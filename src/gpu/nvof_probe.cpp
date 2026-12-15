#include "gpu/nvof_probe.h"

#include <windows.h>

namespace ofg {

NvOfProbeResult probe_nvof_support(ID3D11Device* device) {
    NvOfProbeResult res{};
    HMODULE mod = LoadLibraryExW(L"nvofapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mod) {
        res.detail = "nvofapi64.dll not present in System32";
        return res;
    }

    res.dll_found = true;
    FARPROC proc = GetProcAddress(mod, "NvOFAPICreateInstanceD3D11");
    if (!proc) {
        res.detail = "NvOFAPICreateInstanceD3D11 export missing";
        FreeLibrary(mod);
        return res;
    }

    res.entrypoint_found = true;

    // Check adapter vendor; NVOFA requires NVIDIA hardware (PCI vendor 0x10DE, non-TU117).
    if (device) {
        IDXGIDevice* dxgi_dev = nullptr;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi_dev)))) {
            IDXGIAdapter* adapter = nullptr;
            if (SUCCEEDED(dxgi_dev->GetAdapter(&adapter))) {
                DXGI_ADAPTER_DESC desc{};
                if (SUCCEEDED(adapter->GetDesc(&desc))) {
                    res.hardware_available = (desc.VendorId == 0x10DE);
                    res.detail = res.hardware_available
                        ? "nvofapi64.dll + NvOFAPICreateInstanceD3D11 ready on NVIDIA adapter"
                        : "nvofapi64.dll found, active D3D11 adapter is non-NVIDIA";
                }
                adapter->Release();
            }
            dxgi_dev->Release();
        }
    }

    FreeLibrary(mod);
    return res;
}

} // namespace ofg
