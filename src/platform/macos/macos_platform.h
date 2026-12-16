#pragma once

#include "core/config.h"
#include "core/qpc_clock.h"
#include "platform/macos/metal_interpolator.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace ofg {

struct MacWindowEntry {
    uint32_t window_id = 0;
    int32_t pid = 0;
    std::string app_name;
    std::string exe_name;
    std::string title;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool is_borderless_fullscreen = false;
};

enum class MacCheckVerdict {
    Pass = 0,
    Warn = 1,
    Fail = 2
};

struct MacSystemCheckOptions {
    AppConfig app_cfg{};
    bool run_pipeline_probe = true;
};

struct MacSystemCheckReport {
    MacCheckVerdict overall = MacCheckVerdict::Pass;

    std::string cpu_name;
    uint32_t logical_cores = 0;
    double timer_jitter_ms = 0.0;
    MacCheckVerdict cpu_verdict = MacCheckVerdict::Pass;
    std::string cpu_note;

    std::string display_name;
    uint32_t display_width = 0;
    uint32_t display_height = 0;
    double display_hz = 60.0;
    MacCheckVerdict display_verdict = MacCheckVerdict::Pass;
    std::string display_note;

    std::string gpu_name;
    std::string gpu_vendor;
    uint64_t gpu_vram_mb = 0;
    bool gpu_is_uma = true;
    bool screen_capture_permitted = false;
    std::string active_backend;
    std::string active_quality;
    MacCheckVerdict gpu_verdict = MacCheckVerdict::Pass;
    std::string gpu_note;

    bool pipeline_tested = false;
    uint32_t probe_width = 0;
    uint32_t probe_height = 0;
    double analysis_ms = 0.0;
    double warp_ms = 0.0;
    double cycle_ms = 0.0;
    double frame_budget_ms = 0.0;
    MacCheckVerdict pipeline_verdict = MacCheckVerdict::Pass;
    std::string pipeline_note;
};

struct MacLiveSessionOptions {
    uint32_t target_window_id = 0;
    AppConfig app_cfg{};
    bool allow_tearing = false;
    bool show_fps_overlay = false;
    bool no_foreground_gate = false;
    bool profile_gpu = false;
    double max_seconds = 0.0;
};

struct MacLiveSessionStats {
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

struct MacLiveSessionController {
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

std::vector<MacWindowEntry> enumerate_macos_windows();
bool find_macos_window_by_query(const std::string& query, MacWindowEntry& out_entry);
bool find_macos_window_by_id(uint32_t window_id, MacWindowEntry& out_entry);
double query_macos_display_hz();
bool has_macos_screen_capture_permission();
const char* macos_verdict_label(MacCheckVerdict v);

MacSystemCheckReport run_macos_system_check(const MacSystemCheckOptions& opts);
MacLiveSessionStats run_macos_live_session(
    const MacLiveSessionOptions& opts,
    MacLiveSessionController* controller = nullptr);

} // namespace ofg
