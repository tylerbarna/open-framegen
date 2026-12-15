#include "core/config.h"
#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"
#include "pacing/frame_pacer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> make_synthetic_frame(uint32_t w, uint32_t h, float shift_x, float shift_y) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            float sx = static_cast<float>(x) - shift_x;
            float sy = static_cast<float>(y) - shift_y;
            float v1 = 0.5f + 0.35f * std::sin(sx * 0.045f) * std::cos(sy * 0.045f);
            float v2 = 0.5f + 0.35f * std::sin((sx + sy) * 0.025f);
            float v3 = 0.5f + 0.35f * std::cos((sx - sy) * 0.035f);
            size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            buf[idx + 0] = static_cast<uint8_t>(std::clamp(v1 * 255.0f, 0.0f, 255.0f));
            buf[idx + 1] = static_cast<uint8_t>(std::clamp(v2 * 255.0f, 0.0f, 255.0f));
            buf[idx + 2] = static_cast<uint8_t>(std::clamp(v3 * 255.0f, 0.0f, 255.0f));
            buf[idx + 3] = 255;
        }
    }
    return buf;
}

double median(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    return vals[vals.size() / 2];
}

double p99(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    size_t idx = std::min(vals.size() - 1, (vals.size() * 99) / 100);
    return vals[idx];
}

} // namespace

int main(int argc, char** argv) {
    uint32_t width = 2560;
    uint32_t height = 1440;
    double target_fps = 144.0;
    double input_fps = 60.0;
    int iters = 30;
    bool force_warp = false;
    ofg::BackendKind backend = ofg::BackendKind::Auto;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--width" && i + 1 < argc) width = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--height" && i + 1 < argc) height = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--target-fps" && i + 1 < argc) target_fps = std::stod(argv[++i]);
        else if (arg == "--input-fps" && i + 1 < argc) input_fps = std::stod(argv[++i]);
        else if (arg == "--iters" && i + 1 < argc) iters = std::stoi(argv[++i]);
        else if (arg == "--warp") force_warp = true;
        else if (arg == "--backend" && i + 1 < argc) {
            std::string b = argv[++i];
            if (b == "hlsl") backend = ofg::BackendKind::Hlsl;
            else if (b == "nvof") backend = ofg::BackendKind::NvOf;
            else backend = ofg::BackendKind::Auto;
        }
    }

    try {
        ofg::D3D11Context ctx(force_warp);
        ofg::FrameInterpolator interp(ctx.device(), ctx.context(), {}, {}, backend);
        interp.initialize(width, height);
        interp.set_profiling_enabled(true);

        const char* active_name = (interp.active_backend() == ofg::BackendKind::NvOf) ? "NVOFA" : "HLSL";
        std::wcout << L"ofg-bench adapter: " << ctx.adapter_info().description
                   << L" (" << width << L"x" << height << L", "
                   << input_fps << L" -> " << target_fps << L" Hz, " << iters << L" cycles, backend="
                   << (interp.active_backend() == ofg::BackendKind::NvOf ? L"NVOFA" : L"HLSL") << L")\n";

        auto tex0 = interp.create_input_texture(width, height);
        auto tex1 = interp.create_input_texture(width, height);
        auto tex2 = interp.create_input_texture(width, height);
        auto out_tex = interp.create_output_texture(width, height);

        interp.upload_rgba8(tex0.Get(), make_synthetic_frame(width, height, 0.0f, 0.0f), width, height);
        interp.upload_rgba8(tex1.Get(), make_synthetic_frame(width, height, 6.0f, 2.0f), width, height);
        interp.upload_rgba8(tex2.Get(), make_synthetic_frame(width, height, 12.0f, 4.0f), width, height);

        // Warm up 3 frames
        interp.push_frame(tex0.Get());
        interp.push_frame(tex1.Get());
        interp.push_frame(tex2.Get());
        interp.render_phase(0.5f, out_tex.Get());
        ctx.context()->Flush();

        ofg::TargetRateConfig rcfg{};
        rcfg.target_fps = target_fps;
        ofg::FramePacer pacer(rcfg);

        const uint64_t t_in_us = static_cast<uint64_t>(std::llround(1000000.0 / input_fps));
        std::vector<double> copy_ms, p0_ms, p1_ms, p2_ms, p3_ms, p4_ms, cycle_ms;

        ID3D11Texture2D* inputs[3] = {tex0.Get(), tex1.Get(), tex2.Get()};
        for (int i = 0; i < iters + 2; ++i) {
            uint64_t arrival = static_cast<uint64_t>(i) * t_in_us;
            auto jobs = pacer.on_input_frame(arrival);
            interp.push_frame(inputs[i % 3]);

            if (i < 2) continue;

            const auto& t = interp.last_timings();
            double this_cycle_warp = 0.0;
            for (const auto& j : jobs) {
                if (!j.is_passthrough_only) {
                    interp.render_phase(j.alpha, out_tex.Get());
                    p4_ms.push_back(interp.last_timings().pass4_warp_ms);
                    this_cycle_warp += interp.last_timings().pass4_warp_ms;
                }
            }
            copy_ms.push_back(t.copy_ms);
            p0_ms.push_back(t.pass0_pyramid_cut_ms);
            p1_ms.push_back(t.pass1_flow_ms);
            p2_ms.push_back(t.pass2_disocclusion_ms);
            p3_ms.push_back(t.pass3_hud_mask_ms);
            cycle_ms.push_back(t.analysis_total_ms() + this_cycle_warp);
        }

        std::cout << std::fixed << std::setprecision(3);
        std::cout << "Backend:              " << active_name << "\n";
        std::cout << "Median Copy:          " << median(copy_ms) << " ms\n";
        std::cout << "Median Pass 0 (Cut):  " << median(p0_ms) << " ms\n";
        std::cout << "Median Pass 1 (Flow): " << median(p1_ms) << " ms\n";
        std::cout << "Median Pass 2 (Occ):  " << median(p2_ms) << " ms\n";
        std::cout << "Median Pass 3 (HUD):  " << median(p3_ms) << " ms\n";
        std::cout << "Median Pass 4 (Warp): " << median(p4_ms) << " ms / synthetic frame\n";
        std::cout << "Median Full Cycle:    " << median(cycle_ms) << " ms (P99=" << p99(cycle_ms) << " ms)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "ofg-bench failed: " << ex.what() << "\n";
        return 1;
    }
}
