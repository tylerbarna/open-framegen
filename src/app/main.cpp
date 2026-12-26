#include "app/live_session.h"
#include "app/system_check.h"
#include "app/updater.h"
#include "app/user_settings.h"
#include "app/window_finder.h"
#include "core/config.h"
#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"
#include "gpu/nvof_probe.h"
#include "pacing/frame_pacer.h"

#include <roapi.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#ifndef OFG_VERSION_STRING
#define OFG_VERSION_STRING "0.2.0"
#endif

namespace {

const char* quality_label(ofg::QualityPreset q) {
    switch (q) {
    case ofg::QualityPreset::Quality: return "Quality";
    case ofg::QualityPreset::Balanced: return "Balanced";
    case ofg::QualityPreset::Performance: return "Performance";
    default: return "Auto";
    }
}

void parse_adapter_arg(const std::string& val, int& out_index, std::string& out_filter) {
    out_index = -1;
    out_filter.clear();
    if (val.empty() || val == "auto" || val == "Auto") {
        return;
    }
    bool all_digits = true;
    for (char c : val) {
        if (c < '0' || c > '9') {
            all_digits = false;
            break;
        }
    }
    if (all_digits) {
        out_index = std::stoi(val);
    } else {
        out_filter = val;
    }
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

void print_help() {
    std::cout
        << "open-framegen v" << OFG_VERSION_STRING << " (Zero-Injection D3D11 Frame Generation)\n"
        << "Usage:\n"
        << "  open-framegen --probe [--adapter <idx|name>] [--warp]\n"
        << "  open-framegen --check [--adapter <idx|name>] [--target-fps <hz|auto>] [--quality <preset>] [--backend <mode>] [--warp]\n"
        << "  open-framegen --list-windows\n"
        << "  open-framegen --list-profiles\n"
        << "  open-framegen --export-profile <name>\n"
        << "  open-framegen --check-update | --update\n"
        << "  open-framegen --window-title \"Game\" --target-fps 144 [--backend auto|nvof|hlsl] [--quality auto|quality|balanced|performance]\n"
        << "  open-framegen --hwnd 0x12345 --target-fps auto [--vrr-clamp --allow-tearing]\n\n"
        << "Options:\n"
        << "  --probe                 Inspect D3D11 adapters, UMA/iGPU, tearing support, shaders, and NVOFA\n"
        << "  --check                 Run CPU, timer, display, GPU, and pipeline timing compatibility checks\n"
        << "  --list-windows          List visible capturable windows, executables, and sizes\n"
        << "  --list-profiles         List saved user profiles and bundled community profiles\n"
        << "  --export-profile <name> Print a saved profile formatted for community profile PRs\n"
        << "  --check-update          Check GitHub Releases for a newer version\n"
        << "  --update                Download, SHA-256 verify, and apply the latest release\n"
        << "  --window-title <substr> Case-insensitive window title substring or executable name\n"
        << "  --hwnd <hex_or_dec>     Explicit target window HWND\n"
        << "  --target-fps <hz|auto>  Target output FPS (e.g. 120, 144, 165, 240, 2x, or auto)\n"
        << "  --multiplier <m>        Multiplier relative to input FPS (e.g. 2.0, 2.4, 2.75)\n"
        << "  --backend <mode>        Motion backend: auto (default), nvof, or hlsl\n"
        << "  --quality <preset>      Shader/flow preset: auto (default), quality, balanced, or performance\n"
        << "  --adapter <idx|name>    GPU adapter selection: auto (default), adapter index, or name substring\n"
        << "  --capture <mode>        Capture backend: auto (default), wgc, or dxgi\n"
        << "  --hud <mode>            HUD protection: standard (default), strong, or off\n"
        << "  --min-score <0-95>      Repeat the last frame when a generated one scores lower (default 0 = never)\n"
        << "  --neural                Correct NVIDIA's motion with a small network (experimental, costs more GPU time)\n"
        << "  --vrr-clamp             Apply -3 Hz VRR reflex ceiling clamp when display Hz is known\n"
        << "  --allow-tearing         Enable DXGI_PRESENT_ALLOW_TEARING (VRR / FreeSync / G-Sync)\n"
        << "  --show-fps              Draw compact on-screen FPS / backend / frame-time HUD\n"
        << "  --profile <name>        Load saved or community profile\n"
        << "  --profile-gpu           Collect per-frame GPU timestamp queries (adds minor sync cost)\n"
        << "  --max-seconds <sec>     Automatically stop after <sec> seconds (0 = until closed/hotkey)\n"
        << "  --no-foreground-gate    Keep overlay active even when target window is not foreground\n"
        << "  --allow-anticheat       Allow attaching to kernel anti-cheat games (use at your own risk)\n"
        << "  --warp                  Force Microsoft WARP D3D11 software adapter\n"
        << "  --version, -v           Print version and exit\n"
        << "  Panic Exit Hotkey:      Ctrl+Shift+F12 or Ctrl+C\n";
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetDllDirectoryW(L"");
    SetConsoleOutputCP(CP_UTF8);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RoInitialize(RO_INIT_MULTITHREADED);

    std::vector<std::string> args_u8;
    args_u8.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        args_u8.push_back(wide_to_utf8(argv[i] ? argv[i] : L""));
    }

    ofg::AppConfig cfg{};
    ofg::CaptureMode capture_mode = ofg::CaptureMode::Auto;
    bool probe = false;
    bool run_check = false;
    bool list_windows = false;
    bool list_profiles = false;
    bool check_update = false;
    bool apply_update = false;
    bool allow_tearing = false;
    bool show_fps_overlay = false;
    bool no_fg_gate = false;
    bool cli_allow_anticheat = false;
    bool profile_gpu = false;
    double max_seconds = 0.0;
    std::string window_title_substr;
    std::string profile_name;
    std::string export_profile_name;
    HWND explicit_hwnd = nullptr;
    bool explicit_rate = false;

    try {
        const auto settings = ofg::load_user_settings(ofg::default_settings_path());
        const auto community = ofg::load_community_profiles(ofg::default_community_profiles_dir());
        const auto all_profiles = ofg::merged_profiles(settings, community);

        // First pass: check if --profile was provided so explicit CLI flags override profile values
        for (int i = 1; i < argc; ++i) {
            if (args_u8[i] == "--profile" && i + 1 < argc) {
                profile_name = args_u8[++i];
            }
        }
        if (!profile_name.empty()) {
            const ofg::WindowProfile* matched = ofg::find_profile_by_query(all_profiles, profile_name);
            if (!matched) {
                std::cerr << "Saved or community profile \"" << profile_name << "\" not found.\n";
                RoUninitialize();
                return 1;
            }
            window_title_substr = !matched->exe_name.empty() ? matched->exe_name : matched->window_filter;
            ofg::parse_target_fps_mode(matched->target_fps_mode, cfg.rate);
            explicit_rate = true;
            cfg.rate.vrr_ceiling_clamp = matched->vrr_clamp;
            allow_tearing = matched->allow_tearing;
            show_fps_overlay = matched->show_fps_overlay;
            if (matched->backend == "nvof") cfg.backend = ofg::BackendKind::NvOf;
            else if (matched->backend == "hlsl") cfg.backend = ofg::BackendKind::Hlsl;
            else cfg.backend = ofg::BackendKind::Auto;
            ofg::parse_quality_preset(matched->quality, cfg.quality);
            parse_adapter_arg(settings.adapter, cfg.adapter_index, cfg.adapter_filter);
            cfg.shader = ofg::resolve_shader_params(matched->hud_strength, matched->shader_params);
        }

        for (int i = 1; i < argc; ++i) {
            const std::string& arg = args_u8[i];
            if (arg == "--help" || arg == "-h") {
                print_help();
                RoUninitialize();
                return 0;
            } else if (arg == "--version" || arg == "-v") {
                std::cout << "open-framegen " << OFG_VERSION_STRING << "\n";
                RoUninitialize();
                return 0;
            } else if (arg == "--probe") {
                probe = true;
            } else if (arg == "--check") {
                run_check = true;
            } else if (arg == "--list-windows") {
                list_windows = true;
            } else if (arg == "--list-profiles") {
                list_profiles = true;
            } else if (arg == "--export-profile" && i + 1 < argc) {
                export_profile_name = args_u8[++i];
            } else if (arg == "--check-update") {
                check_update = true;
            } else if (arg == "--update") {
                apply_update = true;
            } else if (arg == "--warp") {
                cfg.force_warp = true;
            } else if (arg == "--vrr-clamp") {
                cfg.rate.vrr_ceiling_clamp = true;
            } else if (arg == "--allow-tearing") {
                allow_tearing = true;
            } else if (arg == "--show-fps") {
                show_fps_overlay = true;
            } else if (arg == "--profile" && i + 1 < argc) {
                ++i;
            } else if (arg == "--no-foreground-gate") {
                no_fg_gate = true;
            } else if (arg == "--allow-anticheat") {
                cli_allow_anticheat = true;
            } else if (arg == "--profile-gpu") {
                profile_gpu = true;
            } else if (arg == "--max-seconds" && i + 1 < argc) {
                size_t pos = 0;
                const std::string& v = args_u8[++i];
                max_seconds = std::stod(v, &pos);
                if (pos != v.size() || max_seconds < 0.0) {
                    throw std::runtime_error("Invalid --max-seconds value: " + v);
                }
            } else if (arg == "--window-title" && i + 1 < argc) {
                window_title_substr = args_u8[++i];
            } else if (arg == "--hwnd" && i + 1 < argc) {
                size_t pos = 0;
                const std::string& v = args_u8[++i];
                uintptr_t raw_hwnd = static_cast<uintptr_t>(std::stoull(v, &pos, 0));
                if (pos != v.size() || raw_hwnd == 0) {
                    throw std::runtime_error("Invalid --hwnd value: " + v);
                }
                explicit_hwnd = reinterpret_cast<HWND>(raw_hwnd);
            } else if (arg == "--target-fps" && i + 1 < argc) {
                const std::string& v = args_u8[++i];
                if (!ofg::parse_target_fps_mode(v, cfg.rate)) {
                    throw std::runtime_error("Invalid --target-fps value: " + v);
                }
                explicit_rate = true;
            } else if (arg == "--multiplier" && i + 1 < argc) {
                size_t pos = 0;
                const std::string& v = args_u8[++i];
                double mult = std::stod(v, &pos);
                if (pos != v.size() || mult < 1.1 || mult > 8.0) {
                    throw std::runtime_error("Invalid --multiplier value (expected 1.1..8.0): " + v);
                }
                cfg.rate.auto_display_hz = false;
                cfg.rate.multiplier = mult;
                explicit_rate = true;
            } else if (arg == "--backend" && i + 1 < argc) {
                const std::string& b = args_u8[++i];
                if (b == "hlsl") cfg.backend = ofg::BackendKind::Hlsl;
                else if (b == "nvof") cfg.backend = ofg::BackendKind::NvOf;
                else if (b == "auto") cfg.backend = ofg::BackendKind::Auto;
                else throw std::runtime_error("Invalid --backend value: " + b);
            } else if (arg == "--quality" && i + 1 < argc) {
                const std::string& q = args_u8[++i];
                if (!ofg::parse_quality_preset(q, cfg.quality)) {
                    throw std::runtime_error("Invalid --quality value: " + q);
                }
            } else if (arg == "--adapter" && i + 1 < argc) {
                parse_adapter_arg(args_u8[++i], cfg.adapter_index, cfg.adapter_filter);
            } else if (arg == "--capture" && i + 1 < argc) {
                const std::string& c = args_u8[++i];
                if (c == "wgc") capture_mode = ofg::CaptureMode::Wgc;
                else if (c == "dxgi") capture_mode = ofg::CaptureMode::DxgiDup;
                else if (c == "auto") capture_mode = ofg::CaptureMode::Auto;
                else throw std::runtime_error("Invalid --capture value: " + c);
            } else if (arg == "--hud" && i + 1 < argc) {
                const std::string& h = args_u8[++i];
                if (h == "strong") {
                    cfg.shader.hud_diff_thresh = 0.025f;
                    cfg.shader.hud_edge_thresh = 0.08f;
                } else if (h == "off") {
                    cfg.shader.hud_diff_thresh = 0.0f;
                    cfg.shader.hud_edge_thresh = 999.0f;
                } else if (h == "standard") {
                    ofg::ShaderParamsConfig def{};
                    cfg.shader.hud_diff_thresh = def.hud_diff_thresh;
                    cfg.shader.hud_edge_thresh = def.hud_edge_thresh;
                } else {
                    throw std::runtime_error("Invalid --hud value: " + h);
                }
            } else if (arg == "--min-score" && i + 1 < argc) {
                const std::string& v = args_u8[++i];
                char* end = nullptr;
                const double score = std::strtod(v.c_str(), &end);
                if (end == v.c_str() || *end != '\0' || !(score >= 0.0 && score <= 95.0)) {
                    throw std::runtime_error("Invalid --min-score value (0 to 95): " + v);
                }
                cfg.shader.min_frame_score = static_cast<float>(score);
            } else if (arg == "--neural") {
                cfg.shader.neural = true;
            } else {
                throw std::runtime_error("Unknown or incomplete argument: " + arg);
            }
        }

        if (list_windows) {
            auto windows = ofg::enumerate_capturable_windows();
            const auto running_exes = ofg::snapshot_running_exe_names();
            const auto game_paths = ofg::query_registered_game_paths();
            std::cout << "Capturable windows (" << windows.size() << "):\n";
            for (const auto& w : windows) {
                LONG width = w.bounds.right - w.bounds.left;
                LONG height = w.bounds.bottom - w.bounds.top;
                const auto ac = ofg::detect_anticheat_game(w, running_exes, game_paths);
                std::cout << "  HWND=0x" << std::hex << reinterpret_cast<uintptr_t>(w.hwnd)
                          << std::dec << " [" << width << "x" << height;
                if (!w.exe_name.empty()) {
                    std::cout << " | " << wide_to_utf8(w.exe_name);
                }
                if (w.is_borderless_fullscreen) {
                    std::cout << " | BorderlessFS";
                }
                if (ac.detected) {
                    const bool ac_allowed = ofg::is_anticheat_game_allowed(settings, w.exe_name);
                    std::cout << " | Anti-Cheat: " << ac.anticheat_name
                              << (ac_allowed ? " (Allowed)" : " (Blocked)");
                }
                std::cout << "] " << wide_to_utf8(w.title) << "\n";
            }
            RoUninitialize();
            return 0;
        }

        if (list_profiles) {
            std::cout << "Available profiles (" << all_profiles.size() << "):\n";
            for (const auto& p : all_profiles) {
                std::cout << "  [" << (p.is_community ? "Community" : "User") << "] "
                          << p.name << " (filter=\"" << p.window_filter << "\"";
                if (!p.exe_name.empty()) {
                    std::cout << ", exe=\"" << p.exe_name << "\"";
                }
                std::cout << ", target=" << p.target_fps_mode
                          << ", quality=" << p.quality << ")\n";
            }
            RoUninitialize();
            return 0;
        }

        if (!export_profile_name.empty()) {
            const ofg::WindowProfile* matched = ofg::find_profile_by_query(all_profiles, export_profile_name);
            if (!matched) {
                std::cerr << "Profile \"" << export_profile_name << "\" not found.\n";
                RoUninitialize();
                return 1;
            }
            std::string gpu_name;
            try {
                ofg::D3D11Context d3d(cfg.force_warp, cfg.adapter_index, cfg.adapter_filter);
                gpu_name = wide_to_utf8(d3d.adapter_info().description);
            } catch (...) {
            }
            std::cout << ofg::export_profile_json(*matched, gpu_name);
            RoUninitialize();
            return 0;
        }

        if (check_update || apply_update) {
            const auto res = ofg::check_for_updates(OFG_VERSION_STRING);
            if (!res.success) {
                std::cerr << "Update check failed: " << res.error << "\n";
                RoUninitialize();
                return 1;
            }
            std::cout << "Current version: v" << res.current_version << "\n"
                      << "Latest release:  v" << res.latest_version << "\n"
                      << "Release URL:     " << res.release_url << "\n";
            if (!res.update_available) {
                std::cout << "You are already running the latest release.\n";
                RoUninitialize();
                return 0;
            }
            std::cout << "Update available: v" << res.latest_version << "\n";
            if (apply_update) {
                const auto apply = ofg::download_and_apply_update(res, false);
                if (!apply.launched) {
                    std::cerr << "Update failed: " << apply.error << "\n";
                    RoUninitialize();
                    return 1;
                }
                std::cout << apply.message << "\n";
            }
            RoUninitialize();
            return 0;
        }

        if (probe) {
            const auto adapters = ofg::enumerate_hardware_adapters();
            std::cout << "Detected hardware GPU adapters (" << adapters.size() << "):\n";
            for (const auto& ad : adapters) {
                std::cout << "  [" << ad.index << "] " << wide_to_utf8(ad.description)
                          << " (" << ofg::vendor_name_from_id(ad.vendor_id)
                          << ", VRAM=" << ad.dedicated_vram_mb << " MB"
                          << ", type=" << (ad.is_uma ? "UMA/iGPU" : "Discrete")
                          << ", outputs=" << (ad.has_outputs ? "yes" : "no") << ")\n";
            }

            ofg::D3D11Context ctx(cfg.force_warp, cfg.adapter_index, cfg.adapter_filter);
            const auto& info = ctx.adapter_info();
            std::cout << "Selected adapter: [" << info.adapter_index << "] " << wide_to_utf8(info.description)
                      << " (vendor=" << ofg::vendor_name_from_id(info.vendor_id)
                      << " 0x" << std::hex << info.vendor_id
                      << ", device=0x" << info.device_id << std::dec
                      << ", VRAM=" << info.dedicated_vram_mb << " MB"
                      << ", UMA=" << (info.is_uma ? "yes" : "no")
                      << ", WARP=" << (info.is_warp ? "yes" : "no") << ")\n";
            std::cout << "DXGI_FEATURE_PRESENT_ALLOW_TEARING: "
                      << (info.allow_tearing_supported ? "supported" : "not supported") << "\n";

            auto nvof = ofg::probe_nvof_support(ctx.device());
            std::cout << "NVOFA probe: " << nvof.detail << "\n";

            ofg::FrameInterpolator interp(ctx.device(), ctx.context(), cfg.shader, {}, cfg.backend, cfg.quality);
            interp.initialize(1920, 1080);
            std::cout << "Active motion backend: "
                      << (interp.active_backend() == ofg::BackendKind::NvOf ? "NVOFA" : "HLSL")
                      << " | Active quality preset (1080p): " << quality_label(interp.active_quality()) << "\n";
            std::cout << "Effective target FPS for 60 Hz input: "
                      << ofg::FramePacer::effective_target_fps(cfg.rate, 60.0) << " Hz\n";
            RoUninitialize();
            return 0;
        }

        if (run_check) {
            ofg::SystemCheckOptions check_opts{};
            check_opts.app_cfg = cfg;
            if (!explicit_rate) {
                check_opts.app_cfg.rate.auto_display_hz = true;
            }
            check_opts.run_pipeline_probe = true;
            const auto rep = ofg::run_system_compatibility_check(check_opts);
            std::cout << std::fixed << std::setprecision(2);
            std::cout << "Compatibility Check: " << ofg::verdict_label(rep.overall) << "\n"
                      << "  [CPU]     " << ofg::verdict_label(rep.cpu_verdict) << " | " << rep.cpu_name
                      << " (" << rep.logical_cores << " threads, QPC " << rep.qpc_mhz << " MHz, "
                      << "hi-res timer=" << (rep.hires_timer_supported ? "yes" : "no")
                      << ", max wake jitter=" << rep.timer_jitter_ms << " ms) - " << rep.cpu_note << "\n"
                      << "  [Display] " << ofg::verdict_label(rep.display_verdict) << " | " << rep.display_name
                      << " (" << rep.display_width << "x" << rep.display_height << " @ " << rep.display_hz << " Hz, "
                      << "DWM=" << (rep.dwm_composition ? "on" : "off")
                      << ", ALLOW_TEARING=" << (rep.allow_tearing_supported ? "yes" : "no") << ") - "
                      << rep.display_note << "\n"
                      << "  [GPU]     " << ofg::verdict_label(rep.gpu_verdict) << " | " << rep.gpu_name
                      << " (" << rep.gpu_vendor << ", VRAM=" << rep.gpu_vram_mb << " MB, "
                      << (rep.gpu_is_uma ? "UMA/iGPU" : (rep.gpu_is_warp ? "WARP" : "Discrete"))
                      << ", NVOFA=" << (rep.nvof_available ? "yes" : "no")
                      << ", WGC=" << (rep.wgc_supported ? "yes" : "no") << ") - " << rep.gpu_note << "\n"
                      << "  [Engine]  " << ofg::verdict_label(rep.pipeline_verdict) << " | "
                      << rep.active_backend << " (" << rep.active_quality << ")";
            if (rep.pipeline_tested) {
                std::cout << " @ " << rep.probe_width << "x" << rep.probe_height
                          << " -> analysis=" << rep.analysis_ms << " ms, warp=" << rep.warp_ms
                          << " ms, total=" << rep.cycle_ms << " ms (budget " << rep.frame_budget_ms << " ms)";
            }
            std::cout << " - " << rep.pipeline_note << "\n";
            RoUninitialize();
            return (rep.overall == ofg::CheckVerdict::Fail) ? 1 : 0;
        }

        HWND target = explicit_hwnd;
        if (!target && !window_title_substr.empty()) {
            target = ofg::find_window_by_title_substr(utf8_to_wide(window_title_substr));
        }

        if (!target) {
            if (!window_title_substr.empty()) {
                std::cerr << "No visible capturable window matched \"" << window_title_substr << "\".\n";
                RoUninitialize();
                return 1;
            }
            print_help();
            RoUninitialize();
            return 0;
        }

        ofg::WindowEntry target_entry{};
        const bool got_target_entry = ofg::resolve_window_process_entry(target, target_entry);
        const bool per_game_allowed = got_target_entry && ofg::is_anticheat_game_allowed(settings, target_entry.exe_name);
        const bool allow_anticheat = cli_allow_anticheat || per_game_allowed;
        if (!allow_anticheat && got_target_entry) {
            const auto ac = ofg::detect_anticheat_game(target_entry);
            if (ac.detected) {
                const std::string title_label = target_entry.title.empty()
                    ? std::string("(untitled)")
                    : wide_to_utf8(target_entry.title);
                std::cerr
                    << "Refusing to attach to \"" << title_label << "\""
                    << (target_entry.exe_name.empty() ? "" : " (" + wide_to_utf8(target_entry.exe_name) + ")")
                    << ": detected kernel anti-cheat (" << ac.anticheat_name << ").\n"
                    << "Kernel anti-cheat drivers can flag, block, or penalize topmost transparent overlays "
                    << "and screen capture, and generated frames add latency.\n"
                    << "Attaching to protected games is blocked by default. Allow this game in OpenFrameGen Settings "
                    << "or pass --allow-anticheat at your own risk.\n";
                RoUninitialize();
                return 1;
            }
        }

        ofg::LiveSessionOptions opts{};
        opts.target_hwnd = target;
        opts.app_cfg = cfg;
        opts.capture_mode = capture_mode;
        opts.allow_tearing = allow_tearing;
        opts.show_fps_overlay = show_fps_overlay;
        opts.no_foreground_gate = no_fg_gate;
        opts.allow_anticheat = allow_anticheat;
        opts.profile_gpu = profile_gpu;
        opts.max_seconds = max_seconds;

        std::cout << "Starting open-framegen live session (panic hotkey: Ctrl+Shift+F12)..." << std::endl;
        auto stats = ofg::run_live_session(opts);

        std::cout << std::fixed << std::setprecision(2);
        std::cout << "Session exited (" << stats.exit_reason << "):\n"
                  << "  active_capture      = " << stats.active_capture << "\n"
                  << "  active_backend      = " << stats.active_backend << "\n"
                  << "  active_quality      = " << stats.active_quality << "\n"
                  << "  effective_target_hz = " << stats.effective_target_hz << "\n"
                  << "  border_suppressed   = " << (stats.border_suppressed ? "yes" : "no") << "\n"
                  << "  captured_frames     = " << stats.captured_frames << "\n"
                  << "  presented_frames    = " << stats.presented_frames << "\n"
                  << "  synthesized_frames  = " << stats.synthesized_frames << "\n"
                  << "  dropped_frames      = " << stats.dropped_frames << "\n"
                  << "  achieved_output_fps = " << stats.achieved_output_fps << "\n"
                  << "  hitches / max gap   = " << stats.hitches << " / " << stats.max_present_gap_ms << " ms\n"
                  << "  display_hz / pauses = " << stats.display_hz << " / " << stats.pauses << "\n"
                  << "  device_recoveries   = " << stats.device_recoveries << "\n"
                  << "  latency_timeouts    = " << stats.latency_timeouts << "\n"
                  << "  present_dt p50/p95  = " << stats.p50_present_dt_ms << " / " << stats.p95_present_dt_ms << " ms\n"
                  << "  gpu analysis/warp   = " << stats.median_analysis_ms << " / " << stats.median_warp_ms << " ms\n";

        RoUninitialize();
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        RoUninitialize();
        return 1;
    }
}
