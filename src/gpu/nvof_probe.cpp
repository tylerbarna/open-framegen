#include "gpu/nvof_probe.h"

#include "nvOpticalFlowD3D11.h"

#include <wrl/client.h>
#include <windows.h>

#include <algorithm>
#include <vector>

namespace ofg {

namespace {

using PfnNvOFAPICreateInstanceD3D11 = NV_OF_STATUS(NVOFAPI*)(uint32_t, NV_OF_D3D11_API_FUNCTION_LIST*);

} // namespace

NvOfProbeResult probe_nvof_support(ID3D11Device* device) {
    NvOfProbeResult res{};
    HMODULE mod = LoadLibraryExW(L"nvofapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mod) {
        res.detail = "nvofapi64.dll not present in System32 (HLSL compute active)";
        return res;
    }

    res.dll_found = true;
    auto create_inst = reinterpret_cast<PfnNvOFAPICreateInstanceD3D11>(
        GetProcAddress(mod, "NvOFAPICreateInstanceD3D11"));
    if (!create_inst) {
        res.detail = "NvOFAPICreateInstanceD3D11 export missing (HLSL compute active)";
        FreeLibrary(mod);
        return res;
    }

    res.entrypoint_found = true;

    if (!device) {
        res.detail = "No D3D11 device provided for NVOFA probe";
        FreeLibrary(mod);
        return res;
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_dev))) || !dxgi_dev) {
        res.detail = "IDXGIDevice unavailable for NVOFA probe";
        FreeLibrary(mod);
        return res;
    }
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgi_dev->GetAdapter(&adapter)) || !adapter) {
        res.detail = "DXGI adapter unavailable for NVOFA probe";
        FreeLibrary(mod);
        return res;
    }
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(adapter->GetDesc(&desc)) || desc.VendorId != 0x10DEu) {
        res.detail = "Non-NVIDIA D3D11 adapter; using universal HLSL compute";
        FreeLibrary(mod);
        return res;
    }

    NV_OF_D3D11_API_FUNCTION_LIST api{};
    if (create_inst(NV_OF_API_VERSION, &api) != NV_OF_SUCCESS || !api.nvCreateOpticalFlowD3D11) {
        res.detail = "nvofapi64.dll API initialization failed; using HLSL compute";
        FreeLibrary(mod);
        return res;
    }

    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    device->GetImmediateContext(&ctx);
    NvOFHandle handle = nullptr;
    NV_OF_STATUS st = api.nvCreateOpticalFlowD3D11(device, ctx.Get(), &handle);
    if (st != NV_OF_SUCCESS || !handle) {
        res.detail = "NVIDIA GPU lacks NVOFA hardware (e.g. Pascal / TU117); using HLSL compute";
        FreeLibrary(mod);
        return res;
    }

    bool supports_grid_4 = true;
    if (api.nvOFGetCaps) {
        uint32_t count = 0;
        if (api.nvOFGetCaps(handle, NV_OF_CAPS_SUPPORTED_OUTPUT_GRID_SIZES, nullptr, &count) == NV_OF_SUCCESS && count > 0) {
            std::vector<uint32_t> grids(count, 0u);
            if (api.nvOFGetCaps(handle, NV_OF_CAPS_SUPPORTED_OUTPUT_GRID_SIZES, grids.data(), &count) == NV_OF_SUCCESS) {
                supports_grid_4 = (std::find(grids.begin(), grids.end(), static_cast<uint32_t>(NV_OF_OUTPUT_VECTOR_GRID_SIZE_4)) != grids.end());
            }
        }
    }

    if (api.nvOFDestroy) {
        api.nvOFDestroy(handle);
    }
    FreeLibrary(mod);

    res.hardware_available = supports_grid_4;
    res.detail = supports_grid_4
        ? "nvofapi64.dll + NvOFD3D11 hardware optical flow ready"
        : "NVIDIA NVOFA 4x4 grid unsupported; using HLSL compute";
    return res;
}

} // namespace ofg
