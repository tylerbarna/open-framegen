#pragma once

#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ofg {

struct AdapterCandidate {
    int index = -1;
    std::wstring description;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint64_t dedicated_vram_mb = 0;
    uint64_t shared_system_mb = 0;
    LUID luid{};
    bool has_outputs = false;
    bool is_uma = false;
};

struct AdapterInfo {
    std::wstring description;
    int adapter_index = -1;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint64_t dedicated_vram_mb = 0;
    uint64_t shared_system_mb = 0;
    LUID luid{};
    bool is_warp = false;
    bool is_uma = false;
    bool allow_tearing_supported = false;
    D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;
};

const char* vendor_name_from_id(uint32_t vendor_id);
std::vector<AdapterCandidate> enumerate_hardware_adapters();

class D3D11Context {
public:
    explicit D3D11Context(
        bool force_warp = false,
        int adapter_index = -1,
        const std::string& adapter_filter = {});

    ID3D11Device* device() const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return context_.Get(); }
    IDXGIFactory5* factory() const { return factory_.Get(); }
    const AdapterInfo& adapter_info() const { return info_; }

private:
    Microsoft::WRL::ComPtr<IDXGIFactory5> factory_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    AdapterInfo info_;
};

} // namespace ofg
