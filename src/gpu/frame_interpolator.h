#pragma once

#include "core/config.h"
#include "gpu/neural_flow.h"
#include "gpu/nvof_backend.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ofg {

struct PassTimingsMs {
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

class FrameInterpolator {
public:
    FrameInterpolator(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const ShaderParamsConfig& shader_cfg = {},
        const std::wstring& shader_dir = {},
        BackendKind requested_backend = BackendKind::Auto,
        QualityPreset requested_quality = QualityPreset::Auto);

    void initialize(uint32_t width, uint32_t height, DXGI_FORMAT input_format = DXGI_FORMAT_R8G8B8A8_UNORM);
    void reset_temporal_state();
    void set_profiling_enabled(bool enabled, bool sync_readback = true) {
        profiling_enabled_ = enabled;
        profiling_sync_ = sync_readback;
    }
    void set_shader_params(const ShaderParamsConfig& cfg) { cfg_ = cfg; }
    const ShaderParamsConfig& shader_params() const { return cfg_; }

    // Pushes a new input frame into the 3-frame ring buffer and runs Pass 0..3 once when >= 2 frames exist.
    void push_frame(ID3D11Texture2D* input_frame);

    // Runs Pass 4 for arbitrary continuous phase alpha in [0.0, 1.0] into out_rgba8 (DXGI_FORMAT_R8G8B8A8_UNORM).
    void render_phase(float alpha, ID3D11Texture2D* out_rgba8);

    // Optional compact VRAM-resident FPS / backend HUD pill drawn directly into out_rgba8.
    void render_fps_overlay(ID3D11Texture2D* out_rgba8, const std::string& text);

    // Helper factories & test/benchmark readback helpers (never called in real-time render loop).
    Microsoft::WRL::ComPtr<ID3D11Texture2D> create_input_texture(uint32_t width, uint32_t height, DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM) const;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> create_output_texture(uint32_t width, uint32_t height) const;
    void upload_rgba8(ID3D11Texture2D* tex, const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height) const;
    std::vector<uint8_t> download_rgba8(ID3D11Texture2D* tex, uint32_t width, uint32_t height) const;
    std::vector<float> download_flow_rg32f(uint32_t* out_w = nullptr, uint32_t* out_h = nullptr) const;
    std::vector<uint8_t> download_hud_mask_r8() const;
    uint32_t read_cut_flag() const;

    // How trustworthy the generated frames are (0 to 100, see CSFrameScore), read without waiting: a frame or two old.
    struct FrameScoreStats {
        double last_score = -1.0;  // -1 = none yet
        bool repeating = false;    // the last scored frame was replaced by a repeat
        uint64_t scored = 0;
        uint64_t repeated = 0;
    };
    const FrameScoreStats& frame_score_stats() const { return score_stats_; }
    // The current score. Waits for the GPU, so for tests and benchmarks only.
    double read_frame_score(bool* out_repeating = nullptr) const;

    const PassTimingsMs& last_timings() const { return last_timings_; }
    BackendKind active_backend() const { return active_backend_; }
    bool neural_active() const { return use_neural_ && active_backend_ == BackendKind::NvOf; }
    QualityPreset active_quality() const { return active_quality_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint64_t frame_count() const { return frame_count_; }

private:
    struct alignas(16) FrameParamsCB {
        uint32_t full_size[2];
        uint32_t src_level_size[2];
        uint32_t dst_level_size[2];
        uint32_t pyramid_level;
        float alpha;
        float cut_mad_thresh;
        float occ_thresh;
        float hud_diff_thresh;
        float hud_edge_thresh;
        float cut_hist_thresh;
        uint32_t quality_mode;
        float flow_to_luma_scale;
        float pad2;
    };
    static_assert(sizeof(FrameParamsCB) == 64, "FrameParamsCB must be 16-byte aligned (64 bytes)");

    struct alignas(16) FpsOverlayCB {
        uint32_t target_size[2];
        uint32_t box_origin[2];
        uint32_t box_size[2];
        uint32_t char_count;
        uint32_t scale;
        uint32_t packed_chars[12];
    };
    static_assert(sizeof(FpsOverlayCB) == 80, "FpsOverlayCB must be 16-byte aligned (80 bytes)");

    struct TexView {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
        uint32_t w = 0;
        uint32_t h = 0;
    };

    TexView create_tex2d(uint32_t w, uint32_t h, DXGI_FORMAT fmt, UINT bind_flags) const;
    ID3D11UnorderedAccessView* get_or_create_output_uav(ID3D11Texture2D* out_rgba8);
    void update_cb(uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h, uint32_t level, float alpha, float pad2 = 0.0f);
    void dispatch_2d(ID3D11ComputeShader* cs, uint32_t w, uint32_t h, uint32_t group = 16u);
    void clear_cs_bindings();
    void stamp_analysis(int slot, int idx);
    bool try_read_analysis_slot(int slot, bool blocking);
    bool try_read_warp_slot(int slot, bool blocking);

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    ShaderParamsConfig cfg_{};
    std::wstring shader_dir_;
    BackendKind requested_backend_ = BackendKind::Auto;
    BackendKind active_backend_ = BackendKind::Hlsl;
    QualityPreset requested_quality_ = QualityPreset::Auto;
    QualityPreset active_quality_ = QualityPreset::Quality;
    NvOfBackend nvof_;
    NeuralFlow neural_;
    bool use_neural_ = false;
    TexView neural_doubt_;  // per 16x16 px: how well the motion of the network and of the hardware fit

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    DXGI_FORMAT input_format_ = DXGI_FORMAT_R8G8B8A8_UNORM;
    uint64_t frame_count_ = 0;
    bool profiling_enabled_ = false;
    bool profiling_sync_ = true;
    PassTimingsMs last_timings_{};

    Microsoft::WRL::ComPtr<ID3D11Buffer> cbuffer_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> fps_overlay_cbuffer_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_clamp_;

    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_luma_half_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_downsample_2x_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_scene_cut_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_flow_wide_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_flow_rescue_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_flow_rescue_fine_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_flow_level_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_flow_level_balanced_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_flow_median_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_disocclusion_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_motion_cells_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_motion_regions_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_frame_score_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_hud_mask_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_hud_dilate_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_warp_composite_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_neural_composite_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_neural_doubt_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_fps_overlay_;

    // 3-frame input ring buffer + 2-slot luma pyramids (prev=0, curr=1)
    TexView ring_[3];
    TexView luma_pyr_[2][5]; // levels 0..4 -> 1/2, 1/4, 1/8, 1/16, 1/32

    // Motion & mask buffers
    TexView flow_l4_;     // 1/32
    TexView flow_l3_;     // 1/16
    TexView flow_l2_;     // 1/8
    TexView flow_l1_;     // 1/4 raw
    TexView flow_final_;  // 1/4 median-filtered
    TexView occ_conf_;    // 1/4 (c_prev, c_curr)
    TexView nvof_occ_;    // 1/4 forward-backward NVOFA occlusion prior
    TexView flow_final_8_; // 1/8 median-filtered (Performance preset)
    TexView occ_conf_8_;   // 1/8 (c_prev, c_curr) (Performance preset)
    TexView motion_cells_;   // per 16x16 px: the motion and how bad it is
    TexView motion_regions_; // where to mix both frames, and the motion around such areas
    TexView hud_seed_;    // full res
    TexView hud_mask_;    // full res dilated
    TexView hud_edges_;   // full res running average of luma gradients, packed into 32 bits
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cached_out_tex_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> cached_out_uav_;

    Microsoft::WRL::ComPtr<ID3D11Buffer> cut_flag_buf_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cut_flag_staging_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> cut_flag_uav_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cut_flag_srv_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> score_buf_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> score_staging_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> score_uav_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> score_srv_;
    bool score_staging_pending_ = false;
    FrameScoreStats score_stats_{};
    bool cut_staging_pending_ = false;

    // Ring-buffered GPU timestamp queries (async non-blocking in live sessions, sync in benchmarks)
    static constexpr int kQuerySlots = 4;
    struct AnalysisQuerySlot {
        Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
        Microsoft::WRL::ComPtr<ID3D11Query> ts[6];
        bool pending = false;
    };
    struct WarpQuerySlot {
        Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
        Microsoft::WRL::ComPtr<ID3D11Query> ts[2];
        bool pending = false;
    };
    AnalysisQuerySlot analysis_queries_[kQuerySlots];
    WarpQuerySlot warp_queries_[kQuerySlots];
    int analysis_q_write_ = 0;
    int warp_q_write_ = 0;
};

} // namespace ofg
