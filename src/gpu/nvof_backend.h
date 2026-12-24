#pragma once

#include "core/config.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <string>

namespace ofg {

class NvOfBackend {
public:
    NvOfBackend();
    ~NvOfBackend();

    NvOfBackend(const NvOfBackend&) = delete;
    NvOfBackend& operator=(const NvOfBackend&) = delete;

    bool initialize(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        uint32_t width,
        uint32_t height,
        ID3D11Buffer* cbuffer,
        const std::wstring& shader_dir,
        QualityPreset quality = QualityPreset::Quality);

    // Fused pass: packs NVOFA R8 luma (full or half res) and writes half-res R16F luma in one read.
    void pack_frame_luma_and_half(
        ID3D11ShaderResourceView* color_srv,
        ID3D11UnorderedAccessView* half_luma_uav,
        uint32_t half_w,
        uint32_t half_h);

    // Submits pending D3D11 writes and launches async hardware OFA execution.
    bool submit_execute(bool reset_temporal_hints);

    // Resolves hardware OFA vectors (and bidirectional midpoint occlusion) into quarter-res output.
    void resolve_flow(
        ID3D11ShaderResourceView* prev_luma_qtr_srv,
        ID3D11ShaderResourceView* curr_luma_qtr_srv,
        ID3D11UnorderedAccessView* out_flow_rg16f_uav,
        uint32_t out_flow_w,
        uint32_t out_flow_h,
        ID3D11UnorderedAccessView* out_occ_rg8_uav = nullptr);

    void reset_temporal_state();
    void shutdown();

    bool is_ready() const { return ready_; }
    bool has_bidirectional() const { return has_bidirectional_; }
    bool is_half_res() const { return half_res_; }
    float scale_factor() const { return half_res_ ? 2.0f : 1.0f; }
    uint32_t raw_flow_width() const { return raw_flow_w_; }
    uint32_t raw_flow_height() const { return raw_flow_h_; }
    uint32_t flow_width() const { return flow_w_; }
    uint32_t flow_height() const { return flow_h_; }
    const std::string& status_detail() const { return status_detail_; }

private:
    struct Impl;
    bool ready_ = false;
    bool has_bidirectional_ = false;
    bool half_res_ = false;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t of_w_ = 0;
    uint32_t of_h_ = 0;
    uint32_t raw_flow_w_ = 0;
    uint32_t raw_flow_h_ = 0;
    uint32_t flow_w_ = 0;
    uint32_t flow_h_ = 0;
    std::string status_detail_;
    std::unique_ptr<Impl> impl_;
};

} // namespace ofg
