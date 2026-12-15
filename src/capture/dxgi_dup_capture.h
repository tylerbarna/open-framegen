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

private:
    struct Impl;
    ID3D11Device* device_ = nullptr;
    std::unique_ptr<Impl> impl_;
};

} // namespace ofg
