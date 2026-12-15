#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> make_pan_with_hud(uint32_t w, uint32_t h, float shift_x, float shift_y) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            float sx = static_cast<float>(x) - shift_x;
            float sy = static_cast<float>(y) - shift_y;
            float r = 0.35f + 0.25f * std::sin(sx * 0.08f) + 0.15f * std::cos(sy * 0.08f);
            float g = 0.45f + 0.25f * std::cos(sx * 0.07f) + 0.15f * std::sin(sy * 0.07f);
            float b = 0.40f + 0.20f * std::sin((sx + sy) * 0.06f);
            size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            buf[idx + 0] = static_cast<uint8_t>(std::clamp(r * 255.0f, 0.0f, 255.0f));
            buf[idx + 1] = static_cast<uint8_t>(std::clamp(g * 255.0f, 0.0f, 255.0f));
            buf[idx + 2] = static_cast<uint8_t>(std::clamp(b * 255.0f, 0.0f, 255.0f));
            buf[idx + 3] = 255;

            // Crisp stationary HUD ring & crossbars at fixed screen coordinates
            bool on_hud_box = (x >= 32 && x <= 96 && y >= 32 && y <= 64) &&
                              (x == 32 || x == 96 || y == 32 || y == 64 || x == 64 || y == 48);
            if (on_hud_box) {
                buf[idx + 0] = 250;
                buf[idx + 1] = 250;
                buf[idx + 2] = 250;
            }
        }
    }
    return buf;
}

} // namespace

int main(int argc, char** argv) {
    bool force_warp = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--warp") force_warp = true;
    }

    constexpr uint32_t W = 320;
    constexpr uint32_t H = 240;

    ofg::D3D11Context ctx(force_warp);
    ofg::FrameInterpolator interp(ctx.device(), ctx.context());
    interp.initialize(W, H);

    auto t0 = interp.create_input_texture(W, H);
    auto t1 = interp.create_input_texture(W, H);
    auto t2 = interp.create_input_texture(W, H);
    auto out_tex = interp.create_output_texture(W, H);

    auto f0 = make_pan_with_hud(W, H, 0.0f, 0.0f);
    auto f1 = make_pan_with_hud(W, H, 12.0f, 4.0f);
    auto f2 = make_pan_with_hud(W, H, 24.0f, 8.0f);

    interp.upload_rgba8(t0.Get(), f0, W, H);
    interp.upload_rgba8(t1.Get(), f1, W, H);
    interp.upload_rgba8(t2.Get(), f2, W, H);

    interp.push_frame(t0.Get());
    interp.push_frame(t1.Get());
    interp.push_frame(t2.Get());
    interp.render_phase(0.5f, out_tex.Get());

    auto out_px = interp.download_rgba8(out_tex.Get(), W, H);

    double sse = 0.0;
    uint64_t count = 0;
    int max_err = 0;
    for (uint32_t y = 32; y <= 64; ++y) {
        for (uint32_t x = 32; x <= 96; ++x) {
            bool on_hud_box = (x == 32 || x == 96 || y == 32 || y == 64 || x == 64 || y == 48);
            if (!on_hud_box) continue;
            size_t idx = (static_cast<size_t>(y) * W + x) * 4u;
            for (int c = 0; c < 3; ++c) {
                int diff = std::abs(static_cast<int>(out_px[idx + c]) - static_cast<int>(f2[idx + c]));
                max_err = std::max(max_err, diff);
                sse += static_cast<double>(diff * diff);
                ++count;
            }
        }
    }

    double mse = sse / static_cast<double>(count);
    double psnr = (mse <= 1e-9) ? 99.0 : 10.0 * std::log10((255.0 * 255.0) / mse);
    std::cout << "HUD ROI PSNR=" << psnr << " dB, max_err=" << max_err << " ("
              << (ctx.adapter_info().is_warp ? "WARP" : "GPU") << ")\n";

    if (psnr < 45.0 || max_err > 2) {
        std::cerr << "FAIL: Static HUD smeared across fast panning background\n";
        return 1;
    }

    return 0;
}
