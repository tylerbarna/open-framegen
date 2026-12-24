#include "gpu/nvof_backend.h"

#include "gpu/shader_compiler.h"

#include "nvOpticalFlowD3D11.h"

#include <algorithm>
#include <filesystem>
#include <vector>

namespace ofg {

namespace {

using PfnNvOFAPICreateInstanceD3D11 = NV_OF_STATUS(NVOFAPI*)(uint32_t, NV_OF_D3D11_API_FUNCTION_LIST*);

bool query_cap_min(
    const NV_OF_D3D11_API_FUNCTION_LIST& api,
    NvOFHandle handle,
    NV_OF_CAPS cap,
    uint32_t& out_val) {
    uint32_t count = 0;
    if (api.nvOFGetCaps(handle, cap, nullptr, &count) != NV_OF_SUCCESS || count == 0) {
        return false;
    }
    std::vector<uint32_t> vals(count, 0u);
    if (api.nvOFGetCaps(handle, cap, vals.data(), &count) != NV_OF_SUCCESS) {
        return false;
    }
    out_val = vals[0];
    return true;
}

bool supports_format(
    const NV_OF_D3D11_API_FUNCTION_LIST& api,
    NvOFHandle handle,
    NV_OF_BUFFER_USAGE usage,
    DXGI_FORMAT fmt) {
    uint32_t count = 0;
    if (api.nvOFGetSurfaceFormatCountD3D11(handle, usage, NV_OF_MODE_OPTICALFLOW, &count) != NV_OF_SUCCESS || count == 0) {
        return false;
    }
    std::vector<DXGI_FORMAT> fmts(count);
    if (api.nvOFGetSurfaceFormatD3D11(handle, usage, NV_OF_MODE_OPTICALFLOW, fmts.data()) != NV_OF_SUCCESS) {
        return false;
    }
    return std::find(fmts.begin(), fmts.end(), fmt) != fmts.end();
}

} // namespace

struct NvOfBackend::Impl {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    ID3D11Buffer* cbuffer = nullptr;

    HMODULE dll = nullptr;
    NV_OF_D3D11_API_FUNCTION_LIST api{};
    NvOFHandle handle = nullptr;

    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_pack_luma;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_convert_flow;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_splat_midpoint;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_resolve_midpoint;

    static constexpr int kLumaSlots = 4;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> luma_tex[kLumaSlots];
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> luma_uav[kLumaSlots];
    NvOFGPUBufferHandle luma_of[kLumaSlots]{};
    int curr_slot = 0;
    bool temporal_reset_pending = true;
    bool bidirectional = false;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> raw_flow_tex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> raw_flow_srv;
    NvOFGPUBufferHandle raw_flow_of = nullptr;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> bwd_flow_tex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> bwd_flow_srv;
    NvOFGPUBufferHandle bwd_flow_of = nullptr;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> splat_fwd_tex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> splat_fwd_srv;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> splat_fwd_uav;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> splat_bwd_tex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> splat_bwd_srv;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> splat_bwd_uav;

    Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_clamp;
};

NvOfBackend::NvOfBackend() = default;

NvOfBackend::~NvOfBackend() {
    shutdown();
}

bool NvOfBackend::initialize(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    uint32_t width,
    uint32_t height,
    ID3D11Buffer* cbuffer,
    const std::wstring& shader_dir,
    QualityPreset quality) {
    shutdown();

    if (!device || !context || !cbuffer || width == 0 || height == 0) {
        status_detail_ = "Invalid parameters for NvOfBackend";
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_dev)))) {
        status_detail_ = "No IDXGIDevice interface";
        return false;
    }
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgi_dev->GetAdapter(&adapter))) {
        status_detail_ = "Failed to query DXGI adapter";
        return false;
    }
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(adapter->GetDesc(&desc)) || desc.VendorId != 0x10DE) {
        status_detail_ = "Non-NVIDIA D3D11 adapter; using HLSL flow";
        return false;
    }

    impl_ = std::make_unique<Impl>();
    impl_->device = device;
    impl_->context = context;
    impl_->cbuffer = cbuffer;

    impl_->dll = LoadLibraryExW(L"nvofapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!impl_->dll) {
        status_detail_ = "nvofapi64.dll not present";
        shutdown();
        return false;
    }

    auto create_inst = reinterpret_cast<PfnNvOFAPICreateInstanceD3D11>(
        GetProcAddress(impl_->dll, "NvOFAPICreateInstanceD3D11"));
    if (!create_inst || create_inst(NV_OF_API_VERSION, &impl_->api) != NV_OF_SUCCESS) {
        status_detail_ = "NvOFAPICreateInstanceD3D11 failed";
        shutdown();
        return false;
    }

    if (impl_->api.nvCreateOpticalFlowD3D11(device, context, &impl_->handle) != NV_OF_SUCCESS || !impl_->handle) {
        status_detail_ = "nvCreateOpticalFlowD3D11 unavailable on this GPU";
        shutdown();
        return false;
    }

    uint32_t min_w = 160;
    uint32_t min_h = 160;
    uint32_t max_w = 8192;
    uint32_t max_h = 8192;
    query_cap_min(impl_->api, impl_->handle, NV_OF_CAPS_WIDTH_MIN, min_w);
    query_cap_min(impl_->api, impl_->handle, NV_OF_CAPS_HEIGHT_MIN, min_h);
    query_cap_min(impl_->api, impl_->handle, NV_OF_CAPS_WIDTH_MAX, max_w);
    query_cap_min(impl_->api, impl_->handle, NV_OF_CAPS_HEIGHT_MAX, max_h);

    const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    const uint32_t half_w = std::max(1u, (width + 1u) / 2u);
    const uint32_t half_h = std::max(1u, (height + 1u) / 2u);
    const bool want_half = (pixels >= 1920ULL * 1080ULL || quality == QualityPreset::Performance) &&
                           (half_w >= min_w && half_h >= min_h && half_w <= max_w && half_h <= max_h);

    const uint32_t of_w = want_half ? half_w : width;
    const uint32_t of_h = want_half ? half_h : height;
    if (of_w < min_w || of_h < min_h || of_w > max_w || of_h > max_h) {
        status_detail_ = "Resolution outside NVOFA hardware bounds";
        shutdown();
        return false;
    }

    if (!supports_format(impl_->api, impl_->handle, NV_OF_BUFFER_USAGE_INPUT, DXGI_FORMAT_R8_UNORM) ||
        !supports_format(impl_->api, impl_->handle, NV_OF_BUFFER_USAGE_OUTPUT, DXGI_FORMAT_R16G16_SINT)) {
        status_detail_ = "Required R8_UNORM / R16G16_SINT NVOFA surface formats unsupported";
        shutdown();
        return false;
    }

    NV_OF_INIT_PARAMS init{};
    init.width = of_w;
    init.height = of_h;
    init.outGridSize = NV_OF_OUTPUT_VECTOR_GRID_SIZE_4;
    init.hintGridSize = NV_OF_HINT_VECTOR_GRID_SIZE_UNDEFINED;
    init.mode = NV_OF_MODE_OPTICALFLOW;
    // Judge by the size the flow runs at: half resolution above 1080p, so 1440p can afford the better level too.
    const uint64_t of_pixels = static_cast<uint64_t>(of_w) * of_h;
    init.perfLevel = (quality == QualityPreset::Quality && of_pixels <= 1920ULL * 1080ULL)
        ? NV_OF_PERF_LEVEL_MEDIUM
        : NV_OF_PERF_LEVEL_FAST;
    init.enableExternalHints = NV_OF_FALSE;
    init.enableOutputCost = NV_OF_FALSE;
    init.disparityRange = NV_OF_STEREO_DISPARITY_RANGE_UNDEFINED;
    init.enableRoi = NV_OF_FALSE;
    init.predDirection = NV_OF_PRED_DIRECTION_BOTH;
    init.enableGlobalFlow = NV_OF_FALSE;
    init.inputBufferFormat = NV_OF_BUFFER_FORMAT_GRAYSCALE8;

    NV_OF_STATUS st = impl_->api.nvOFInit(impl_->handle, &init);
    if (st != NV_OF_SUCCESS && init.perfLevel == NV_OF_PERF_LEVEL_SLOW) {
        init.perfLevel = NV_OF_PERF_LEVEL_MEDIUM;
        st = impl_->api.nvOFInit(impl_->handle, &init);
    }
    if (st != NV_OF_SUCCESS && init.perfLevel != NV_OF_PERF_LEVEL_FAST) {
        init.perfLevel = NV_OF_PERF_LEVEL_FAST;
        st = impl_->api.nvOFInit(impl_->handle, &init);
    }
    if (st != NV_OF_SUCCESS) {
        init.predDirection = NV_OF_PRED_DIRECTION_FORWARD;
        init.perfLevel = (quality == QualityPreset::Performance)
            ? NV_OF_PERF_LEVEL_FAST
            : ((quality == QualityPreset::Quality) ? NV_OF_PERF_LEVEL_MEDIUM : NV_OF_PERF_LEVEL_FAST);
        st = impl_->api.nvOFInit(impl_->handle, &init);
        if (st != NV_OF_SUCCESS && init.perfLevel != NV_OF_PERF_LEVEL_FAST) {
            init.perfLevel = NV_OF_PERF_LEVEL_FAST;
            st = impl_->api.nvOFInit(impl_->handle, &init);
        }
    }
    if (st != NV_OF_SUCCESS) {
        status_detail_ = "nvOFInit failed";
        shutdown();
        return false;
    }
    impl_->bidirectional = (init.predDirection == NV_OF_PRED_DIRECTION_BOTH);

    width_ = width;
    height_ = height;
    half_res_ = want_half;
    of_w_ = of_w;
    of_h_ = of_h;
    raw_flow_w_ = std::max(1u, (of_w + 3u) / 4u);
    raw_flow_h_ = std::max(1u, (of_h + 3u) / 4u);
    flow_w_ = std::max(1u, (width + 3u) / 4u);
    flow_h_ = std::max(1u, (height + 3u) / 4u);

    D3D11_TEXTURE2D_DESC in_desc{};
    in_desc.Width = of_w_;
    in_desc.Height = of_h_;
    in_desc.MipLevels = 1;
    in_desc.ArraySize = 1;
    in_desc.Format = DXGI_FORMAT_R8_UNORM;
    in_desc.SampleDesc.Count = 1;
    in_desc.Usage = D3D11_USAGE_DEFAULT;
    in_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

    for (int i = 0; i < Impl::kLumaSlots; ++i) {
        if (FAILED(device->CreateTexture2D(&in_desc, nullptr, &impl_->luma_tex[i])) ||
            FAILED(device->CreateUnorderedAccessView(impl_->luma_tex[i].Get(), nullptr, &impl_->luma_uav[i])) ||
            impl_->api.nvOFRegisterResourceD3D11(impl_->handle, impl_->luma_tex[i].Get(), &impl_->luma_of[i]) != NV_OF_SUCCESS) {
            status_detail_ = "Failed to register NVOFA input buffer";
            shutdown();
            return false;
        }
    }

    D3D11_TEXTURE2D_DESC out_desc{};
    out_desc.Width = raw_flow_w_;
    out_desc.Height = raw_flow_h_;
    out_desc.MipLevels = 1;
    out_desc.ArraySize = 1;
    out_desc.Format = DXGI_FORMAT_R16G16_SINT;
    out_desc.SampleDesc.Count = 1;
    out_desc.Usage = D3D11_USAGE_DEFAULT;
    out_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

    if (FAILED(device->CreateTexture2D(&out_desc, nullptr, &impl_->raw_flow_tex)) ||
        FAILED(device->CreateShaderResourceView(impl_->raw_flow_tex.Get(), nullptr, &impl_->raw_flow_srv)) ||
        impl_->api.nvOFRegisterResourceD3D11(impl_->handle, impl_->raw_flow_tex.Get(), &impl_->raw_flow_of) != NV_OF_SUCCESS) {
        status_detail_ = "Failed to register NVOFA output flow buffer";
        shutdown();
        return false;
    }

    if (impl_->bidirectional) {
        if (FAILED(device->CreateTexture2D(&out_desc, nullptr, &impl_->bwd_flow_tex)) ||
            FAILED(device->CreateShaderResourceView(impl_->bwd_flow_tex.Get(), nullptr, &impl_->bwd_flow_srv)) ||
            impl_->api.nvOFRegisterResourceD3D11(impl_->handle, impl_->bwd_flow_tex.Get(), &impl_->bwd_flow_of) != NV_OF_SUCCESS) {
            status_detail_ = "Failed to register NVOFA backward flow buffer";
            shutdown();
            return false;
        }

        D3D11_TEXTURE2D_DESC sp_desc{};
        sp_desc.Width = raw_flow_w_;
        sp_desc.Height = raw_flow_h_;
        sp_desc.MipLevels = 1;
        sp_desc.ArraySize = 1;
        sp_desc.Format = DXGI_FORMAT_R32_UINT;
        sp_desc.SampleDesc.Count = 1;
        sp_desc.Usage = D3D11_USAGE_DEFAULT;
        sp_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

        if (FAILED(device->CreateTexture2D(&sp_desc, nullptr, &impl_->splat_fwd_tex)) ||
            FAILED(device->CreateShaderResourceView(impl_->splat_fwd_tex.Get(), nullptr, &impl_->splat_fwd_srv)) ||
            FAILED(device->CreateUnorderedAccessView(impl_->splat_fwd_tex.Get(), nullptr, &impl_->splat_fwd_uav)) ||
            FAILED(device->CreateTexture2D(&sp_desc, nullptr, &impl_->splat_bwd_tex)) ||
            FAILED(device->CreateShaderResourceView(impl_->splat_bwd_tex.Get(), nullptr, &impl_->splat_bwd_srv)) ||
            FAILED(device->CreateUnorderedAccessView(impl_->splat_bwd_tex.Get(), nullptr, &impl_->splat_bwd_uav))) {
            status_detail_ = "Failed to create NVOFA midpoint splat buffers";
            shutdown();
            return false;
        }

        D3D11_SAMPLER_DESC samp_desc{};
        samp_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        samp_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp_desc.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device->CreateSamplerState(&samp_desc, &impl_->linear_clamp))) {
            status_detail_ = "Failed to create NVOFA linear sampler";
            shutdown();
            return false;
        }
    }

    try {
        std::wstring dir = shader_dir.empty() ? default_shader_dir() : shader_dir;
        std::filesystem::path base(dir);
        impl_->cs_pack_luma = compile_compute_shader(device, (base / L"nvof_convert.hlsl").wstring(), "CSPackLumaR8");
        impl_->cs_convert_flow = compile_compute_shader(device, (base / L"nvof_convert.hlsl").wstring(), "CSConvertNvOfFlow");
        if (impl_->bidirectional) {
            impl_->cs_splat_midpoint = compile_compute_shader(device, (base / L"nvof_convert.hlsl").wstring(), "CSSplatNvOfMidpoint");
            impl_->cs_resolve_midpoint = compile_compute_shader(device, (base / L"nvof_convert.hlsl").wstring(), "CSResolveNvOfMidpoint");
        }
    } catch (const std::exception& ex) {
        status_detail_ = ex.what();
        shutdown();
        return false;
    }

    impl_->curr_slot = 0;
    impl_->temporal_reset_pending = true;
    ready_ = true;
    has_bidirectional_ = impl_->bidirectional;
    status_detail_ = impl_->bidirectional
        ? (half_res_ ? "NVOFA hardware flow initialized (half-res 4x4 S10.5 bidirectional midpoint)"
                     : "NVOFA hardware flow initialized (4x4 S10.5 bidirectional midpoint)")
        : "NVOFA hardware flow initialized (4x4 S10.5)";
    return true;
}

void NvOfBackend::pack_frame_luma_and_half(
    ID3D11ShaderResourceView* color_srv,
    ID3D11UnorderedAccessView* half_luma_uav,
    uint32_t half_w,
    uint32_t half_h) {
    if (!ready_ || !impl_ || !color_srv || !half_luma_uav) return;
    impl_->curr_slot = (impl_->curr_slot + 1) % Impl::kLumaSlots;

    ID3D11ShaderResourceView* srvs[] = {color_srv};
    ID3D11UnorderedAccessView* uavs[] = {impl_->luma_uav[impl_->curr_slot].Get(), half_luma_uav};
    ID3D11Buffer* cbs[] = {impl_->cbuffer};
    impl_->context->CSSetShader(impl_->cs_pack_luma.Get(), nullptr, 0);
    impl_->context->CSSetConstantBuffers(0, 1, cbs);
    impl_->context->CSSetShaderResources(0, 1, srvs);
    impl_->context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    impl_->context->Dispatch((half_w + 15u) / 16u, (half_h + 15u) / 16u, 1u);

    ID3D11ShaderResourceView* null_srv[1] = {};
    ID3D11UnorderedAccessView* null_uav[2] = {};
    impl_->context->CSSetShaderResources(0, 1, null_srv);
    impl_->context->CSSetUnorderedAccessViews(0, 2, null_uav, nullptr);
}

void NvOfBackend::reset_temporal_state() {
    if (!impl_) return;
    impl_->curr_slot = 0;
    impl_->temporal_reset_pending = true;
}

bool NvOfBackend::submit_execute(bool reset_temporal_hints) {
    if (!ready_ || !impl_) return false;

    const int prev_slot = (impl_->curr_slot + Impl::kLumaSlots - 1) % Impl::kLumaSlots;
    const bool force_reset = reset_temporal_hints || impl_->temporal_reset_pending;
    NV_OF_EXECUTE_INPUT_PARAMS in_params{};
    in_params.inputFrame = impl_->luma_of[prev_slot];
    in_params.referenceFrame = impl_->luma_of[impl_->curr_slot];
    in_params.disableTemporalHints = force_reset ? NV_OF_TRUE : NV_OF_FALSE;

    NV_OF_EXECUTE_OUTPUT_PARAMS out_params{};
    out_params.outputBuffer = impl_->raw_flow_of;
    if (impl_->bidirectional) {
        out_params.bwdOutputBuffer = impl_->bwd_flow_of;
    }

    // Submit pending D3D11 compute writes to luma_tex before the OFA engine reads them.
    impl_->context->Flush();

    if (impl_->api.nvOFExecute(impl_->handle, &in_params, &out_params) != NV_OF_SUCCESS) {
        return false;
    }
    impl_->temporal_reset_pending = false;
    return true;
}

void NvOfBackend::resolve_flow(
    ID3D11ShaderResourceView* prev_luma_qtr_srv,
    ID3D11ShaderResourceView* curr_luma_qtr_srv,
    ID3D11UnorderedAccessView* out_flow_rg16f_uav,
    uint32_t out_flow_w,
    uint32_t out_flow_h,
    ID3D11UnorderedAccessView* out_occ_rg8_uav) {
    if (!ready_ || !impl_ || !out_flow_rg16f_uav) return;

    ID3D11ShaderResourceView* null_srvs[6] = {};
    ID3D11UnorderedAccessView* null_uavs[2] = {};
    ID3D11Buffer* cbs[] = {impl_->cbuffer};
    const uint32_t raw_gx = (raw_flow_w_ + 15u) / 16u;
    const uint32_t raw_gy = (raw_flow_h_ + 15u) / 16u;
    const uint32_t dst_gx = (out_flow_w + 15u) / 16u;
    const uint32_t dst_gy = (out_flow_h + 15u) / 16u;

    if (impl_->bidirectional && prev_luma_qtr_srv && curr_luma_qtr_srv && out_occ_rg8_uav) {
        // 1. Clear midpoint splat buffers via native UAV clear
        const UINT zero[4] = {0u, 0u, 0u, 0u};
        impl_->context->ClearUnorderedAccessViewUint(impl_->splat_fwd_uav.Get(), zero);
        impl_->context->ClearUnorderedAccessViewUint(impl_->splat_bwd_uav.Get(), zero);

        // 2. Project forward & backward NVOFA vectors to midpoint (alpha=0.5)
        ID3D11ShaderResourceView* splat_srvs[] = {impl_->raw_flow_srv.Get(), impl_->bwd_flow_srv.Get()};
        ID3D11UnorderedAccessView* splat_uavs[] = {impl_->splat_fwd_uav.Get(), impl_->splat_bwd_uav.Get()};
        impl_->context->CSSetShader(impl_->cs_splat_midpoint.Get(), nullptr, 0);
        impl_->context->CSSetConstantBuffers(0, 1, cbs);
        impl_->context->CSSetShaderResources(0, 2, splat_srvs);
        impl_->context->CSSetUnorderedAccessViews(0, 2, splat_uavs, nullptr);
        impl_->context->Dispatch(raw_gx, raw_gy, 1u);
        impl_->context->CSSetShaderResources(0, 2, null_srvs);
        impl_->context->CSSetUnorderedAccessViews(0, 2, null_uavs, nullptr);

        // 3. Resolve best midpoint flow & forward-backward occlusion confidence at quarter-res
        ID3D11ShaderResourceView* res_srvs[] = {
            impl_->raw_flow_srv.Get(),
            impl_->bwd_flow_srv.Get(),
            impl_->splat_fwd_srv.Get(),
            impl_->splat_bwd_srv.Get(),
            prev_luma_qtr_srv,
            curr_luma_qtr_srv
        };
        ID3D11UnorderedAccessView* res_uavs[] = {out_flow_rg16f_uav, out_occ_rg8_uav};
        ID3D11SamplerState* samps[] = {impl_->linear_clamp.Get()};
        ID3D11SamplerState* null_samp[1] = {};
        impl_->context->CSSetShader(impl_->cs_resolve_midpoint.Get(), nullptr, 0);
        impl_->context->CSSetConstantBuffers(0, 1, cbs);
        impl_->context->CSSetSamplers(0, 1, samps);
        impl_->context->CSSetShaderResources(0, 6, res_srvs);
        impl_->context->CSSetUnorderedAccessViews(0, 2, res_uavs, nullptr);
        impl_->context->Dispatch(dst_gx, dst_gy, 1u);
        impl_->context->CSSetSamplers(0, 1, null_samp);
        impl_->context->CSSetShaderResources(0, 6, null_srvs);
        impl_->context->CSSetUnorderedAccessViews(0, 2, null_uavs, nullptr);
        return;
    }

    ID3D11ShaderResourceView* srvs[] = {impl_->raw_flow_srv.Get()};
    ID3D11UnorderedAccessView* uavs[] = {out_flow_rg16f_uav};
    impl_->context->CSSetShader(impl_->cs_convert_flow.Get(), nullptr, 0);
    impl_->context->CSSetConstantBuffers(0, 1, cbs);
    impl_->context->CSSetShaderResources(0, 1, srvs);
    impl_->context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    impl_->context->Dispatch(dst_gx, dst_gy, 1u);
    impl_->context->CSSetShaderResources(0, 1, null_srvs);
    impl_->context->CSSetUnorderedAccessViews(0, 1, null_uavs, nullptr);
}

void NvOfBackend::shutdown() {
    ready_ = false;
    has_bidirectional_ = false;
    half_res_ = false;
    if (!impl_) return;

    if (impl_->handle && impl_->api.nvOFUnregisterResourceD3D11) {
        for (int i = 0; i < Impl::kLumaSlots; ++i) {
            if (impl_->luma_of[i]) {
                impl_->api.nvOFUnregisterResourceD3D11(impl_->luma_of[i]);
                impl_->luma_of[i] = nullptr;
            }
        }
        if (impl_->raw_flow_of) {
            impl_->api.nvOFUnregisterResourceD3D11(impl_->raw_flow_of);
            impl_->raw_flow_of = nullptr;
        }
        if (impl_->bwd_flow_of) {
            impl_->api.nvOFUnregisterResourceD3D11(impl_->bwd_flow_of);
            impl_->bwd_flow_of = nullptr;
        }
    }
    if (impl_->handle && impl_->api.nvOFDestroy) {
        impl_->api.nvOFDestroy(impl_->handle);
        impl_->handle = nullptr;
    }
    if (impl_->dll) {
        FreeLibrary(impl_->dll);
        impl_->dll = nullptr;
    }
    impl_.reset();
    width_ = 0;
    height_ = 0;
    of_w_ = 0;
    of_h_ = 0;
    raw_flow_w_ = 0;
    raw_flow_h_ = 0;
    flow_w_ = 0;
    flow_h_ = 0;
}

} // namespace ofg
