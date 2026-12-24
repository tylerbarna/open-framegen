#include "overlay/overlay_window.h"

#include "core/hr_check.h"

#include <algorithm>

namespace ofg {

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace {

LRESULT CALLBACK overlay_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

OverlayWindow::~OverlayWindow() {
    destroy();
}

void OverlayWindow::create(
    ID3D11Device* device,
    IDXGIFactory5* factory,
    const RECT& bounds,
    bool allow_tearing) {
    destroy();

    device_ = device;
    width_ = static_cast<uint32_t>(std::max<LONG>(1, bounds.right - bounds.left));
    height_ = static_cast<uint32_t>(std::max<LONG>(1, bounds.bottom - bounds.top));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = overlay_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"OpenFrameGenOverlayClass";
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        wc.lpszClassName,
        L"open-framegen overlay",
        WS_POPUP,
        bounds.left,
        bounds.top,
        static_cast<int>(width_),
        static_cast<int>(height_),
        nullptr,
        nullptr,
        wc.hInstance,
        nullptr);
    if (!hwnd_) {
        throw std::runtime_error("CreateWindowExW failed for overlay window");
    }

    SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE);
    SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);

    BOOL tearing_ok = FALSE;
    if (allow_tearing && factory) {
        factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing_ok, sizeof(tearing_ok));
    }
    tearing_enabled_ = (tearing_ok == TRUE);

    DXGI_SWAP_CHAIN_DESC1 sc_desc{};
    sc_desc.Width = width_;
    sc_desc.Height = height_;
    sc_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc_desc.SampleDesc.Count = 1;
    sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc_desc.BufferCount = 3;
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc_desc.Scaling = DXGI_SCALING_STRETCH;
    sc_desc.AlphaMode = tearing_enabled_ ? DXGI_ALPHA_MODE_UNSPECIFIED : DXGI_ALPHA_MODE_IGNORE;
    sc_desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                    (tearing_enabled_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);

    Microsoft::WRL::ComPtr<IDXGISwapChain1> sc1;
    if (tearing_enabled_) {
        // ALLOW_TEARING is valid on CreateSwapChainForHwnd (invalid on CreateSwapChainForComposition).
        throw_if_failed(
            factory->CreateSwapChainForHwnd(device, hwnd_, &sc_desc, nullptr, nullptr, &sc1),
            "CreateSwapChainForHwnd failed");
    } else {
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
        throw_if_failed(device->QueryInterface(IID_PPV_ARGS(&dxgi_dev)), "QueryInterface(IDXGIDevice) failed");

        throw_if_failed(DCompositionCreateDevice(dxgi_dev.Get(), IID_PPV_ARGS(&dcomp_device_)), "DCompositionCreateDevice failed");
        throw_if_failed(dcomp_device_->CreateTargetForHwnd(hwnd_, TRUE, &dcomp_target_), "CreateTargetForHwnd failed");
        throw_if_failed(dcomp_device_->CreateVisual(&dcomp_visual_), "CreateVisual failed");
        throw_if_failed(dcomp_target_->SetRoot(dcomp_visual_.Get()), "SetRoot failed");

        throw_if_failed(
            factory->CreateSwapChainForComposition(device, &sc_desc, nullptr, &sc1),
            "CreateSwapChainForComposition failed");
    }

    if (factory) {
        factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);
    }

    throw_if_failed(sc1.As(&swapchain_), "QueryInterface(IDXGISwapChain2) failed");
    throw_if_failed(swapchain_->SetMaximumFrameLatency(1), "SetMaximumFrameLatency failed");
    if (HANDLE wait_h = swapchain_->GetFrameLatencyWaitableObject()) {
        frame_latency_waitable_ = std::shared_ptr<void>(wait_h, [](void* h) {
            if (h) CloseHandle(static_cast<HANDLE>(h));
        });
    }

    if (!tearing_enabled_) {
        throw_if_failed(dcomp_visual_->SetContent(swapchain_.Get()), "SetContent(swapchain) failed");
        throw_if_failed(dcomp_device_->Commit(), "DirectComposition Commit failed");
    }
}

void OverlayWindow::update_bounds(const RECT& bounds) {
    if (!hwnd_) return;
    const LONG raw_w = bounds.right - bounds.left;
    const LONG raw_h = bounds.bottom - bounds.top;
    if (raw_w <= 0 || raw_h <= 0) return;

    const uint32_t w = static_cast<uint32_t>(raw_w);
    const uint32_t h = static_cast<uint32_t>(raw_h);
    SetWindowPos(
        hwnd_,
        HWND_TOPMOST,
        bounds.left,
        bounds.top,
        static_cast<int>(w),
        static_cast<int>(h),
        SWP_NOACTIVATE);

    if (w != width_ || h != height_) {
        std::lock_guard<std::mutex> lk(swapchain_mu_);
        if ((w != width_ || h != height_) && swapchain_) {
            const UINT flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                               (tearing_enabled_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);
            if (SUCCEEDED(swapchain_->ResizeBuffers(3, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, flags))) {
                width_ = w;
                height_ = h;
                if (dcomp_device_) {
                    dcomp_device_->Commit();
                }
            }
        }
    }
}

void OverlayWindow::set_visible(bool visible) {
    if (hwnd_) {
        ShowWindow(hwnd_, visible ? SW_SHOWNA : SW_HIDE);
    }
}

bool OverlayWindow::wait_for_frame_latency(uint32_t timeout_ms) {
    std::shared_ptr<void> waitable;
    {
        std::lock_guard<std::mutex> lk(swapchain_mu_);
        if (!swapchain_ || !frame_latency_waitable_) return true;
        waitable = frame_latency_waitable_;
    }
    // The waitable is a semaphore that only a completed Present refills: waiting twice without
    // presenting would block for the whole timeout.
    if (!latency_slot_held_) {
        latency_slot_held_ = WaitForSingleObjectEx(static_cast<HANDLE>(waitable.get()), timeout_ms, TRUE) == WAIT_OBJECT_0;
    }
    return latency_slot_held_;
}

HRESULT OverlayWindow::present(ID3D11Texture2D* frame_rgba8, ID3D11DeviceContext* context, bool wait_latency) {
    if (!frame_rgba8 || !context) return S_OK;
    if (wait_latency) {
        wait_for_frame_latency(100);
    }

    std::lock_guard<std::mutex> lk(swapchain_mu_);
    if (!swapchain_) return S_OK;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> backbuffer;
    HRESULT hr = swapchain_->GetBuffer(0, IID_PPV_ARGS(&backbuffer));
    if (FAILED(hr)) {
        return hr;
    }

    D3D11_TEXTURE2D_DESC bb_desc{};
    D3D11_TEXTURE2D_DESC src_desc{};
    backbuffer->GetDesc(&bb_desc);
    frame_rgba8->GetDesc(&src_desc);

    if (bb_desc.Width == src_desc.Width && bb_desc.Height == src_desc.Height) {
        context->CopyResource(backbuffer.Get(), frame_rgba8);
    } else {
        if ((bb_desc.Width > src_desc.Width || bb_desc.Height > src_desc.Height) && device_) {
            Microsoft::WRL::ComPtr<ID3D11RenderTargetView> bb_rtv;
            if (SUCCEEDED(device_->CreateRenderTargetView(backbuffer.Get(), nullptr, &bb_rtv)) && bb_rtv) {
                const float kBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                context->ClearRenderTargetView(bb_rtv.Get(), kBlack);
            }
        }
        D3D11_BOX box{
            0, 0, 0,
            std::min(bb_desc.Width, src_desc.Width),
            std::min(bb_desc.Height, src_desc.Height),
            1
        };
        if (box.right > 0 && box.bottom > 0) {
            context->CopySubresourceRegion(backbuffer.Get(), 0, 0, 0, 0, frame_rgba8, 0, &box);
        }
    }

    // CreateSwapChainForComposition is DWM-composited (never tears); sync_interval=0 lets QpcClock handle pacing.
    const UINT sync_interval = 0u;
    const UINT flags = tearing_enabled_ ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    hr = swapchain_->Present(sync_interval, flags);
    if (SUCCEEDED(hr)) {
        latency_slot_held_ = false;
    }
    return hr;
}

void OverlayWindow::destroy() {
    {
        std::lock_guard<std::mutex> lk(swapchain_mu_);
        frame_latency_waitable_.reset();
        latency_slot_held_ = false;
        swapchain_.Reset();
        dcomp_visual_.Reset();
        dcomp_target_.Reset();
        dcomp_device_.Reset();
        device_ = nullptr;
    }
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

} // namespace ofg
