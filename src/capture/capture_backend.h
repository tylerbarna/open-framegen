#pragma once

#include <d3d11.h>

#include <cstdint>
#include <functional>

namespace ofg {

struct CapturedFrame {
    ID3D11Texture2D* texture = nullptr;
    uint64_t system_relative_us = 0;
    uint64_t arrival_qpc_us = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

class ICaptureBackend {
public:
    using FrameCallback = std::function<void(const CapturedFrame&)>;

    virtual ~ICaptureBackend() = default;
    virtual void start(HWND target_hwnd, FrameCallback on_frame = nullptr) = 0;
    virtual void stop() = 0;
    virtual bool is_borderless_suppressed() const = 0;
    virtual HANDLE frame_event() const = 0;
    virtual bool consume_latest_frame(const std::function<void(const CapturedFrame&)>& consumer) = 0;
};

} // namespace ofg
