#pragma once

#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <cstdint>
#include <mutex>

namespace ofg {

class OverlayWindow {
public:
    OverlayWindow() = default;
    ~OverlayWindow();

    OverlayWindow(const OverlayWindow&) = delete;
    OverlayWindow& operator=(const OverlayWindow&) = delete;

    void create(
        ID3D11Device* device,
        IDXGIFactory5* factory,
        const RECT& bounds,
        bool allow_tearing);
    void update_bounds(const RECT& bounds);
    void set_visible(bool visible);
    void wait_for_frame_latency(uint32_t timeout_ms = 100);
    HRESULT present(ID3D11Texture2D* frame_rgba8, ID3D11DeviceContext* context, bool wait_latency = true);
    void destroy();

    HWND hwnd() const { return hwnd_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    bool tearing_enabled() const { return tearing_enabled_; }

private:
    ID3D11Device* device_ = nullptr;
    HWND hwnd_ = nullptr;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool tearing_enabled_ = false;

    Microsoft::WRL::ComPtr<IDCompositionDevice> dcomp_device_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> dcomp_target_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> dcomp_visual_;
    Microsoft::WRL::ComPtr<IDXGISwapChain2> swapchain_;
    HANDLE frame_latency_waitable_ = nullptr;
    mutable std::mutex swapchain_mu_;
};

} // namespace ofg
