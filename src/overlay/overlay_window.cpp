#include "overlay/overlay_window.h"

#include "core/hr_check.h"

namespace ofg {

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

    width_ = static_cast<uint32_t>(bounds.right - bounds.left);
    height_ = static_cast<uint32_t>(bounds.bottom - bounds.top);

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

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
    throw_if_failed(device->QueryInterface(IID_PPV_ARGS(&dxgi_dev)), "QueryInterface(IDXGIDevice) failed");

    throw_if_failed(DCompositionCreateDevice(dxgi_dev.Get(), IID_PPV_ARGS(&dcomp_device_)), "DCompositionCreateDevice failed");
    throw_if_failed(dcomp_device_->CreateTargetForHwnd(hwnd_, TRUE, &dcomp_target_), "CreateTargetForHwnd failed");
    throw_if_failed(dcomp_device_->CreateVisual(&dcomp_visual_), "CreateVisual failed");
    throw_if_failed(dcomp_target_->SetRoot(dcomp_visual_.Get()), "SetRoot failed");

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
    sc_desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    sc_desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                    (tearing_enabled_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);

    Microsoft::WRL::ComPtr<IDXGISwapChain1> sc1;
    throw_if_failed(
        factory->CreateSwapChainForComposition(device, &sc_desc, nullptr, &sc1),
        "CreateSwapChainForComposition failed");
    throw_if_failed(sc1.As(&swapchain_), "QueryInterface(IDXGISwapChain2) failed");
    throw_if_failed(swapchain_->SetMaximumFrameLatency(1), "SetMaximumFrameLatency failed");
    frame_latency_waitable_ = swapchain_->GetFrameLatencyWaitableObject();

    throw_if_failed(dcomp_visual_->SetContent(swapchain_.Get()), "SetContent(swapchain) failed");
    throw_if_failed(dcomp_device_->Commit(), "DirectComposition Commit failed");
}

void OverlayWindow::set_visible(bool visible) {
    if (hwnd_) {
        ShowWindow(hwnd_, visible ? SW_SHOWNA : SW_HIDE);
    }
}

void OverlayWindow::present(ID3D11Texture2D* frame_rgba8, ID3D11DeviceContext* context) {
    if (!swapchain_ || !frame_rgba8 || !context) return;
    if (frame_latency_waitable_) {
        WaitForSingleObjectEx(frame_latency_waitable_, 100, TRUE);
    }

    Microsoft::WRL::ComPtr<ID3D11Texture2D> backbuffer;
    if (SUCCEEDED(swapchain_->GetBuffer(0, IID_PPV_ARGS(&backbuffer)))) {
        context->CopyResource(backbuffer.Get(), frame_rgba8);
    }
    const UINT sync_interval = tearing_enabled_ ? 0u : 1u;
    const UINT flags = tearing_enabled_ ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    swapchain_->Present(sync_interval, flags);
}

void OverlayWindow::destroy() {
    if (frame_latency_waitable_) {
        CloseHandle(frame_latency_waitable_);
        frame_latency_waitable_ = nullptr;
    }
    swapchain_.Reset();
    dcomp_visual_.Reset();
    dcomp_target_.Reset();
    dcomp_device_.Reset();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

} // namespace ofg
