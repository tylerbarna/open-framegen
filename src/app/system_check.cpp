#include "app/system_check.h"

#include "core/qpc_clock.h"
#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"
#include "gpu/nvof_probe.h"
#include "pacing/frame_pacer.h"

#include <dwmapi.h>
#include <intrin.h>
#include <roapi.h>
#include <windows.graphics.capture.h>
#include <wrl.h>
#include <wrl/wrappers/corewrappers.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace ofg {

namespace {

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

std::string wide_to_utf8_sc(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string trim_cpu_str(std::string s) {
    while (!s.empty() && (s.back() == '\0' || s.back() == ' ')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && s[i] == ' ') ++i;
    s = s.substr(i);
    std::string collapsed;
    bool prev_space = false;
    for (char c : s) {
        if (c == '\0') break;
        if (c == ' ') {
            if (!prev_space) collapsed.push_back(c);
            prev_space = true;
        } else {
            collapsed.push_back(c);
            prev_space = false;
        }
    }
    return collapsed;
}

bool query_display_config_info(const wchar_t* gdi_device_name, std::string& out_friendly_name, double& out_exact_hz) {
    if (!gdi_device_name || gdi_device_name[0] == L'\0') return false;
    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS ||
        path_count == 0) {
        return false;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr) != ERROR_SUCCESS) {
        return false;
    }
    paths.resize(path_count);

    for (const auto& path : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src_name{};
        src_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src_name.header.size = sizeof(src_name);
        src_name.header.adapterId = path.sourceInfo.adapterId;
        src_name.header.id = path.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src_name.header) != ERROR_SUCCESS) {
            continue;
        }
        if (_wcsicmp(src_name.viewGdiDeviceName, gdi_device_name) != 0) {
            continue;
        }

        if (path.targetInfo.refreshRate.Denominator > 0 && path.targetInfo.refreshRate.Numerator > 0) {
            out_exact_hz = static_cast<double>(path.targetInfo.refreshRate.Numerator) /
                           static_cast<double>(path.targetInfo.refreshRate.Denominator);
        }
        DISPLAYCONFIG_TARGET_DEVICE_NAME tgt_name{};
        tgt_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tgt_name.header.size = sizeof(tgt_name);
        tgt_name.header.adapterId = path.targetInfo.adapterId;
        tgt_name.header.id = path.targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&tgt_name.header) == ERROR_SUCCESS &&
            tgt_name.flags.friendlyNameFromEdid &&
            tgt_name.monitorFriendlyDeviceName[0] != L'\0') {
            out_friendly_name = trim_cpu_str(wide_to_utf8_sc(tgt_name.monitorFriendlyDeviceName));
        }
        return true;
    }
    return false;
}

std::string query_cpu_brand() {
    int info[4]{};
    __cpuid(info, static_cast<int>(0x80000000u));
    const unsigned int max_ext = static_cast<unsigned int>(info[0]);
    if (max_ext < 0x80000004u) {
        return "x64 Processor";
    }
    char brand[49]{};
    for (unsigned int i = 0; i < 3; ++i) {
        int regs[4]{};
        __cpuid(regs, static_cast<int>(0x80000002u + i));
        std::memcpy(brand + i * 16, regs, 16);
    }
    std::string cleaned = trim_cpu_str(brand);
    return cleaned.empty() ? std::string("x64 Processor") : cleaned;
}

bool check_wgc_supported() {
    Microsoft::WRL::Wrappers::RoInitializeWrapper ro_init(RO_INIT_MULTITHREADED);
    Microsoft::WRL::Wrappers::HStringReference session_class_id(
        RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureSession);
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSessionStatics> statics;
    if (FAILED(RoGetActivationFactory(session_class_id.Get(), IID_PPV_ARGS(&statics))) || !statics) {
        return false;
    }
    boolean supported = FALSE;
    if (FAILED(statics->IsSupported(&supported))) {
        return false;
    }
    return supported == TRUE;
}

const char* backend_name(BackendKind b) {
    switch (b) {
    case BackendKind::NvOf: return "NVOFA";
    case BackendKind::Hlsl: return "HLSL";
    default: return "Auto";
    }
}

const char* quality_name(QualityPreset q) {
    switch (q) {
    case QualityPreset::Quality: return "Quality";
    case QualityPreset::Balanced: return "Balanced";
    case QualityPreset::Performance: return "Performance";
    default: return "Auto";
    }
}

CheckVerdict worst_verdict(CheckVerdict a, CheckVerdict b) {
    return static_cast<int>(a) >= static_cast<int>(b) ? a : b;
}

double median_val(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    return vals[vals.size() / 2];
}

std::vector<uint8_t> make_probe_frame(uint32_t w, uint32_t h, int frame_idx) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4u, 28u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            px[idx + 0] = 24;
            px[idx + 1] = 32;
            px[idx + 2] = 48;
            px[idx + 3] = 255;
        }
    }
    const uint32_t bar_x0 = static_cast<uint32_t>((frame_idx * 10) % std::max(64u, w - 48u));
    const uint32_t bar_x1 = std::min(w, bar_x0 + 40u);
    for (uint32_t y = h / 4; y < (h * 3) / 4; ++y) {
        for (uint32_t x = bar_x0; x < bar_x1; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            px[idx + 0] = 240;
            px[idx + 1] = 120;
            px[idx + 2] = 40;
            px[idx + 3] = 255;
        }
    }
    // Static corner HUD box
    for (uint32_t y = 16; y < 34 && y < h; ++y) {
        for (uint32_t x = 16; x < 96 && x < w; ++x) {
            if (y < 18 || y >= 32 || x < 18 || x >= 94) {
                const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
                px[idx + 0] = 245;
                px[idx + 1] = 245;
                px[idx + 2] = 245;
                px[idx + 3] = 255;
            }
        }
    }
    return px;
}

} // namespace

const char* verdict_label(CheckVerdict v) {
    switch (v) {
    case CheckVerdict::Pass: return "PASS";
    case CheckVerdict::Warn: return "WARN";
    default: return "FAIL";
    }
}

SystemCheckReport run_system_compatibility_check(const SystemCheckOptions& opts) {
    SystemCheckReport r{};

    // 1. CPU & OS high-resolution waitable timer
    r.cpu_name = query_cpu_brand();
    r.logical_cores = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (r.logical_cores == 0) {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        r.logical_cores = si.dwNumberOfProcessors;
    }

    QpcClock clock;
    LARGE_INTEGER freq_li{};
    QueryPerformanceFrequency(&freq_li);
    r.qpc_mhz = freq_li.QuadPart > 0 ? static_cast<double>(freq_li.QuadPart) / 1000000.0 : 0.0;
    HANDLE htimer = CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    r.hires_timer_supported = (htimer != nullptr);
    if (htimer) CloseHandle(htimer);

    double max_err_ms = 0.0;
    for (int i = 0; i < 5; ++i) {
        const uint64_t t0 = clock.now_us();
        const uint64_t target = t0 + 2000ULL;
        clock.sleep_until_us(target);
        const uint64_t t1 = clock.now_us();
        const double err_ms = (t1 >= target) ? static_cast<double>(t1 - target) / 1000.0 : 0.0;
        max_err_ms = std::max(max_err_ms, err_ms);
    }
    r.timer_jitter_ms = max_err_ms;
    if (!r.hires_timer_supported || r.timer_jitter_ms > 2.5) {
        r.cpu_verdict = CheckVerdict::Warn;
        r.cpu_note = r.hires_timer_supported
            ? "Timer jitter above 2.5 ms; background load may affect pacing"
            : "High-resolution waitable timer unavailable";
    } else if (r.logical_cores < 4) {
        r.cpu_verdict = CheckVerdict::Warn;
        r.cpu_note = "Fewer than 4 logical cores detected";
    } else {
        r.cpu_verdict = CheckVerdict::Pass;
        r.cpu_note = "Timer pacing nominal";
    }

    // 2. Display / Monitor check
    HMONITOR mon = opts.reference_hwnd
        ? MonitorFromWindow(opts.reference_hwnd, MONITOR_DEFAULTTONEAREST)
        : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        r.display_name = wide_to_utf8_sc(mi.szDevice);
        DISPLAY_DEVICEW dd{};
        dd.cb = sizeof(dd);
        if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0) && dd.DeviceString[0] != L'\0') {
            std::string friendly = wide_to_utf8_sc(dd.DeviceString);
            if (!friendly.empty()) {
                r.display_name = friendly;
            }
        }
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
            r.display_width = dm.dmPelsWidth;
            r.display_height = dm.dmPelsHeight;
            if (dm.dmDisplayFrequency > 1) {
                r.display_hz = static_cast<double>(dm.dmDisplayFrequency);
            }
        }
        std::string edid_name;
        double exact_hz = 0.0;
        if (query_display_config_info(mi.szDevice, edid_name, exact_hz)) {
            if (!edid_name.empty()) {
                r.display_name = edid_name;
            }
            if (exact_hz > 10.0 && exact_hz < 1000.0) {
                r.display_hz = exact_hz;
            }
        }
    }
    if (r.display_name.empty()) {
        r.display_name = "Primary Display";
    }
    BOOL dwm_on = FALSE;
    if (SUCCEEDED(DwmIsCompositionEnabled(&dwm_on))) {
        r.dwm_composition = (dwm_on == TRUE);
    }

    // 3. GPU, VRR/Tearing, NVOFA & WGC
    try {
        D3D11Context ctx(opts.app_cfg.force_warp, opts.app_cfg.adapter_index, opts.app_cfg.adapter_filter);
        const auto& info = ctx.adapter_info();
        r.gpu_name = wide_to_utf8_sc(info.description);
        r.gpu_vendor = vendor_name_from_id(info.vendor_id);
        r.gpu_vram_mb = info.dedicated_vram_mb;
        r.gpu_is_uma = info.is_uma;
        r.gpu_is_warp = info.is_warp;
        r.allow_tearing_supported = info.allow_tearing_supported;

        const auto nvof = probe_nvof_support(ctx.device());
        r.nvof_available = nvof.hardware_available;
        r.wgc_supported = check_wgc_supported();

        if (r.display_hz < 90.0) {
            r.display_verdict = CheckVerdict::Warn;
            r.display_note = "Sub-90 Hz refresh works for 30->60 FPS; 120+ Hz recommended for 60 FPS input";
        } else if (!r.allow_tearing_supported) {
            r.display_verdict = CheckVerdict::Warn;
            r.display_note = "ALLOW_TEARING unsupported; using DWM composition";
        } else {
            r.display_verdict = CheckVerdict::Pass;
            r.display_note = "High refresh + VRR tearing ready";
        }

        if (r.gpu_is_warp) {
            r.gpu_verdict = CheckVerdict::Warn;
            r.gpu_note = "Software WARP adapter active";
        } else if (!r.wgc_supported) {
            r.gpu_verdict = CheckVerdict::Warn;
            r.gpu_note = "WGC unavailable; DXGI Desktop Duplication fallback will be used";
        } else {
            r.gpu_verdict = CheckVerdict::Pass;
            r.gpu_note = r.nvof_available ? "NVOFA hardware flow ready" : "HLSL compute flow ready";
        }

        // 4. Live pipeline timing probe
        const uint32_t probe_w = r.gpu_is_warp ? 640u : 1280u;
        const uint32_t probe_h = r.gpu_is_warp ? 360u : 720u;
        r.probe_width = probe_w;
        r.probe_height = probe_h;

        FrameInterpolator interp(
            ctx.device(),
            ctx.context(),
            opts.app_cfg.shader,
            {},
            opts.app_cfg.backend,
            opts.app_cfg.quality);
        interp.initialize(probe_w, probe_h, DXGI_FORMAT_R8G8B8A8_UNORM);
        r.active_backend = backend_name(interp.active_backend());
        r.active_quality = quality_name(interp.active_quality());

        if (opts.run_pipeline_probe) {
            interp.set_profiling_enabled(true);
            auto in_tex = interp.create_input_texture(probe_w, probe_h, DXGI_FORMAT_R8G8B8A8_UNORM);
            auto out_tex = interp.create_output_texture(probe_w, probe_h);

            std::vector<double> an_ms;
            std::vector<double> wp_ms;
            std::vector<double> cyc_ms;
            for (int f = 0; f < 6; ++f) {
                auto pixels = make_probe_frame(probe_w, probe_h, f);
                interp.upload_rgba8(in_tex.Get(), pixels, probe_w, probe_h);
                interp.push_frame(in_tex.Get());
                interp.render_phase(0.5f, out_tex.Get());
                if (f >= 2) {
                    const auto& tm = interp.last_timings();
                    an_ms.push_back(tm.analysis_total_ms());
                    wp_ms.push_back(tm.pass4_warp_ms);
                    cyc_ms.push_back(tm.analysis_total_ms() + tm.pass4_warp_ms);
                }
            }

            r.pipeline_tested = true;
            r.analysis_ms = median_val(an_ms);
            r.warp_ms = median_val(wp_ms);
            r.cycle_ms = median_val(cyc_ms);
            TargetRateConfig rate_cfg = opts.app_cfg.rate;
            if (rate_cfg.display_max_hz <= 0.0 && r.display_hz > 0.0) {
                rate_cfg.display_max_hz = r.display_hz;
            }
            double target_hz = FramePacer::effective_target_fps(rate_cfg, 60.0);
            if (target_hz <= 0.0) {
                target_hz = r.display_hz > 0.0 ? r.display_hz : 120.0;
            }
            r.frame_budget_ms = 1000.0 / std::max(target_hz, 30.0);

            const auto out_pixels = interp.download_rgba8(out_tex.Get(), probe_w, probe_h);
            bool any_nonzero = false;
            for (size_t i = 0; i < out_pixels.size(); i += 128) {
                if (out_pixels[i] != 0) {
                    any_nonzero = true;
                    break;
                }
            }
            if (!any_nonzero) {
                r.pipeline_verdict = CheckVerdict::Fail;
                r.pipeline_note = "Interpolator produced blank output";
            } else if (r.gpu_is_warp) {
                r.pipeline_verdict = CheckVerdict::Pass;
                r.pipeline_note = "WARP functional probe passed (software timing not real-time)";
            } else if (r.cycle_ms > r.frame_budget_ms) {
                r.pipeline_verdict = CheckVerdict::Warn;
                r.pipeline_note = "GPU time exceeds target frame budget; try Balanced or Performance";
            } else if (r.cycle_ms > 0.75 * r.frame_budget_ms) {
                r.pipeline_verdict = CheckVerdict::Warn;
                r.pipeline_note = "Tight GPU headroom at current preset";
            } else {
                r.pipeline_verdict = CheckVerdict::Pass;
                r.pipeline_note = "Pipeline timing within frame budget";
            }
        }
    } catch (const std::exception& ex) {
        r.gpu_verdict = CheckVerdict::Fail;
        r.gpu_note = ex.what();
        r.pipeline_verdict = CheckVerdict::Fail;
        r.pipeline_note = "D3D11 initialization failed";
    }

    r.overall = worst_verdict(
        worst_verdict(r.cpu_verdict, r.display_verdict),
        worst_verdict(r.gpu_verdict, r.pipeline_verdict));
    return r;
}

} // namespace ofg
