#pragma once

#include <cstdint>
#include <string>

namespace ofg {

enum class BackendKind {
    Auto = 0,
    Hlsl = 1,
    NvOf = 2,
    Vulkan = 3,
    Metal = 4
};

enum class QualityPreset {
    Auto = 0,
    Quality = 1,
    Balanced = 2,
    Performance = 3
};

struct TargetRateConfig {
    double target_fps = 120.0;
    double multiplier = 0.0;       // If > 0, overrides target_fps as multiplier * input_fps
    bool auto_display_hz = false;
    bool vrr_ceiling_clamp = false;
    double display_max_hz = 0.0;
};

struct ShaderParamsConfig {
    float cut_mad_thresh = 0.22f;
    float cut_hist_thresh = 0.55f;
    float occ_thresh = 3.0f;
    float hud_diff_thresh = 0.015f;
    float hud_edge_thresh = 0.12f;
    // Generated frames scoring below this (0 to 100) are replaced by a repeat of the last real one. 0 = never.
    float min_frame_score = 0.0f;
    // Correct NVIDIA's motion with a small network (gpu/neural_flow.h). Read by initialize(). Experimental.
    bool neural = false;
};

struct AppConfig {
    TargetRateConfig rate;
    ShaderParamsConfig shader;
    BackendKind backend = BackendKind::Auto;
    QualityPreset quality = QualityPreset::Auto;
    int adapter_index = -1;        // -1 = Auto (High-Performance DXGI GPU)
    std::string adapter_filter;    // Optional case-insensitive adapter name substring
    bool force_warp = false;
};

} // namespace ofg
