#pragma once

#include "core/config.h"
#include "core/qpc_clock.h"
#include "platform/linux/vulkan_interpolator.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace ofg {

struct LinuxWindowEntry {
    uint64_t window_id = 0; // X11 Window ID
    int32_t pid = 0;
    std::string exe_name;
    std::string title;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool is_borderless_fullscreen = false;
};

enum class LinuxCheckVerdict {
    Pass = 0,
    Warn = 1,
    Fail = 2
};

struct LinuxSystemCheckOptions {
    AppConfig app_cfg{};
    bool run_pipeline_probe = true;
};

struct LinuxSystemCheckReport {
    LinuxCheckVerdict overall = LinuxCheckVerdict::Pass;

    std::string cpu_name;
    uint32_t logical_cores = 0;
    double timer_jitter_ms = 0.0;
    LinuxCheckVerdict cpu_verdict = LinuxCheckVerdict::Pass;
    std::string cpu_note;

    std::string display_name;
    std::string session_type;
    uint32_t display_width = 0;
    uint32_t display_height = 0;
    double display_hz = 60.0;
    LinuxCheckVerdict display_verdict = LinuxCheckVerdict::Pass;
    std::string display_note;

    std::string gpu_name;
    std::string gpu_vendor;
    uint64_t gpu_vram_mb = 0;
    bool gpu_is_uma = false;
    bool gpu_is_software = false;
    std::string active_backend;
    std::string active_quality;
    LinuxCheckVerdict gpu_verdict = LinuxCheckVerdict::Pass;
    std::string gpu_note;

    bool pipeline_tested = false;
    uint32_t probe_width = 0;
    uint32_t probe_height = 0;
    double analysis_ms = 0.0;
    double warp_ms = 0.0;
    double cycle_ms = 0.0;
    double frame_budget_ms = 0.0;
    LinuxCheckVerdict pipeline_verdict = LinuxCheckVerdict::Pass;
    std::string pipeline_note;
};

struct LinuxLiveSessionOptions {
    uint64_t target_window_id = 0;
    AppConfig app_cfg{};
    bool show_fps_overlay = false;
    bool no_foreground_gate = false;
    bool profile_gpu = false;
    double max_seconds = 0.0;
};

struct LinuxLiveSessionStats {
    uint64_t captured_frames = 0;
    uint64_t presented_frames = 0;
    uint64_t synthesized_frames = 0;
    uint64_t dropped_frames = 0;
    double p50_present_dt_ms = 0.0;
    double p95_present_dt_ms = 0.0;
    double median_analysis_ms = 0.0;
    double median_warp_ms = 0.0;
    double effective_target_hz = 0.0;
    std::string active_backend;
    std::string active_quality;
    std::string active_capture;
    std::string exit_reason;
};

struct LinuxLiveSessionController {
    std::atomic<bool> stop_requested{false};
    std::atomic<uint64_t> captured_frames{0};
    std::atomic<uint64_t> presented_frames{0};
    std::atomic<uint64_t> synthesized_frames{0};
    std::atomic<uint64_t> dropped_frames{0};
    std::atomic<double> effective_target_hz{0.0};
    std::atomic<double> estimated_input_fps{0.0};
    std::atomic<double> recent_present_dt_ms{0.0};
    std::atomic<bool> overlay_paused{false};
    WakeSignal stop_signal;

    void reset() {
        stop_requested.store(false);
        stop_signal.reset();
        captured_frames.store(0);
        presented_frames.store(0);
        synthesized_frames.store(0);
        dropped_frames.store(0);
        effective_target_hz.store(0.0);
        estimated_input_fps.store(0.0);
        recent_present_dt_ms.store(0.0);
        overlay_paused.store(false);
    }

    void request_stop() {
        stop_requested.store(true);
        stop_signal.signal();
    }
};

std::vector<LinuxWindowEntry> enumerate_linux_windows();
bool find_linux_window_by_query(const std::string& query, LinuxWindowEntry& out_entry);
bool find_linux_window_by_id(uint64_t window_id, LinuxWindowEntry& out_entry);
double query_linux_display_hz(uint32_t* out_w = nullptr, uint32_t* out_h = nullptr);
const char* linux_verdict_label(LinuxCheckVerdict v);

LinuxSystemCheckReport run_linux_system_check(const LinuxSystemCheckOptions& opts);
LinuxLiveSessionStats run_linux_live_session(
    const LinuxLiveSessionOptions& opts,
    LinuxLiveSessionController* controller = nullptr);

} // namespace ofg
