#pragma once

#include "capture/capture_backend.h"

#include <memory>

namespace ofg {

class DxgiDupCapture final : public ICaptureBackend {
public:
    explicit DxgiDupCapture(ID3D11Device* device);
    ~DxgiDupCapture() override;

    void start(HWND target_hwnd, FrameCallback on_frame = nullptr) override;
    void stop() override;
    bool is_borderless_suppressed() const override { return true; }

    HANDLE frame_event() const override;
    bool consume_latest_frame(const std::function<void(const CapturedFrame&)>& consumer) override;

    // Converts a desktop/HDR/10-bit surface to B8G8R8A8_UNORM via the internal PSBlit pipeline (for unit tests).
    static bool convert_surface_for_test(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        ID3D11Texture2D* src_tex,
        ID3D11Texture2D* dst_bgra8_rtv_tex);

private:
    struct Impl;
    ID3D11Device* device_ = nullptr;
    std::unique_ptr<Impl> impl_;
};

} // namespace ofg
