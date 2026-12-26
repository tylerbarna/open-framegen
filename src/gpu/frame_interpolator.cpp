#include "gpu/frame_interpolator.h"

#include "core/hr_check.h"
#include "gpu/shader_compiler.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <thread>

namespace ofg {

namespace {

uint32_t div_ceil_2(uint32_t v) {
    return std::max(1u, (v + 1u) / 2u);
}

// Waits for a GPU query, but not forever: a result that never arrives would otherwise spin one CPU core for good.
HRESULT wait_query(ID3D11DeviceContext* context, ID3D11Query* query, void* data, UINT size) {
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    HRESULT hr = context->GetData(query, data, size, 0u);
    while (hr == S_FALSE) {
        if (std::chrono::steady_clock::now() > give_up) {
            std::cerr << "GPU timer result did not arrive within 2 s; skipping it\n";
            return DXGI_ERROR_WAIT_TIMEOUT;
        }
        std::this_thread::yield();
        hr = context->GetData(query, data, size, 0u);
    }
    return hr;
}

// Must match numthreads in warp_composite.hlsl and flow_pyramid.hlsl. Pixels there take very different paths, and a
// group waits for its slowest pixel, so small groups finish sooner.
constexpr uint32_t kWarpGroup = 8u;
constexpr uint32_t kFlowGroup = 8u;

} // namespace

FrameInterpolator::FrameInterpolator(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const ShaderParamsConfig& shader_cfg,
    const std::wstring& shader_dir,
    BackendKind requested_backend,
    QualityPreset requested_quality)
    : device_(device),
      context_(context),
      cfg_(shader_cfg),
      shader_dir_(shader_dir.empty() ? default_shader_dir() : shader_dir),
      requested_backend_(requested_backend),
      requested_quality_(requested_quality) {
    std::filesystem::path base(shader_dir_);

    cs_luma_half_          = compile_compute_shader(device_, (base / L"pyramid_cut.hlsl").wstring(), "CSLumaHalf");
    cs_downsample_2x_      = compile_compute_shader(device_, (base / L"pyramid_cut.hlsl").wstring(), "CSDownsample2x");
    cs_scene_cut_          = compile_compute_shader(device_, (base / L"pyramid_cut.hlsl").wstring(), "CSSceneCut");
    cs_flow_level_         = compile_compute_shader(device_, (base / L"flow_pyramid.hlsl").wstring(), "CSFlowLevel");
    cs_flow_wide_          = compile_compute_shader(device_, (base / L"flow_pyramid.hlsl").wstring(), "CSFlowWide");
    cs_flow_rescue_        = compile_compute_shader(device_, (base / L"flow_pyramid.hlsl").wstring(), "CSFlowRescue");
    cs_flow_rescue_fine_   = compile_compute_shader(device_, (base / L"flow_pyramid.hlsl").wstring(), "CSFlowRescueFine");
    cs_flow_level_balanced_= compile_compute_shader(device_, (base / L"flow_pyramid.hlsl").wstring(), "CSFlowLevelBalanced");
    cs_flow_median_        = compile_compute_shader(device_, (base / L"flow_pyramid.hlsl").wstring(), "CSFlowMedian");
    cs_disocclusion_       = compile_compute_shader(device_, (base / L"disocclusion.hlsl").wstring(), "CSDisocclusion");
    cs_motion_cells_       = compile_compute_shader(device_, (base / L"disocclusion.hlsl").wstring(), "CSMotionCells");
    cs_motion_regions_     = compile_compute_shader(device_, (base / L"disocclusion.hlsl").wstring(), "CSMotionRegions");
    cs_frame_score_        = compile_compute_shader(device_, (base / L"disocclusion.hlsl").wstring(), "CSFrameScore");
    cs_hud_mask_           = compile_compute_shader(device_, (base / L"hud_mask.hlsl").wstring(), "CSHudMask");
    cs_hud_dilate_         = compile_compute_shader(device_, (base / L"hud_mask.hlsl").wstring(), "CSHudDilate");
    cs_warp_composite_     = compile_compute_shader(device_, (base / L"warp_composite.hlsl").wstring(), "CSWarpComposite");
    cs_fps_overlay_        = compile_compute_shader(device_, (base / L"fps_overlay.hlsl").wstring(), "CSFpsOverlay");

    D3D11_BUFFER_DESC cb_desc{};
    cb_desc.ByteWidth = sizeof(FrameParamsCB);
    cb_desc.Usage = D3D11_USAGE_DYNAMIC;
    cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    throw_if_failed(device_->CreateBuffer(&cb_desc, nullptr, &cbuffer_), "CreateBuffer(FrameParamsCB) failed");

    D3D11_BUFFER_DESC fps_cb_desc{};
    fps_cb_desc.ByteWidth = sizeof(FpsOverlayCB);
    fps_cb_desc.Usage = D3D11_USAGE_DYNAMIC;
    fps_cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    fps_cb_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    throw_if_failed(device_->CreateBuffer(&fps_cb_desc, nullptr, &fps_overlay_cbuffer_), "CreateBuffer(FpsOverlayCB) failed");

    D3D11_SAMPLER_DESC samp_desc{};
    samp_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.MaxLOD = D3D11_FLOAT32_MAX;
    throw_if_failed(device_->CreateSamplerState(&samp_desc, &linear_clamp_), "CreateSamplerState failed");

    D3D11_BUFFER_DESC cut_desc{};
    cut_desc.ByteWidth = sizeof(uint32_t);
    cut_desc.Usage = D3D11_USAGE_DEFAULT;
    cut_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    cut_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    cut_desc.StructureByteStride = sizeof(uint32_t);
    throw_if_failed(device_->CreateBuffer(&cut_desc, nullptr, &cut_flag_buf_), "CreateBuffer(cut_flag) failed");

    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc{};
    uav_desc.Format = DXGI_FORMAT_UNKNOWN;
    uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.NumElements = 1;
    throw_if_failed(device_->CreateUnorderedAccessView(cut_flag_buf_.Get(), &uav_desc, &cut_flag_uav_), "CreateUAV(cut_flag) failed");

    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = DXGI_FORMAT_UNKNOWN;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srv_desc.Buffer.NumElements = 1;
    throw_if_failed(device_->CreateShaderResourceView(cut_flag_buf_.Get(), &srv_desc, &cut_flag_srv_), "CreateSRV(cut_flag) failed");

    D3D11_BUFFER_DESC cut_stg_desc{};
    cut_stg_desc.ByteWidth = sizeof(uint32_t);
    cut_stg_desc.Usage = D3D11_USAGE_STAGING;
    cut_stg_desc.BindFlags = 0;
    cut_stg_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    cut_stg_desc.MiscFlags = 0;
    throw_if_failed(device_->CreateBuffer(&cut_stg_desc, nullptr, &cut_flag_staging_), "CreateBuffer(cut_flag_staging) failed");

    const uint32_t score_init[3] = {0u, 0u, 0u};
    D3D11_SUBRESOURCE_DATA score_data{score_init, 0, 0};
    cut_desc.ByteWidth = sizeof(score_init);
    uav_desc.Buffer.NumElements = 3;
    srv_desc.Buffer.NumElements = 3;
    cut_stg_desc.ByteWidth = sizeof(score_init);
    throw_if_failed(device_->CreateBuffer(&cut_desc, &score_data, &score_buf_), "CreateBuffer(score) failed");
    throw_if_failed(device_->CreateUnorderedAccessView(score_buf_.Get(), &uav_desc, &score_uav_), "CreateUAV(score) failed");
    throw_if_failed(device_->CreateShaderResourceView(score_buf_.Get(), &srv_desc, &score_srv_), "CreateSRV(score) failed");
    throw_if_failed(device_->CreateBuffer(&cut_stg_desc, nullptr, &score_staging_), "CreateBuffer(score_staging) failed");

    D3D11_QUERY_DESC qd_disjoint{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    D3D11_QUERY_DESC qd_ts{D3D11_QUERY_TIMESTAMP, 0};
    for (int s = 0; s < kQuerySlots; ++s) {
        throw_if_failed(device_->CreateQuery(&qd_disjoint, &analysis_queries_[s].disjoint), "CreateQuery(analysis disjoint) failed");
        for (auto& q : analysis_queries_[s].ts) {
            throw_if_failed(device_->CreateQuery(&qd_ts, &q), "CreateQuery(analysis timestamp) failed");
        }
        throw_if_failed(device_->CreateQuery(&qd_disjoint, &warp_queries_[s].disjoint), "CreateQuery(warp disjoint) failed");
        for (auto& q : warp_queries_[s].ts) {
            throw_if_failed(device_->CreateQuery(&qd_ts, &q), "CreateQuery(warp timestamp) failed");
        }
    }
}

FrameInterpolator::TexView FrameInterpolator::create_tex2d(uint32_t w, uint32_t h, DXGI_FORMAT fmt, UINT bind_flags) const {
    TexView tv{};
    tv.w = w;
    tv.h = h;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = fmt;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = bind_flags;

    throw_if_failed(device_->CreateTexture2D(&desc, nullptr, &tv.tex), "CreateTexture2D failed");

    if (bind_flags & D3D11_BIND_SHADER_RESOURCE) {
        throw_if_failed(device_->CreateShaderResourceView(tv.tex.Get(), nullptr, &tv.srv), "CreateSRV failed");
    }
    if (bind_flags & D3D11_BIND_UNORDERED_ACCESS) {
        throw_if_failed(device_->CreateUnorderedAccessView(tv.tex.Get(), nullptr, &tv.uav), "CreateUAV failed");
    }
    return tv;
}

void FrameInterpolator::initialize(uint32_t width, uint32_t height, DXGI_FORMAT input_format) {
    width_ = width;
    height_ = height;
    input_format_ = input_format;
    frame_count_ = 0;
    cut_staging_pending_ = false;
    score_staging_pending_ = false;
    score_stats_ = {};
    const UINT no_score[4] = {0u, 0u, 0u, 0u};
    context_->ClearUnorderedAccessViewUint(score_uav_.Get(), no_score);
    last_timings_ = {};
    for (auto& aq : analysis_queries_) aq.pending = false;
    for (auto& wq : warp_queries_) wq.pending = false;
    analysis_q_write_ = 0;
    warp_q_write_ = 0;
    cached_out_tex_.Reset();
    cached_out_uav_.Reset();

    for (auto& r : ring_) {
        r = create_tex2d(width, height, input_format_, D3D11_BIND_SHADER_RESOURCE);
    }

    uint32_t lw = div_ceil_2(width);
    uint32_t lh = div_ceil_2(height);
    for (int lvl = 0; lvl < 5; ++lvl) {
        luma_pyr_[0][lvl] = create_tex2d(lw, lh, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
        luma_pyr_[1][lvl] = create_tex2d(lw, lh, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
        lw = div_ceil_2(lw);
        lh = div_ceil_2(lh);
    }

    flow_l4_    = create_tex2d(luma_pyr_[0][4].w, luma_pyr_[0][4].h, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    flow_l3_    = create_tex2d(luma_pyr_[0][3].w, luma_pyr_[0][3].h, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    flow_l2_    = create_tex2d(luma_pyr_[0][2].w, luma_pyr_[0][2].h, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    flow_l1_    = create_tex2d(luma_pyr_[0][1].w, luma_pyr_[0][1].h, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    flow_final_ = create_tex2d(luma_pyr_[0][1].w, luma_pyr_[0][1].h, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    occ_conf_   = create_tex2d(luma_pyr_[0][1].w, luma_pyr_[0][1].h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    nvof_occ_   = create_tex2d(luma_pyr_[0][1].w, luma_pyr_[0][1].h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    flow_final_8_ = create_tex2d(luma_pyr_[0][2].w, luma_pyr_[0][2].h, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    occ_conf_8_   = create_tex2d(luma_pyr_[0][2].w, luma_pyr_[0][2].h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    motion_cells_   = create_tex2d((width + 15u) / 16u, (height + 15u) / 16u, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    motion_regions_ = create_tex2d(motion_cells_.w, motion_cells_.h, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    hud_seed_   = create_tex2d(width, height, DXGI_FORMAT_R8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    hud_edges_  = create_tex2d(width, height, DXGI_FORMAT_R32_UINT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
    hud_mask_   = create_tex2d(width, height, DXGI_FORMAT_R8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);

    nvof_.shutdown();
    active_backend_ = BackendKind::Hlsl;
    const QualityPreset nvof_req = (requested_quality_ == QualityPreset::Auto) ? QualityPreset::Quality : requested_quality_;
    if (requested_backend_ != BackendKind::Hlsl) {
        if (nvof_.initialize(device_, context_, width_, height_, cbuffer_.Get(), shader_dir_, nvof_req)) {
            active_backend_ = BackendKind::NvOf;
        }
    }

    use_neural_ = false;
    if (cfg_.neural && active_backend_ == BackendKind::NvOf) try {
        neural_.initialize(device_, context_, width_, height_, shader_dir_);
        const std::wstring composite = (std::filesystem::path(shader_dir_) / L"warp_composite.hlsl").wstring();
        cs_neural_doubt_ = compile_compute_shader(device_, composite, "CSNeuralDoubt");
        cs_neural_composite_ = compile_compute_shader(device_, composite, "CSNeuralComposite");
        neural_doubt_ = create_tex2d(motion_cells_.w, motion_cells_.h, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
        use_neural_ = true;
    } catch (const std::exception& e) {
        std::cerr << "[FrameInterpolator] Motion network not available, continuing without it: " << e.what() << "\n";
    }

    if (requested_quality_ != QualityPreset::Auto) {
        active_quality_ = requested_quality_;
    } else if (active_backend_ == BackendKind::NvOf) {
        active_quality_ = QualityPreset::Quality;
    } else {
        bool is_uma = false;
        bool is_warp = false;
        uint64_t vram_mb = 4096;
        D3D11_FEATURE_DATA_D3D11_OPTIONS2 opts2{};
        if (SUCCEEDED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &opts2, sizeof(opts2)))) {
            is_uma = (opts2.UnifiedMemoryArchitecture == TRUE);
        }
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
        if (SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(&dxgi_dev))) && dxgi_dev) {
            Microsoft::WRL::ComPtr<IDXGIAdapter> ad;
            if (SUCCEEDED(dxgi_dev->GetAdapter(&ad)) && ad) {
                DXGI_ADAPTER_DESC desc{};
                if (SUCCEEDED(ad->GetDesc(&desc))) {
                    vram_mb = static_cast<uint64_t>(desc.DedicatedVideoMemory) / (1024ULL * 1024ULL);
                    is_warp = (desc.VendorId == 0x1414u && desc.DeviceId == 0x8Cu);
                }
            }
        }
        if (is_warp) {
            active_quality_ = QualityPreset::Quality;
        } else if (is_uma && static_cast<uint64_t>(width) * height > 1920ULL * 1080ULL) {
            active_quality_ = QualityPreset::Performance;
        } else if (is_uma || vram_mb <= 2048ULL) {
            active_quality_ = QualityPreset::Balanced;
        } else {
            active_quality_ = QualityPreset::Quality;
        }
    }
}

void FrameInterpolator::reset_temporal_state() {
    frame_count_ = 0;
    cut_staging_pending_ = false;
    score_staging_pending_ = false;
    score_stats_ = {};
    const UINT no_score[4] = {0u, 0u, 0u, 0u};
    context_->ClearUnorderedAccessViewUint(score_uav_.Get(), no_score);
    last_timings_ = {};
    for (auto& aq : analysis_queries_) aq.pending = false;
    for (auto& wq : warp_queries_) wq.pending = false;
    analysis_q_write_ = 0;
    warp_q_write_ = 0;
    cached_out_tex_.Reset();
    cached_out_uav_.Reset();
    nvof_.reset_temporal_state();
}

void FrameInterpolator::update_cb(
    uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h, uint32_t level, float alpha, float pad2) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    throw_if_failed(context_->Map(cbuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped), "Map(cbuffer) failed");
    auto* cb = static_cast<FrameParamsCB*>(mapped.pData);
    cb->full_size[0] = width_;
    cb->full_size[1] = height_;
    cb->src_level_size[0] = src_w;
    cb->src_level_size[1] = src_h;
    cb->dst_level_size[0] = dst_w;
    cb->dst_level_size[1] = dst_h;
    cb->pyramid_level = level;
    cb->alpha = alpha;
    cb->cut_mad_thresh = cfg_.cut_mad_thresh;
    cb->occ_thresh = cfg_.occ_thresh;
    cb->hud_diff_thresh = cfg_.hud_diff_thresh;
    cb->hud_edge_thresh = cfg_.hud_edge_thresh;
    cb->cut_hist_thresh = cfg_.cut_hist_thresh;
    cb->quality_mode = (active_quality_ == QualityPreset::Performance)
        ? 2u
        : ((active_quality_ == QualityPreset::Balanced) ? 1u : 0u);
    cb->flow_to_luma_scale = (active_backend_ == BackendKind::Hlsl && active_quality_ == QualityPreset::Performance)
        ? 0.125f
        : 0.25f;
    cb->pad2 = pad2;
    context_->Unmap(cbuffer_.Get(), 0);
}

void FrameInterpolator::dispatch_2d(ID3D11ComputeShader* cs, uint32_t w, uint32_t h, uint32_t group) {
    context_->CSSetShader(cs, nullptr, 0);
    ID3D11Buffer* cbs[] = {cbuffer_.Get()};
    context_->CSSetConstantBuffers(0, 1, cbs);
    ID3D11SamplerState* samps[] = {linear_clamp_.Get()};
    context_->CSSetSamplers(0, 1, samps);
    context_->Dispatch((w + group - 1u) / group, (h + group - 1u) / group, 1u);
}

void FrameInterpolator::clear_cs_bindings() {
    ID3D11ShaderResourceView* null_srvs[10] = {};
    ID3D11UnorderedAccessView* null_uavs[2] = {};
    context_->CSSetShaderResources(0, 10, null_srvs);
    context_->CSSetUnorderedAccessViews(0, 2, null_uavs, nullptr);
}

void FrameInterpolator::stamp_analysis(int slot, int idx) {
    if (profiling_enabled_ && slot >= 0 && slot < kQuerySlots) {
        context_->End(analysis_queries_[slot].ts[idx].Get());
    }
}

bool FrameInterpolator::try_read_analysis_slot(int slot, bool blocking) {
    auto& aq = analysis_queries_[slot];
    if (!aq.pending) return false;
    auto read = [&](ID3D11Query* query, void* data, UINT size) {
        return blocking ? wait_query(context_, query, data, size)
                        : context_->GetData(query, data, size, D3D11_ASYNC_GETDATA_DONOTFLUSH);
    };
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disj{};
    const HRESULT hr = read(aq.disjoint.Get(), &disj, sizeof(disj));
    if (hr == S_FALSE) return false;
    if (hr != S_OK) {
        aq.pending = false;
        return false;
    }
    uint64_t t[6]{};
    for (int i = 0; i < 6; ++i) {
        const HRESULT thr = read(aq.ts[i].Get(), &t[i], sizeof(t[i]));
        if (thr == S_FALSE) return false;
        if (thr != S_OK) {
            aq.pending = false;
            return false;
        }
    }
    aq.pending = false;
    if (!disj.Disjoint && disj.Frequency > 0) {
        const double inv_ms = 1000.0 / static_cast<double>(disj.Frequency);
        auto dt = [&](int a, int b) -> double {
            return (t[b] > t[a]) ? static_cast<double>(t[b] - t[a]) * inv_ms : 0.0;
        };
        last_timings_.copy_ms = dt(0, 1);
        last_timings_.pass0_pyramid_cut_ms = dt(1, 2);
        last_timings_.pass1_flow_ms = dt(2, 3);
        last_timings_.pass2_disocclusion_ms = dt(3, 4);
        last_timings_.pass3_hud_mask_ms = dt(4, 5);
    }
    return true;
}

bool FrameInterpolator::try_read_warp_slot(int slot, bool blocking) {
    auto& wq = warp_queries_[slot];
    if (!wq.pending) return false;
    auto read = [&](ID3D11Query* query, void* data, UINT size) {
        return blocking ? wait_query(context_, query, data, size)
                        : context_->GetData(query, data, size, D3D11_ASYNC_GETDATA_DONOTFLUSH);
    };
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disj{};
    const HRESULT hr = read(wq.disjoint.Get(), &disj, sizeof(disj));
    if (hr == S_FALSE) return false;
    if (hr != S_OK) {
        wq.pending = false;
        return false;
    }
    uint64_t t0 = 0;
    uint64_t t1 = 0;
    const HRESULT h0 = read(wq.ts[0].Get(), &t0, sizeof(t0));
    if (h0 == S_FALSE) return false;
    const HRESULT h1 = read(wq.ts[1].Get(), &t1, sizeof(t1));
    if (h1 == S_FALSE) return false;
    wq.pending = false;
    if (h0 == S_OK && h1 == S_OK && !disj.Disjoint && disj.Frequency > 0 && t1 > t0) {
        last_timings_.pass4_warp_ms = static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(disj.Frequency);
    }
    return true;
}

void FrameInterpolator::push_frame(ID3D11Texture2D* input_frame) {
    if (!input_frame || width_ == 0 || height_ == 0) return;

    // Rotate ring pointers: ring_[0]=F_{t-2}, ring_[1]=F_{t-1}, ring_[2]=F_t
    if (frame_count_ > 0) {
        std::swap(ring_[0], ring_[1]);
        std::swap(ring_[1], ring_[2]);
        for (int lvl = 0; lvl < 5; ++lvl) {
            std::swap(luma_pyr_[0][lvl], luma_pyr_[1][lvl]);
        }
    }

    int qslot = -1;
    if (profiling_enabled_) {
        if (!profiling_sync_) {
            // Drain oldest completed query slots non-blockingly before reusing analysis_q_write_
            for (int off = 0; off < kQuerySlots; ++off) {
                try_read_analysis_slot((analysis_q_write_ + off) % kQuerySlots, false);
            }
        }
        if (profiling_sync_ || !analysis_queries_[analysis_q_write_].pending) {
            qslot = analysis_q_write_;
            context_->Begin(analysis_queries_[qslot].disjoint.Get());
        }
    }
    stamp_analysis(qslot, 0);
    context_->CopyResource(ring_[2].tex.Get(), input_frame);
    stamp_analysis(qslot, 1);
    if (neural_active()) {
        neural_.describe(ring_[2].srv.Get());
    }

    // Build luma level 0 (fused with NVOFA R8 luma pack when NVOFA is active)
    if (active_backend_ == BackendKind::NvOf) {
        update_cb(width_, height_, luma_pyr_[1][0].w, luma_pyr_[1][0].h, 0u, 0.5f, nvof_.scale_factor());
        nvof_.pack_frame_luma_and_half(
            ring_[2].srv.Get(),
            luma_pyr_[1][0].uav.Get(),
            luma_pyr_[1][0].w,
            luma_pyr_[1][0].h);
    } else {
        update_cb(width_, height_, luma_pyr_[1][0].w, luma_pyr_[1][0].h, 0u, 0.5f);
        ID3D11ShaderResourceView* srvs[] = {ring_[2].srv.Get()};
        ID3D11UnorderedAccessView* uavs[] = {luma_pyr_[1][0].uav.Get()};
        context_->CSSetShaderResources(0, 1, srvs);
        context_->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        dispatch_2d(cs_luma_half_.Get(), luma_pyr_[1][0].w, luma_pyr_[1][0].h);
        clear_cs_bindings();
    }

    // Launch hardware OFA early (when >= 2 frames exist) so OFA executes in parallel with
    // luma pyramid downsampling and scene-cut reduction on the 3D/Compute queue.
    if (active_backend_ == BackendKind::NvOf && frame_count_ >= 1) {
        stamp_analysis(qslot, 2);
    }
    bool nvof_submitted = false;
    bool prev_frame_was_cut = false;
    bool can_copy_cut = true;
    if (active_backend_ == BackendKind::NvOf && frame_count_ >= 1) {
        if (cut_staging_pending_ && cut_flag_staging_) {
            D3D11_MAPPED_SUBRESOURCE cut_map{};
            HRESULT mhr = context_->Map(cut_flag_staging_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &cut_map);
            if (SUCCEEDED(mhr)) {
                prev_frame_was_cut = (*static_cast<const uint32_t*>(cut_map.pData) != 0u);
                context_->Unmap(cut_flag_staging_.Get(), 0);
                cut_staging_pending_ = false;
            } else {
                can_copy_cut = false;
            }
        }
        nvof_submitted = nvof_.submit_execute(frame_count_ == 1 || prev_frame_was_cut);
        if (!nvof_submitted) {
            active_backend_ = BackendKind::Hlsl;
        }
    }

    // Build luma pyramid levels 1..4 (overlapped with OFA when NVOFA is active).
    for (int lvl = 1; lvl < 5; ++lvl) {
        update_cb(
            luma_pyr_[1][lvl - 1].w, luma_pyr_[1][lvl - 1].h,
            luma_pyr_[1][lvl].w, luma_pyr_[1][lvl].h,
            static_cast<uint32_t>(lvl), 0.5f);
        ID3D11ShaderResourceView* s[] = {luma_pyr_[1][lvl - 1].srv.Get()};
        ID3D11UnorderedAccessView* u[] = {luma_pyr_[1][lvl].uav.Get()};
        context_->CSSetShaderResources(0, 1, s);
        context_->CSSetUnorderedAccessViews(0, 1, u, nullptr);
        dispatch_2d(cs_downsample_2x_.Get(), luma_pyr_[1][lvl].w, luma_pyr_[1][lvl].h);
        clear_cs_bindings();
    }

    ++frame_count_;
    if (frame_count_ < 2) {
        if (qslot >= 0) {
            context_->End(analysis_queries_[qslot].disjoint.Get());
        }
        return;
    }

    // Scene cut reduction on 1/16 luma
    {
        update_cb(
            luma_pyr_[0][3].w, luma_pyr_[0][3].h,
            luma_pyr_[1][3].w, luma_pyr_[1][3].h,
            4u, 0.5f);
        ID3D11ShaderResourceView* srvs[] = {luma_pyr_[0][3].srv.Get(), luma_pyr_[1][3].srv.Get()};
        ID3D11UnorderedAccessView* uavs[] = {cut_flag_uav_.Get()};
        context_->CSSetShaderResources(0, 2, srvs);
        context_->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        context_->CSSetShader(cs_scene_cut_.Get(), nullptr, 0);
        ID3D11Buffer* cbs[] = {cbuffer_.Get()};
        context_->CSSetConstantBuffers(0, 1, cbs);
        context_->Dispatch(1u, 1u, 1u);
        clear_cs_bindings();
    }
    if (!nvof_submitted) {
        stamp_analysis(qslot, 2);
    }

    // Pass 1: NVOFA midpoint resolve (or universal HLSL pyramid fallback) -> Median
    bool used_nvof = false;
    auto run_flow_pass = [&](int lvl, ID3D11ShaderResourceView* coarse_srv, ID3D11ShaderResourceView* other_flow, TexView& out_flow,
                             ID3D11ComputeShader* shader, ID3D11UnorderedAccessView* out_occ = nullptr) {
        update_cb(out_flow.w, out_flow.h, out_flow.w, out_flow.h, static_cast<uint32_t>(lvl), 0.5f, used_nvof ? 1.0f : 0.0f);
        ID3D11ShaderResourceView* srvs[] = {luma_pyr_[0][lvl].srv.Get(), luma_pyr_[1][lvl].srv.Get(), coarse_srv, other_flow};
        ID3D11UnorderedAccessView* uavs[] = {out_flow.uav.Get(), out_occ};
        context_->CSSetShaderResources(0, 4, srvs);
        context_->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
        dispatch_2d(shader, out_flow.w, out_flow.h, (lvl == 4) ? 1u : kFlowGroup);  // the wide search uses a group per texel
        clear_cs_bindings();
    };

    if (nvof_submitted) {
        if (can_copy_cut && cut_flag_staging_) {
            context_->CopyResource(cut_flag_staging_.Get(), cut_flag_buf_.Get());
            cut_staging_pending_ = true;
        }
        update_cb(
            nvof_.raw_flow_width(), nvof_.raw_flow_height(),
            flow_l1_.w, flow_l1_.h,
            1u, 0.5f, nvof_.scale_factor());
        nvof_.resolve_flow(
            luma_pyr_[0][1].srv.Get(),
            luma_pyr_[1][1].srv.Get(),
            flow_l1_.uav.Get(),
            flow_l1_.w,
            flow_l1_.h,
            nvof_occ_.uav.Get());
        used_nvof = true;

        // The flow hardware loses very fast camera turns. Search for them ourselves, and repair its result where that
        // fits clearly better.
        run_flow_pass(4, nullptr, flow_l1_.srv.Get(), flow_l4_, cs_flow_wide_.Get());
        run_flow_pass(2, flow_l4_.srv.Get(), flow_l1_.srv.Get(), flow_l2_, cs_flow_rescue_.Get());
        run_flow_pass(1, flow_l2_.srv.Get(), nullptr, flow_l1_, cs_flow_rescue_fine_.Get(), nvof_occ_.uav.Get());
    }

    const bool perf_eighth = (active_backend_ == BackendKind::Hlsl && active_quality_ == QualityPreset::Performance);

    if (!used_nvof) {
        // Not overwritten until the median below, so it still holds the last frame's motion.
        ID3D11ShaderResourceView* last_flow = (frame_count_ > 2) ? (perf_eighth ? flow_final_8_ : flow_final_).srv.Get() : nullptr;
        auto run_flow_lvl = [&](int lvl, ID3D11ShaderResourceView* coarse_srv, TexView& out_flow, ID3D11ComputeShader* shader) {
            run_flow_pass(lvl, coarse_srv, last_flow, out_flow, shader);
        };
        run_flow_lvl(4, nullptr, flow_l4_, cs_flow_wide_.Get());
        run_flow_lvl(3, flow_l4_.srv.Get(), flow_l3_, cs_flow_level_.Get());
        run_flow_lvl(2, flow_l3_.srv.Get(), flow_l2_, cs_flow_level_.Get());
        if (!perf_eighth) {
            ID3D11ComputeShader* lvl1_cs = (active_quality_ == QualityPreset::Balanced)
                ? cs_flow_level_balanced_.Get()
                : cs_flow_level_.Get();
            run_flow_lvl(1, flow_l2_.srv.Get(), flow_l1_, lvl1_cs);
        }
    }

    TexView& active_flow_in = perf_eighth ? flow_l2_ : flow_l1_;
    TexView& active_flow_out = perf_eighth ? flow_final_8_ : flow_final_;
    TexView& active_occ_out = perf_eighth ? occ_conf_8_ : occ_conf_;
    const int luma_occ_lvl = perf_eighth ? 2 : 1;

    {
        update_cb(active_flow_in.w, active_flow_in.h, active_flow_out.w, active_flow_out.h, static_cast<uint32_t>(luma_occ_lvl), 0.5f);
        ID3D11ShaderResourceView* srvs[] = {active_flow_in.srv.Get()};
        ID3D11UnorderedAccessView* uavs[] = {active_flow_out.uav.Get()};
        context_->CSSetShaderResources(0, 1, srvs);
        context_->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        dispatch_2d(cs_flow_median_.Get(), active_flow_out.w, active_flow_out.h);
        clear_cs_bindings();
    }
    stamp_analysis(qslot, 3);

    // Pass 2: Disocclusion confidence
    {
        const bool use_nvof_prior = used_nvof && nvof_.has_bidirectional() && !perf_eighth && nvof_occ_.srv;
        update_cb(active_flow_out.w, active_flow_out.h, active_occ_out.w, active_occ_out.h, static_cast<uint32_t>(luma_occ_lvl), 0.5f, use_nvof_prior ? 1.0f : 0.0f);
        ID3D11ShaderResourceView* srvs[] = {
            luma_pyr_[0][luma_occ_lvl].srv.Get(),
            luma_pyr_[1][luma_occ_lvl].srv.Get(),
            active_flow_out.srv.Get(),
            use_nvof_prior ? nvof_occ_.srv.Get() : nullptr
        };
        ID3D11UnorderedAccessView* uavs[] = {active_occ_out.uav.Get()};
        context_->CSSetShaderResources(0, 4, srvs);
        context_->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        dispatch_2d(cs_disocclusion_.Get(), active_occ_out.w, active_occ_out.h);
        clear_cs_bindings();
    }

    // Areas where the motion as a whole is noise
    {
        update_cb(active_flow_out.w, active_flow_out.h, motion_cells_.w, motion_cells_.h, 0u, 0.5f);
        ID3D11ShaderResourceView* srvs[] = {
            luma_pyr_[0][luma_occ_lvl].srv.Get(),
            luma_pyr_[1][luma_occ_lvl].srv.Get(),
            active_flow_out.srv.Get()
        };
        ID3D11UnorderedAccessView* uavs[] = {motion_cells_.uav.Get()};
        context_->CSSetShaderResources(0, 3, srvs);
        context_->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        dispatch_2d(cs_motion_cells_.Get(), motion_cells_.w, motion_cells_.h, 8u);
        clear_cs_bindings();

        ID3D11ShaderResourceView* srvs_r[] = {
            luma_pyr_[0][luma_occ_lvl].srv.Get(),
            luma_pyr_[1][luma_occ_lvl].srv.Get(),
            nullptr,
            motion_cells_.srv.Get()
        };
        ID3D11UnorderedAccessView* uavs_r[] = {motion_regions_.uav.Get()};
        context_->CSSetShaderResources(0, 4, srvs_r);
        context_->CSSetUnorderedAccessViews(0, 1, uavs_r, nullptr);
        dispatch_2d(cs_motion_regions_.Get(), motion_regions_.w, motion_regions_.h, 8u);
        clear_cs_bindings();

        // Score of this frame pair, and whether to repeat the last frame instead of generating
        update_cb(active_flow_out.w, active_flow_out.h, motion_regions_.w, motion_regions_.h, 0u, 0.5f, cfg_.min_frame_score);
        ID3D11ShaderResourceView* srvs_s[] = {nullptr, nullptr, nullptr, motion_regions_.srv.Get()};
        ID3D11UnorderedAccessView* uavs_s[] = {score_uav_.Get()};
        ID3D11Buffer* cbs_s[] = {cbuffer_.Get()};
        context_->CSSetShaderResources(0, 4, srvs_s);
        context_->CSSetUnorderedAccessViews(0, 1, uavs_s, nullptr);
        context_->CSSetShader(cs_frame_score_.Get(), nullptr, 0);
        context_->CSSetConstantBuffers(0, 1, cbs_s);
        context_->Dispatch(1u, 1u, 1u);
        clear_cs_bindings();

        if (score_staging_pending_) {
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(context_->Map(score_staging_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) {
                const auto* v = static_cast<const uint32_t*>(m.pData);
                score_stats_.repeating = v[0] != 0u;
                score_stats_.last_score = v[1] / 100.0;
                ++score_stats_.scored;
                if (v[0] != 0u) ++score_stats_.repeated;
                context_->Unmap(score_staging_.Get(), 0);
                score_staging_pending_ = false;
            }
        }
        if (!score_staging_pending_) {
            context_->CopyResource(score_staging_.Get(), score_buf_.Get());
            score_staging_pending_ = true;
        }
    }
    stamp_analysis(qslot, 4);

    // Pass 3: 3-frame static HUD mask + shared-memory dilation (dilation reads only hud_seed_)
    {
        ID3D11ShaderResourceView* prev2_srv = (frame_count_ >= 3) ? ring_[0].srv.Get() : ring_[1].srv.Get();
        // The level slot carries the frame count, capped for the edge average, which starts from the first frames and not from
        // zero, and above that running on.
        update_cb(width_, height_, width_, height_, static_cast<uint32_t>(std::min<uint64_t>(frame_count_, 255u) | ((frame_count_ & 4095u) << 8u)), 0.5f);
        ID3D11ShaderResourceView* srvs[] = {prev2_srv, ring_[1].srv.Get(), ring_[2].srv.Get(), active_flow_out.srv.Get()};
        ID3D11UnorderedAccessView* uavs[] = {hud_seed_.uav.Get(), hud_edges_.uav.Get()};
        context_->CSSetShaderResources(0, 4, srvs);
        context_->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
        dispatch_2d(cs_hud_mask_.Get(), width_, height_);
        clear_cs_bindings();

        ID3D11ShaderResourceView* srvs_d[] = {nullptr, nullptr, nullptr, hud_seed_.srv.Get()};
        ID3D11UnorderedAccessView* uavs_d[] = {hud_mask_.uav.Get()};
        context_->CSSetShaderResources(0, 4, srvs_d);
        context_->CSSetUnorderedAccessViews(0, 1, uavs_d, nullptr);
        dispatch_2d(cs_hud_dilate_.Get(), width_, height_);
        clear_cs_bindings();
    }
    stamp_analysis(qslot, 5);

    if (qslot >= 0) {
        context_->End(analysis_queries_[qslot].disjoint.Get());
        analysis_queries_[qslot].pending = true;
        if (profiling_sync_) {
            try_read_analysis_slot(qslot, true);
        } else {
            analysis_q_write_ = (analysis_q_write_ + 1) % kQuerySlots;
        }
    }
}

ID3D11UnorderedAccessView* FrameInterpolator::get_or_create_output_uav(ID3D11Texture2D* out_rgba8) {
    if (!out_rgba8) return nullptr;
    if (cached_out_tex_.Get() != out_rgba8 || !cached_out_uav_) {
        cached_out_uav_.Reset();
        cached_out_tex_ = out_rgba8;
        throw_if_failed(device_->CreateUnorderedAccessView(out_rgba8, nullptr, &cached_out_uav_), "CreateUAV(output) failed");
    }
    return cached_out_uav_.Get();
}

void FrameInterpolator::render_phase(float alpha, ID3D11Texture2D* out_rgba8) {
    if (!out_rgba8 || frame_count_ == 0) return;

    ID3D11UnorderedAccessView* out_uav = get_or_create_output_uav(out_rgba8);

    const bool perf_eighth = (active_backend_ == BackendKind::Hlsl && active_quality_ == QualityPreset::Performance);
    const TexView& active_flow = perf_eighth ? flow_final_8_ : flow_final_;
    const TexView& active_occ = perf_eighth ? occ_conf_8_ : occ_conf_;

    if (frame_count_ < 2) {
        update_cb(width_, height_, width_, height_, 0u, 1.0f);
        ID3D11ShaderResourceView* srvs[] = {
            ring_[2].srv.Get(),
            ring_[2].srv.Get(),
            active_flow.srv.Get(),
            active_occ.srv.Get(),
            hud_mask_.srv.Get(),
            cut_flag_srv_.Get(),
            motion_regions_.srv.Get(),
            score_srv_.Get()
        };
        ID3D11UnorderedAccessView* uavs[] = {out_uav};
        context_->CSSetShaderResources(0, 8, srvs);
        context_->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        dispatch_2d(cs_warp_composite_.Get(), width_, height_, kWarpGroup);
        clear_cs_bindings();
        return;
    }

    int wslot = -1;
    if (profiling_enabled_) {
        if (!profiling_sync_) {
            for (int off = 0; off < kQuerySlots; ++off) {
                try_read_warp_slot((warp_q_write_ + off) % kQuerySlots, false);
            }
        }
        if (profiling_sync_ || !warp_queries_[warp_q_write_].pending) {
            wslot = warp_q_write_;
            context_->Begin(warp_queries_[wslot].disjoint.Get());
            context_->End(warp_queries_[wslot].ts[0].Get());
        }
    }

    // Close to a real frame there is little to correct, and the network did slightly worse there than the normal way. The limits lie
    // beside 1/5 and 4/5, so that frames at five times the rate do not switch back and forth.
    const bool neural = neural_active() && alpha > 0.21f && alpha < 0.79f;
    ID3D11ShaderResourceView* neural_motion = neural ? neural_.estimate(active_flow.srv.Get(), std::clamp(alpha, 1.0f / 3.0f, 2.0f / 3.0f)) : nullptr;  // see NeuralOffset
    if (neural) {
        update_cb(width_, height_, neural_doubt_.w, neural_doubt_.h, 0u, alpha);
        ID3D11ShaderResourceView* frames[] = {ring_[1].srv.Get(), ring_[2].srv.Get(), active_flow.srv.Get()};
        ID3D11UnorderedAccessView* doubt[] = {nullptr, neural_doubt_.uav.Get()};
        context_->CSSetShaderResources(0, 3, frames);
        context_->CSSetShaderResources(8, 1, &neural_motion);
        context_->CSSetUnorderedAccessViews(0, 2, doubt, nullptr);
        dispatch_2d(cs_neural_doubt_.Get(), neural_doubt_.w, neural_doubt_.h, 8u);
        clear_cs_bindings();
    }

    update_cb(width_, height_, width_, height_, 0u, std::clamp(alpha, 0.0f, 1.0f));
    ID3D11ShaderResourceView* srvs[] = {
        ring_[1].srv.Get(),
        ring_[2].srv.Get(),
        active_flow.srv.Get(),
        active_occ.srv.Get(),
        hud_mask_.srv.Get(),
        cut_flag_srv_.Get(),
        motion_regions_.srv.Get(),
        score_srv_.Get(),
        neural_motion,
        neural ? neural_doubt_.srv.Get() : nullptr
    };
    ID3D11UnorderedAccessView* uavs[] = {out_uav};
    context_->CSSetShaderResources(0, 10, srvs);
    context_->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    dispatch_2d(neural ? cs_neural_composite_.Get() : cs_warp_composite_.Get(), width_, height_, kWarpGroup);
    clear_cs_bindings();

    if (wslot >= 0) {
        context_->End(warp_queries_[wslot].ts[1].Get());
        context_->End(warp_queries_[wslot].disjoint.Get());
        warp_queries_[wslot].pending = true;
        if (profiling_sync_) {
            try_read_warp_slot(wslot, true);
        } else {
            warp_q_write_ = (warp_q_write_ + 1) % kQuerySlots;
        }
    }
}

void FrameInterpolator::render_fps_overlay(ID3D11Texture2D* out_rgba8, const std::string& text) {
    if (!out_rgba8 || text.empty() || width_ < 64 || height_ < 32 || !cs_fps_overlay_) {
        return;
    }

    const uint32_t scale = (height_ >= 900) ? 2u : 1u;
    const uint32_t origin_x = (width_ >= 400) ? 14u : 6u;
    const uint32_t origin_y = (height_ >= 400) ? 14u : 6u;
    const uint32_t max_chars = std::min<uint32_t>(48u, static_cast<uint32_t>(text.size()));
    const uint32_t avail_w = (width_ > origin_x + 2u) ? (width_ - origin_x - 2u) : 16u;
    const uint32_t avail_h = (height_ > origin_y + 2u) ? (height_ - origin_y - 2u) : 12u;
    const uint32_t box_w = std::min<uint32_t>(avail_w, (max_chars * 5u + 9u) * scale);
    const uint32_t box_h = std::min<uint32_t>(avail_h, 12u * scale);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    throw_if_failed(
        context_->Map(fps_overlay_cbuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped),
        "Map(fps_overlay_cbuffer) failed");
    auto* cb = static_cast<FpsOverlayCB*>(mapped.pData);
    std::memset(cb, 0, sizeof(FpsOverlayCB));
    cb->target_size[0] = width_;
    cb->target_size[1] = height_;
    cb->box_origin[0] = origin_x;
    cb->box_origin[1] = origin_y;
    cb->box_size[0] = box_w;
    cb->box_size[1] = box_h;
    cb->char_count = max_chars;
    cb->scale = scale;
    for (uint32_t i = 0; i < max_chars; ++i) {
        const uint32_t word_idx = i >> 2u;
        const uint32_t shift = (i & 3u) * 8u;
        cb->packed_chars[word_idx] |= (static_cast<uint32_t>(static_cast<uint8_t>(text[i])) << shift);
    }
    context_->Unmap(fps_overlay_cbuffer_.Get(), 0);

    ID3D11UnorderedAccessView* out_uav = get_or_create_output_uav(out_rgba8);

    context_->CSSetShader(cs_fps_overlay_.Get(), nullptr, 0);
    ID3D11Buffer* cbs[] = {fps_overlay_cbuffer_.Get()};
    context_->CSSetConstantBuffers(0, 1, cbs);
    ID3D11UnorderedAccessView* uavs[] = {out_uav};
    context_->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    context_->Dispatch((box_w + 15u) / 16u, (box_h + 15u) / 16u, 1u);
    clear_cs_bindings();
}

Microsoft::WRL::ComPtr<ID3D11Texture2D> FrameInterpolator::create_input_texture(uint32_t width, uint32_t height, DXGI_FORMAT fmt) const {
    return create_tex2d(width, height, fmt, D3D11_BIND_SHADER_RESOURCE).tex;
}

Microsoft::WRL::ComPtr<ID3D11Texture2D> FrameInterpolator::create_output_texture(uint32_t width, uint32_t height) const {
    return create_tex2d(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS).tex;
}

void FrameInterpolator::upload_rgba8(
    ID3D11Texture2D* tex, const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height) const {
    if (pixels.size() < static_cast<size_t>(width) * height * 4u) {
        throw std::runtime_error("upload_rgba8 buffer smaller than width*height*4");
    }
    context_->UpdateSubresource(tex, 0, nullptr, pixels.data(), width * 4u, 0u);
}

std::vector<uint8_t> FrameInterpolator::download_rgba8(ID3D11Texture2D* tex, uint32_t width, uint32_t height) const {
    D3D11_TEXTURE2D_DESC desc{};
    tex->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    throw_if_failed(device_->CreateTexture2D(&desc, nullptr, &staging), "CreateTexture2D(staging) failed");
    context_->CopyResource(staging.Get(), tex);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    throw_if_failed(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map(staging) failed");
    std::vector<uint8_t> out(static_cast<size_t>(width) * height * 4u);
    const auto* src = static_cast<const uint8_t*>(mapped.pData);
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(out.data() + static_cast<size_t>(y) * width * 4u, src + static_cast<size_t>(y) * mapped.RowPitch, width * 4u);
    }
    context_->Unmap(staging.Get(), 0);
    return out;
}

std::vector<float> FrameInterpolator::download_flow_rg32f(uint32_t* out_w, uint32_t* out_h) const {
    const bool perf_eighth = (active_backend_ == BackendKind::Hlsl && active_quality_ == QualityPreset::Performance);
    const TexView& src_flow = perf_eighth ? flow_final_8_ : flow_final_;
    D3D11_TEXTURE2D_DESC desc{};
    src_flow.tex->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    throw_if_failed(device_->CreateTexture2D(&desc, nullptr, &staging), "CreateTexture2D(flow staging) failed");
    context_->CopyResource(staging.Get(), src_flow.tex.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    throw_if_failed(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map(flow staging) failed");

    auto half_to_float = [](uint16_t h) -> float {
        uint32_t sign = (static_cast<uint32_t>(h & 0x8000u)) << 16;
        uint32_t exp = (h & 0x7C00u) >> 10;
        uint32_t mant = h & 0x03FFu;
        uint32_t bits = 0;
        if (exp == 0) {
            if (mant == 0) {
                bits = sign;
            } else {
                exp = 113;
                while ((mant & 0x0400u) == 0) {
                    mant <<= 1;
                    --exp;
                }
                mant &= 0x03FFu;
                bits = sign | (exp << 23) | (mant << 13);
            }
        } else if (exp == 31) {
            bits = sign | 0x7F800000u | (mant << 13);
        } else {
            bits = sign | ((exp + 112u) << 23) | (mant << 13);
        }
        float f = 0.0f;
        std::memcpy(&f, &bits, sizeof(f));
        return f;
    };

    uint32_t w = src_flow.w;
    uint32_t h = src_flow.h;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    std::vector<float> out(static_cast<size_t>(w) * h * 2u);
    const auto* src = static_cast<const uint8_t*>(mapped.pData);
    for (uint32_t y = 0; y < h; ++y) {
        const auto* row = reinterpret_cast<const uint16_t*>(src + static_cast<size_t>(y) * mapped.RowPitch);
        for (uint32_t x = 0; x < w; ++x) {
            out[(static_cast<size_t>(y) * w + x) * 2u + 0] = half_to_float(row[x * 2u + 0]);
            out[(static_cast<size_t>(y) * w + x) * 2u + 1] = half_to_float(row[x * 2u + 1]);
        }
    }
    context_->Unmap(staging.Get(), 0);
    return out;
}

std::vector<uint8_t> FrameInterpolator::download_hud_mask_r8() const {
    D3D11_TEXTURE2D_DESC desc{};
    hud_mask_.tex->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    throw_if_failed(device_->CreateTexture2D(&desc, nullptr, &staging), "CreateTexture2D(hud staging) failed");
    context_->CopyResource(staging.Get(), hud_mask_.tex.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    throw_if_failed(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map(hud staging) failed");
    std::vector<uint8_t> out(static_cast<size_t>(width_) * height_);
    const auto* src = static_cast<const uint8_t*>(mapped.pData);
    for (uint32_t y = 0; y < height_; ++y) {
        std::memcpy(out.data() + static_cast<size_t>(y) * width_, src + static_cast<size_t>(y) * mapped.RowPitch, width_);
    }
    context_->Unmap(staging.Get(), 0);
    return out;
}

double FrameInterpolator::read_frame_score(bool* out_repeating) const {
    D3D11_BUFFER_DESC desc{};
    score_staging_->GetDesc(&desc);
    Microsoft::WRL::ComPtr<ID3D11Buffer> staging;
    throw_if_failed(device_->CreateBuffer(&desc, nullptr, &staging), "CreateBuffer(score read) failed");
    context_->CopyResource(staging.Get(), score_buf_.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    throw_if_failed(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m), "Map(score read) failed");
    const auto* v = static_cast<const uint32_t*>(m.pData);
    const double score = v[1] / 100.0;
    if (out_repeating) *out_repeating = v[0] != 0u;
    context_->Unmap(staging.Get(), 0);
    return score;
}

uint32_t FrameInterpolator::read_cut_flag() const {
    D3D11_BUFFER_DESC desc{};
    cut_flag_buf_->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;

    Microsoft::WRL::ComPtr<ID3D11Buffer> staging;
    throw_if_failed(device_->CreateBuffer(&desc, nullptr, &staging), "CreateBuffer(cut staging) failed");
    context_->CopyResource(staging.Get(), cut_flag_buf_.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    throw_if_failed(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map(cut staging) failed");
    uint32_t val = *static_cast<const uint32_t*>(mapped.pData);
    context_->Unmap(staging.Get(), 0);
    return val;
}

} // namespace ofg
