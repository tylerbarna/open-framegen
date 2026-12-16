#pragma once

#include "core/config.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ofg {

struct MetalAdapterCandidate {
    int index = -1;
    std::string name;
    std::string vendor;
    uint64_t recommended_vram_mb = 0;
    uint64_t registry_id = 0;
    bool is_uma = true;
    bool is_low_power = false;
    bool is_headless = false;
};

struct MetalAdapterInfo {
    std::string name;
    std::string vendor;
    int adapter_index = -1;
    uint64_t recommended_vram_mb = 0;
    uint64_t registry_id = 0;
    bool is_uma = true;
    bool is_low_power = false;
    bool is_headless = false;
    bool supports_family_apple = false;
};

struct MetalPassTimingsMs {
    double copy_ms = 0.0;
    double pass0_pyramid_cut_ms = 0.0;
    double pass1_flow_ms = 0.0;
    double pass2_disocclusion_ms = 0.0;
    double pass3_hud_mask_ms = 0.0;
    double pass4_warp_ms = 0.0;

    double analysis_total_ms() const {
        return copy_ms + pass0_pyramid_cut_ms + pass1_flow_ms + pass2_disocclusion_ms + pass3_hud_mask_ms;
    }
};

std::vector<MetalAdapterCandidate> enumerate_metal_adapters();

class MetalContext {
public:
    explicit MetalContext(int adapter_index = -1, const std::string& adapter_filter = {});
    ~MetalContext();

    MetalContext(const MetalContext&) = delete;
    MetalContext& operator=(const MetalContext&) = delete;

    void* native_device() const;        // id<MTLDevice>
    void* native_command_queue() const; // id<MTLCommandQueue>
    const MetalAdapterInfo& adapter_info() const { return info_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    MetalAdapterInfo info_;
};

class MetalFrameInterpolator {
public:
    MetalFrameInterpolator(
        MetalContext& ctx,
        const ShaderParamsConfig& shader_cfg = {},
        const std::string& shader_dir = {},
        BackendKind requested_backend = BackendKind::Auto,
        QualityPreset requested_quality = QualityPreset::Auto);
    ~MetalFrameInterpolator();

    MetalFrameInterpolator(const MetalFrameInterpolator&) = delete;
    MetalFrameInterpolator& operator=(const MetalFrameInterpolator&) = delete;

    void initialize(uint32_t width, uint32_t height, bool bgra_input = false);
    void reset_temporal_state();
    void set_profiling_enabled(bool enabled) { profiling_enabled_ = enabled; }
    void set_shader_params(const ShaderParamsConfig& cfg) { cfg_ = cfg; }
    const ShaderParamsConfig& shader_params() const { return cfg_; }

    // Accepts id<MTLTexture> cast to void*
    void push_frame(void* input_mtl_texture);
    void render_phase(float alpha, void* out_mtl_texture);
    void render_fps_overlay(void* out_mtl_texture, const std::string& text);

    // Texture factories & readback helpers (managed/owned via opaque shared_ptr<void> holding CFBridgingRetain)
    std::shared_ptr<void> create_input_texture(uint32_t width, uint32_t height, bool bgra = false) const;
    std::shared_ptr<void> create_output_texture(uint32_t width, uint32_t height, bool bgra = false) const;
    void upload_rgba8(void* mtl_tex, const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height) const;
    std::vector<uint8_t> download_rgba8(void* mtl_tex, uint32_t width, uint32_t height) const;
    std::vector<float> download_flow_rg32f(uint32_t* out_w = nullptr, uint32_t* out_h = nullptr) const;
    std::vector<uint8_t> download_hud_mask_r8() const;
    uint32_t read_cut_flag() const;

    const MetalPassTimingsMs& last_timings() const { return last_timings_; }
    BackendKind active_backend() const { return active_backend_; }
    QualityPreset active_quality() const { return active_quality_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint64_t frame_count() const { return frame_count_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    ShaderParamsConfig cfg_{};
    BackendKind requested_backend_ = BackendKind::Auto;
    BackendKind active_backend_ = BackendKind::Metal;
    QualityPreset requested_quality_ = QualityPreset::Auto;
    QualityPreset active_quality_ = QualityPreset::Quality;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint64_t frame_count_ = 0;
    bool profiling_enabled_ = false;
    MetalPassTimingsMs last_timings_{};
};

} // namespace ofg
