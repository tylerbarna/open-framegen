#pragma once

#include "core/config.h"

#include <windows.h>

#include <cstdint>
#include <string>

namespace ofg {

struct LiveSessionOptions {
    HWND target_hwnd = nullptr;
    AppConfig app_cfg{};
    bool allow_tearing = false;
    bool no_foreground_gate = false;
    double max_seconds = 0.0;
};

struct LiveSessionStats {
    uint64_t captured_frames = 0;
    uint64_t presented_frames = 0;
    uint64_t synthesized_frames = 0;
    uint64_t dropped_frames = 0;
    double p50_present_dt_ms = 0.0;
    double p95_present_dt_ms = 0.0;
    double median_analysis_ms = 0.0;
    double median_warp_ms = 0.0;
    double effective_target_hz = 0.0;
    bool border_suppressed = false;
    std::string exit_reason;
};

LiveSessionStats run_live_session(const LiveSessionOptions& opts);

} // namespace ofg
