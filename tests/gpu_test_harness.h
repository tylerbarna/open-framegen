#pragma once

#include "core/config.h"

#ifdef _WIN32
#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"
#elif defined(__APPLE__)
#include "platform/macos/metal_interpolator.h"
#else
#include "platform/linux/vulkan_interpolator.h"
#endif

#include <cstdint>
#include <string>
#include <vector>

namespace ofg_test {

struct GpuTestSession {
#ifdef _WIN32
    using TexHandle = Microsoft::WRL::ComPtr<ID3D11Texture2D>;
    ofg::D3D11Context ctx;
    ofg::FrameInterpolator interp;

    GpuTestSession(bool force_sw, ofg::BackendKind backend = ofg::BackendKind::Auto, ofg::QualityPreset quality = ofg::QualityPreset::Auto)
        : ctx(force_sw),
          interp(ctx.device(), ctx.context(), {}, {}, backend, quality) {}

    void initialize(uint32_t w, uint32_t h) { interp.initialize(w, h); }
    TexHandle create_input(uint32_t w, uint32_t h) const { return interp.create_input_texture(w, h); }
    TexHandle create_output(uint32_t w, uint32_t h) const { return interp.create_output_texture(w, h); }
    void upload_rgba8(const TexHandle& t, const std::vector<uint8_t>& px, uint32_t w, uint32_t h) const {
        interp.upload_rgba8(t.Get(), px, w, h);
    }
    void push_frame(const TexHandle& t) { interp.push_frame(t.Get()); }
    void render_phase(float alpha, const TexHandle& out) { interp.render_phase(alpha, out.Get()); }
    void render_fps_overlay(const TexHandle& out, const std::string& txt) { interp.render_fps_overlay(out.Get(), txt); }
    std::vector<uint8_t> download_rgba8(const TexHandle& out, uint32_t w, uint32_t h) const {
        return interp.download_rgba8(out.Get(), w, h);
    }
    std::vector<float> download_flow_rg32f(uint32_t* w = nullptr, uint32_t* h = nullptr) const {
        return interp.download_flow_rg32f(w, h);
    }
    std::vector<uint8_t> download_hud_mask_r8() const { return interp.download_hud_mask_r8(); }
    uint32_t read_cut_flag() const { return interp.read_cut_flag(); }
    std::string backend_tag() const { return ctx.adapter_info().is_warp ? "WARP" : "GPU"; }
#elif defined(__APPLE__)
    using TexHandle = std::shared_ptr<void>;
    ofg::MetalContext ctx;
    ofg::MetalFrameInterpolator interp;

    GpuTestSession(bool force_sw, ofg::BackendKind backend = ofg::BackendKind::Auto, ofg::QualityPreset quality = ofg::QualityPreset::Auto)
        : ctx(-1, {}),
          interp(ctx, {}, {}, backend, quality) {
        (void)force_sw;
    }

    void initialize(uint32_t w, uint32_t h) { interp.initialize(w, h, false); }
    TexHandle create_input(uint32_t w, uint32_t h) const { return interp.create_input_texture(w, h, false); }
    TexHandle create_output(uint32_t w, uint32_t h) const { return interp.create_output_texture(w, h, false); }
    void upload_rgba8(const TexHandle& t, const std::vector<uint8_t>& px, uint32_t w, uint32_t h) const {
        interp.upload_rgba8(t.get(), px, w, h);
    }
    void push_frame(const TexHandle& t) { interp.push_frame(t.get()); }
    void render_phase(float alpha, const TexHandle& out) { interp.render_phase(alpha, out.get()); }
    void render_fps_overlay(const TexHandle& out, const std::string& txt) { interp.render_fps_overlay(out.get(), txt); }
    std::vector<uint8_t> download_rgba8(const TexHandle& out, uint32_t w, uint32_t h) const {
        return interp.download_rgba8(out.get(), w, h);
    }
    std::vector<float> download_flow_rg32f(uint32_t* w = nullptr, uint32_t* h = nullptr) const {
        return interp.download_flow_rg32f(w, h);
    }
    std::vector<uint8_t> download_hud_mask_r8() const { return interp.download_hud_mask_r8(); }
    uint32_t read_cut_flag() const { return interp.read_cut_flag(); }
    std::string backend_tag() const { return "Metal (" + ctx.adapter_info().name + ")"; }
#else
    using TexHandle = ofg::VulkanFrameInterpolator::TextureHandle;
    ofg::VulkanContext ctx;
    ofg::VulkanFrameInterpolator interp;

    GpuTestSession(bool force_sw, ofg::BackendKind backend = ofg::BackendKind::Auto, ofg::QualityPreset quality = ofg::QualityPreset::Auto)
        : ctx(force_sw),
          interp(ctx, {}, {}, backend, quality) {}

    void initialize(uint32_t w, uint32_t h) { interp.initialize(w, h); }
    TexHandle create_input(uint32_t w, uint32_t h) const { return interp.create_input_texture(w, h); }
    TexHandle create_output(uint32_t w, uint32_t h) const { return interp.create_output_texture(w, h); }
    void upload_rgba8(const TexHandle& t, const std::vector<uint8_t>& px, uint32_t w, uint32_t h) const {
        interp.upload_rgba8(t, px, w, h);
    }
    void push_frame(const TexHandle& t) { interp.push_frame(t); }
    void render_phase(float alpha, const TexHandle& out) { interp.render_phase(alpha, out); }
    void render_fps_overlay(const TexHandle& out, const std::string& txt) { interp.render_fps_overlay(out, txt); }
    std::vector<uint8_t> download_rgba8(const TexHandle& out, uint32_t w, uint32_t h) const {
        return interp.download_rgba8(out, w, h);
    }
    std::vector<float> download_flow_rg32f(uint32_t* w = nullptr, uint32_t* h = nullptr) const {
        return interp.download_flow_rg32f(w, h);
    }
    std::vector<uint8_t> download_hud_mask_r8() const { return interp.download_hud_mask_r8(); }
    uint32_t read_cut_flag() const { return interp.read_cut_flag(); }
    std::string backend_tag() const {
        return ctx.adapter_info().is_software ? ("Vulkan-SW (" + ctx.adapter_info().name + ")")
                                              : ("Vulkan (" + ctx.adapter_info().name + ")");
    }
#endif
};

} // namespace ofg_test
