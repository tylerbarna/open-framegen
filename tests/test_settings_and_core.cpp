#include "app/updater.h"
#include "app/user_settings.h"
#include "core/qpc_clock.h"
#include "gpu_test_harness.h"

#ifdef _WIN32
#include "app/live_session.h"
#include "app/window_finder.h"
#include "capture/dxgi_dup_capture.h"
#include <windows.h>
#endif

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

#define ASSERT_TRUE(cond, msg)                                                      \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::cerr << "FAIL (" << __LINE__ << "): " << (msg) << "\n";            \
            return 1;                                                               \
        }                                                                           \
    } while (0)

int main() {
    // 1. parse_target_fps_mode valid & invalid cases
    {
        ofg::TargetRateConfig r{};
        ASSERT_TRUE(ofg::parse_target_fps_mode("auto", r) && r.auto_display_hz && r.multiplier == 0.0, "auto");
        ASSERT_TRUE(ofg::parse_target_fps_mode("Auto (Display Hz)", r) && r.auto_display_hz, "Auto (Display Hz)");
        ASSERT_TRUE(ofg::parse_target_fps_mode("144", r) && !r.auto_display_hz && r.multiplier == 0.0 && std::abs(r.target_fps - 144.0) < 1e-6, "144");
        ASSERT_TRUE(ofg::parse_target_fps_mode("2x", r) && !r.auto_display_hz && std::abs(r.multiplier - 2.0) < 1e-6, "2x");
        ASSERT_TRUE(ofg::parse_target_fps_mode("2.5x (Input)", r) && std::abs(r.multiplier - 2.5) < 1e-6, "2.5x (Input)");

        // Invalid / trailing-garbage rejection
        ASSERT_TRUE(!ofg::parse_target_fps_mode("", r), "empty");
        ASSERT_TRUE(!ofg::parse_target_fps_mode("0x", r), "0x");
        ASSERT_TRUE(!ofg::parse_target_fps_mode("-5", r), "-5");
        ASSERT_TRUE(!ofg::parse_target_fps_mode("2abcx", r), "2abcx");
        ASSERT_TRUE(!ofg::parse_target_fps_mode("144abc", r), "144abc");
        ASSERT_TRUE(!ofg::parse_target_fps_mode("NaNx", r), "NaNx");
        ASSERT_TRUE(!ofg::parse_target_fps_mode("my_auto_game", r), "my_auto_game");

        ofg::QualityPreset qp = ofg::QualityPreset::Auto;
        ASSERT_TRUE(ofg::parse_quality_preset("auto", qp) && qp == ofg::QualityPreset::Auto, "quality auto");
        ASSERT_TRUE(ofg::parse_quality_preset("Auto (GPU-Matched)", qp) && qp == ofg::QualityPreset::Auto, "quality auto label");
        ASSERT_TRUE(ofg::parse_quality_preset("quality", qp) && qp == ofg::QualityPreset::Quality, "quality high");
        ASSERT_TRUE(ofg::parse_quality_preset("balanced", qp) && qp == ofg::QualityPreset::Balanced, "quality balanced");
        ASSERT_TRUE(ofg::parse_quality_preset("performance", qp) && qp == ofg::QualityPreset::Performance, "quality performance");
        ASSERT_TRUE(!ofg::parse_quality_preset("ultra_bogus", qp), "quality bogus");
    }

    // 2. UserSettings JSON round-trip with escaped characters, exe_name, & profiles
    {
        std::filesystem::path p = std::filesystem::temp_directory_path() / "ofg_test_settings_roundtrip.json";
        std::error_code ec;
        std::filesystem::remove(p, ec);

        ofg::UserSettings s{};
        ASSERT_TRUE(s.target_fps_mode == "auto" && s.window_filter.empty() && s.allowed_anticheat_games.empty(),
                    "default settings allow no anti-cheat games");
        s.window_filter = "Game \"Alpha\" \\ Test";
        s.target_fps_mode = "2.5x";
        s.backend = "hlsl";
        s.quality = "balanced";
        s.adapter = "Sample GPU Adapter";
        s.hud_strength = "strong";
        s.vrr_clamp = true;
        s.allow_tearing = true;
        s.auto_attach = true;
        s.auto_detect_games = false;
        ASSERT_TRUE(ofg::add_allowed_anticheat_game(s, "GenshinImpact.exe"), "add valid anti-cheat game");
        ASSERT_TRUE(ofg::add_allowed_anticheat_game(s, "GENSHINIMPACT.EXE") && s.allowed_anticheat_games.size() == 1,
                    "deduplicate anti-cheat game case-insensitively");
        ASSERT_TRUE(!ofg::add_allowed_anticheat_game(s, ""), "reject empty anti-cheat exe");
        ASSERT_TRUE(!ofg::add_allowed_anticheat_game(s, "*"), "reject wildcard anti-cheat exe");
        ASSERT_TRUE(!ofg::add_allowed_anticheat_game(s, "*.exe"), "reject *.exe anti-cheat pattern");
        ASSERT_TRUE(!ofg::add_allowed_anticheat_game(s, "C:\\Games\\GenshinImpact.exe"), "reject path in anti-cheat exe");
        ASSERT_TRUE(!ofg::add_allowed_anticheat_game(s, "Genshin Impact"), "reject non-exe title in anti-cheat allowlist");
        s.show_fps_overlay = true;
        s.start_minimized = true;
        s.check_updates_on_startup = true;
        s.auto_install_updates = true;
        s.last_auto_update_version = "0.9.1";

        ofg::WindowProfile p1{};
        p1.name = "Short";
        p1.window_filter = "Sample";
        p1.target_fps_mode = "144";
        p1.backend = "nvof";
        ofg::upsert_profile(s, p1);

        ofg::WindowProfile p2{};
        p2.name = "Specific";
        p2.window_filter = "Sample Game";
        p2.exe_name = "sample_game.exe";
        p2.target_fps_mode = "165";
        p2.backend = "auto";
        p2.quality = "performance";
        p2.show_fps_overlay = true;
        ofg::upsert_profile(s, p2);

        ASSERT_TRUE(ofg::save_user_settings(p, s), "save_user_settings");
        ofg::UserSettings loaded = ofg::load_user_settings(p);
        std::filesystem::remove(p, ec);

        ASSERT_TRUE(loaded.window_filter == s.window_filter, "escaped window_filter roundtrip");
        ASSERT_TRUE(loaded.target_fps_mode == "2.5x", "target_fps_mode roundtrip");
        ASSERT_TRUE(loaded.quality == "balanced", "quality roundtrip");
        ASSERT_TRUE(loaded.adapter == "Sample GPU Adapter", "adapter roundtrip");
        ASSERT_TRUE(loaded.vrr_clamp && loaded.allow_tearing && loaded.auto_attach && !loaded.auto_detect_games, "bool flags roundtrip");
        ASSERT_TRUE(loaded.allowed_anticheat_games.size() == 1 && loaded.allowed_anticheat_games[0] == "genshinimpact.exe",
                    "per-game anti-cheat allowlist roundtrip");
        ASSERT_TRUE(ofg::is_anticheat_game_allowed(loaded, "GenshinImpact.exe") &&
                    ofg::is_anticheat_game_allowed(loaded, L"GENSHINIMPACT.EXE"),
                    "per-game anti-cheat allowlist matches allowed exe");
        ASSERT_TRUE(!ofg::is_anticheat_game_allowed(loaded, "VALORANT-Win64-Shipping.exe"),
                    "per-game anti-cheat allowlist does not allow unrelated games");
        ASSERT_TRUE(ofg::remove_allowed_anticheat_game(loaded, "GENSHINIMPACT.EXE") &&
                    loaded.allowed_anticheat_games.empty(),
                    "remove_allowed_anticheat_game removes normalized entry");
        ASSERT_TRUE(ofg::add_allowed_anticheat_game(loaded, "GenshinImpact.exe"), "restore allowed game for remaining assertions");
        ASSERT_TRUE(loaded.show_fps_overlay && loaded.start_minimized && loaded.check_updates_on_startup, "hud/minimized/updates flags roundtrip");
        ASSERT_TRUE(loaded.auto_install_updates && loaded.last_auto_update_version == "0.9.1", "automatic update settings roundtrip");
        ASSERT_TRUE(!ofg::UserSettings{}.check_updates_on_startup && !ofg::UserSettings{}.auto_install_updates,
                    "no network access unless the user opts in");
        ASSERT_TRUE(loaded.profiles.size() == 2, "profiles count");

        const auto* matched = ofg::find_matching_profile(loaded, "Sample Game - DX11");
        ASSERT_TRUE(matched != nullptr && matched->name == "Specific" && matched->quality == "performance", "longest-match profile");

        // Exact exe_name match takes priority even if title differs
        const auto* matched_exe = ofg::find_matching_profile(loaded, "Unrelated Window Title", "SAMPLE_GAME.EXE");
        ASSERT_TRUE(matched_exe != nullptr && matched_exe->name == "Specific", "exe_name priority match");

        // Export & re-parse community JSON
        const std::string exported = ofg::export_profile_json(*matched_exe, "Reference GPU", "2560x1440", 60);
        ofg::WindowProfile reparsed{};
        ASSERT_TRUE(ofg::parse_profile_json(exported, reparsed), "parse exported profile");
        ASSERT_TRUE(reparsed.name == "Specific" && reparsed.exe_name == "sample_game.exe", "exported profile roundtrip");
        ASSERT_TRUE(exported.find("\"resolution\": \"2560x1440\"") != std::string::npos, "explicit resolution exported");
        ASSERT_TRUE(exported.find("\"source_fps\": 60") != std::string::npos, "explicit source_fps exported");

        const std::string exported_default = ofg::export_profile_json(*matched_exe, "Reference GPU");
        ASSERT_TRUE(exported_default.find("\"resolution\": \"1920x1080\"") == std::string::npos, "no misleading hardcoded 1920x1080");
        ASSERT_TRUE(exported_default.find("\"source_fps\": 0") != std::string::npos, "unset source_fps defaults to 0");

        ASSERT_TRUE(ofg::find_profile_by_query(loaded.profiles, "SAMPLE_GAME.EXE") != nullptr, "find_profile_by_query matches exe_name");
        ASSERT_TRUE(ofg::find_profile_by_query(loaded.profiles, "specific") != nullptr, "find_profile_by_query matches name");

        // Invalid target_fps_mode on disk falls back safely to auto, and legacy blanket / wildcard anti-cheat keys are ignored
        {
            std::filesystem::path bad_p = std::filesystem::temp_directory_path() / "ofg_test_bad_fps.json";
            {
                std::ofstream ofs(bad_p, std::ios::trunc);
                ofs << R"({"target_fps_mode":"not_a_rate","window_filter":"MyGame","allow_anticheat_attach":true,"allowed_anticheat_games":["*","C:\\evil.exe","YuanShen.exe"]})";
            }
            const ofg::UserSettings sanitized = ofg::load_user_settings(bad_p);
            std::filesystem::remove(bad_p, ec);
            ASSERT_TRUE(sanitized.target_fps_mode == "auto", "invalid target_fps_mode on disk resets to auto");
            ASSERT_TRUE(sanitized.allowed_anticheat_games.size() == 1 && sanitized.allowed_anticheat_games[0] == "yuanshen.exe",
                        "wildcard/path entries rejected and legacy blanket flag ignored");
            ASSERT_TRUE(!ofg::is_anticheat_game_allowed(sanitized, "VALORANT-Win64-Shipping.exe") &&
                        !ofg::is_anticheat_game_allowed(sanitized, "GenshinImpact.exe") &&
                        ofg::is_anticheat_game_allowed(sanitized, "YuanShen.exe"),
                        "per-game allowlist enforces exact executable match");
        }

        ASSERT_TRUE(ofg::remove_profile(loaded, "Specific"), "remove_profile");
        ASSERT_TRUE(loaded.profiles.size() == 1, "profiles count after remove");
    }

    // 2b. Community profiles loading, template exclusion, and user-override precedence
    {
        const auto comm_dir = ofg::default_community_profiles_dir();
        const auto comm = ofg::load_community_profiles(comm_dir);
        ASSERT_TRUE(!comm.empty(), "community profiles loaded");
        bool saw_test_target = false;
        bool saw_template = false;
        for (const auto& cp : comm) {
            ASSERT_TRUE(cp.is_community, "community flag set");
            if (cp.exe_name == "ofg-test-target.exe") saw_test_target = true;
            if (cp.name == "Example Game") saw_template = true;
        }
        ASSERT_TRUE(saw_test_target, "bundled ofg-test-target community profile loaded");
        ASSERT_TRUE(!saw_template, "_template.json excluded at runtime");

        ofg::UserSettings u{};
        ofg::WindowProfile override_p{};
        override_p.name = "My Custom Test Target";
        override_p.window_filter = "ofg-test-target-window";
        override_p.exe_name = "ofg-test-target.exe";
        override_p.target_fps_mode = "240";
        ofg::upsert_profile(u, override_p);
        const auto merged = ofg::merged_profiles(u, comm);
        const auto* m = ofg::find_matching_profile_in_list(merged, "ofg-test-target-window", "ofg-test-target.exe");
        ASSERT_TRUE(m != nullptr && !m->is_community && m->target_fps_mode == "240", "user profile overrides community profile");

        // Community profile JSON cannot grant anti-cheat opt-in for new users
        ofg::WindowProfile ac_comm{};
        const std::string crafted_comm = R"({"name":"Protected","window_filter":"Genshin Impact","exe_name":"GenshinImpact.exe","allow_anticheat":true,"allowed_anticheat_games":["genshinimpact.exe"]})";
        ASSERT_TRUE(ofg::parse_profile_json(crafted_comm, ac_comm), "community profile with disallowed keys parses");
        ofg::UserSettings clean_user{};
        ofg::apply_profile_to_settings(clean_user, ac_comm);
        ASSERT_TRUE(clean_user.allowed_anticheat_games.empty() &&
                    !ofg::is_anticheat_game_allowed(clean_user, "GenshinImpact.exe"),
                    "community profile never grants anti-cheat opt-in");
    }

#ifdef _WIN32
    // 3. LiveSessionController::reset resets public counters
    {
        ofg::LiveSessionController ctrl;
        ctrl.captured_frames.store(42);
        ctrl.presented_frames.store(100);
        ctrl.synthesized_frames.store(58);
        ctrl.dropped_frames.store(3);
        ctrl.effective_target_hz.store(144.0);
        ctrl.recent_present_dt_ms.store(6.94);
        ctrl.overlay_paused.store(true);
        ctrl.reset();
        ASSERT_TRUE(ctrl.captured_frames.load() == 0, "reset captured_frames");
        ASSERT_TRUE(ctrl.presented_frames.load() == 0, "reset presented_frames");
        ASSERT_TRUE(ctrl.synthesized_frames.load() == 0, "reset synthesized_frames");
        ASSERT_TRUE(ctrl.dropped_frames.load() == 0, "reset dropped_frames");
        ASSERT_TRUE(ctrl.effective_target_hz.load() == 0.0, "reset effective_target_hz");
        ASSERT_TRUE(ctrl.recent_present_dt_ms.load() == 0.0, "reset recent_present_dt_ms");
        ASSERT_TRUE(!ctrl.overlay_paused.load(), "reset overlay_paused");
    }
#endif

    // 4. QpcClock monotonicity, >55 ms wait (10-19 FPS support), and interruptible early wake
    {
        ofg::QpcClock clk;
        uint64_t t0 = clk.now_us();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        uint64_t t1 = clk.now_us();
        ASSERT_TRUE(t1 >= t0, "QpcClock monotonic");

        // Ensure waits > 51.25 ms are not truncated (supports 10-19 FPS input cadence)
        const uint64_t before_long = clk.now_us();
        clk.sleep_until_us(before_long + 65000ULL);
        const uint64_t after_long = clk.now_us();
        ASSERT_TRUE(after_long >= before_long + 62000ULL, "QpcClock >55 ms wait not truncated");

        // Ensure sleep_until_us_interruptible breaks early on signaled WakeSignal
        ofg::WakeSignal wake_sig;
        std::thread setter([&wake_sig]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            wake_sig.signal();
        });
        const void* wakes[1] = {wake_sig.native_handle()};
        const uint64_t before_int = clk.now_us();
        auto res = clk.sleep_until_us_interruptible(before_int + 150000ULL, wakes, 1);
        const uint64_t after_int = clk.now_us();
        setter.join();
        ASSERT_TRUE(res.reason == ofg::SleepWakeReason::WakeHandleSignaled && res.wake_index == 0,
                    "sleep_until_us_interruptible wake reason");
        ASSERT_TRUE(after_int < before_int + 100000ULL, "sleep_until_us_interruptible exited early");

        // Short (<1.5ms) interruptible wait must not oversleep by a full 1ms+ poll quantum
        ofg::WakeSignal idle_sig;
        const void* idle_wakes[1] = {idle_sig.native_handle()};
        const uint64_t before_short = clk.now_us();
        auto short_res = clk.sleep_until_us_interruptible(before_short + 800ULL, idle_wakes, 1);
        const uint64_t after_short = clk.now_us();
        ASSERT_TRUE(short_res.reason == ofg::SleepWakeReason::DeadlineReached, "short interruptible wait deadline");
        ASSERT_TRUE(after_short >= before_short + 750ULL && after_short < before_short + 5000ULL,
                    "short interruptible wait bounded without 1ms poll overshoot");

        // Pre-signaled WakeSignal (e.g., stop requested before wait loop begins) exits immediately
        ofg::WakeSignal pre_sig;
        ofg::WakeSignal other_sig;
        pre_sig.signal();
        const void* pre_wakes[2] = {other_sig.native_handle(), pre_sig.native_handle()};
        const uint64_t before_pre = clk.now_us();
        auto pre_res = clk.sleep_until_us_interruptible(before_pre + 500000ULL, pre_wakes, 2);
        const uint64_t after_pre = clk.now_us();
        ASSERT_TRUE(pre_res.reason == ofg::SleepWakeReason::WakeHandleSignaled && pre_res.wake_index == 1,
                    "pre-signaled wake handle returned immediately");
        ASSERT_TRUE(after_pre < before_pre + 50000ULL, "pre-signaled wait did not stall");
    }

    // 5. FrameInterpolator::reset_temporal_state resets frame_count without reallocating
    {
        ofg_test::GpuTestSession gpu(true);
        gpu.initialize(64, 64);
        auto in_tex = gpu.create_input(64, 64);
        gpu.push_frame(in_tex);
        gpu.push_frame(in_tex);
        ASSERT_TRUE(gpu.interp.frame_count() == 2, "frame_count before reset");
        gpu.interp.reset_temporal_state();
        ASSERT_TRUE(gpu.interp.frame_count() == 0, "frame_count after reset_temporal_state");
    }

#ifdef _WIN32
    // 6. DxgiDupCapture PSBlit conversion from R16G16B16A16_FLOAT (scRGB HDR) & R10G10B10A2_UNORM -> B8G8R8A8_UNORM
    {
        ofg::D3D11Context ctx(true);
        constexpr uint32_t kW = 16;
        constexpr uint32_t kH = 16;

        D3D11_TEXTURE2D_DESC dst_desc{};
        dst_desc.Width = kW;
        dst_desc.Height = kH;
        dst_desc.MipLevels = 1;
        dst_desc.ArraySize = 1;
        dst_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        dst_desc.SampleDesc.Count = 1;
        dst_desc.Usage = D3D11_USAGE_DEFAULT;
        dst_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        D3D11_TEXTURE2D_DESC stg_desc = dst_desc;
        stg_desc.Usage = D3D11_USAGE_STAGING;
        stg_desc.BindFlags = 0;
        stg_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

        Microsoft::WRL::ComPtr<ID3D11Texture2D> dst_tex;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> stg_tex;
        ASSERT_TRUE(SUCCEEDED(ctx.device()->CreateTexture2D(&dst_desc, nullptr, &dst_tex)), "CreateTexture2D dst");
        ASSERT_TRUE(SUCCEEDED(ctx.device()->CreateTexture2D(&stg_desc, nullptr, &stg_tex)), "CreateTexture2D stg");

        // 6a. R16G16B16A16_FLOAT (R=1.0=0x3C00, G=0.25=0x3400, B=0.0=0x0000, A=1.0=0x3C00)
        std::vector<uint16_t> hdr_pixels(static_cast<size_t>(kW) * kH * 4u, 0u);
        for (size_t i = 0; i < hdr_pixels.size(); i += 4) {
            hdr_pixels[i + 0] = 0x3C00u; // R = 1.0
            hdr_pixels[i + 1] = 0x3400u; // G = 0.25
            hdr_pixels[i + 2] = 0x0000u; // B = 0.0
            hdr_pixels[i + 3] = 0x3C00u; // A = 1.0
        }
        D3D11_TEXTURE2D_DESC hdr_desc = dst_desc;
        hdr_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        hdr_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA hdr_init{hdr_pixels.data(), kW * 8u, 0u};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> hdr_tex;
        ASSERT_TRUE(SUCCEEDED(ctx.device()->CreateTexture2D(&hdr_desc, &hdr_init, &hdr_tex)), "CreateTexture2D hdr");
        ASSERT_TRUE(ofg::DxgiDupCapture::convert_surface_for_test(ctx.device(), ctx.context(), hdr_tex.Get(), dst_tex.Get()),
                    "PSBlit R16G16B16A16_FLOAT");

        ctx.context()->CopyResource(stg_tex.Get(), dst_tex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        ASSERT_TRUE(SUCCEEDED(ctx.context()->Map(stg_tex.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Map hdr stg");
        const uint8_t* p = static_cast<const uint8_t*>(mapped.pData);
        const uint8_t b0 = p[0], g0 = p[1], r0 = p[2], a0 = p[3];
        ctx.context()->Unmap(stg_tex.Get(), 0);
        ASSERT_TRUE(b0 <= 2 && g0 >= 125 && g0 <= 145 && r0 >= 253 && a0 == 255, "R16G16B16A16_FLOAT converted pixel values");

        // 6b. R10G10B10A2_UNORM (R=1.0=1023, G=0.5=512, B=0.0=0, A=1.0=3)
        const uint32_t packed_10 = (3u << 30) | (0u << 20) | (512u << 10) | 1023u;
        std::vector<uint32_t> p10(static_cast<size_t>(kW) * kH, packed_10);
        D3D11_TEXTURE2D_DESC p10_desc = dst_desc;
        p10_desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
        p10_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA p10_init{p10.data(), kW * 4u, 0u};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> p10_tex;
        ASSERT_TRUE(SUCCEEDED(ctx.device()->CreateTexture2D(&p10_desc, &p10_init, &p10_tex)), "CreateTexture2D r10g10b10a2");
        ASSERT_TRUE(ofg::DxgiDupCapture::convert_surface_for_test(ctx.device(), ctx.context(), p10_tex.Get(), dst_tex.Get()),
                    "PSBlit R10G10B10A2_UNORM");

        ctx.context()->CopyResource(stg_tex.Get(), dst_tex.Get());
        ASSERT_TRUE(SUCCEEDED(ctx.context()->Map(stg_tex.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Map p10 stg");
        p = static_cast<const uint8_t*>(mapped.pData);
        const uint8_t b1 = p[0], g1 = p[1], r1 = p[2], a1 = p[3];
        ctx.context()->Unmap(stg_tex.Get(), 0);
        ASSERT_TRUE(b1 <= 2 && g1 >= 124 && g1 <= 132 && r1 >= 253 && a1 == 255, "R10G10B10A2_UNORM converted pixel values");
    }

    // 7. Hardware adapter enumeration, vendor classification & explicit adapter error handling
    {
        auto adapters = ofg::enumerate_hardware_adapters();
        ASSERT_TRUE(std::string(ofg::vendor_name_from_id(0x10DEu)) == "NVIDIA", "NVIDIA vendor name");
        ASSERT_TRUE(std::string(ofg::vendor_name_from_id(0x1002u)) == "AMD", "AMD vendor name");
        ASSERT_TRUE(std::string(ofg::vendor_name_from_id(0x8086u)) == "Intel", "Intel vendor name");
        for (const auto& ad : adapters) {
            ASSERT_TRUE(!ad.description.empty(), "adapter description non-empty");
        }

        bool idx_threw = false;
        try {
            ofg::D3D11Context bad_idx(false, 999, {});
        } catch (const std::runtime_error&) {
            idx_threw = true;
        }
        ASSERT_TRUE(idx_threw, "explicit invalid adapter_index throws");

        bool filter_threw = false;
        try {
            ofg::D3D11Context bad_filter(false, -1, "__nonexistent_adapter_name__");
        } catch (const std::runtime_error&) {
            filter_threw = true;
        }
        ASSERT_TRUE(filter_threw, "explicit unmatched adapter_filter throws");
    }

    // 8. Window exclusion rules & Toolhelp32 enumeration
    {
        ASSERT_TRUE(ofg::is_excluded_non_game_window(nullptr, L"chrome.exe"), "chrome excluded");
        ASSERT_TRUE(ofg::is_excluded_non_game_window(nullptr, L"EXPLORER.EXE"), "explorer excluded case-insensitive");
        ASSERT_TRUE(ofg::is_excluded_non_game_window(nullptr, L"mstsc.exe"), "mstsc excluded");
        ASSERT_TRUE(ofg::is_excluded_non_game_window(nullptr, L"NVIDIA Overlay.exe"), "NVIDIA Overlay excluded");
        ASSERT_TRUE(ofg::is_excluded_non_game_window(nullptr, L"SteelSeriesGGClient.exe"), "SteelSeriesGGClient excluded");
        ASSERT_TRUE(ofg::is_excluded_non_game_window(nullptr, L"Code.exe"), "VS Code excluded");
        ASSERT_TRUE(ofg::is_excluded_non_game_window(nullptr, L"powerpnt.exe"), "powerpnt excluded");
        ASSERT_TRUE(ofg::is_excluded_non_game_window(nullptr, L"XboxPcApp.exe"), "XboxPcApp excluded");
        ASSERT_TRUE(ofg::is_excluded_non_game_window(nullptr, L"vlc.exe"), "vlc excluded");
        ASSERT_TRUE(ofg::is_excluded_non_game_window(nullptr, L"Discord.exe"), "Discord excluded");
        ASSERT_TRUE(!ofg::is_excluded_non_game_window(nullptr, L"ofg-test-target.exe"), "test target not excluded");
        const auto wins = ofg::enumerate_capturable_windows();
        (void)wins;

        // Candidate filtering & ranking: exclude desktop/overlay/browser windows and avoid blind index-0 selection
        std::vector<ofg::WindowEntry> raw_cands;
        raw_cands.push_back(ofg::WindowEntry{nullptr, 1, L"explorer.exe", L"Program Manager", {0, 0, 1920, 1080}, true});
        raw_cands.push_back(ofg::WindowEntry{nullptr, 2, L"NVIDIA Overlay.exe", L"NVIDIA GeForce Overlay", {0, 0, 1920, 1080}, true});
        raw_cands.push_back(ofg::WindowEntry{nullptr, 3, L"OpenFrameGen.exe", L"OpenFrameGen", {0, 0, 580, 564}, false});
        raw_cands.push_back(ofg::WindowEntry{nullptr, 4, L"chrome.exe", L"Browser Tab", {0, 0, 1280, 720}, false});
        raw_cands.push_back(ofg::WindowEntry{nullptr, 5, L"notepad.exe", L"Untitled - Notepad", {0, 0, 800, 600}, false});

        const auto no_game_sel = ofg::filter_and_rank_window_candidates(raw_cands, {L"eldenring.exe"});
        ASSERT_TRUE(no_game_sel.candidates.size() == 1 && no_game_sel.candidates[0].exe_name == L"notepad.exe",
                    "excluded desktop/overlay/self/browser windows filtered out");
        ASSERT_TRUE(no_game_sel.recommended_index == -1,
                    "unregistered non-game window is not blindly auto-selected");

        raw_cands.push_back(ofg::WindowEntry{nullptr, 6, L"eldenring.exe", L"ELDEN RING", {0, 0, 2560, 1440}, true});
        const auto game_sel = ofg::filter_and_rank_window_candidates(raw_cands, {L"eldenring.exe"});
        ASSERT_TRUE(game_sel.candidates.size() == 2, "both non-excluded candidates retained");
        ASSERT_TRUE(game_sel.recommended_index == 0 && game_sel.candidates[0].exe_name == L"eldenring.exe",
                    "registered/borderless game ranked first and recommended");

        raw_cands.push_back(ofg::WindowEntry{nullptr, 7, L"profile_game.exe", L"Profile Game", {0, 0, 1280, 720}, false});
        const auto prof_sel = ofg::filter_and_rank_window_candidates(
            raw_cands,
            {L"eldenring.exe"},
            [](const ofg::WindowEntry& w) { return w.exe_name == L"profile_game.exe"; });
        ASSERT_TRUE(prof_sel.recommended_index == 0 && prof_sel.candidates[0].exe_name == L"profile_game.exe",
                    "matched profile outranks registered game");

        const auto pref_sel = ofg::filter_and_rank_window_candidates(raw_cands, {L"eldenring.exe"}, {}, L"Notepad");
        ASSERT_TRUE(pref_sel.recommended_index == 0 && pref_sel.candidates[0].exe_name == L"notepad.exe",
                    "explicit preferred_filter promotes matching candidate");

        // Anti-cheat detection & default attach blocking
        {
            const ofg::WindowEntry val{nullptr, 10, L"VALORANT-Win64-Shipping.exe", L"VALORANT  ", {0, 0, 2560, 1440}, true};
            const auto ac_val = ofg::detect_anticheat_game(val, {});
            ASSERT_TRUE(ac_val.detected && ac_val.anticheat_name == "Riot Vanguard", "Valorant detected as Riot Vanguard");

            const ofg::WindowEntry fn{nullptr, 11, L"FortniteClient-Win64-Shipping.exe", L"Fortnite  ", {0, 0, 1920, 1080}, true};
            const auto ac_fn = ofg::detect_anticheat_game(fn, {});
            ASSERT_TRUE(ac_fn.detected && ac_fn.anticheat_name == "Easy Anti-Cheat", "Fortnite detected as Easy Anti-Cheat");

            const ofg::WindowEntry cod{nullptr, 12, L"cod.exe", L"Call of Duty", {0, 0, 1920, 1080}, true};
            ASSERT_TRUE(ofg::detect_anticheat_game(cod, {}).detected, "Call of Duty detected");

            const ofg::WindowEntry apex{nullptr, 13, L"r5apex.exe", L"Apex Legends", {0, 0, 1920, 1080}, true};
            ASSERT_TRUE(ofg::detect_anticheat_game(apex, {}).detected, "Apex Legends detected");

            const ofg::WindowEntry r6{nullptr, 14, L"RainbowSix.exe", L"Rainbow Six", {0, 0, 1920, 1080}, true};
            ASSERT_TRUE(ofg::detect_anticheat_game(r6, {}).detected, "Rainbow Six detected");

            const ofg::WindowEntry hd2{nullptr, 15, L"helldivers2.exe", L"HELLDIVERS 2", {0, 0, 1920, 1080}, true};
            ASSERT_TRUE(ofg::detect_anticheat_game(hd2, {}).detected, "Helldivers 2 detected");

            const ofg::WindowEntry genshin{nullptr, 25, L"GenshinImpact.exe", L"Genshin Impact", {0, 0, 2560, 1440}, true};
            const auto ac_genshin = ofg::detect_anticheat_game(genshin, {});
            ASSERT_TRUE(ac_genshin.detected && ac_genshin.anticheat_name == "HoYoProtect Anti-Cheat",
                        "GenshinImpact.exe detected as HoYoProtect Anti-Cheat");

            const ofg::WindowEntry yuanshen{nullptr, 26, L"YuanShen.exe", L"YuanShen", {0, 0, 1920, 1080}, true};
            const auto ac_yuanshen = ofg::detect_anticheat_game(yuanshen, {});
            ASSERT_TRUE(ac_yuanshen.detected && ac_yuanshen.anticheat_name == "HoYoProtect Anti-Cheat",
                        "YuanShen.exe detected as HoYoProtect Anti-Cheat");

            // Titleless anti-cheat window still resolves and triggers detection
            const ofg::WindowEntry untitled_genshin{nullptr, 27, L"GenshinImpact.exe", L"", {0, 0, 1920, 1080}, false};
            ASSERT_TRUE(ofg::detect_anticheat_game(untitled_genshin, {}).detected,
                        "titleless GenshinImpact.exe detected");
            ofg::WindowEntry invalid_entry{};
            ASSERT_TRUE(!ofg::resolve_window_process_entry(nullptr, invalid_entry),
                        "resolve_window_process_entry rejects null HWND");

            const ofg::WindowEntry suffix_be{nullptr, 16, L"customgame_be.exe", L"Custom BE", {0, 0, 1280, 720}, false};
            ASSERT_TRUE(ofg::detect_anticheat_game(suffix_be, {}).detected, "_be.exe heuristic detected");

            const ofg::WindowEntry cs2{nullptr, 17, L"cs2.exe", L"Counter-Strike 2", {0, 0, 1920, 1080}, true};
            ASSERT_TRUE(!ofg::detect_anticheat_game(cs2, {}).detected, "cs2.exe alone (VAC) not flagged as kernel anti-cheat");
            ASSERT_TRUE(ofg::detect_anticheat_game(cs2, {L"faceitclient.exe"}).detected, "cs2.exe with FACEIT client flagged");
            ASSERT_TRUE(ofg::detect_anticheat_game(cs2, {L"eseaclient.exe"}).detected, "cs2.exe with ESEA client flagged");

            const ofg::WindowEntry test_tgt{nullptr, 18, L"ofg-test-target.exe", L"ofg-test-target-window", {0, 0, 640, 360}, false};
            ASSERT_TRUE(!ofg::detect_anticheat_game(test_tgt, {L"easyanticheat_eos.exe"}).detected, "ofg-test-target never flagged");

            // Game directory marker detection (via GameConfigStore path) & shared-root guard
            wchar_t tmp[MAX_PATH]{};
            GetTempPathW(MAX_PATH, tmp);
            const std::filesystem::path ac_root = std::filesystem::path(tmp) / L"ofg_ac_dir_test";
            std::error_code ec;
            std::filesystem::remove_all(ac_root, ec);

            const std::filesystem::path game_exe = ac_root / L"MyGame" / L"Binaries" / L"Win64" / L"MyGame-Win64-Shipping.exe";
            const std::filesystem::path eac_dir = ac_root / L"MyGame" / L"EasyAntiCheat";
            std::filesystem::create_directories(game_exe.parent_path(), ec);
            std::filesystem::create_directories(eac_dir, ec);
            {
                std::ofstream ofs(game_exe, std::ios::binary);
                ofs << "stub";
            }
            {
                std::ofstream ofs(eac_dir / L"EasyAntiCheat_EOS_Setup.exe", std::ios::binary);
                ofs << "stub";
            }
            const ofg::WindowEntry dir_game{nullptr, 19, L"MyGame-Win64-Shipping.exe", L"MyGame", {0, 0, 1920, 1080}, false};
            const auto dir_ac = ofg::detect_anticheat_game(dir_game, {}, {game_exe});
            ASSERT_TRUE(dir_ac.detected && dir_ac.anticheat_name == "Easy Anti-Cheat", "game dir EAC marker detected");

            const std::filesystem::path hoyo_dir = ac_root / L"HoyoGame";
            const std::filesystem::path hoyo_exe = hoyo_dir / L"CustomClient.exe";
            std::filesystem::create_directories(hoyo_dir, ec);
            {
                std::ofstream ofs(hoyo_exe, std::ios::binary);
                ofs << "stub";
            }
            {
                std::ofstream ofs(hoyo_dir / L"mhypbase.dll", std::ios::binary);
                ofs << "stub";
            }
            const ofg::WindowEntry hoyo_win{nullptr, 28, L"CustomClient.exe", L"HoyoGame", {0, 0, 1920, 1080}, false};
            const auto hoyo_ac = ofg::detect_anticheat_game(hoyo_win, {}, {hoyo_exe});
            ASSERT_TRUE(hoyo_ac.detected && hoyo_ac.anticheat_name == "HoYoProtect Anti-Cheat",
                        "game dir HoYoProtect mhypbase.dll marker detected");

            // Shared library root ("common") must NOT leak BattlEye to unrelated sibling game
            const std::filesystem::path shared_common = ac_root / L"common";
            const std::filesystem::path safe_exe = shared_common / L"SafeGame.exe";
            std::filesystem::create_directories(shared_common / L"BattlEye", ec);
            {
                std::ofstream ofs(safe_exe, std::ios::binary);
                ofs << "stub";
            }
            const ofg::WindowEntry safe_win{nullptr, 20, L"SafeGame.exe", L"Safe Game", {0, 0, 1280, 720}, false};
            ASSERT_TRUE(!ofg::detect_anticheat_game(safe_win, {}, {safe_exe}).detected, "shared common root does not false-positive");
            std::filesystem::remove_all(ac_root, ec);

            // Per-game ranking & recommendation blocking
            std::vector<ofg::WindowEntry> ac_cands;
            ac_cands.push_back(val);
            ac_cands.push_back(genshin);
            ac_cands.push_back(ofg::WindowEntry{nullptr, 21, L"notepad.exe", L"Notes", {0, 0, 800, 600}, false});

            const auto blocked_sel = ofg::filter_and_rank_window_candidates(
                ac_cands,
                {L"valorant-win64-shipping.exe", L"genshinimpact.exe"},
                {},
                L"VALORANT",
                {},
                {},
                {});
            ASSERT_TRUE(blocked_sel.candidates.size() == 3, "all windows listed when blocked");
            ASSERT_TRUE(blocked_sel.recommended_index == -1, "anti-cheat windows not recommended by default");
            ASSERT_TRUE(blocked_sel.candidates[0].exe_name == L"notepad.exe", "non-anticheat window ranked above blocked anti-cheat");
            ASSERT_TRUE(blocked_sel.candidate_anticheat[1].detected && blocked_sel.candidate_anticheat[2].detected,
                        "candidate_anticheat metadata preserved");

            ofg::UserSettings genshin_only{};
            ofg::add_allowed_anticheat_game(genshin_only, "GenshinImpact.exe");
            const auto per_game_sel = ofg::filter_and_rank_window_candidates(
                ac_cands,
                {L"valorant-win64-shipping.exe", L"genshinimpact.exe"},
                {},
                L"VALORANT",
                [&](const ofg::WindowEntry& w) {
                    return ofg::is_anticheat_game_allowed(genshin_only, w.exe_name);
                },
                {},
                {});
            ASSERT_TRUE(per_game_sel.recommended_index == 0 &&
                        per_game_sel.candidates[0].exe_name == L"GenshinImpact.exe",
                        "explicitly allowed anti-cheat game ranked & recommended");
            ASSERT_TRUE(per_game_sel.candidates[1].exe_name == L"notepad.exe" &&
                        per_game_sel.candidates[2].exe_name == L"VALORANT-Win64-Shipping.exe",
                        "unallowed anti-cheat game stays blocked below non-anticheat windows");
        }
    }
#endif

    // 9. Updater SemVer, release JSON parsing, trusted URL validation, and SHA-256 verification
    {
        const auto v020 = ofg::parse_semver("v0.2.0");
        const auto v021 = ofg::parse_semver("0.2.1");
        const auto v022 = ofg::parse_semver("0.2.2");
        const auto v0100 = ofg::parse_semver("0.10.0");
        ASSERT_TRUE(v020.valid && v021.valid && v022.valid && v0100.valid, "valid semver");
        ASSERT_TRUE(ofg::compare_semver(v020, v021) < 0, "0.2.0 < 0.2.1");
        ASSERT_TRUE(ofg::compare_semver(v021, v022) < 0, "0.2.1 < 0.2.2");
        ASSERT_TRUE(ofg::compare_semver(v022, v0100) < 0, "0.2.2 < 0.10.0");
        ASSERT_TRUE(ofg::compare_semver(v020, ofg::parse_semver("0.2.0")) == 0, "0.2.0 == 0.2.0");
        ASSERT_TRUE(!ofg::parse_semver("invalid").valid, "invalid semver rejected");

        {
            using Action = ofg::AutoUpdateAction;
            ofg::UpdateCheckResult u{};
            u.success = true;
            u.update_available = true;
            u.latest_version = "0.4.0";
            u.zip_url = "zip";
            u.sha256_url = "sha";
            ASSERT_TRUE(ofg::decide_auto_update(u, true, "", "") == Action::Install, "installs a new version");
            ASSERT_TRUE(ofg::decide_auto_update(u, true, "0.3.9", "0.4.0") == Action::Install, "installs one it only announced");
            ASSERT_TRUE(ofg::decide_auto_update(u, true, "0.4.0", "") == Action::Notify, "does not repeat a failed install");
            ASSERT_TRUE(ofg::decide_auto_update(u, false, "", "") == Action::Notify, "announces without auto-install");
            ASSERT_TRUE(ofg::decide_auto_update(u, false, "", "0.4.0") == Action::None, "announces a version once");
            u.sha256_url.clear();
            ASSERT_TRUE(ofg::decide_auto_update(u, true, "", "") == Action::Notify, "never installs without a checksum");
            u.update_available = false;
            ASSERT_TRUE(ofg::decide_auto_update(u, true, "", "") == Action::None, "nothing to do when up to date");
        }

        ASSERT_TRUE(ofg::is_trusted_github_asset_url("https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/app.zip"), "github.com allowed");
        ASSERT_TRUE(ofg::is_trusted_github_asset_url("https://api.github.com/repos/tylerbarna/open-framegen/releases/latest"), "api.github.com repo allowed");
        ASSERT_TRUE(ofg::is_trusted_github_asset_url("https://objects.githubusercontent.com/some/path"), "objects.githubusercontent.com allowed");
        ASSERT_TRUE(ofg::is_trusted_github_asset_url("https://release-assets.githubusercontent.com/some/path"), "release-assets.githubusercontent.com allowed");
        ASSERT_TRUE(ofg::is_trusted_github_asset_url("https://github.com:443/tylerbarna/open-framegen/releases/download/v0.3.0/app.zip"), "explicit :443 allowed");
        ASSERT_TRUE(!ofg::is_trusted_github_asset_url("http://github.com/tylerbarna/open-framegen/releases"), "http rejected");
        ASSERT_TRUE(!ofg::is_trusted_github_asset_url("https://example.com/evil.exe"), "non-github domain rejected");
        ASSERT_TRUE(!ofg::is_trusted_github_asset_url("https://github.com/other/repo/releases/download/v1.0/app.zip"), "other github repo rejected");
        ASSERT_TRUE(!ofg::is_trusted_github_asset_url("https://api.github.com/repos/other/repo/releases/latest"), "other api.github repo rejected");
        ASSERT_TRUE(!ofg::is_trusted_github_asset_url("https://github.com@evil.com/tylerbarna/open-framegen/releases"), "userinfo @ rejected");
        ASSERT_TRUE(!ofg::is_trusted_github_asset_url("https://github.com:8443/tylerbarna/open-framegen/releases/download/v0.3.0/app.zip"), "non-443 port rejected");
        ASSERT_TRUE(!ofg::is_trusted_github_asset_url("https://github.com/tylerbarna/open-framegen/../../other/repo"), "dot-dot path traversal rejected");
        ASSERT_TRUE(!ofg::is_trusted_github_asset_url("https://github.com/tylerbarna/open-framegen/\\evil"), "backslash rejected");

        // Release page URL validation & fallback sanitization
        ASSERT_TRUE(ofg::is_trusted_release_page_url("https://github.com/tylerbarna/open-framegen"), "repo root release URL allowed");
        ASSERT_TRUE(ofg::is_trusted_release_page_url("https://github.com/tylerbarna/open-framegen/releases/tag/v0.3.0"), "release tag URL allowed");
        ASSERT_TRUE(!ofg::is_trusted_release_page_url("https://github.com/tylerbarna/open-framegen-evil/releases"), "lookalike repo prefix rejected");
        ASSERT_TRUE(!ofg::is_trusted_release_page_url("https://github.com/tylerbarna/open-framegen@evil.com"), "userinfo suffix rejected");
        ASSERT_TRUE(!ofg::is_trusted_release_page_url("https://github.com/tylerbarna/open-framegen/../other/evil"), "release page traversal rejected");
        ASSERT_TRUE(!ofg::is_trusted_release_page_url("javascript:alert(1)"), "non-https release URL rejected");
        ASSERT_TRUE(
            ofg::sanitize_release_page_url("https://evil.example.com/phish") ==
                "https://github.com/tylerbarna/open-framegen/releases",
            "untrusted release URL falls back safely");

        // Redirect URL resolution & validation
        ASSERT_TRUE(
            ofg::resolve_redirect_url(
                "https://github.com/tylerbarna/open-framegen/releases/latest",
                "/tylerbarna/open-framegen/releases/tag/v0.3.0") ==
                "https://github.com/tylerbarna/open-framegen/releases/tag/v0.3.0",
            "origin-relative redirect resolved");
        ASSERT_TRUE(
            ofg::resolve_redirect_url(
                "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/app.zip",
                "//objects.githubusercontent.com/github-production-release-asset/123") ==
                "https://objects.githubusercontent.com/github-production-release-asset/123",
            "protocol-relative redirect resolved");
        ASSERT_TRUE(
            !ofg::is_trusted_github_asset_url(ofg::resolve_redirect_url(
                "https://github.com/tylerbarna/open-framegen/releases/latest",
                "http://objects.githubusercontent.com/downgrade")),
            "http downgrade redirect rejected");
        ASSERT_TRUE(
            !ofg::is_trusted_github_asset_url(ofg::resolve_redirect_url(
                "https://github.com/tylerbarna/open-framegen/releases/latest",
                "https://evil.example.com/payload.exe")),
            "untrusted host redirect rejected");
        ASSERT_TRUE(
            ofg::resolve_redirect_url("https://github.com/tylerbarna/open-framegen/releases/latest", "relative/no-slash").empty(),
            "ambiguous relative redirect rejected");

        const std::string mock_release = R"({
            "tag_name": "v0.3.0",
            "draft": false,
            "html_url": "https://github.com/tylerbarna/open-framegen/releases/tag/v0.3.0",
            "body": "Performance improvements",
            "assets": [
                {
                    "name": "OpenFrameGen-v0.3.0-win64-Setup.exe",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/OpenFrameGen-v0.3.0-win64-Setup.exe"
                },
                {
                    "name": "open-framegen-v0.3.0-win64.zip",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/open-framegen-v0.3.0-win64.zip"
                },
                {
                    "name": "open-framegen-v0.3.0-win64-SHA256.txt",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/open-framegen-v0.3.0-win64-SHA256.txt"
                },
                {
                    "name": "open-framegen-v0.3.0-linux-x86_64.tar.gz",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/open-framegen-v0.3.0-linux-x86_64.tar.gz"
                },
                {
                    "name": "open-framegen-v0.3.0-linux-x86_64-SHA256.txt",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/open-framegen-v0.3.0-linux-x86_64-SHA256.txt"
                },
                {
                    "name": "open-framegen-v0.3.0-macos-arm64.tar.gz",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/open-framegen-v0.3.0-macos-arm64.tar.gz"
                },
                {
                    "name": "open-framegen-v0.3.0-macos-arm64-SHA256.txt",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/open-framegen-v0.3.0-macos-arm64-SHA256.txt"
                },
                {
                    "name": "evil.exe",
                    "browser_download_url": "https://evil.example.org/evil.exe"
                }
            ]
        })";

        ofg::UpdateCheckResult upd{};
        ASSERT_TRUE(ofg::parse_github_release_json(mock_release, "0.2.0", upd), "parse mock release");
        ASSERT_TRUE(upd.success && upd.update_available, "update available 0.2.0 -> 0.3.0");
        ASSERT_TRUE(upd.latest_version == "0.3.0", "latest_version 0.3.0");
#ifdef _WIN32
        ASSERT_TRUE(upd.installer_name == "OpenFrameGen-v0.3.0-win64-Setup.exe", "installer asset parsed");
        ASSERT_TRUE(upd.zip_name == "open-framegen-v0.3.0-win64.zip", "zip asset parsed");
#else
        ASSERT_TRUE(!upd.zip_name.empty() && !upd.zip_url.empty(), "platform tarball asset parsed");
#endif
        ASSERT_TRUE(!upd.sha256_url.empty(), "sha256 asset parsed");

#ifdef __APPLE__
        const std::string mac_both_release = R"({
            "tag_name": "v0.3.0",
            "draft": false,
            "assets": [
                {
                    "name": "open-framegen-v0.3.0-macos-arm64.tar.gz",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/open-framegen-v0.3.0-macos-arm64.tar.gz"
                },
                {
                    "name": "open-framegen-v0.3.0-macos-arm64-SHA256.txt",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/open-framegen-v0.3.0-macos-arm64-SHA256.txt"
                },
                {
                    "name": "open-framegen-v0.3.0-macos-universal.tar.gz",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/open-framegen-v0.3.0-macos-universal.tar.gz"
                },
                {
                    "name": "open-framegen-v0.3.0-macos-universal-SHA256.txt",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/open-framegen-v0.3.0-macos-universal-SHA256.txt"
                }
            ]
        })";
        ofg::UpdateCheckResult mac_upd{};
        ASSERT_TRUE(ofg::parse_github_release_json(mac_both_release, "0.2.0", mac_upd), "parse macOS multi-asset release");
        ASSERT_TRUE(mac_upd.zip_name == "open-framegen-v0.3.0-macos-arm64.tar.gz", "primary arm64 tarball selected");
        ASSERT_TRUE(mac_upd.sha256_url.find("macos-arm64-SHA256.txt") != std::string::npos,
                    "primary arm64 sha256 manifest not overwritten by universal");
#endif

        ofg::UpdateCheckResult same{};
        ASSERT_TRUE(ofg::parse_github_release_json(mock_release, "0.3.0", same) && !same.update_available, "0.3.0 up-to-date");

        ofg::UpdateCheckResult draft_res{};
        ASSERT_TRUE(!ofg::parse_github_release_json(R"({"tag_name":"v0.3.0","draft":true})", "0.2.0", draft_res), "draft rejected");
        ofg::UpdateCheckResult pre_res{};
        ASSERT_TRUE(!ofg::parse_github_release_json(R"({"tag_name":"v0.3.0","draft":false,"prerelease":true})", "0.2.0", pre_res), "prerelease rejected");

        const std::string malicious_url_release = R"({
            "tag_name": "v0.3.0",
            "draft": false,
            "html_url": "https://github.com/tylerbarna/open-framegen-phish/releases/tag/v0.3.0",
            "assets": []
        })";
        ofg::UpdateCheckResult mal_url_res{};
        ASSERT_TRUE(ofg::parse_github_release_json(malicious_url_release, "0.2.0", mal_url_res), "malicious html_url release parsed");
        ASSERT_TRUE(
            mal_url_res.release_url == "https://github.com/tylerbarna/open-framegen/releases",
            "malicious html_url sanitized to canonical releases page");

        const std::string traversal_release = R"({
            "tag_name": "v0.3.0",
            "draft": false,
            "assets": [
                {
                    "name": "..\\..\\evil-win64.zip",
                    "browser_download_url": "https://github.com/tylerbarna/open-framegen/releases/download/v0.3.0/evil-win64.zip"
                }
            ]
        })";
        ofg::UpdateCheckResult trav_res{};
        ASSERT_TRUE(ofg::parse_github_release_json(traversal_release, "0.2.0", trav_res) && trav_res.zip_url.empty(), "path traversal asset name ignored");

        const std::string manifest =
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  open-framegen-v0.3.0-win64.zip\n"
            "0000000000000000000000000000000000000000000000000000000000000000 *dist/OpenFrameGen-v0.3.0-win64-Setup.exe\n";
        ASSERT_TRUE(
            ofg::parse_sha256_manifest(manifest, "open-framegen-v0.3.0-win64.zip") ==
                "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "parse_sha256_manifest");
        ASSERT_TRUE(
            ofg::parse_sha256_manifest(manifest, "OpenFrameGen-v0.3.0-win64-Setup.exe") ==
                "0000000000000000000000000000000000000000000000000000000000000000",
            "parse_sha256_manifest binary mode + path");

        std::filesystem::path sha_file = std::filesystem::temp_directory_path() / "ofg_sha256_test.bin";
        {
            std::ofstream ofs(sha_file, std::ios::binary | std::ios::trunc);
            ofs.write("abc", 3);
        }
        std::string computed_hex;
        std::string sha_err;
        ASSERT_TRUE(ofg::compute_file_sha256_hex(sha_file, computed_hex, sha_err), "compute_file_sha256_hex");
        std::error_code ec;
        std::filesystem::remove(sha_file, ec);
        ASSERT_TRUE(
            computed_hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "SHA-256 of 'abc' matches NIST vector");

#ifdef _WIN32
        // Inno Setup directory matching & portable/installer helper script generation
        ASSERT_TRUE(
            ofg::is_inno_install_dir_match(
                L"C:\\Users\\Demo\\AppData\\Local\\Programs\\OpenFrameGen\\",
                std::filesystem::path(L"c:/users/demo/appdata/local/programs/openframegen")),
            "Inno InstallLocation matches current exe dir ignoring case, slash, trailing backslash");
        ASSERT_TRUE(
            !ofg::is_inno_install_dir_match(
                L"C:\\Users\\Demo\\AppData\\Local\\Programs\\OpenFrameGen\\",
                std::filesystem::path(L"D:\\Portable\\OpenFrameGen")),
            "Portable install dir does not match separate Inno Setup InstallLocation");
        ASSERT_TRUE(
            !ofg::is_inno_install_dir_match(L"", std::filesystem::path(L"C:\\OpenFrameGen")),
            "Empty Inno InstallLocation rejected");

        const std::string zip_ps = ofg::build_update_helper_script(false, true);
        ASSERT_TRUE(zip_ps.find("param(") != std::string::npos, "portable script uses param()");
        ASSERT_TRUE(zip_ps.find("$env:OFG_UPDATE_ASSET_PATH") != std::string::npos, "portable script reads env/param without path interpolation");
        ASSERT_TRUE(zip_ps.find("Stop-Process -Force") != std::string::npos, "portable script stops sibling processes");
        ASSERT_TRUE(zip_ps.find("'ofg-bench'") != std::string::npos, "portable script includes ofg-bench");
        ASSERT_TRUE(zip_ps.find("ZipFile]::ExtractToDirectory($pkg, $ext)") != std::string::npos,
                    "portable script unpacks without a PowerShell module");
        ASSERT_TRUE(zip_ps.find("Copy-Item -LiteralPath $_.FullName -Destination $dst -Recurse -Force\n") != std::string::npos,
                    "portable script keeps Copy-Item -LiteralPath terminating on error");
        ASSERT_TRUE(zip_ps.find("MessageBox]::Show") != std::string::npos && zip_ps.find("exit 1") != std::string::npos,
                    "portable script surfaces error and exits non-zero on failure");

        const std::string setup_ps = ofg::build_update_helper_script(true, false);
        ASSERT_TRUE(setup_ps.find("$proc.ExitCode -ne 0") != std::string::npos, "installer script checks exit code");
        ASSERT_TRUE(setup_ps.find("MessageBox]::Show") == std::string::npos, "non-GUI CLI update skips MessageBox");

        const std::string quiet_zip = ofg::build_update_helper_script(false, true, true, true);
        ASSERT_TRUE(quiet_zip.find("MessageBox]::Show") == std::string::npos, "unattended update shows no dialog");
        ASSERT_TRUE(quiet_zip.find("-ArgumentList '--minimized'") != std::string::npos, "unattended update returns to the tray");
        ASSERT_TRUE(zip_ps.find("--minimized") == std::string::npos, "clicked update reopens the window");
        ASSERT_TRUE(ofg::build_update_helper_script(true, true, true, true).find("'/VERYSILENT','/SUPPRESSMSGBOXES'") != std::string::npos,
                    "unattended installer is silent");

        // Run the real portable update script: once cleanly, once with a locked file, which must
        // leave the old version complete.
        for (const bool locked : {false, true}) {
            const std::filesystem::path root = std::filesystem::temp_directory_path() / (locked ? L"ofg_upd_[l]'k" : L"ofg_upd_[o]'k");
            const std::filesystem::path app = root / L"app", pkg = root / L"pkg", stage = root / L"stage";
            std::filesystem::remove_all(root, ec);
            for (const auto& d : {app / L"shaders", pkg / L"shaders", pkg / L"zz_new", stage}) std::filesystem::create_directories(d, ec);
            auto put = [](const std::filesystem::path& p, const char* text) { std::ofstream(p, std::ios::binary | std::ios::trunc) << text; };
            auto get = [](const std::filesystem::path& p) {
                std::ifstream f(p, std::ios::binary);
                return std::string(std::istreambuf_iterator<char>(f), {});
            };
            for (const wchar_t* f : {L"a.txt", L"shaders/m.cso", L"z.txt"}) {
                put(app / f, "old");
                put(pkg / f, "new");
            }
            put(app / L"mine.txt", "mine");
            put(pkg / L"added.txt", "new");
            put(pkg / L"zz_new/n.txt", "new");

            // The real process list would stop other tests running beside this one.
            std::string script = ofg::build_update_helper_script(false, false, true, false);
            const std::string names = "@('OpenFrameGen', 'open-framegen', 'ofg-bench')";
            const size_t at = script.find(names);
            ASSERT_TRUE(at != std::string::npos, "process list in portable script");
            script.replace(at, names.size(), "@('ofg-no-such-process')");
            // As when started from PowerShell 7: a module this PowerShell cannot use comes first.
            std::filesystem::create_directories(root / L"mods/Microsoft.PowerShell.Archive", ec);
            put(root / L"mods/Microsoft.PowerShell.Archive/Microsoft.PowerShell.Archive.psm1",
                "function Expand-Archive { throw 'wrong module' }\n");
            put(stage / L"apply.ps1", ("\xEF\xBB\xBF" + script).c_str());
            put(stage / L"run.ps1",
                "\xEF\xBB\xBF$ErrorActionPreference='Stop'\n"
                "Add-Type -AssemblyName System.IO.Compression.FileSystem\n"
                "$r = Split-Path -Parent $PSScriptRoot\n"
                "[System.IO.Compression.ZipFile]::CreateFromDirectory(\"$r\\pkg\", \"$r\\stage\\u.zip\")\n"
                "$env:PSModulePath=\"$r\\mods;$env:PSModulePath\"\n"
                "$env:OFG_UPDATE_CALLER_PID='0'; $env:OFG_UPDATE_ASSET_PATH=\"$r\\stage\\u.zip\"\n"
                "$env:OFG_UPDATE_INSTALL_DIR=\"$r\\app\"; $env:OFG_UPDATE_STAGE_DIR=\"$r\\stage\"\n"
                "& \"$PSScriptRoot\\apply.ps1\"\nexit $LASTEXITCODE\n");

            HANDLE lock = INVALID_HANDLE_VALUE;
            if (locked) {
                lock = CreateFileW((app / L"z.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
                ASSERT_TRUE(lock != INVALID_HANDLE_VALUE, "lock a file of the old version");
            }
            wchar_t sys[MAX_PATH]{};
            GetSystemDirectoryW(sys, MAX_PATH);
            const std::filesystem::path shell = std::filesystem::path(sys) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
            std::wstring line = ofg::build_powershell_file_command_line(shell, stage / L"run.ps1");
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            ASSERT_TRUE(CreateProcessW(shell.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, root.c_str(), &si, &pi) != FALSE,
                        "run the update script");
            const DWORD waited = WaitForSingleObject(pi.hProcess, 45000);
            DWORD code = 99;
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
            const char* want = locked ? "old" : "new";
            const bool files_ok = get(app / L"a.txt") == want && get(app / L"shaders/m.cso") == want && get(app / L"z.txt") == want;
            const bool added_ok = std::filesystem::exists(app / L"added.txt") != locked && std::filesystem::exists(app / L"zz_new/n.txt") != locked;
            const bool mine_ok = get(app / L"mine.txt") == "mine";
            const std::string log = get(stage / L"update.log");
            std::filesystem::remove_all(root, ec);
            if (waited != WAIT_OBJECT_0 || !files_ok || !added_ok) std::cerr << "exit " << code << "\n" << log << "\n";
            ASSERT_TRUE(waited == WAIT_OBJECT_0 && (code == 0) == !locked, "update script exit code");
            ASSERT_TRUE(files_ok && added_ok, locked ? "failed update restores the old version" : "update replaces and adds files");
            ASSERT_TRUE(mine_ok, "update leaves other files alone");
        }

        // PowerShell 5.1 end-to-end check with curly apostrophes (U+2018/U+2019), ASCII ', and [ ] brackets
        {
            wchar_t sys_dir[MAX_PATH]{};
            const UINT sys_len = GetSystemDirectoryW(sys_dir, MAX_PATH);
            ASSERT_TRUE(sys_len > 0 && sys_len < MAX_PATH, "GetSystemDirectoryW");
            const std::filesystem::path ps_exe =
                std::filesystem::path(std::wstring(sys_dir, sys_len)) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
            const std::filesystem::path ps_root =
                std::filesystem::temp_directory_path() / L"ofg_ps51_\u2018curly\u2019_'apos'_[1]";
            const std::filesystem::path ps_src = ps_root / L"src_[a]";
            const std::filesystem::path ps_dst = ps_root / L"dst_[b]";
            std::filesystem::remove_all(ps_root, ec);
            std::filesystem::create_directories(ps_src, ec);
            std::filesystem::create_directories(ps_dst, ec);
            {
                std::ofstream ofs(ps_src / L"payload_[1].txt", std::ios::binary | std::ios::trunc);
                ofs << "ok";
            }

            const std::filesystem::path ps_script = ps_root / L"check_paths.ps1";
            {
                std::ofstream ps(ps_script, std::ios::binary | std::ios::trunc);
                static constexpr char kBom[3] = {'\xEF', '\xBB', '\xBF'};
                ps.write(kBom, 3);
                ps << "param(\n"
                   << "  [string]$SrcDir = $env:OFG_TEST_SRC,\n"
                   << "  [string]$DstDir = $env:OFG_TEST_DST\n"
                   << ")\n"
                   << "$ErrorActionPreference = 'Stop'\n"
                   << "if (-not (Test-Path -LiteralPath $SrcDir -PathType Container)) { throw 'Missing SrcDir' }\n"
                   << "Get-ChildItem -LiteralPath $SrcDir -Force | ForEach-Object {\n"
                   << "  Copy-Item -LiteralPath $_.FullName -Destination $DstDir -Recurse -Force\n"
                   << "}\n"
                   << "if (-not (Test-Path -LiteralPath (Join-Path $DstDir 'payload_[1].txt') -PathType Leaf)) { throw 'Copy failed' }\n";
            }

            SetEnvironmentVariableW(L"OFG_TEST_SRC", ps_src.c_str());
            SetEnvironmentVariableW(L"OFG_TEST_DST", ps_dst.c_str());
            std::wstring cmd = ofg::build_powershell_file_command_line(ps_exe, ps_script);
            ASSERT_TRUE(cmd.find(L"-NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File ") != std::wstring::npos,
                        "build_powershell_file_command_line format");

            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESHOWWINDOW;
            si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi{};
            const BOOL launched = CreateProcessW(
                ps_exe.c_str(),
                cmd.data(),
                nullptr,
                nullptr,
                FALSE,
                CREATE_NO_WINDOW,
                nullptr,
                ps_root.c_str(),
                &si,
                &pi);
            SetEnvironmentVariableW(L"OFG_TEST_SRC", nullptr);
            SetEnvironmentVariableW(L"OFG_TEST_DST", nullptr);
            ASSERT_TRUE(launched != FALSE, "CreateProcessW PowerShell 5.1 curly/bracket path launch");
            WaitForSingleObject(pi.hProcess, 15000);
            DWORD ps_exit = 99;
            GetExitCodeProcess(pi.hProcess, &ps_exit);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            const bool copied_ok = std::filesystem::exists(ps_dst / L"payload_[1].txt", ec);
            std::filesystem::remove_all(ps_root, ec);
            ASSERT_TRUE(ps_exit == 0 && copied_ok, "PowerShell 5.1 handled curly apostrophes and [ ] brackets cleanly");
        }
#endif
#ifndef _WIN32
        // POSIX updater uses unique mkdtemp directories under /tmp and cleans them up on errors.
        {
            auto count_tmp_prefix = [](const char* pfx) {
                size_t cnt = 0;
                std::error_code tec;
                for (const auto& entry : std::filesystem::directory_iterator("/tmp", tec)) {
                    const std::string nm = entry.path().filename().string();
                    if (nm.rfind(pfx, 0) == 0) {
                        ++cnt;
                    }
                }
                return cnt;
            };
            const size_t before_upd = count_tmp_prefix("open-framegen-update-");
            const size_t before_fetch = count_tmp_prefix("open-framegen-fetch-");

            ofg::UpdateCheckResult bad_sha{};
            bad_sha.success = true;
            bad_sha.update_available = true;
            bad_sha.current_version = "0.2.1";
            bad_sha.latest_version = "0.2.2";
            bad_sha.zip_name = "open-framegen-v0.2.2-linux-x86_64.tar.gz";
            bad_sha.zip_url = "https://github.com/tylerbarna/open-framegen/releases/download/v0.2.2/open-framegen-v0.2.2-linux-x86_64.tar.gz";
            bad_sha.sha256_url = "https://evil.example.com/SHA256.txt";
            const auto r1 = ofg::download_and_apply_update(bad_sha, false);
            ASSERT_TRUE(!r1.launched && !r1.error.empty(), "untrusted sha256_url fails");

            ofg::UpdateCheckResult bad_name = bad_sha;
            bad_name.sha256_url = "https://github.com/tylerbarna/open-framegen/releases/download/v0.2.2/open-framegen-v0.2.2-linux-x86_64-SHA256.txt";
            bad_name.zip_name = "..";
            const auto r2 = ofg::download_and_apply_update(bad_name, false);
            ASSERT_TRUE(!r2.launched && r2.error == "Invalid release asset filename.", "dotdot zip_name fails fast");

            ASSERT_TRUE(count_tmp_prefix("open-framegen-update-") == before_upd,
                        "POSIX updater cleaned up /tmp/open-framegen-update-* on error");
            ASSERT_TRUE(count_tmp_prefix("open-framegen-fetch-") == before_fetch,
                        "POSIX updater cleaned up /tmp/open-framegen-fetch-* on error");
        }
#endif
    }

    std::cout << "test_settings_and_core passed\n";
    return 0;
}
