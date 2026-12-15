#include "gpu/d3d11_context.h"

#include "core/hr_check.h"

#include <d3d11_4.h>

namespace ofg {

D3D11Context::D3D11Context(bool force_warp) {
    if (!force_warp) {
        char buf[8]{};
        DWORD n = GetEnvironmentVariableA("OFG_FORCE_WARP", buf, static_cast<DWORD>(sizeof(buf)));
        if (n > 0 && buf[0] == '1') {
            force_warp = true;
        }
    }

    Microsoft::WRL::ComPtr<IDXGIFactory2> factory2;
    throw_if_failed(CreateDXGIFactory1(IID_PPV_ARGS(&factory2)), "CreateDXGIFactory1 failed");
    factory2.As(&factory_);

    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
    };

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#if defined(_DEBUG)
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    D3D_DRIVER_TYPE driver_type = force_warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE;
    HRESULT hr = D3D11CreateDevice(
        nullptr,
        driver_type,
        nullptr,
        flags,
        levels,
        static_cast<UINT>(std::size(levels)),
        D3D11_SDK_VERSION,
        &device_,
        &info_.feature_level,
        &context_);

    if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        hr = D3D11CreateDevice(
            nullptr,
            driver_type,
            nullptr,
            flags,
            levels,
            static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION,
            &device_,
            &info_.feature_level,
            &context_);
    }

    if (FAILED(hr) && !force_warp) {
        driver_type = D3D_DRIVER_TYPE_WARP;
        hr = D3D11CreateDevice(
            nullptr,
            driver_type,
            nullptr,
            flags,
            levels,
            static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION,
            &device_,
            &info_.feature_level,
            &context_);
    }

    throw_if_failed(hr, "D3D11CreateDevice failed");
    info_.is_warp = (driver_type == D3D_DRIVER_TYPE_WARP);

    Microsoft::WRL::ComPtr<ID3D10Multithread> multithread;
    if (SUCCEEDED(device_.As(&multithread)) && multithread) {
        multithread->SetMultithreadProtected(TRUE);
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    if (SUCCEEDED(device_.As(&dxgi_device))) {
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dxgi_device->GetAdapter(&adapter))) {
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc))) {
                info_.description = desc.Description;
                info_.vendor_id = desc.VendorId;
                info_.device_id = desc.DeviceId;
                info_.dedicated_vram_mb = static_cast<uint64_t>(desc.DedicatedVideoMemory) / (1024ULL * 1024ULL);
            }
        }
    }

    if (factory_) {
        BOOL allow_tearing = FALSE;
        if (SUCCEEDED(factory_->CheckFeatureSupport(
                DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow_tearing, sizeof(allow_tearing)))) {
            info_.allow_tearing_supported = (allow_tearing == TRUE);
        }
    }
}

} // namespace ofg
