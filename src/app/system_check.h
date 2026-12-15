#pragma once

#include "core/config.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ofg {

enum class CheckVerdict {
    Pass = 0,
    Warn = 1,
    Fail = 2
};

struct SystemCheckOptions {
    HWND reference_hwnd = nullptr;
    AppConfig app_cfg{};
    bool run_pipeline_probe = true;
};

struct SystemCheckReport {
    CheckVerdict overall = CheckVerdict::Pass;

    // CPU & OS timer
    std::string cpu_name;
    uint32_t logical_cores = 0;
    double qpc_mhz = 0.0;
    bool hires_timer_supported = false;
    double timer_jitter_ms = 0.0;
    CheckVerdict cpu_verdict = CheckVerdict::Pass;
    std::string cpu_note;

    // Display / Monitor
    std::string display_name;
    uint32_t display_width = 0;
    uint32_t display_height = 0;
    double display_hz = 60.0;
    bool dwm_composition = false;
    bool allow_tearing_supported = false;
    CheckVerdict display_verdict = CheckVerdict::Pass;
    std::string display_note;

    // GPU & Capture / Interpolation
    std::string gpu_name;
    std::string gpu_vendor;
    uint64_t gpu_vram_mb = 0;
    bool gpu_is_uma = false;
    bool gpu_is_warp = false;
    bool nvof_available = false;
    bool wgc_supported = false;
    std::string active_backend;
    std::string active_quality;
    CheckVerdict gpu_verdict = CheckVerdict::Pass;
    std::string gpu_note;

    // Live pipeline probe
    bool pipeline_tested = false;
    uint32_t probe_width = 0;
    uint32_t probe_height = 0;
    double analysis_ms = 0.0;
    double warp_ms = 0.0;
    double cycle_ms = 0.0;
    double frame_budget_ms = 0.0;
    CheckVerdict pipeline_verdict = CheckVerdict::Pass;
    std::string pipeline_note;
};

SystemCheckReport run_system_compatibility_check(const SystemCheckOptions& opts);
const char* verdict_label(CheckVerdict v);

} // namespace ofg
