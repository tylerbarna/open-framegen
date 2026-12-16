#include "capture/dxgi_dup_capture.h"

#include "core/hr_check.h"

#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace ofg {

namespace {

constexpr const char* kDupBlitShaderSrc = R"(
cbuffer DupBlitCB : register(b0) {
    float2 uv_min;
    float2 uv_size;
    uint is_scrgb_hdr;
    uint3 pad;
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSBlit(uint vid : SV_VertexID) {
    VSOut o;
    // Clockwise in screen space so front-face survives even without CULL_NONE:
    // (-1,-1) -> (-1,3) -> (3,-1)
    float2 p = float2((vid == 2) ? 3.0f : -1.0f, (vid == 1) ? 3.0f : -1.0f);
    o.pos = float4(p, 0.0f, 1.0f);
    o.uv = float2((p.x + 1.0f) * 0.5f, (1.0f - p.y) * 0.5f);
    return o;
}

Texture2D<float4> SrcTex : register(t0);
SamplerState PointClamp  : register(s0);

float4 PSBlit(VSOut i) : SV_Target {
    float2 suv = uv_min + i.uv * uv_size;
    float4 c = SrcTex.SampleLevel(PointClamp, suv, 0.0f);
    if (is_scrgb_hdr != 0u) {
        float3 rgb = max(c.rgb, 0.0f);
        float peak = max(rgb.r, max(rgb.g, rgb.b));
        if (peak > 1.0f) {
            rgb *= (1.0f + (peak - 1.0f) * 0.15f) / peak;
        }
        rgb = pow(saturate(rgb), 1.0f / 2.2f);
        return float4(rgb, 1.0f);
    }
    return float4(saturate(c.rgb), 1.0f);
}
)";

struct alignas(16) DupBlitCB {
    float uv_min[2];
    float uv_size[2];
    uint32_t is_scrgb_hdr;
    uint32_t pad[3];
};
static_assert(sizeof(DupBlitCB) == 32, "DupBlitCB must be 32 bytes");

bool query_target_rect(HWND hwnd, RECT& out_bounds) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return false;
    }
    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return false;
    }
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &out_bounds, sizeof(out_bounds)))) {
        if (!GetWindowRect(hwnd, &out_bounds)) {
            return false;
        }
    }
    return (out_bounds.right - out_bounds.left) >= 16 && (out_bounds.bottom - out_bounds.top) >= 16;
}

uint64_t qpc_to_us(int64_t qpc_ticks, uint64_t freq_hz) {
    if (qpc_ticks <= 0 || freq_hz == 0) return 0ULL;
    const uint64_t q = static_cast<uint64_t>(qpc_ticks);
    return (q / freq_hz) * 1000000ULL + ((q % freq_hz) * 1000000ULL) / freq_hz;
}

uint64_t query_qpc_us(uint64_t freq_hz) {
    LARGE_INTEGER cnt{};
    QueryPerformanceCounter(&cnt);
    return qpc_to_us(cnt.QuadPart, freq_hz);
}

std::string wide_to_utf8_desc(const wchar_t* w) {
    if (!w || !*w) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), needed - 1, nullptr, nullptr);
    return out;
}

struct BlitPipeline {
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_blit;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_blit;
    Microsoft::WRL::ComPtr<ID3D11Buffer> blit_cb;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> point_clamp;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rs_cull_none;

    bool init(ID3D11Device* dev) {
        if (vs_blit && ps_blit && blit_cb && point_clamp && rs_cull_none) {
            return true;
        }
        if (!dev) return false;
        Microsoft::WRL::ComPtr<ID3DBlob> vs_blob;
        Microsoft::WRL::ComPtr<ID3DBlob> ps_blob;
        Microsoft::WRL::ComPtr<ID3DBlob> err;
        if (FAILED(D3DCompile(
                kDupBlitShaderSrc, std::strlen(kDupBlitShaderSrc), "dup_blit",
                nullptr, nullptr, "VSBlit", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs_blob, &err))) {
            return false;
        }
        if (FAILED(D3DCompile(
                kDupBlitShaderSrc, std::strlen(kDupBlitShaderSrc), "dup_blit",
                nullptr, nullptr, "PSBlit", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps_blob, &err))) {
            return false;
        }
        if (FAILED(dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs_blit))) {
            return false;
        }
        if (FAILED(dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &ps_blit))) {
            return false;
        }
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(DupBlitCB);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev->CreateBuffer(&cbd, nullptr, &blit_cb))) {
            return false;
        }
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev->CreateSamplerState(&sd, &point_clamp))) {
            return false;
        }
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        return SUCCEEDED(dev->CreateRasterizerState(&rd, &rs_cull_none));
    }

    void reset() {
        vs_blit.Reset();
        ps_blit.Reset();
        blit_cb.Reset();
        point_clamp.Reset();
        rs_cull_none.Reset();
    }

    bool draw(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* src_tex,
        const D3D11_TEXTURE2D_DESC& ddesc,
        ID3D11RenderTargetView* dst_rtv,
        UINT src_x, UINT src_y, UINT copy_w, UINT copy_h,
        UINT dst_x, UINT dst_y) {
        if (!init(dev) || !ctx || !src_tex || !dst_rtv || ddesc.Width == 0 || ddesc.Height == 0 || copy_w == 0 || copy_h == 0) {
            return false;
        }
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> src_srv;
        if (FAILED(dev->CreateShaderResourceView(src_tex, nullptr, &src_srv))) {
            return false;
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(blit_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            return false;
        }
        auto* cb = static_cast<DupBlitCB*>(mapped.pData);
        cb->uv_min[0] = static_cast<float>(src_x) / static_cast<float>(ddesc.Width);
        cb->uv_min[1] = static_cast<float>(src_y) / static_cast<float>(ddesc.Height);
        cb->uv_size[0] = static_cast<float>(copy_w) / static_cast<float>(ddesc.Width);
        cb->uv_size[1] = static_cast<float>(copy_h) / static_cast<float>(ddesc.Height);
        cb->is_scrgb_hdr = (ddesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) ? 1u : 0u;
        cb->pad[0] = cb->pad[1] = cb->pad[2] = 0u;
        ctx->Unmap(blit_cb.Get(), 0);

        D3D11_VIEWPORT vp{};
        vp.TopLeftX = static_cast<float>(dst_x);
        vp.TopLeftY = static_cast<float>(dst_y);
        vp.Width = static_cast<float>(copy_w);
        vp.Height = static_cast<float>(copy_h);
        vp.MaxDepth = 1.0f;

        ID3D11RenderTargetView* rtvs[] = {dst_rtv};
        ID3D11ShaderResourceView* srvs[] = {src_srv.Get()};
        ID3D11Buffer* cbs[] = {blit_cb.Get()};
        ID3D11SamplerState* samps[] = {point_clamp.Get()};

        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->RSSetState(rs_cull_none.Get());
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(nullptr, 0u);
        ctx->VSSetShader(vs_blit.Get(), nullptr, 0);
        ctx->PSSetShader(ps_blit.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, cbs);
        ctx->PSSetShaderResources(0, 1, srvs);
        ctx->PSSetSamplers(0, 1, samps);
        ctx->OMSetRenderTargets(1, rtvs, nullptr);
        ctx->Draw(3, 0);

        ID3D11RenderTargetView* null_rtv[1] = {};
        ID3D11ShaderResourceView* null_srv[1] = {};
        ctx->OMSetRenderTargets(1, null_rtv, nullptr);
        ctx->PSSetShaderResources(0, 1, null_srv);
        return true;
    }
};

} // namespace

struct DxgiDupCapture::Impl {
    struct Slot {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> dup_tex;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> dup_rtv;
        Microsoft::WRL::ComPtr<IDXGIKeyedMutex> dup_mutex;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> consumer_tex;
        Microsoft::WRL::ComPtr<IDXGIKeyedMutex> consumer_mutex;
        uint64_t mutex_key = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t ts_us = 0;
        uint64_t arrival_qpc_us = 0;
    };

    ID3D11Device* consumer_device = nullptr;
    HWND target_hwnd = nullptr;
    HMONITOR target_mon = nullptr;
    RECT mon_rect{};
    uint64_t qpc_freq = 10000000ULL;

    bool using_shared_device = false;
    bool cross_adapter_sharing = false;
    LUID dup_adapter_luid{};
    bool has_dup_adapter_luid = false;
    std::string dup_adapter_name;
    std::string last_error_detail;
    Microsoft::WRL::ComPtr<ID3D11Device> dup_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> dup_context;
    Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> dupl;

    BlitPipeline blit_pipeline;

    HANDLE frame_event = nullptr;
    std::atomic<bool> stop_flag{false};
    std::thread worker;

    std::mutex mu;
    FrameCallback callback;
    Slot slots[3];
    int pending_slot = -1;
    int active_slot = -1;

    bool init_blit_pipeline() {
        return blit_pipeline.init(dup_device.Get());
    }

    static bool adapter_owns_monitor(IDXGIAdapter* ad, HMONITOR mon) {
        if (!ad || !mon) return false;
        for (UINT i = 0;; ++i) {
            Microsoft::WRL::ComPtr<IDXGIOutput> out;
            if (ad->EnumOutputs(i, &out) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od{};
            if (SUCCEEDED(out->GetDesc(&od)) && od.Monitor == mon) return true;
        }
        return false;
    }

    bool ensure_dup_device_for_monitor(HMONITOR cur_mon, bool throw_on_fail) {
        if (!consumer_device) return false;

        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
        HRESULT hr = consumer_device->QueryInterface(IID_PPV_ARGS(&dxgi_dev));
        if (FAILED(hr) || !dxgi_dev) {
            last_error_detail = "QueryInterface(IDXGIDevice) failed (" + format_hr(hr) + ")";
            if (throw_on_fail) throw_if_failed(hr, "QueryInterface(IDXGIDevice) failed");
            return false;
        }
        Microsoft::WRL::ComPtr<IDXGIAdapter> dev_adapter;
        hr = dxgi_dev->GetAdapter(&dev_adapter);
        if (FAILED(hr) || !dev_adapter) {
            last_error_detail = "IDXGIDevice::GetAdapter failed (" + format_hr(hr) + ")";
            if (throw_on_fail) throw_if_failed(hr, "GetAdapter failed");
            return false;
        }
        DXGI_ADAPTER_DESC dev_ad_desc{};
        dev_adapter->GetDesc(&dev_ad_desc);

        Microsoft::WRL::ComPtr<IDXGIAdapter> target_adapter = dev_adapter;
        bool is_cross = false;
        if (cur_mon && !adapter_owns_monitor(dev_adapter.Get(), cur_mon)) {
            Microsoft::WRL::ComPtr<IDXGIFactory1> fac;
            if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac))) || !fac) {
                dev_adapter->GetParent(IID_PPV_ARGS(&fac));
            }
            if (fac) {
                for (UINT aidx = 0;; ++aidx) {
                    Microsoft::WRL::ComPtr<IDXGIAdapter1> cand;
                    if (fac->EnumAdapters1(aidx, &cand) == DXGI_ERROR_NOT_FOUND) break;
                    if (adapter_owns_monitor(cand.Get(), cur_mon)) {
                        target_adapter = cand;
                        DXGI_ADAPTER_DESC cand_desc{};
                        cand->GetDesc(&cand_desc);
                        is_cross = (cand_desc.AdapterLuid.LowPart != dev_ad_desc.AdapterLuid.LowPart ||
                                    cand_desc.AdapterLuid.HighPart != dev_ad_desc.AdapterLuid.HighPart);
                        break;
                    }
                }
            }
        }

        DXGI_ADAPTER_DESC target_ad_desc{};
        target_adapter->GetDesc(&target_ad_desc);
        dup_adapter_name = wide_to_utf8_desc(target_ad_desc.Description);
        if (dup_device && dup_context && has_dup_adapter_luid &&
            dup_adapter_luid.LowPart == target_ad_desc.AdapterLuid.LowPart &&
            dup_adapter_luid.HighPart == target_ad_desc.AdapterLuid.HighPart) {
            return true;
        }

        dupl.Reset();
        output1.Reset();
        blit_pipeline.reset();
        {
            std::lock_guard<std::mutex> lk(mu);
            reset_slots();
        }
        dup_context.Reset();
        dup_device.Reset();
        has_dup_adapter_luid = false;

        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        HRESULT dup_hr = D3D11CreateDevice(
            target_adapter.Get(),
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels,
            static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION,
            &dup_device,
            nullptr,
            &dup_context);
        if (SUCCEEDED(dup_hr) && dup_device && dup_context) {
            using_shared_device = true;
            cross_adapter_sharing = is_cross;
        } else if (!is_cross) {
            using_shared_device = false;
            cross_adapter_sharing = false;
            dup_device = consumer_device;
            consumer_device->GetImmediateContext(&dup_context);
        } else {
            last_error_detail = "D3D11CreateDevice failed for monitor adapter [" + dup_adapter_name + "] (" + format_hr(dup_hr) + ")";
            if (throw_on_fail) throw_if_failed(dup_hr, "D3D11CreateDevice failed for monitor adapter");
            return false;
        }

        dup_adapter_luid = target_ad_desc.AdapterLuid;
        has_dup_adapter_luid = true;
        init_blit_pipeline();
        return true;
    }

    bool rebind_output() {
        dupl.Reset();
        output1.Reset();
        last_error_detail.clear();
        if (!target_hwnd) {
            last_error_detail = "Target HWND is null for DXGI OutputDuplication";
            return false;
        }

        HMONITOR cur_mon = MonitorFromWindow(target_hwnd, MONITOR_DEFAULTTONEAREST);
        if (!ensure_dup_device_for_monitor(cur_mon, false) || !dup_device) {
            if (last_error_detail.empty()) {
                last_error_detail = "Failed to initialize DXGI duplication device";
            }
            return false;
        }

        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
        HRESULT hr = dup_device->QueryInterface(IID_PPV_ARGS(&dxgi_dev));
        if (FAILED(hr) || !dxgi_dev) {
            last_error_detail = "dup_device QueryInterface(IDXGIDevice) failed (" + format_hr(hr) + ")";
            return false;
        }
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        hr = dxgi_dev->GetAdapter(&adapter);
        if (FAILED(hr) || !adapter) {
            last_error_detail = "dup_device GetAdapter failed (" + format_hr(hr) + ")";
            return false;
        }

        Microsoft::WRL::ComPtr<IDXGIOutput> matched_output;
        RECT matched_rect{};
        HMONITOR matched_hmon = cur_mon;
        for (UINT idx = 0;; ++idx) {
            Microsoft::WRL::ComPtr<IDXGIOutput> out;
            if (adapter->EnumOutputs(idx, &out) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            DXGI_OUTPUT_DESC od{};
            if (SUCCEEDED(out->GetDesc(&od))) {
                if (!matched_output) {
                    matched_output = out;
                    matched_rect = od.DesktopCoordinates;
                    matched_hmon = od.Monitor;
                }
                if (od.Monitor == cur_mon) {
                    matched_output = out;
                    matched_rect = od.DesktopCoordinates;
                    matched_hmon = od.Monitor;
                    break;
                }
            }
        }
        if (!matched_output) {
            last_error_detail = "No DXGI output found on adapter [" + dup_adapter_name +
                                "] (cross_adapter=" + (cross_adapter_sharing ? "yes" : "no") + ")";
            return false;
        }
        hr = matched_output.As(&output1);
        if (FAILED(hr) || !output1) {
            last_error_detail = "IDXGIOutput1 query failed on adapter [" + dup_adapter_name + "] (" + format_hr(hr) + ")";
            return false;
        }
        hr = output1->DuplicateOutput(dup_device.Get(), &dupl);
        if (FAILED(hr) || !dupl) {
            dupl.Reset();
            last_error_detail = "IDXGIOutput1::DuplicateOutput failed on adapter [" + dup_adapter_name +
                                "] (cross_adapter=" + (cross_adapter_sharing ? "yes" : "no") +
                                ", hr=" + format_hr(hr) + ")";
            if (hr == DXGI_ERROR_UNSUPPORTED && cross_adapter_sharing) {
                last_error_detail += " (hybrid/Optimus GPU limitation; use default --capture wgc)";
            } else if (hr == E_ACCESSDENIED) {
                last_error_detail += " (desktop locked or secure desktop active)";
            }
            return false;
        }
        target_mon = matched_hmon;
        mon_rect = matched_rect;
        return true;
    }

    void reset_slots() {
        pending_slot = -1;
        active_slot = -1;
        for (auto& s : slots) {
            s.consumer_mutex.Reset();
            s.consumer_tex.Reset();
            s.dup_mutex.Reset();
            s.dup_rtv.Reset();
            s.dup_tex.Reset();
            s.mutex_key = 0;
            s.width = 0;
            s.height = 0;
            s.ts_us = 0;
            s.arrival_qpc_us = 0;
        }
    }
};

DxgiDupCapture::DxgiDupCapture(ID3D11Device* device)
    : device_(device), impl_(std::make_unique<Impl>()) {
    impl_->frame_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    impl_->qpc_freq = freq.QuadPart > 0 ? static_cast<uint64_t>(freq.QuadPart) : 10000000ULL;
}

DxgiDupCapture::~DxgiDupCapture() {
    stop();
    if (impl_ && impl_->frame_event) {
        CloseHandle(impl_->frame_event);
        impl_->frame_event = nullptr;
    }
}

HANDLE DxgiDupCapture::frame_event() const {
    return impl_ ? impl_->frame_event : nullptr;
}

void DxgiDupCapture::start(HWND target_hwnd, FrameCallback on_frame) {
    stop();
    if (!device_ || !target_hwnd || !IsWindow(target_hwnd)) {
        throw std::runtime_error("Invalid device or target HWND for DXGI OutputDuplication");
    }

    impl_->consumer_device = device_;
    impl_->target_hwnd = target_hwnd;

    const HMONITOR cur_mon = MonitorFromWindow(target_hwnd, MONITOR_DEFAULTTONEAREST);
    impl_->ensure_dup_device_for_monitor(cur_mon, true);

    if (!impl_->rebind_output()) {
        throw std::runtime_error(
            impl_->last_error_detail.empty()
                ? "IDXGIOutput1::DuplicateOutput failed for target monitor"
                : impl_->last_error_detail);
    }

    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->callback = std::move(on_frame);
        impl_->reset_slots();
    }
    if (impl_->frame_event) {
        ResetEvent(impl_->frame_event);
    }

    impl_->stop_flag.store(false);
    impl_->worker = std::thread([this]() {
        int consecutive_errors = 0;
        while (!impl_->stop_flag.load()) {
            const HMONITOR cur_mon = MonitorFromWindow(impl_->target_hwnd, MONITOR_DEFAULTTONEAREST);
            if (!impl_->dupl || (cur_mon && cur_mon != impl_->target_mon)) {
                if (!impl_->rebind_output()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    continue;
                }
            }

            DXGI_OUTDUPL_FRAME_INFO info{};
            Microsoft::WRL::ComPtr<IDXGIResource> res;
            HRESULT hr = impl_->dupl->AcquireNextFrame(16, &info, &res);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
                consecutive_errors = 0;
                continue;
            }
            if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
                consecutive_errors = 0;
                impl_->dupl.Reset();
                impl_->output1.Reset();
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                continue;
            }
            if (FAILED(hr)) {
                if (++consecutive_errors >= 3) {
                    consecutive_errors = 0;
                    impl_->dupl.Reset();
                    impl_->output1.Reset();
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                continue;
            }
            consecutive_errors = 0;

            const uint64_t arrival_qpc_us = query_qpc_us(impl_->qpc_freq);
            const bool has_image = (info.AccumulatedFrames > 0);
            Microsoft::WRL::ComPtr<ID3D11Texture2D> desktop_tex;
            if (has_image && res) {
                res.As(&desktop_tex);
            }
            res.Reset();

            RECT win_rect{};
            if (desktop_tex && query_target_rect(impl_->target_hwnd, win_rect)) {
                D3D11_TEXTURE2D_DESC ddesc{};
                desktop_tex->GetDesc(&ddesc);

                const LONG win_w = win_rect.right - win_rect.left;
                const LONG win_h = win_rect.bottom - win_rect.top;

                const LONG inter_l = std::max(win_rect.left, impl_->mon_rect.left);
                const LONG inter_t = std::max(win_rect.top, impl_->mon_rect.top);
                const LONG inter_r = std::min(win_rect.right, impl_->mon_rect.left + static_cast<LONG>(ddesc.Width));
                const LONG inter_b = std::min(win_rect.bottom, impl_->mon_rect.top + static_cast<LONG>(ddesc.Height));

                if (win_w >= 16 && win_h >= 16 && inter_r > inter_l && inter_b > inter_t) {
                    const uint32_t uw = static_cast<uint32_t>(win_w);
                    const uint32_t uh = static_cast<uint32_t>(win_h);

                    int slot_idx = 0;
                    uint64_t expected_key = 0;
                    {
                        std::lock_guard<std::mutex> lk(impl_->mu);
                        for (int i = 0; i < 3; ++i) {
                            if (i != impl_->pending_slot && i != impl_->active_slot) {
                                slot_idx = i;
                                break;
                            }
                        }
                        expected_key = impl_->slots[slot_idx].mutex_key;
                    }

                    auto& slot = impl_->slots[slot_idx];
                    if (!slot.dup_tex || slot.width != uw || slot.height != uh) {
                        slot.consumer_mutex.Reset();
                        slot.consumer_tex.Reset();
                        slot.dup_mutex.Reset();
                        slot.dup_rtv.Reset();
                        slot.dup_tex.Reset();
                        slot.mutex_key = 0;
                        expected_key = 0;

                        D3D11_TEXTURE2D_DESC tdesc{};
                        tdesc.Width = uw;
                        tdesc.Height = uh;
                        tdesc.MipLevels = 1;
                        tdesc.ArraySize = 1;
                        tdesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                        tdesc.SampleDesc.Count = 1;
                        tdesc.Usage = D3D11_USAGE_DEFAULT;
                        tdesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                        if (impl_->using_shared_device) {
                            tdesc.MiscFlags = impl_->cross_adapter_sharing
                                ? (D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX)
                                : D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
                        } else {
                            tdesc.MiscFlags = 0u;
                        }

                        bool created = SUCCEEDED(impl_->dup_device->CreateTexture2D(&tdesc, nullptr, &slot.dup_tex)) &&
                                       SUCCEEDED(impl_->dup_device->CreateRenderTargetView(slot.dup_tex.Get(), nullptr, &slot.dup_rtv));
                        if (created && impl_->using_shared_device) {
                            if (impl_->cross_adapter_sharing) {
                                Microsoft::WRL::ComPtr<IDXGIResource1> shared_res1;
                                Microsoft::WRL::ComPtr<ID3D11Device1> dev1;
                                HANDLE nt_handle = nullptr;
                                created = SUCCEEDED(slot.dup_tex.As(&slot.dup_mutex)) &&
                                          SUCCEEDED(slot.dup_tex.As(&shared_res1)) &&
                                          SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(&dev1))) &&
                                          SUCCEEDED(shared_res1->CreateSharedHandle(
                                              nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &nt_handle)) &&
                                          nt_handle != nullptr;
                                if (created) {
                                    created = SUCCEEDED(dev1->OpenSharedResource1(nt_handle, IID_PPV_ARGS(&slot.consumer_tex))) &&
                                              SUCCEEDED(slot.consumer_tex.As(&slot.consumer_mutex));
                                    CloseHandle(nt_handle);
                                }
                            } else {
                                Microsoft::WRL::ComPtr<IDXGIResource> shared_res;
                                HANDLE shared_handle = nullptr;
                                created = SUCCEEDED(slot.dup_tex.As(&slot.dup_mutex)) &&
                                          SUCCEEDED(slot.dup_tex.As(&shared_res)) &&
                                          SUCCEEDED(shared_res->GetSharedHandle(&shared_handle)) &&
                                          shared_handle != nullptr &&
                                          SUCCEEDED(device_->OpenSharedResource(shared_handle, IID_PPV_ARGS(&slot.consumer_tex))) &&
                                          SUCCEEDED(slot.consumer_tex.As(&slot.consumer_mutex));
                            }
                        } else if (created) {
                            slot.consumer_tex = slot.dup_tex;
                        }

                        if (created) {
                            slot.width = uw;
                            slot.height = uh;
                        } else {
                            slot.consumer_mutex.Reset();
                            slot.consumer_tex.Reset();
                            slot.dup_mutex.Reset();
                            slot.dup_rtv.Reset();
                            slot.dup_tex.Reset();
                            slot.width = 0;
                            slot.height = 0;
                        }
                    }

                    bool locked_ok = true;
                    if (slot.dup_tex && slot.dup_mutex) {
                        locked_ok = (slot.dup_mutex->AcquireSync(expected_key, 50) == S_OK);
                    }

                    if (slot.dup_tex && locked_ok) {
                        const bool extends_offscreen =
                            (inter_l > win_rect.left) || (inter_t > win_rect.top) ||
                            (inter_r < win_rect.right) || (inter_b < win_rect.bottom);
                        if (extends_offscreen && slot.dup_rtv) {
                            const float kBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                            impl_->dup_context->ClearRenderTargetView(slot.dup_rtv.Get(), kBlack);
                        }

                        const UINT src_x = static_cast<UINT>(inter_l - impl_->mon_rect.left);
                        const UINT src_y = static_cast<UINT>(inter_t - impl_->mon_rect.top);
                        const UINT copy_w = static_cast<UINT>(inter_r - inter_l);
                        const UINT copy_h = static_cast<UINT>(inter_b - inter_t);
                        const UINT dst_x = static_cast<UINT>(inter_l - win_rect.left);
                        const UINT dst_y = static_cast<UINT>(inter_t - win_rect.top);

                        bool copied = false;
                        if (ddesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
                            D3D11_BOX src_box{src_x, src_y, 0, src_x + copy_w, src_y + copy_h, 1};
                            impl_->dup_context->CopySubresourceRegion(
                                slot.dup_tex.Get(), 0, dst_x, dst_y, 0, desktop_tex.Get(), 0, &src_box);
                            copied = true;
                        } else if (slot.dup_rtv) {
                            copied = impl_->blit_pipeline.draw(
                                impl_->dup_device.Get(),
                                impl_->dup_context.Get(),
                                desktop_tex.Get(),
                                ddesc,
                                slot.dup_rtv.Get(),
                                src_x, src_y, copy_w, copy_h,
                                dst_x, dst_y);
                        }

                        if (copied) {
                            impl_->dup_context->Flush();
                        }
                        if (slot.dup_mutex) {
                            slot.dup_mutex->ReleaseSync(copied ? 1 : expected_key);
                        }

                        if (copied) {
                            uint64_t ts_us = qpc_to_us(info.LastPresentTime.QuadPart, impl_->qpc_freq);
                            if (ts_us == 0) {
                                ts_us = arrival_qpc_us;
                            }
                            slot.ts_us = ts_us;
                            slot.arrival_qpc_us = arrival_qpc_us;

                            FrameCallback direct_cb;
                            {
                                std::lock_guard<std::mutex> lk(impl_->mu);
                                slot.mutex_key = 1;
                                if (impl_->callback) {
                                    direct_cb = impl_->callback;
                                    impl_->active_slot = slot_idx;
                                } else {
                                    impl_->pending_slot = slot_idx;
                                }
                            }

                            if (direct_cb) {
                                bool c_locked = true;
                                if (slot.consumer_mutex) {
                                    c_locked = (slot.consumer_mutex->AcquireSync(1, 50) == S_OK);
                                }
                                if (c_locked) {
                                    CapturedFrame cf{
                                        slot.consumer_tex.Get(),
                                        slot.ts_us,
                                        slot.arrival_qpc_us,
                                        slot.width,
                                        slot.height
                                    };
                                    direct_cb(cf);
                                    if (slot.consumer_mutex) {
                                        slot.consumer_mutex->ReleaseSync(0);
                                    }
                                    std::lock_guard<std::mutex> lk(impl_->mu);
                                    slot.mutex_key = 0;
                                    impl_->active_slot = -1;
                                } else {
                                    std::lock_guard<std::mutex> lk(impl_->mu);
                                    impl_->active_slot = -1;
                                }
                            } else if (impl_->frame_event) {
                                SetEvent(impl_->frame_event);
                            }
                        }
                    }
                }
            }

            desktop_tex.Reset();
            impl_->dupl->ReleaseFrame();
        }
    });
}

bool DxgiDupCapture::consume_latest_frame(const std::function<void(const CapturedFrame&)>& consumer) {
    if (!impl_ || !consumer) return false;

    int slot_idx = -1;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> c_mutex;
    uint64_t ts_us = 0;
    uint64_t arrival_qpc_us = 0;
    uint32_t w = 0;
    uint32_t h = 0;

    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->pending_slot < 0) return false;
        slot_idx = impl_->pending_slot;
        impl_->pending_slot = -1;
        impl_->active_slot = slot_idx;
        const auto& s = impl_->slots[slot_idx];
        tex = s.consumer_tex;
        c_mutex = s.consumer_mutex;
        ts_us = s.ts_us;
        arrival_qpc_us = s.arrival_qpc_us;
        w = s.width;
        h = s.height;
    }

    bool consumed = false;
    bool released_to_zero = false;
    struct ConsumeGuard {
        Impl* impl;
        int slot_idx;
        Microsoft::WRL::ComPtr<IDXGIKeyedMutex>& c_mutex;
        bool& locked;
        bool& released_to_zero;
        ~ConsumeGuard() {
            if (locked && c_mutex) {
                c_mutex->ReleaseSync(0);
                released_to_zero = true;
            }
            std::lock_guard<std::mutex> lk(impl->mu);
            if (released_to_zero) {
                impl->slots[slot_idx].mutex_key = 0;
            }
            impl->active_slot = -1;
        }
    };
    bool locked = false;
    ConsumeGuard guard{impl_.get(), slot_idx, c_mutex, locked, released_to_zero};
    if (tex && w > 0 && h > 0) {
        if (c_mutex) {
            locked = (c_mutex->AcquireSync(1, 50) == S_OK);
        } else {
            locked = true;
        }
        if (locked) {
            CapturedFrame cf{tex.Get(), ts_us, arrival_qpc_us, w, h};
            consumer(cf);
            consumed = true;
        }
    }
    return consumed;
}

bool DxgiDupCapture::convert_surface_for_test(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    ID3D11Texture2D* src_tex,
    ID3D11Texture2D* dst_bgra8_rtv_tex) {
    if (!device || !context || !src_tex || !dst_bgra8_rtv_tex) return false;
    D3D11_TEXTURE2D_DESC sdesc{};
    D3D11_TEXTURE2D_DESC ddesc{};
    src_tex->GetDesc(&sdesc);
    dst_bgra8_rtv_tex->GetDesc(&ddesc);
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> dst_rtv;
    if (FAILED(device->CreateRenderTargetView(dst_bgra8_rtv_tex, nullptr, &dst_rtv)) || !dst_rtv) {
        return false;
    }
    BlitPipeline pipe;
    const UINT cw = std::min(sdesc.Width, ddesc.Width);
    const UINT ch = std::min(sdesc.Height, ddesc.Height);
    return pipe.draw(device, context, src_tex, sdesc, dst_rtv.Get(), 0u, 0u, cw, ch, 0u, 0u);
}

void DxgiDupCapture::stop() {
    if (!impl_) return;
    impl_->stop_flag.store(true);
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->callback = nullptr;
        impl_->reset_slots();
    }
    impl_->dupl.Reset();
    impl_->output1.Reset();
    impl_->blit_pipeline.reset();
    impl_->dup_context.Reset();
    impl_->dup_device.Reset();
    impl_->has_dup_adapter_luid = false;
    impl_->using_shared_device = false;
    impl_->cross_adapter_sharing = false;
}

} // namespace ofg
