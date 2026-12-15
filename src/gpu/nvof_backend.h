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

    void pack_frame_luma(ID3D11ShaderResourceView* color_srv);
    bool execute(bool reset_temporal_hints, ID3D11UnorderedAccessView* out_flow_rg16f_uav);
    void reset_temporal_state();
    void shutdown();

    bool is_ready() const { return ready_; }
    uint32_t flow_width() const { return flow_w_; }
    uint32_t flow_height() const { return flow_h_; }
    const std::string& status_detail() const { return status_detail_; }

private:
    struct Impl;
    bool ready_ = false;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t flow_w_ = 0;
    uint32_t flow_h_ = 0;
    std::string status_detail_;
    std::unique_ptr<Impl> impl_;
};

} // namespace ofg
