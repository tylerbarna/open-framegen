#include "app/updater.h"
#include "app/user_settings.h"
#include "core/config.h"
#include "pacing/frame_pacer.h"
#include "platform/macos/macos_platform.h"
#include "platform/macos/metal_interpolator.h"

#import <AppKit/AppKit.h>
#include <algorithm>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>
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

void print_help() {
    std::cout
        << "open-framegen v" << OFG_VERSION_STRING << " (Zero-Injection Metal Frame Generation for macOS)\n"
        << "Usage:\n"
        << "  open-framegen --probe [--adapter <idx|name>]\n"
        << "  open-framegen --check [--adapter <idx|name>] [--target-fps <hz|auto>] [--quality <preset>]\n"
        << "  open-framegen --list-windows\n"
        << "  open-framegen --list-profiles\n"
        << "  open-framegen --export-profile <name>\n"
        << "  open-framegen --check-update | --update\n"
        << "  open-framegen --window-title \"Game\" --target-fps 120 [--quality auto|quality|balanced|performance]\n"
        << "  open-framegen --window-id <id> --target-fps auto [--show-fps]\n\n"
        << "Options:\n"
        << "  --probe                 Inspect Metal GPU devices, UMA memory, and shader pipeline\n"
        << "  --check                 Run CPU, timer, display, Metal GPU, and pipeline timing checks\n"
        << "  --list-windows          List visible macOS windows, PIDs, and dimensions\n"
        << "  --list-profiles         List saved user profiles and bundled community profiles\n"
        << "  --export-profile <name> Print a saved profile formatted for community profile PRs\n"
        << "  --check-update          Check GitHub Releases for a newer version\n"
        << "  --update                Download, SHA-256 verify, and apply the latest release\n"
        << "  --window-title <substr> Case-insensitive window title or app name match\n"
        << "  --window-id <id>        Explicit macOS CGWindowID\n"
        << "  --target-fps <hz|auto>  Target output FPS (e.g. 120, 144, 2x, or auto)\n"
        << "  --multiplier <m>        Multiplier relative to input FPS (e.g. 2.0, 2.5)\n"
        << "  --backend <mode>        Motion backend: auto (default) or metal\n"
        << "  --quality <preset>      Shader/flow preset: auto (default), quality, balanced, or performance\n"
        << "  --adapter <idx|name>    Metal GPU selection: auto (default), index, or name substring\n"
        << "  --hud <mode>            HUD protection: standard (default), strong, or off\n"
        << "  --allow-tearing         Disable CAMetalLayer display sync when supported\n"
        << "  --show-fps              Draw compact on-screen FPS / backend / frame-time HUD\n"
        << "  --profile <name>        Load saved or community profile\n"
        << "  --profile-gpu           Collect per-frame GPU pass timings\n"
        << "  --max-seconds <sec>     Automatically stop after <sec> seconds\n"
        << "  --no-foreground-gate    Keep overlay active when target window is not frontmost\n"
        << "  --version, -v           Print version and exit\n";
}

} // namespace

int main(int argc, char** argv) {
    ofg::AppConfig cfg{};
    bool probe = false;
    bool run_check = false;
    bool list_windows = false;
    bool list_profiles = false;
    bool check_update = false;
    bool apply_update = false;
    bool allow_tearing = false;
    bool show_fps_overlay = false;
    bool no_fg_gate = false;
    bool profile_gpu = false;
    double max_seconds = 0.0;
    std::string window_title_substr;
    std::string profile_name;
    std::string export_profile_name;
    uint32_t explicit_window_id = 0;
    bool explicit_rate = false;

    try {
        const auto settings = ofg::load_user_settings(ofg::default_settings_path());
        const auto community = ofg::load_community_profiles(ofg::default_community_profiles_dir());
        const auto all_profiles = ofg::merged_profiles(settings, community);

        for (int i = 1; i < argc; ++i) {
            if (std::string(argv[i]) == "--profile" && i + 1 < argc) {
                profile_name = argv[++i];
            }
        }
        if (!profile_name.empty()) {
            const ofg::WindowProfile* matched = ofg::find_profile_by_query(all_profiles, profile_name);
            if (!matched) {
                std::cerr << "Saved or community profile \"" << profile_name << "\" not found.\n";
                return 1;
            }
            window_title_substr = !matched->window_filter.empty() ? matched->window_filter : matched->exe_name;
            ofg::parse_target_fps_mode(matched->target_fps_mode, cfg.rate);
            explicit_rate = true;
            cfg.rate.vrr_ceiling_clamp = matched->vrr_clamp;
            allow_tearing = matched->allow_tearing;
            show_fps_overlay = matched->show_fps_overlay;
            ofg::parse_quality_preset(matched->quality, cfg.quality);
            parse_adapter_arg(settings.adapter, cfg.adapter_index, cfg.adapter_filter);
            cfg.shader = ofg::resolve_shader_params(matched->hud_strength, matched->shader_params);
        }

        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--help" || arg == "-h") {
                print_help();
                return 0;
            } else if (arg == "--version" || arg == "-v") {
                std::cout << "open-framegen " << OFG_VERSION_STRING << "\n";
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
                export_profile_name = argv[++i];
            } else if (arg == "--check-update") {
                check_update = true;
            } else if (arg == "--update") {
                apply_update = true;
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
            } else if (arg == "--profile-gpu") {
                profile_gpu = true;
            } else if (arg == "--max-seconds" && i + 1 < argc) {
                max_seconds = std::stod(argv[++i]);
                if (max_seconds < 0.0) throw std::runtime_error("Invalid --max-seconds");
            } else if (arg == "--window-title" && i + 1 < argc) {
                window_title_substr = argv[++i];
            } else if (arg == "--window-id" && i + 1 < argc) {
                explicit_window_id = static_cast<uint32_t>(std::stoul(argv[++i], nullptr, 0));
            } else if (arg == "--target-fps" && i + 1 < argc) {
                const std::string v = argv[++i];
                if (!ofg::parse_target_fps_mode(v, cfg.rate)) {
                    throw std::runtime_error("Invalid --target-fps value: " + v);
                }
                explicit_rate = true;
            } else if (arg == "--multiplier" && i + 1 < argc) {
                double mult = std::stod(argv[++i]);
                if (mult < 1.1 || mult > 8.0) throw std::runtime_error("Invalid --multiplier");
                cfg.rate.auto_display_hz = false;
                cfg.rate.multiplier = mult;
                explicit_rate = true;
            } else if (arg == "--backend" && i + 1 < argc) {
                const std::string b = argv[++i];
                if (b == "auto" || b == "metal") cfg.backend = ofg::BackendKind::Metal;
                else throw std::runtime_error("Invalid --backend for macOS (expected auto or metal): " + b);
            } else if (arg == "--quality" && i + 1 < argc) {
                const std::string q = argv[++i];
                if (!ofg::parse_quality_preset(q, cfg.quality)) {
                    throw std::runtime_error("Invalid --quality value: " + q);
                }
            } else if (arg == "--adapter" && i + 1 < argc) {
                parse_adapter_arg(argv[++i], cfg.adapter_index, cfg.adapter_filter);
            } else if (arg == "--hud" && i + 1 < argc) {
                const std::string h = argv[++i];
                if (h == "strong") {
                    cfg.shader.hud_diff_thresh = 0.025f;
                    cfg.shader.hud_edge_thresh = 0.08f;
                } else if (h == "off") {
                    cfg.shader.hud_diff_thresh = 0.0f;
                    cfg.shader.hud_edge_thresh = 999.0f;
                } else if (h == "standard") {
                    cfg.shader = ofg::ShaderParamsConfig{};
                } else {
                    throw std::runtime_error("Invalid --hud value: " + h);
                }
            } else {
                throw std::runtime_error("Unknown or incomplete argument: " + arg);
            }
        }

        if (list_windows) {
            const auto windows = ofg::enumerate_macos_windows();
            std::cout << "Capturable macOS windows (" << windows.size() << "):\n";
            for (const auto& w : windows) {
                std::cout << "  ID=" << w.window_id
                          << " [" << w.width << "x" << w.height
                          << " | " << w.exe_name;
                if (w.is_borderless_fullscreen) std::cout << " | BorderlessFS";
                std::cout << "] " << w.title << "\n";
            }
            return 0;
        }

        if (list_profiles) {
            std::cout << "Available profiles (" << all_profiles.size() << "):\n";
            for (const auto& p : all_profiles) {
                std::cout << "  [" << (p.is_community ? "Community" : "User") << "] "
                          << p.name << " (filter=\"" << p.window_filter << "\""
                          << ", target=" << p.target_fps_mode
                          << ", quality=" << p.quality << ")\n";
            }
            return 0;
        }

        if (!export_profile_name.empty()) {
            const ofg::WindowProfile* matched = ofg::find_profile_by_query(all_profiles, export_profile_name);
            if (!matched) {
                std::cerr << "Profile \"" << export_profile_name << "\" not found.\n";
                return 1;
            }
            std::string gpu_name;
            try {
                ofg::MetalContext ctx(cfg.adapter_index, cfg.adapter_filter);
                gpu_name = ctx.adapter_info().name;
            } catch (...) {
            }
            std::cout << ofg::export_profile_json(*matched, gpu_name);
            return 0;
        }

        if (check_update || apply_update) {
            const auto res = ofg::check_for_updates(OFG_VERSION_STRING);
            if (!res.success) {
                std::cerr << "Update check failed: " << res.error << "\n";
                return 1;
            }
            std::cout << "Current version: v" << res.current_version << "\n"
                      << "Latest release:  v" << res.latest_version << "\n"
                      << "Release URL:     " << res.release_url << "\n";
            if (!res.update_available) {
                std::cout << "You are already running the latest release.\n";
                return 0;
            }
            std::cout << "Update available: v" << res.latest_version << "\n";
            if (apply_update) {
                const auto apply = ofg::download_and_apply_update(res, false);
                if (!apply.launched) {
                    std::cerr << "Update failed: " << apply.error << "\n";
                    return 1;
                }
                std::cout << apply.message << "\n";
            }
            return 0;
        }

        if (probe) {
            const auto adapters = ofg::enumerate_metal_adapters();
            std::cout << "Detected Metal GPU adapters (" << adapters.size() << "):\n";
            for (const auto& ad : adapters) {
                std::cout << "  [" << ad.index << "] " << ad.name
                          << " (" << ad.vendor
                          << ", MaxWorkingSet=" << ad.recommended_vram_mb << " MB"
                          << ", UMA=" << (ad.is_uma ? "yes" : "no")
                          << ", LowPower=" << (ad.is_low_power ? "yes" : "no") << ")\n";
            }
            ofg::MetalContext ctx(cfg.adapter_index, cfg.adapter_filter);
            const auto& info = ctx.adapter_info();
            std::cout << "Selected adapter: [" << info.adapter_index << "] " << info.name
                      << " (vendor=" << info.vendor
                      << ", MaxWorkingSet=" << info.recommended_vram_mb << " MB"
                      << ", UMA=" << (info.is_uma ? "yes" : "no") << ")\n";
            std::cout << "ScreenCaptureKit TCC permission: "
                      << (ofg::has_macos_screen_capture_permission() ? "granted" : "not granted") << "\n";

            ofg::MetalFrameInterpolator interp(ctx, cfg.shader, {}, cfg.backend, cfg.quality);
            interp.initialize(1920, 1080, false);
            std::cout << "Active motion backend: Metal | Active quality preset (1080p): "
                      << quality_label(interp.active_quality()) << "\n";
            std::cout << "Main display refresh rate: " << ofg::query_macos_display_hz() << " Hz\n";
            return 0;
        }

        if (run_check) {
            ofg::MacSystemCheckOptions opts{};
            opts.app_cfg = cfg;
            if (!explicit_rate) opts.app_cfg.rate.auto_display_hz = true;
            opts.run_pipeline_probe = true;
            const auto rep = ofg::run_macos_system_check(opts);
            std::cout << std::fixed << std::setprecision(2);
            std::cout << "Compatibility Check: " << ofg::macos_verdict_label(rep.overall) << "\n"
                      << "  [CPU]     " << ofg::macos_verdict_label(rep.cpu_verdict) << " | " << rep.cpu_name
                      << " (" << rep.logical_cores << " threads, max wake jitter=" << rep.timer_jitter_ms << " ms) - "
                      << rep.cpu_note << "\n"
                      << "  [Display] " << ofg::macos_verdict_label(rep.display_verdict) << " | " << rep.display_name
                      << " (" << rep.display_width << "x" << rep.display_height << " @ " << rep.display_hz << " Hz) - "
                      << rep.display_note << "\n"
                      << "  [GPU]     " << ofg::macos_verdict_label(rep.gpu_verdict) << " | " << rep.gpu_name
                      << " (" << rep.gpu_vendor << ", WorkingSet=" << rep.gpu_vram_mb << " MB, "
                      << (rep.gpu_is_uma ? "UMA" : "Discrete")
                      << ", ScreenCapture=" << (rep.screen_capture_permitted ? "granted" : "prompt/needed") << ") - "
                      << rep.gpu_note << "\n"
                      << "  [Engine]  " << ofg::macos_verdict_label(rep.pipeline_verdict) << " | "
                      << rep.active_backend << " (" << rep.active_quality << ")";
            if (rep.pipeline_tested) {
                std::cout << " @ " << rep.probe_width << "x" << rep.probe_height
                          << " -> analysis=" << rep.analysis_ms << " ms, warp=" << rep.warp_ms
                          << " ms, total=" << rep.cycle_ms << " ms (budget " << rep.frame_budget_ms << " ms)";
            }
            std::cout << " - " << rep.pipeline_note << "\n";
            return (rep.overall == ofg::MacCheckVerdict::Fail) ? 1 : 0;
        }

        uint32_t target_id = explicit_window_id;
        if (target_id == 0 && !window_title_substr.empty()) {
            ofg::MacWindowEntry entry{};
            if (ofg::find_macos_window_by_query(window_title_substr, entry)) {
                target_id = entry.window_id;
            }
        }
        if (target_id == 0) {
            if (!window_title_substr.empty()) {
                std::cerr << "No visible capturable macOS window matched \"" << window_title_substr << "\".\n";
                return 1;
            }
            print_help();
            return 0;
        }

        ofg::MacLiveSessionOptions sopts{};
        sopts.target_window_id = target_id;
        sopts.app_cfg = cfg;
        sopts.allow_tearing = allow_tearing;
        sopts.show_fps_overlay = show_fps_overlay;
        sopts.no_foreground_gate = no_fg_gate;
        sopts.profile_gpu = profile_gpu;
        sopts.max_seconds = max_seconds;

        std::cout << "Starting open-framegen macOS session (Ctrl+C to stop)..." << std::endl;
        ofg::MacLiveSessionStats stats{};
        std::string session_err;
        bool session_ok = false;

        @autoreleasepool {
            [NSApplication sharedApplication];
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
            [NSApp finishLaunching];

            std::thread worker([&]() {
                try {
                    stats = ofg::run_macos_live_session(sopts);
                    session_ok = true;
                } catch (const std::exception& ex) {
                    session_err = ex.what();
                }
                dispatch_async(dispatch_get_main_queue(), ^{
                    [NSApp stop:nil];
                    NSEvent* wakeup = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                                         location:NSZeroPoint
                                                    modifierFlags:0
                                                        timestamp:0
                                                     windowNumber:0
                                                          context:nil
                                                          subtype:0
                                                            data1:0
                                                            data2:0];
                    [NSApp postEvent:wakeup atStart:YES];
                });
            });

            [NSApp run];
            if (worker.joinable()) {
                worker.join();
            }
        }

        if (!session_ok) {
            throw std::runtime_error(session_err.empty() ? "macOS session failed" : session_err);
        }
        std::cout << std::fixed << std::setprecision(2)
                  << "Session exited (" << stats.exit_reason << "):\n"
                  << "  active_capture      = " << stats.active_capture << "\n"
                  << "  active_backend      = " << stats.active_backend << "\n"
                  << "  active_quality      = " << stats.active_quality << "\n"
                  << "  effective_target_hz = " << stats.effective_target_hz << "\n"
                  << "  captured_frames     = " << stats.captured_frames << "\n"
                  << "  presented_frames    = " << stats.presented_frames << "\n"
                  << "  synthesized_frames  = " << stats.synthesized_frames << "\n"
                  << "  dropped_frames      = " << stats.dropped_frames << "\n"
                  << "  present_dt p50/p95  = " << stats.p50_present_dt_ms << " / " << stats.p95_present_dt_ms << " ms\n"
                  << "  gpu analysis/warp   = " << stats.median_analysis_ms << " / " << stats.median_warp_ms << " ms\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
}
