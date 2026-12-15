#pragma once

#include <d3d11.h>

#include <string>

namespace ofg {

struct NvOfProbeResult {
    bool dll_found = false;
    bool entrypoint_found = false;
    bool hardware_available = false;
    std::string detail;
};

NvOfProbeResult probe_nvof_support(ID3D11Device* device);

} // namespace ofg
