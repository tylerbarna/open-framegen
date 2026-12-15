#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    bool force_warp = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--warp") force_warp = true;
    }

    constexpr uint32_t W = 256;
    constexpr uint32_t H = 256;

    ofg::D3D11Context ctx(force_warp);
    ofg::FrameInterpolator interp(ctx.device(), ctx.context());
    interp.initialize(W, H);

    auto t0 = interp.create_input_texture(W, H);
    auto t1 = interp.create_input_texture(W, H);
    auto out_tex = interp.create_output_texture(W, H);

    // Frame A: dark blue/black scene; Frame B: bright orange/white scene (hard scene cut)
    std::vector<uint8_t> frame_a(W * H * 4u);
    std::vector<uint8_t> frame_b(W * H * 4u);
    for (size_t i = 0; i < W * H; ++i) {
        frame_a[i * 4 + 0] = 20;
        frame_a[i * 4 + 1] = 25;
        frame_a[i * 4 + 2] = 45;
        frame_a[i * 4 + 3] = 255;

        frame_b[i * 4 + 0] = 240;
        frame_b[i * 4 + 1] = 210;
        frame_b[i * 4 + 2] = 170;
        frame_b[i * 4 + 3] = 255;
    }

    interp.upload_rgba8(t0.Get(), frame_a, W, H);
    interp.upload_rgba8(t1.Get(), frame_b, W, H);
    interp.push_frame(t0.Get());
    interp.push_frame(t1.Get());

    if (interp.read_cut_flag() != 1u) {
        std::cerr << "Expected cut_flag == 1 on hard scene cut, got " << interp.read_cut_flag() << "\n";
        return 1;
    }

    interp.render_phase(0.5f, out_tex.Get());
    auto out_px = interp.download_rgba8(out_tex.Get(), W, H);
    if (out_px != frame_b) {
        std::cerr << "Hard scene cut did not produce bit-exact Frame B passthrough\n";
        return 1;
    }

    // Small local change must NOT trigger a scene cut
    std::vector<uint8_t> frame_b_minor = frame_b;
    for (uint32_t y = 100; y < 120; ++y) {
        for (uint32_t x = 100; x < 120; ++x) {
            size_t idx = (static_cast<size_t>(y) * W + x) * 4u;
            frame_b_minor[idx + 0] = 180;
        }
    }
    interp.upload_rgba8(t0.Get(), frame_b_minor, W, H);
    interp.push_frame(t0.Get());
    if (interp.read_cut_flag() != 0u) {
        std::cerr << "False-positive scene cut triggered on minor frame change\n";
        return 1;
    }

    // Subtle global brightness drift (5%) must NOT trigger a false-positive histogram cut
    std::vector<uint8_t> frame_b_drift = frame_b_minor;
    for (size_t i = 0; i < W * H; ++i) {
        frame_b_drift[i * 4 + 0] = static_cast<uint8_t>(std::min(255, frame_b_drift[i * 4 + 0] + 12));
        frame_b_drift[i * 4 + 1] = static_cast<uint8_t>(std::min(255, frame_b_drift[i * 4 + 1] + 12));
        frame_b_drift[i * 4 + 2] = static_cast<uint8_t>(std::min(255, frame_b_drift[i * 4 + 2] + 12));
    }
    interp.upload_rgba8(t1.Get(), frame_b_drift, W, H);
    interp.push_frame(t1.Get());
    if (interp.read_cut_flag() != 0u) {
        std::cerr << "False-positive scene cut triggered on 5% brightness drift\n";
        return 1;
    }

    // Iso-mean-luma hard cut (bimodal dark/bright blocks -> uniform mid-luma) with MAD ~0.18 but disjoint histogram
    std::vector<uint8_t> frame_bimodal(W * H * 4u);
    std::vector<uint8_t> frame_mid(W * H * 4u);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            bool hi = (((x / 32) + (y / 32)) % 2) == 0;
            uint8_t v = hi ? 175 : 85; // mean 130, MAD vs 130 = 45/255 = 0.176 < 0.22!
            size_t idx = (static_cast<size_t>(y) * W + x) * 4u;
            frame_bimodal[idx + 0] = v;
            frame_bimodal[idx + 1] = v;
            frame_bimodal[idx + 2] = v;
            frame_bimodal[idx + 3] = 255;
            frame_mid[idx + 0] = 130;
            frame_mid[idx + 1] = 130;
            frame_mid[idx + 2] = 130;
            frame_mid[idx + 3] = 255;
        }
    }
    interp.upload_rgba8(t0.Get(), frame_bimodal, W, H);
    interp.upload_rgba8(t1.Get(), frame_mid, W, H);
    interp.push_frame(t0.Get());
    interp.push_frame(t1.Get());
    if (interp.read_cut_flag() != 1u) {
        std::cerr << "Expected 64-bin histogram cut on iso-mean-luma scene cut (MAD=0.176, hist_l1=1.0)\n";
        return 1;
    }

    std::cout << "test_scene_cut passed (" << (ctx.adapter_info().is_warp ? "WARP" : "GPU") << ")\n";
    return 0;
}
