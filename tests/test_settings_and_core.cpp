#include "app/live_session.h"
#include "app/user_settings.h"
#include "capture/dxgi_dup_capture.h"
#include "core/qpc_clock.h"
#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>
#include <windows.h>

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

    // 2. UserSettings JSON round-trip with escaped characters & profiles
    {
        wchar_t tmp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tmp);
        std::filesystem::path p = std::filesystem::path(tmp) / L"ofg_test_settings_roundtrip.json";
        std::error_code ec;
        std::filesystem::remove(p, ec);

        ofg::UserSettings s{};
        s.window_filter = "Game \"Alpha\" \\ Test";
        s.target_fps_mode = "2.5x";
        s.backend = "hlsl";
        s.quality = "balanced";
        s.adapter = "NVIDIA GeForce RTX 2080";
        s.hud_strength = "strong";
        s.vrr_clamp = true;
        s.allow_tearing = true;
        s.auto_attach = true;
        s.show_fps_overlay = true;
        s.start_minimized = true;

        ofg::WindowProfile p1{};
        p1.name = "Short";
        p1.window_filter = "Genshin";
        p1.target_fps_mode = "144";
        p1.backend = "nvof";
        ofg::upsert_profile(s, p1);

        ofg::WindowProfile p2{};
        p2.name = "Specific";
        p2.window_filter = "Genshin Impact";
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
        ASSERT_TRUE(loaded.adapter == "NVIDIA GeForce RTX 2080", "adapter roundtrip");
        ASSERT_TRUE(loaded.vrr_clamp && loaded.allow_tearing && loaded.auto_attach, "bool flags roundtrip");
        ASSERT_TRUE(loaded.show_fps_overlay && loaded.start_minimized, "hud/minimized flags roundtrip");
        ASSERT_TRUE(loaded.profiles.size() == 2, "profiles count");

        const auto* matched = ofg::find_matching_profile(loaded, "Genshin Impact - Luna");
        ASSERT_TRUE(matched != nullptr && matched->name == "Specific" && matched->quality == "performance", "longest-match profile");

        ASSERT_TRUE(ofg::remove_profile(loaded, "Specific"), "remove_profile");
        ASSERT_TRUE(loaded.profiles.size() == 1, "profiles count after remove");
    }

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

    // 4. QpcClock monotonicity, >55 ms wait (10-19 FPS support), and interruptible early wake
    {
        ofg::QpcClock clk;
        uint64_t t0 = clk.now_us();
        Sleep(2);
        uint64_t t1 = clk.now_us();
        ASSERT_TRUE(t1 >= t0, "QpcClock monotonic");

        // Ensure waits > 51.25 ms are not truncated (supports 10-19 FPS input cadence)
        const uint64_t before_long = clk.now_us();
        clk.sleep_until_us(before_long + 65000ULL);
        const uint64_t after_long = clk.now_us();
        ASSERT_TRUE(after_long >= before_long + 62000ULL, "QpcClock >55 ms wait not truncated");

        // Ensure sleep_until_us_interruptible breaks early on signaled handle
        HANDLE wake_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ASSERT_TRUE(wake_ev != nullptr, "CreateEventW");
        std::thread setter([wake_ev]() {
            Sleep(15);
            SetEvent(wake_ev);
        });
        const void* wakes[1] = {wake_ev};
        const uint64_t before_int = clk.now_us();
        auto res = clk.sleep_until_us_interruptible(before_int + 150000ULL, wakes, 1);
        const uint64_t after_int = clk.now_us();
        setter.join();
        CloseHandle(wake_ev);
        ASSERT_TRUE(res.reason == ofg::SleepWakeReason::WakeHandleSignaled && res.wake_index == 0,
                    "sleep_until_us_interruptible wake reason");
        ASSERT_TRUE(after_int < before_int + 100000ULL, "sleep_until_us_interruptible exited early");
    }

    // 5. FrameInterpolator::reset_temporal_state resets frame_count without reallocating
    {
        ofg::D3D11Context ctx(true);
        ofg::FrameInterpolator interp(ctx.device(), ctx.context(), {}, {}, ofg::BackendKind::Hlsl);
        interp.initialize(64, 64);
        auto in_tex = interp.create_input_texture(64, 64);
        interp.push_frame(in_tex.Get());
        interp.push_frame(in_tex.Get());
        ASSERT_TRUE(interp.frame_count() == 2, "frame_count before reset");
        interp.reset_temporal_state();
        ASSERT_TRUE(interp.frame_count() == 0, "frame_count after reset_temporal_state");
    }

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
        // BGRA8: B~0, G~136 (0.25^(1/2.2)*255), R=255, A=255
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

    std::cout << "test_settings_and_core passed\n";
    return 0;
}
