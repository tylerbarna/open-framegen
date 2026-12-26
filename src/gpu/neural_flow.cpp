#include "gpu/neural_flow.h"

#include "core/hr_check.h"
#include "gpu/neural_layout.h"
#include "gpu/shader_compiler.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <utility>

namespace ofg {

namespace {

struct alignas(16) NeuralParamsCB {
    uint32_t level_size[2];
    uint32_t coarse_size[2];
    uint32_t fine_size[2];
    float phase;
    float pad;
};
static_assert(sizeof(NeuralParamsCB) == 32, "must match neural_common.hlsli");

constexpr uint32_t kGroup = 8u;

} // namespace

NeuralFlow::Array NeuralFlow::create_array(uint32_t w, uint32_t h, uint32_t channels) const {
    Array a;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    const bool plain = channels == 0u;  // two channels, not an array
    desc.ArraySize = plain ? 1u : (channels + 3u) / 4u;
    desc.Format = plain ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    throw_if_failed(device_->CreateTexture2D(&desc, nullptr, &a.tex), "CreateTexture2D(neural) failed");

    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = desc.Format;
    srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    srv.Texture2DArray.MipLevels = 1;
    srv.Texture2DArray.ArraySize = desc.ArraySize;
    throw_if_failed(device_->CreateShaderResourceView(a.tex.Get(), plain ? nullptr : &srv, &a.srv), "CreateSRV(neural) failed");

    D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = desc.Format;
    uav.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
    uav.Texture2DArray.ArraySize = desc.ArraySize;
    throw_if_failed(device_->CreateUnorderedAccessView(a.tex.Get(), plain ? nullptr : &uav, &a.uav), "CreateUAV(neural) failed");
    return a;
}

void NeuralFlow::load_shaders(const std::wstring& shader_dir) {
    const std::filesystem::path base = std::filesystem::path(shader_dir) / L"neural";
    auto load = [&](const std::string& name) {
        return compile_compute_shader(device_, (base / (name + ".hlsl")).wstring(), name.c_str());
    };
    pack_ = compile_compute_shader(device_, (base / L"CSNeuralPack.hlsl").wstring(), "CSNeuralPack");
    auto load_level = [&](const std::string& first, int blocks) {
        std::vector<Shader> passes{load(first)};
        for (int b = 0; b < blocks; ++b) passes.push_back(load(first + "Block" + std::to_string(b)));
        return passes;
    };
    describe_passes_.clear();
    look_passes_.clear();
    for (int level = 0; level < kLevels; ++level) {
        const std::string n = std::to_string(level);
        describe_passes_.push_back(load_level("CSNeuralDescribe" + n, neural_layout::kDescribeBlocks[level]));
        look_passes_.push_back(load_level("CSNeuralLook" + n, neural_layout::kLookBlocks[level]));
        move_passes_[level] = load("CSNeuralMove" + n);
    }
}

void NeuralFlow::initialize(
    ID3D11Device* device, ID3D11DeviceContext* context, uint32_t width, uint32_t height, const std::wstring& shader_dir) {
    device_ = device;
    context_ = context;
    // Same rounding as the app's luma pyramid, which the motion comes from
    fine_w_ = std::max(1u, ((width + 1u) / 2u + 1u) / 2u);
    fine_h_ = std::max(1u, ((height + 1u) / 2u + 1u) / 2u);
    uint32_t w = fine_w_, h = fine_h_;
    for (int level = 0; level < kLevels; ++level) {
        w = std::max(1u, (w + 1u) / 2u);
        h = std::max(1u, (h + 1u) / 2u);
        w_[level] = w;
        h_[level] = h;
    }

    if (move_passes_[kLevels - 1] == nullptr) load_shaders(shader_dir);  // not again for a new frame size

    for (int level = 0; level < kLevels; ++level) {
        for (auto& side : features_) side[level] = create_array(w_[level], h_[level], neural_layout::kDescribeChannels[level]);
        scratch_[level] = create_array(w_[level], h_[level], neural_layout::kDescribeChannels[level]);
        for (auto& side : state_) side[level] = create_array(w_[level], h_[level], neural_layout::kLookChannels[level]);
        peaks_[level] = create_array(w_[level], h_[level], 0u);
        moves_[level] = level == 0 ? create_array(w_[0] * 2u, h_[0] * 2u, 8u) : create_array(w_[level], h_[level], 8u);
    }
    packed_ = create_array(w_[0], h_[0], 12u);

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(NeuralParamsCB);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    throw_if_failed(device_->CreateBuffer(&cb, nullptr, &params_), "CreateBuffer(neural) failed");

    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    throw_if_failed(device_->CreateSamplerState(&sampler, &linear_clamp_), "CreateSamplerState(neural) failed");
}

void NeuralFlow::bind_level(int level, float phase) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    throw_if_failed(context_->Map(params_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped), "Map(neural) failed");
    const int coarse = std::min(level + 1, kLevels - 1);
    const NeuralParamsCB cb{{w_[level], h_[level]}, {w_[coarse], h_[coarse]}, {fine_w_, fine_h_}, phase, 0.0f};
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context_->Unmap(params_.Get(), 0);
    context_->CSSetConstantBuffers(0, 1, params_.GetAddressOf());
    context_->CSSetSamplers(0, 1, linear_clamp_.GetAddressOf());
}

void NeuralFlow::run(ID3D11ComputeShader* cs, const std::vector<ID3D11ShaderResourceView*>& inputs, const Array& out, int level,
                     ID3D11UnorderedAccessView* second) {
    ID3D11UnorderedAccessView* uavs[2] = {out.uav.Get(), second};
    ID3D11UnorderedAccessView* no_uavs[2] = {};
    const std::vector<ID3D11ShaderResourceView*> no_srvs(inputs.size(), nullptr);
    context_->CSSetShader(cs, nullptr, 0);
    context_->CSSetShaderResources(0, static_cast<UINT>(inputs.size()), inputs.data());
    context_->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    context_->Dispatch((w_[level] + kGroup - 1u) / kGroup, (h_[level] + kGroup - 1u) / kGroup, 1u);
    context_->CSSetShaderResources(0, static_cast<UINT>(no_srvs.size()), no_srvs.data());
    context_->CSSetUnorderedAccessViews(0, 2, no_uavs, nullptr);
}

void NeuralFlow::describe(ID3D11ShaderResourceView* frame) {
    for (int level = 0; level < kLevels; ++level) std::swap(features_[0][level], features_[1][level]);
    bind_level(0, 0.5f);
    run(pack_.Get(), {frame}, packed_, 0);
    for (int level = 0; level < kLevels; ++level) {
        if (level > 0) bind_level(level, 0.5f);
        const auto& passes = describe_passes_[level];
        // Alternate so that the last pass writes into features_
        const Array* target[2] = {&features_[1][level], &scratch_[level]};
        ID3D11ShaderResourceView* source = (level == 0 ? packed_ : features_[1][level - 1]).srv.Get();
        for (size_t i = 0; i < passes.size(); ++i) {
            const Array& out = *target[(passes.size() - 1u - i) & 1u];
            run(passes[i].Get(), {source}, out, level);
            source = out.srv.Get();
        }
    }
}

ID3D11ShaderResourceView* NeuralFlow::estimate(ID3D11ShaderResourceView* motion, float phase) {
    for (int level = kLevels - 1; level >= 0; --level) {
        bind_level(level, phase);
        ID3D11ShaderResourceView* coarse = level < kLevels - 1 ? moves_[level + 1].srv.Get() : nullptr;
        ID3D11ShaderResourceView* coarse_state = level < kLevels - 1 ? state_[state_at_[level + 1]][level + 1].srv.Get() : nullptr;
        const auto& passes = look_passes_[level];
        int at = 0;
        run(passes[0].Get(), {features_[0][level].srv.Get(), features_[1][level].srv.Get(), motion, coarse, coarse_state},
            state_[at][level], level, peaks_[level].uav.Get());
        for (size_t i = 1; i < passes.size(); ++i) {
            run(passes[i].Get(), {state_[at][level].srv.Get()}, state_[1 - at][level], level);
            at = 1 - at;
        }
        state_at_[level] = at;
        run(move_passes_[level].Get(), {state_[at][level].srv.Get(), nullptr, motion, coarse, peaks_[level].srv.Get()}, moves_[level], level);
    }
    return moves_[0].srv.Get();
}

} // namespace ofg
