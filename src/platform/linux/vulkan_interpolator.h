#pragma once

#include "core/config.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ofg {

struct VulkanAdapterCandidate {
    int index = -1;
    std::string name;
    std::string vendor;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint64_t dedicated_vram_mb = 0;
    bool is_uma = false;
    bool is_software = false;
};

struct VulkanAdapterInfo {
    std::string name;
    std::string vendor;
    int adapter_index = -1;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint64_t dedicated_vram_mb = 0;
    bool is_uma = false;
    bool is_software = false;
    uint32_t api_version = 0;
};

struct VulkanPassTimingsMs {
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

std::vector<VulkanAdapterCandidate> enumerate_vulkan_adapters();

class VulkanContext {
public:
    explicit VulkanContext(
        bool force_software = false,
        int adapter_index = -1,
        const std::string& adapter_filter = {});
    ~VulkanContext();

    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    struct Impl;
    Impl* impl() const { return impl_.get(); }
    const VulkanAdapterInfo& adapter_info() const { return info_; }

private:
    std::unique_ptr<Impl> impl_;
    VulkanAdapterInfo info_;
};

class VulkanFrameInterpolator {
public:
    VulkanFrameInterpolator(
        VulkanContext& ctx,
        const ShaderParamsConfig& shader_cfg = {},
        const std::string& shader_dir = {},
        BackendKind requested_backend = BackendKind::Auto,
        QualityPreset requested_quality = QualityPreset::Auto);
    ~VulkanFrameInterpolator();

    VulkanFrameInterpolator(const VulkanFrameInterpolator&) = delete;
    VulkanFrameInterpolator& operator=(const VulkanFrameInterpolator&) = delete;

    void initialize(uint32_t width, uint32_t height);
    void reset_temporal_state();
    void set_profiling_enabled(bool enabled) { profiling_enabled_ = enabled; }
    void set_shader_params(const ShaderParamsConfig& cfg) { cfg_ = cfg; }
    const ShaderParamsConfig& shader_params() const { return cfg_; }

    struct TextureHandle {
        struct Impl;
        std::shared_ptr<Impl> impl;
    };

    void push_frame(const TextureHandle& input_tex);
    void render_phase(float alpha, const TextureHandle& out_tex);
    void render_fps_overlay(const TextureHandle& out_tex, const std::string& text);

    TextureHandle create_input_texture(uint32_t width, uint32_t height) const;
    TextureHandle create_output_texture(uint32_t width, uint32_t height) const;
    void upload_rgba8(const TextureHandle& tex, const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height) const;
    std::vector<uint8_t> download_rgba8(const TextureHandle& tex, uint32_t width, uint32_t height) const;
    std::vector<float> download_flow_rg32f(uint32_t* out_w = nullptr, uint32_t* out_h = nullptr) const;
    std::vector<uint8_t> download_hud_mask_r8() const;
    uint32_t read_cut_flag() const;

    const VulkanPassTimingsMs& last_timings() const { return last_timings_; }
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
    BackendKind active_backend_ = BackendKind::Vulkan;
    QualityPreset requested_quality_ = QualityPreset::Auto;
    QualityPreset active_quality_ = QualityPreset::Quality;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint64_t frame_count_ = 0;
    bool profiling_enabled_ = false;
    VulkanPassTimingsMs last_timings_{};
};

} // namespace ofg
