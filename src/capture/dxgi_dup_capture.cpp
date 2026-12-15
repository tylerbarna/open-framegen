#include "capture/dxgi_dup_capture.h"

#include "core/hr_check.h"

#include <dwmapi.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace ofg {

namespace {

bool query_target_rect(HWND hwnd, RECT& out_bounds) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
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

} // namespace

struct DxgiDupCapture::Impl {
    struct Slot {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        uint32_t width = 0;
        uint32_t height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM;
        uint64_t ts_us = 0;
    };

    HWND target_hwnd = nullptr;
    HMONITOR target_mon = nullptr;
    RECT mon_rect{};
    uint64_t qpc_freq = 10000000ULL;

    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> dupl;

    HANDLE frame_event = nullptr;
    std::atomic<bool> stop_flag{false};
    std::thread worker;

    std::mutex mu;
    FrameCallback callback;
    Slot slots[3];
    int write_slot = 0;
    int pending_slot = -1;
    int active_slot = -1;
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

    impl_->target_hwnd = target_hwnd;
    impl_->target_mon = MonitorFromWindow(target_hwnd, MONITOR_DEFAULTTONEAREST);
    device_->GetImmediateContext(&impl_->context);

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
    throw_if_failed(device_->QueryInterface(IID_PPV_ARGS(&dxgi_dev)), "QueryInterface(IDXGIDevice) failed");

    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    throw_if_failed(dxgi_dev->GetAdapter(&adapter), "GetAdapter failed");

    Microsoft::WRL::ComPtr<IDXGIOutput> matched_output;
    for (UINT idx = 0;; ++idx) {
        Microsoft::WRL::ComPtr<IDXGIOutput> out;
        if (adapter->EnumOutputs(idx, &out) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_OUTPUT_DESC od{};
        if (SUCCEEDED(out->GetDesc(&od))) {
            if (!matched_output) {
                matched_output = out;
                impl_->mon_rect = od.DesktopCoordinates;
            }
            if (od.Monitor == impl_->target_mon) {
                matched_output = out;
                impl_->mon_rect = od.DesktopCoordinates;
                break;
            }
        }
    }
    if (!matched_output) {
        throw std::runtime_error("No DXGI output found for target monitor");
    }

    throw_if_failed(matched_output.As(&impl_->output1), "QueryInterface(IDXGIOutput1) failed");
    throw_if_failed(
        impl_->output1->DuplicateOutput(device_, &impl_->dupl),
        "IDXGIOutput1::DuplicateOutput failed");

    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->callback = std::move(on_frame);
        impl_->pending_slot = -1;
        impl_->active_slot = -1;
        impl_->write_slot = 0;
        for (auto& s : impl_->slots) {
            s.tex.Reset();
            s.width = 0;
            s.height = 0;
        }
    }
    if (impl_->frame_event) {
        ResetEvent(impl_->frame_event);
    }

    impl_->stop_flag.store(false);
    impl_->worker = std::thread([this]() {
        while (!impl_->stop_flag.load()) {
            if (!impl_->dupl) {
                if (FAILED(impl_->output1->DuplicateOutput(device_, &impl_->dupl))) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    continue;
                }
            }

            DXGI_OUTDUPL_FRAME_INFO info{};
            Microsoft::WRL::ComPtr<IDXGIResource> res;
            HRESULT hr = impl_->dupl->AcquireNextFrame(16, &info, &res);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
                continue;
            }
            if (hr == DXGI_ERROR_ACCESS_LOST) {
                impl_->dupl.Reset();
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                continue;
            }
            if (FAILED(hr)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                continue;
            }

            const bool has_image = (info.AccumulatedFrames > 0);
            Microsoft::WRL::ComPtr<ID3D11Texture2D> desktop_tex;
            if (has_image && res) {
                res.As(&desktop_tex);
            }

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
                    {
                        std::lock_guard<std::mutex> lk(impl_->mu);
                        for (int i = 0; i < 3; ++i) {
                            if (i != impl_->pending_slot && i != impl_->active_slot) {
                                slot_idx = i;
                                break;
                            }
                        }
                    }

                    auto& slot = impl_->slots[slot_idx];
                    if (!slot.tex || slot.width != uw || slot.height != uh || slot.format != ddesc.Format) {
                        D3D11_TEXTURE2D_DESC tdesc{};
                        tdesc.Width = uw;
                        tdesc.Height = uh;
                        tdesc.MipLevels = 1;
                        tdesc.ArraySize = 1;
                        tdesc.Format = ddesc.Format;
                        tdesc.SampleDesc.Count = 1;
                        tdesc.Usage = D3D11_USAGE_DEFAULT;
                        tdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                        if (SUCCEEDED(device_->CreateTexture2D(&tdesc, nullptr, &slot.tex))) {
                            slot.width = uw;
                            slot.height = uh;
                            slot.format = ddesc.Format;
                        } else {
                            slot.tex.Reset();
                        }
                    }

                    if (slot.tex) {
                        D3D11_BOX src_box{};
                        src_box.left = static_cast<UINT>(inter_l - impl_->mon_rect.left);
                        src_box.top = static_cast<UINT>(inter_t - impl_->mon_rect.top);
                        src_box.right = static_cast<UINT>(inter_r - impl_->mon_rect.left);
                        src_box.bottom = static_cast<UINT>(inter_b - impl_->mon_rect.top);
                        src_box.front = 0;
                        src_box.back = 1;

                        const UINT dst_x = static_cast<UINT>(inter_l - win_rect.left);
                        const UINT dst_y = static_cast<UINT>(inter_t - win_rect.top);
                        impl_->context->CopySubresourceRegion(
                            slot.tex.Get(), 0, dst_x, dst_y, 0, desktop_tex.Get(), 0, &src_box);

                        uint64_t ts_us = qpc_to_us(info.LastPresentTime.QuadPart, impl_->qpc_freq);
                        if (ts_us == 0) {
                            LARGE_INTEGER now{};
                            QueryPerformanceCounter(&now);
                            ts_us = qpc_to_us(now.QuadPart, impl_->qpc_freq);
                        }
                        slot.ts_us = ts_us;

                        FrameCallback direct_cb;
                        {
                            std::lock_guard<std::mutex> lk(impl_->mu);
                            if (impl_->callback) {
                                direct_cb = impl_->callback;
                            } else {
                                impl_->pending_slot = slot_idx;
                            }
                        }

                        if (direct_cb) {
                            CapturedFrame cf{slot.tex.Get(), slot.ts_us, slot.width, slot.height};
                            direct_cb(cf);
                        } else if (impl_->frame_event) {
                            SetEvent(impl_->frame_event);
                        }
                    }
                }
            }

            impl_->dupl->ReleaseFrame();
        }
    });
}

bool DxgiDupCapture::consume_latest_frame(const std::function<void(const CapturedFrame&)>& consumer) {
    if (!impl_ || !consumer) return false;

    int slot_idx = -1;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    uint64_t ts_us = 0;
    uint32_t w = 0;
    uint32_t h = 0;

    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->pending_slot < 0) return false;
        slot_idx = impl_->pending_slot;
        impl_->pending_slot = -1;
        impl_->active_slot = slot_idx;
        const auto& s = impl_->slots[slot_idx];
        tex = s.tex;
        ts_us = s.ts_us;
        w = s.width;
        h = s.height;
    }

    bool consumed = false;
    if (tex && w > 0 && h > 0) {
        CapturedFrame cf{tex.Get(), ts_us, w, h};
        consumer(cf);
        consumed = true;
    }

    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->active_slot = -1;
    }
    return consumed;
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
        impl_->pending_slot = -1;
        impl_->active_slot = -1;
        for (auto& s : impl_->slots) {
            s.tex.Reset();
            s.width = 0;
            s.height = 0;
        }
    }
    impl_->dupl.Reset();
    impl_->output1.Reset();
    impl_->context.Reset();
}

} // namespace ofg
