#include "gpu/d3d11_context.h"

#include "core/hr_check.h"

#include <d3d11_4.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace ofg {

namespace {

bool is_software_dxgi_adapter(const DXGI_ADAPTER_DESC1& desc) {
    if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u) {
        return true;
    }
    // Microsoft Basic Render Driver (WARP)
    return desc.VendorId == 0x1414u && desc.DeviceId == 0x8Cu;
}

std::string wide_to_lower_ascii(const std::wstring& w) {
    std::string out;
    out.reserve(w.size());
    for (wchar_t ch : w) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch <= 0x7Fu ? ch : L'?'))));
    }
    return out;
}

std::string str_to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool query_is_uma(ID3D11Device* dev, uint64_t dedicated_vram_mb) {
    if (!dev) return false;
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 opts2{};
    if (SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &opts2, sizeof(opts2)))) {
        return opts2.UnifiedMemoryArchitecture == TRUE;
    }
    return dedicated_vram_mb <= 512ULL;
}

int find_adapter_index_by_luid(IDXGIFactory1* factory, LUID luid) {
    if (!factory) return -1;
    for (UINT idx = 0;; ++idx) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> ad;
        if (factory->EnumAdapters1(idx, &ad) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 d{};
        if (SUCCEEDED(ad->GetDesc1(&d))) {
            if (d.AdapterLuid.LowPart == luid.LowPart && d.AdapterLuid.HighPart == luid.HighPart) {
                return static_cast<int>(idx);
            }
        }
    }
    return -1;
}

} // namespace

const char* vendor_name_from_id(uint32_t vendor_id) {
    switch (vendor_id) {
    case 0x10DEu: return "NVIDIA";
    case 0x1002u:
    case 0x1022u: return "AMD";
    case 0x8086u: return "Intel";
    case 0x1414u: return "Microsoft WARP";
    case 0x5143u: return "Qualcomm";
    default: return "Unknown";
    }
}

std::vector<AdapterCandidate> enumerate_hardware_adapters() {
    std::vector<AdapterCandidate> out;
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory1;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory1))) || !factory1) {
        return out;
    }

    for (UINT idx = 0;; ++idx) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> ad;
        if (factory1->EnumAdapters1(idx, &ad) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(ad->GetDesc1(&desc)) || is_software_dxgi_adapter(desc)) {
            continue;
        }

        AdapterCandidate cand{};
        cand.index = static_cast<int>(idx);
        cand.description = desc.Description;
        cand.vendor_id = desc.VendorId;
        cand.device_id = desc.DeviceId;
        cand.dedicated_vram_mb = static_cast<uint64_t>(desc.DedicatedVideoMemory) / (1024ULL * 1024ULL);
        cand.shared_system_mb = static_cast<uint64_t>(desc.SharedSystemMemory) / (1024ULL * 1024ULL);
        cand.luid = desc.AdapterLuid;

        Microsoft::WRL::ComPtr<IDXGIOutput> dummy_out;
        cand.has_outputs = SUCCEEDED(ad->EnumOutputs(0, &dummy_out));

        // Probe D3D11 feature support quickly to check UnifiedMemoryArchitecture (APU/iGPU)
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        Microsoft::WRL::ComPtr<ID3D11Device> probe_dev;
        if (SUCCEEDED(D3D11CreateDevice(
                ad.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                &probe_dev, nullptr, nullptr)) && probe_dev) {
            cand.is_uma = query_is_uma(probe_dev.Get(), cand.dedicated_vram_mb);
        } else {
            cand.is_uma = (cand.dedicated_vram_mb <= 512ULL);
        }

        out.push_back(std::move(cand));
    }
    return out;
}

D3D11Context::D3D11Context(
    bool force_warp,
    int adapter_index,
    const std::string& adapter_filter) {
    const bool explicit_adapter = (adapter_index >= 0) || !adapter_filter.empty();
    if (!force_warp && !explicit_adapter) {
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

    Microsoft::WRL::ComPtr<IDXGIAdapter1> chosen_adapter;
    if (!force_warp && factory_) {
        if (adapter_index >= 0) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> ad;
            if (SUCCEEDED(factory_->EnumAdapters1(static_cast<UINT>(adapter_index), &ad)) && ad) {
                DXGI_ADAPTER_DESC1 desc{};
                if (SUCCEEDED(ad->GetDesc1(&desc)) && !is_software_dxgi_adapter(desc)) {
                    chosen_adapter = ad;
                }
            }
            if (!chosen_adapter) {
                throw std::runtime_error("Requested DXGI adapter index not found or is a software adapter: " + std::to_string(adapter_index));
            }
        }
        if (!chosen_adapter && !adapter_filter.empty()) {
            const std::string needle = str_to_lower_ascii(adapter_filter);
            for (UINT idx = 0;; ++idx) {
                Microsoft::WRL::ComPtr<IDXGIAdapter1> ad;
                if (factory_->EnumAdapters1(idx, &ad) == DXGI_ERROR_NOT_FOUND) {
                    break;
                }
                DXGI_ADAPTER_DESC1 desc{};
                if (SUCCEEDED(ad->GetDesc1(&desc)) && !is_software_dxgi_adapter(desc)) {
                    if (wide_to_lower_ascii(desc.Description).find(needle) != std::string::npos) {
                        chosen_adapter = ad;
                        break;
                    }
                }
            }
            if (!chosen_adapter) {
                throw std::runtime_error("No hardware DXGI adapter matched filter: " + adapter_filter);
            }
        }
        if (!chosen_adapter && adapter_index < 0 && adapter_filter.empty()) {
            // Prefer high-performance GPU on hybrid/Optimus/AMD Advantage systems via IDXGIFactory6
            Microsoft::WRL::ComPtr<IDXGIFactory6> factory6;
            if (SUCCEEDED(factory_.As(&factory6)) && factory6) {
                for (UINT idx = 0;; ++idx) {
                    Microsoft::WRL::ComPtr<IDXGIAdapter1> ad;
                    if (factory6->EnumAdapterByGpuPreference(
                            idx, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&ad)) == DXGI_ERROR_NOT_FOUND) {
                        break;
                    }
                    DXGI_ADAPTER_DESC1 desc{};
                    if (SUCCEEDED(ad->GetDesc1(&desc)) && !is_software_dxgi_adapter(desc)) {
                        chosen_adapter = ad;
                        break;
                    }
                }
            }
        }
    }

    auto try_create = [&](IDXGIAdapter* ad, D3D_DRIVER_TYPE dt) -> HRESULT {
        HRESULT hr = D3D11CreateDevice(
            ad, dt, nullptr, flags, levels, static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION, &device_, &info_.feature_level, &context_);
        if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
            UINT no_dbg_flags = flags & ~D3D11_CREATE_DEVICE_DEBUG;
            hr = D3D11CreateDevice(
                ad, dt, nullptr, no_dbg_flags, levels, static_cast<UINT>(std::size(levels)),
                D3D11_SDK_VERSION, &device_, &info_.feature_level, &context_);
        }
        return hr;
    };

    D3D_DRIVER_TYPE driver_type = D3D_DRIVER_TYPE_HARDWARE;
    HRESULT hr = E_FAIL;
    if (force_warp) {
        driver_type = D3D_DRIVER_TYPE_WARP;
        hr = try_create(nullptr, driver_type);
    } else if (chosen_adapter) {
        driver_type = D3D_DRIVER_TYPE_UNKNOWN;
        hr = try_create(chosen_adapter.Get(), driver_type);
        if (FAILED(hr)) {
            driver_type = D3D_DRIVER_TYPE_HARDWARE;
            hr = try_create(nullptr, driver_type);
        }
    } else {
        driver_type = D3D_DRIVER_TYPE_HARDWARE;
        hr = try_create(nullptr, driver_type);
    }

    if (FAILED(hr) && !force_warp) {
        driver_type = D3D_DRIVER_TYPE_WARP;
        hr = try_create(nullptr, driver_type);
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
                info_.shared_system_mb = static_cast<uint64_t>(desc.SharedSystemMemory) / (1024ULL * 1024ULL);
                info_.luid = desc.AdapterLuid;
                info_.adapter_index = find_adapter_index_by_luid(factory_.Get(), desc.AdapterLuid);
                info_.is_uma = info_.is_warp ? false : query_is_uma(device_.Get(), info_.dedicated_vram_mb);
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
