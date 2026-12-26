#include "app/live_session.h"
#include "app/system_check.h"
#include "app/test_viewport.h"
#include "app/user_settings.h"
#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"

#include <roapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#define ASSERT_TRUE(cond, msg)                                                      \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::cerr << "FAIL (" << __LINE__ << "): " << (msg) << "\n";            \
            return 1;                                                               \
        }                                                                           \
    } while (0)

namespace {

double mean_abs_diff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    uint64_t sum = 0;
    for (size_t i = 0; i < a.size(); i += 4) {
        sum += static_cast<uint64_t>(std::abs(static_cast<int>(a[i + 0]) - static_cast<int>(b[i + 0])));
        sum += static_cast<uint64_t>(std::abs(static_cast<int>(a[i + 1]) - static_cast<int>(b[i + 1])));
        sum += static_cast<uint64_t>(std::abs(static_cast<int>(a[i + 2]) - static_cast<int>(b[i + 2])));
    }
    const double channels = static_cast<double>(a.size() / 4) * 3.0;
    return static_cast<double>(sum) / channels;
}

double psnr_rgb(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    double sse = 0.0;
    uint64_t count = 0;
    for (size_t i = 0; i < a.size(); i += 4) {
        for (int c = 0; c < 3; ++c) {
            const double diff = static_cast<double>(a[i + c]) - static_cast<double>(b[i + c]);
            sse += diff * diff;
            ++count;
        }
    }
    const double mse = sse / static_cast<double>(std::max<uint64_t>(1, count));
    return (mse <= 1e-9) ? 99.0 : (10.0 * std::log10((255.0 * 255.0) / mse));
}

} // namespace

int main(int argc, char** argv) {
    RoInitialize(RO_INIT_MULTITHREADED);
    struct RoGuard {
        ~RoGuard() { RoUninitialize(); }
    } ro_guard;

    try {
    bool force_warp = false;
    bool headless = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--warp") {
            force_warp = true;
        } else if (std::string(argv[i]) == "--headless") {
            headless = true;
        }
    }

    // 1. System compatibility check (CPU, display, GPU, pipeline timing probe)
    bool hw_wgc_ready = false;
    {
        ofg::SystemCheckOptions opts{};
        opts.app_cfg.force_warp = force_warp;
        opts.app_cfg.rate.auto_display_hz = true;
        opts.app_cfg.rate.vrr_ceiling_clamp = true;
        opts.run_pipeline_probe = true;
        const auto rep = ofg::run_system_compatibility_check(opts);
        ASSERT_TRUE(!rep.cpu_name.empty(), "cpu_name populated");
        ASSERT_TRUE(rep.logical_cores >= 1, "logical_cores >= 1");
        ASSERT_TRUE(rep.qpc_mhz > 0.1, "qpc_mhz valid");
        ASSERT_TRUE(!rep.gpu_name.empty(), "gpu_name populated");
        ASSERT_TRUE(rep.pipeline_tested, "pipeline_tested true");
        ASSERT_TRUE(rep.pipeline_verdict != ofg::CheckVerdict::Fail, "pipeline probe did not fail");
        ASSERT_TRUE(rep.frame_budget_ms > 0.0, "frame_budget_ms > 0");
        if (rep.display_hz > 30.0) {
            const double expected_budget = 1000.0 / std::max(rep.display_hz - 3.0, 30.0);
            ASSERT_TRUE(std::abs(rep.frame_budget_ms - expected_budget) < 0.05,
                        "frame_budget_ms reflects VRR-clamped display Hz");
        }
        if (force_warp) {
            ASSERT_TRUE(rep.pipeline_note.find("WARP") != std::string::npos,
                        "WARP probe reports software timing note");
        }
        hw_wgc_ready = (!force_warp && !rep.gpu_is_warp && rep.wgc_supported);
    }

    // 2. TestViewport offscreen rendering across all 2D & 3D scenes + HUD overlays
    {
        constexpr uint32_t kW = 320;
        constexpr uint32_t kH = 200;
        const ofg::TestSceneKind scenes[] = {
            ofg::TestSceneKind::MotionGrid2D,
            ofg::TestSceneKind::Parallax2D,
            ofg::TestSceneKind::Orbital3D,
            ofg::TestSceneKind::Corridor3D,
        };
        for (const auto sc : scenes) {
            auto f0 = ofg::TestViewport::render_offscreen_frame_for_test(
                kW, kH, sc, ofg::TestHudKind::None, 0.25f, force_warp);
            auto f1 = ofg::TestViewport::render_offscreen_frame_for_test(
                kW, kH, sc, ofg::TestHudKind::None, 0.65f, force_warp);
            ASSERT_TRUE(f0.size() == kW * kH * 4u, "frame size");
            const double motion_diff = mean_abs_diff(f0, f1);
            ASSERT_TRUE(motion_diff > 1.5, "scene shows clear frame-to-frame motion");
        }

        auto base = ofg::TestViewport::render_offscreen_frame_for_test(
            kW, kH, ofg::TestSceneKind::Orbital3D, ofg::TestHudKind::None, 0.50f, force_warp);
        const ofg::TestHudKind huds[] = {
            ofg::TestHudKind::Shooter,
            ofg::TestHudKind::ActionRpg,
            ofg::TestHudKind::OpenWorld,
            ofg::TestHudKind::Platformer,
            ofg::TestHudKind::Moba,
        };
        for (const auto h : huds) {
            auto with_hud = ofg::TestViewport::render_offscreen_frame_for_test(
                kW, kH, ofg::TestSceneKind::Orbital3D, h, 0.50f, force_warp);
            ASSERT_TRUE(mean_abs_diff(base, with_hud) > 0.3, "HUD overlay visibly modifies output");
        }
    }

    // 3. Interpolating consecutive TestViewport frames produces valid mid-phase output
    {
        constexpr uint32_t kW = 320;
        constexpr uint32_t kH = 200;
        auto f0 = ofg::TestViewport::render_offscreen_frame_for_test(
            kW, kH, ofg::TestSceneKind::MotionGrid2D, ofg::TestHudKind::Shooter, 0.500f, force_warp);
        auto f1 = ofg::TestViewport::render_offscreen_frame_for_test(
            kW, kH, ofg::TestSceneKind::MotionGrid2D, ofg::TestHudKind::Shooter, 0.516f, force_warp);
        auto f2 = ofg::TestViewport::render_offscreen_frame_for_test(
            kW, kH, ofg::TestSceneKind::MotionGrid2D, ofg::TestHudKind::Shooter, 0.533f, force_warp);

        ofg::D3D11Context ctx(force_warp);
        ofg::FrameInterpolator interp(ctx.device(), ctx.context(), {}, {}, ofg::BackendKind::Hlsl);
        interp.initialize(kW, kH);
        auto in_tex = interp.create_input_texture(kW, kH);
        auto out_tex = interp.create_output_texture(kW, kH);

        interp.upload_rgba8(in_tex.Get(), f0, kW, kH);
        interp.push_frame(in_tex.Get());
        interp.upload_rgba8(in_tex.Get(), f1, kW, kH);
        interp.push_frame(in_tex.Get());
        interp.upload_rgba8(in_tex.Get(), f2, kW, kH);
        interp.push_frame(in_tex.Get());
        interp.render_phase(0.5f, out_tex.Get());

        ASSERT_TRUE(interp.read_cut_flag() == 0u, "continuous test scene did not trigger false cut");
        auto mid = interp.download_rgba8(out_tex.Get(), kW, kH);
        ASSERT_TRUE(mean_abs_diff(mid, f1) > 0.2 && mean_abs_diff(mid, f2) > 0.2,
                    "interpolated mid-phase frame differs from both endpoints");

        // Ground-truth mid-phase PSNR check at a resolution where HUD overlays fit without clipping
        {
            constexpr uint32_t kEvalW = 640;
            constexpr uint32_t kEvalH = 360;
            interp.initialize(kEvalW, kEvalH, DXGI_FORMAT_B8G8R8A8_UNORM);
            auto eval_in = interp.create_input_texture(kEvalW, kEvalH, DXGI_FORMAT_B8G8R8A8_UNORM);
            auto eval_out = interp.create_output_texture(kEvalW, kEvalH);
            auto bgra_to_rgba = [](const std::vector<uint8_t>& bgra) {
                std::vector<uint8_t> rgba = bgra;
                for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
                    std::swap(rgba[i + 0], rgba[i + 2]);
                }
                return rgba;
            };

            for (const auto sc : {ofg::TestSceneKind::Parallax2D, ofg::TestSceneKind::Orbital3D, ofg::TestSceneKind::MotionGrid2D}) {
                // Average the gain over several moments: a single frame of the repeating grid moves by
                // half a dB for reasons unrelated to quality.
                constexpr float kDt = 1.0f / 48.0f;
                constexpr int kMoments = 8;
                double gain_sum = 0.0;
                for (int m = 0; m < kMoments; ++m) {
                    const float t0 = 1.20f + 0.37f * static_cast<float>(m);
                    auto sf0 = ofg::TestViewport::render_offscreen_frame_for_test(kEvalW, kEvalH, sc, ofg::TestHudKind::ActionRpg, t0, force_warp);
                    auto sf1 = ofg::TestViewport::render_offscreen_frame_for_test(kEvalW, kEvalH, sc, ofg::TestHudKind::ActionRpg, t0 + kDt, force_warp);
                    auto sf2 = ofg::TestViewport::render_offscreen_frame_for_test(kEvalW, kEvalH, sc, ofg::TestHudKind::ActionRpg, t0 + 2.0f * kDt, force_warp);
                    auto sgt = bgra_to_rgba(ofg::TestViewport::render_offscreen_frame_for_test(kEvalW, kEvalH, sc, ofg::TestHudKind::ActionRpg, t0 + 1.5f * kDt, force_warp));
                    auto sf1_rgba = bgra_to_rgba(sf1);
                    auto sf2_rgba = bgra_to_rgba(sf2);

                    interp.reset_temporal_state();
                    interp.upload_rgba8(eval_in.Get(), sf0, kEvalW, kEvalH);
                    interp.push_frame(eval_in.Get());
                    interp.upload_rgba8(eval_in.Get(), sf1, kEvalW, kEvalH);
                    interp.push_frame(eval_in.Get());
                    interp.upload_rgba8(eval_in.Get(), sf2, kEvalW, kEvalH);
                    interp.push_frame(eval_in.Get());
                    interp.render_phase(0.5f, eval_out.Get());
                    auto spred = interp.download_rgba8(eval_out.Get(), kEvalW, kEvalH);

                    std::vector<uint8_t> snaive(sf1_rgba.size(), 255);
                    for (size_t i = 0; i < sf1_rgba.size(); i += 4) {
                        for (int c = 0; c < 3; ++c) {
                            snaive[i + c] = static_cast<uint8_t>((static_cast<int>(sf1_rgba[i + c]) + static_cast<int>(sf2_rgba[i + c])) / 2);
                        }
                    }
                    const double p_ofg = psnr_rgb(spred, sgt);
                    const double p_naive = psnr_rgb(snaive, sgt);
                    gain_sum += p_ofg - p_naive;
                }
                const double gain = gain_sum / kMoments;
                std::cout << "Scene " << static_cast<int>(sc) << ": " << gain << " dB better than a 50/50 blend\n";
                ASSERT_TRUE(gain > 3.0, "TestViewport interpolation beats naive 50/50 blend vs ground truth");
            }
        }
    }

    // 4. TestViewport window start / live config update / stop lifecycle
    if (!headless) {
        ofg::TestViewport vp;
        ofg::TestViewportConfig vc{};
        vc.force_warp = force_warp;
        vc.source_fps = 48.0;
        vc.scene = ofg::TestSceneKind::MotionGrid2D;
        vc.hud = ofg::TestHudKind::Shooter;
        vc.windowed_bounds = {40, 40, 360, 280};
        ASSERT_TRUE(vp.start(vc), "TestViewport::start");
        ASSERT_TRUE(vp.hwnd() != nullptr && IsWindow(vp.hwnd()), "TestViewport HWND valid");
        Sleep(160);
        vc.scene = ofg::TestSceneKind::Orbital3D;
        vc.hud = ofg::TestHudKind::ActionRpg;
        vc.source_fps = 60.0;
        vp.update_config(vc);
        Sleep(120);
        ASSERT_TRUE(vp.rendered_frames() >= 3, "TestViewport rendered frames");
        vp.stop();
        ASSERT_TRUE(!vp.is_running() && vp.hwnd() == nullptr, "TestViewport stopped cleanly");
    }

    // 5. UserSettings custom shader params round-trip & LiveSessionController live updates
    {
        wchar_t tmp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tmp);
        std::filesystem::path p = std::filesystem::path(tmp) / L"ofg_test_tuned_settings.json";
        std::error_code ec;
        std::filesystem::remove(p, ec);

        ofg::UserSettings s{};
        ofg::ShaderParamsConfig custom{};
        custom.occ_thresh = 1.85f;
        custom.hud_diff_thresh = 0.032f;
        custom.hud_edge_thresh = 0.06f;
        custom.cut_mad_thresh = 0.16f;
        custom.cut_hist_thresh = 0.42f;
        custom.min_frame_score = 55.0f;
        custom.neural = true;
        ofg::apply_shader_params_to_settings(s, custom);
        ASSERT_TRUE(s.hud_strength == "custom", "custom hud_strength tagged");

        ASSERT_TRUE(ofg::save_user_settings(p, s), "save tuned settings");
        const auto loaded = ofg::load_user_settings(p);
        std::filesystem::remove(p, ec);
        ASSERT_TRUE(loaded.hud_strength == "custom", "loaded hud_strength custom");
        const auto resolved = ofg::resolve_shader_params(loaded.hud_strength, loaded.shader_params);
        ASSERT_TRUE(std::abs(resolved.occ_thresh - 1.85f) < 1e-3f, "occ_thresh roundtrip");
        ASSERT_TRUE(std::abs(resolved.hud_diff_thresh - 0.032f) < 1e-3f, "hud_diff_thresh roundtrip");
        ASSERT_TRUE(std::abs(resolved.hud_edge_thresh - 0.06f) < 1e-3f, "hud_edge_thresh roundtrip");
        ASSERT_TRUE(std::abs(resolved.cut_mad_thresh - 0.16f) < 1e-3f, "cut_mad_thresh roundtrip");
        ASSERT_TRUE(std::abs(resolved.cut_hist_thresh - 0.42f) < 1e-3f, "cut_hist_thresh roundtrip");
        ASSERT_TRUE(std::abs(resolved.min_frame_score - 55.0f) < 1e-3f, "min_frame_score roundtrip");
        ASSERT_TRUE(resolved.neural, "neural roundtrip");

        ofg::LiveSessionController ctrl;
        ctrl.set_shader_params(custom);
        ofg::ShaderParamsConfig got{};
        ASSERT_TRUE(ctrl.consume_shader_params(got), "consume_shader_params true when dirty");
        ASSERT_TRUE(std::abs(got.occ_thresh - 1.85f) < 1e-3f, "consume_shader_params value");
        ASSERT_TRUE(!ctrl.consume_shader_params(got), "consume_shader_params cleared after read");
        ctrl.bypass_interpolation.store(true);
        ctrl.no_foreground_gate.store(true);
        ctrl.reset();
        ASSERT_TRUE(!ctrl.bypass_interpolation.load(), "reset clears bypass_interpolation");
        ASSERT_TRUE(!ctrl.no_foreground_gate.load(), "reset clears no_foreground_gate");

        ofg::UserSettings off_s{};
        ofg::ShaderParamsConfig off_p{};
        off_p.hud_diff_thresh = 0.0f;
        off_p.hud_edge_thresh = 999.0f;
        ofg::apply_shader_params_to_settings(off_s, off_p);
        ASSERT_TRUE(off_s.hud_strength == "off", "off hud_strength tagged cleanly");
    }

    // 6. End-to-end live WGC capture + interpolation overlay on TestViewport (HW + WGC)
    if (hw_wgc_ready && !headless) {
        ofg::TestViewport vp;
        ofg::TestViewportConfig vc{};
        vc.force_warp = false;
        vc.source_fps = 48.0;
        vc.scene = ofg::TestSceneKind::Orbital3D;
        vc.hud = ofg::TestHudKind::ActionRpg;
        vc.windowed_bounds = {60, 60, 540, 360};
        ASSERT_TRUE(vp.start(vc), "Live TestViewport::start");
        Sleep(100);

        ofg::LiveSessionController ctrl;
        ctrl.no_foreground_gate.store(true);
        ofg::LiveSessionOptions lopts{};
        lopts.target_hwnd = vp.hwnd();
        lopts.capture_mode = ofg::CaptureMode::Wgc;
        lopts.no_foreground_gate = true;
        lopts.show_fps_overlay = true;
        lopts.profile_gpu = true;
        lopts.install_console_handler = false;
        lopts.register_panic_hotkey = false;
        lopts.max_seconds = 1.1;
        lopts.app_cfg.rate.target_fps = 144.0;

        ofg::ShaderParamsConfig tuned{};
        tuned.occ_thresh = 2.4f;
        ctrl.set_shader_params(tuned);

        const auto stats = ofg::run_live_session(lopts, &ctrl);

        // A driver reset must rebuild the session on the same window and keep presenting. About 1.8 s are gone before the
        // rebuild starts (0.6 s, a 1 s pause, starting and stopping), and the total must beat the 1.1 s session above.
        lopts.max_seconds = 4.0;
        lopts.simulate_device_loss_after_s = 0.6;
        const auto recovered = ofg::run_live_session(lopts, &ctrl);
        vp.stop();
        // Say what happened when this fails. Windows sometimes hands over far fewer frames than the window draws.
        std::cout << "Device loss: " << recovered.device_recoveries << " rebuilds, " << recovered.presented_frames
                  << " frames against " << stats.presented_frames << " without, ended by "
                  << recovered.exit_reason << "; captured " << recovered.captured_frames
                  << ", pauses " << recovered.pauses << ", longest gap " << recovered.max_present_gap_ms << " ms\n";
        ASSERT_TRUE(recovered.device_recoveries == 1, "session rebuilt once after device loss");
        ASSERT_TRUE(recovered.exit_reason == "max_seconds_elapsed", "recovered session ran to its time limit");
        ASSERT_TRUE(recovered.presented_frames > stats.presented_frames, "recovered session kept presenting");

        ASSERT_TRUE(stats.active_capture == "WGC", "live TestViewport uses WGC capture");
        ASSERT_TRUE(stats.captured_frames >= 15, "live TestViewport captured >= 15 frames");
        ASSERT_TRUE(stats.synthesized_frames > 0, "live TestViewport synthesized interpolated frames");
        ASSERT_TRUE(stats.presented_frames > stats.captured_frames, "live TestViewport increased frame rate");
        ASSERT_TRUE(stats.exit_reason == "max_seconds_elapsed", "live TestViewport exited cleanly on timer");
    }

    std::cout << "test_diagnostics_and_viewport passed (" << (force_warp ? "WARP" : "HW") << ")\n";
    return 0;
    } catch (const std::exception& ex) {
        std::cerr << "EXCEPTION: " << ex.what() << "\n";
        return 1;
    }
}
