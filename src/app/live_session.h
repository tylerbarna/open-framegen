#pragma once

#include "core/config.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace ofg {

enum class CaptureMode {
    Auto = 0,
    Wgc = 1,
    DxgiDup = 2
};

struct LiveSessionOptions {
    HWND target_hwnd = nullptr;
    AppConfig app_cfg{};
    CaptureMode capture_mode = CaptureMode::Auto;
    bool allow_tearing = false;
    bool show_fps_overlay = false;
    bool no_foreground_gate = false;
    bool allow_anticheat = false;
    bool profile_gpu = false;
    bool install_console_handler = true;
    bool register_panic_hotkey = true;
    double max_seconds = 0.0;
    // Test hook: treat the graphics device as lost this many seconds into the first attempt (0 = off).
    double simulate_device_loss_after_s = 0.0;
};

struct LiveSessionStats {
    uint64_t captured_frames = 0;
    uint64_t presented_frames = 0;
    uint64_t synthesized_frames = 0;
    uint64_t dropped_frames = 0;
    // Swapchain frame-latency waits that hit their timeout (each one is a visible stall).
    uint64_t latency_timeouts = 0;
    // Present-to-present gaps longer than 2.5 output periods.
    uint64_t hitches = 0;
    double max_present_gap_ms = 0.0;
    // Times output paused because the target was minimized, hidden, or not in the foreground.
    uint64_t pauses = 0;
    // Refresh rate of the target's display when the session ended.
    double display_hz = 0.0;
    // Times the session was rebuilt after a graphics driver reset.
    uint64_t device_recoveries = 0;
    // Present-to-present intervals measured, and their total length. Pauses and resizes are left out.
    uint64_t timed_presents = 0;
    double presenting_ms = 0.0;
    // Presents per second over that time; compare with effective_target_hz.
    double achieved_output_fps = 0.0;
    double p50_present_dt_ms = 0.0;
    double p95_present_dt_ms = 0.0;
    double median_analysis_ms = 0.0;
    double median_warp_ms = 0.0;
    double effective_target_hz = 0.0;
    bool border_suppressed = false;
    std::string active_backend;
    std::string active_quality;
    std::string active_capture;
    std::string exit_reason;
};

class LiveSessionController {
public:
    void reset() {
        std::lock_guard<std::mutex> lk(mu_);
        stop_requested_.store(false);
        session_tid_ = 0;
        stop_event_ = nullptr;
        captured_frames.store(0);
        presented_frames.store(0);
        synthesized_frames.store(0);
        dropped_frames.store(0);
        effective_target_hz.store(0.0);
        estimated_input_fps.store(0.0);
        recent_present_dt_ms.store(0.0);
        recent_gpu_ms.store(0.0);
        frame_score.store(-1.0);
        scored_frames.store(0);
        repeated_frames.store(0);
        overlay_paused.store(false);
        bypass_interpolation.store(false);
        no_foreground_gate.store(false);
        shader_params_dirty_.store(false);
        shader_params_ = ShaderParamsConfig{};
        active_backend_.clear();
        active_quality_.clear();
    }

    void attach_session(DWORD tid, HANDLE stop_event) {
        std::lock_guard<std::mutex> lk(mu_);
        session_tid_ = tid;
        stop_event_ = stop_event;
        if (stop_requested_.load() && stop_event_) {
            SetEvent(stop_event_);
            if (session_tid_ != 0) {
                PostThreadMessageW(session_tid_, WM_QUIT, 0, 0);
            }
        }
    }

    void detach_session() {
        std::lock_guard<std::mutex> lk(mu_);
        session_tid_ = 0;
        stop_event_ = nullptr;
    }

    void request_stop() {
        stop_requested_.store(true);
        std::lock_guard<std::mutex> lk(mu_);
        if (stop_event_) {
            SetEvent(stop_event_);
        }
        if (session_tid_ != 0) {
            PostThreadMessageW(session_tid_, WM_QUIT, 0, 0);
        }
    }

    bool stop_requested() const { return stop_requested_.load(); }

    void set_backend_name(const std::string& name) {
        std::lock_guard<std::mutex> lk(mu_);
        active_backend_ = name;
    }

    std::string active_backend() const {
        std::lock_guard<std::mutex> lk(mu_);
        return active_backend_;
    }

    void set_quality_name(const std::string& name) {
        std::lock_guard<std::mutex> lk(mu_);
        active_quality_ = name;
    }

    std::string active_quality() const {
        std::lock_guard<std::mutex> lk(mu_);
        return active_quality_;
    }

    void set_shader_params(const ShaderParamsConfig& cfg) {
        std::lock_guard<std::mutex> lk(mu_);
        shader_params_ = cfg;
        shader_params_dirty_.store(true);
    }

    bool consume_shader_params(ShaderParamsConfig& out) {
        if (!shader_params_dirty_.exchange(false)) {
            return false;
        }
        std::lock_guard<std::mutex> lk(mu_);
        out = shader_params_;
        return true;
    }

    std::atomic<uint64_t> captured_frames{0};
    std::atomic<uint64_t> presented_frames{0};
    std::atomic<uint64_t> synthesized_frames{0};
    std::atomic<uint64_t> dropped_frames{0};
    std::atomic<double> effective_target_hz{0.0};
    std::atomic<double> estimated_input_fps{0.0};
    std::atomic<double> recent_present_dt_ms{0.0};
    std::atomic<double> recent_gpu_ms{0.0};
    std::atomic<double> frame_score{-1.0};  // 0 to 100, -1 = none yet
    std::atomic<uint64_t> scored_frames{0};
    std::atomic<uint64_t> repeated_frames{0};  // of the scored ones
    std::atomic<bool> overlay_paused{false};
    std::atomic<bool> bypass_interpolation{false};
    std::atomic<bool> no_foreground_gate{false};

private:
    mutable std::mutex mu_;
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> shader_params_dirty_{false};
    ShaderParamsConfig shader_params_{};
    DWORD session_tid_ = 0;
    HANDLE stop_event_ = nullptr;
    std::string active_backend_;
    std::string active_quality_;
};

// Runs until stopped. If the graphics driver resets, rebuilds the session on the same window.
LiveSessionStats run_live_session(const LiveSessionOptions& opts, LiveSessionController* controller = nullptr);

} // namespace ofg
