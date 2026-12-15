#pragma once

#include "capture/capture_backend.h"

#include <memory>

namespace ofg {

class WgcCapture final : public ICaptureBackend {
public:
    explicit WgcCapture(ID3D11Device* device);
    ~WgcCapture() override;

    void start(HWND target_hwnd, FrameCallback on_frame = nullptr) override;
    void stop() override;
    bool is_borderless_suppressed() const override { return border_suppressed_; }

    HANDLE frame_event() const override;
    bool consume_latest_frame(const std::function<void(const CapturedFrame&)>& consumer) override;

private:
    struct Impl;
    ID3D11Device* device_ = nullptr;
    bool border_suppressed_ = false;
    std::shared_ptr<Impl> impl_;
};

} // namespace ofg
