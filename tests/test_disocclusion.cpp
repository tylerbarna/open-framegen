#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> make_cel_foreground_over_textured_bg(
    uint32_t w,
    uint32_t h,
    float fg_x,
    float fg_y) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u);
    constexpr float kBoxW = 64.0f;
    constexpr float kBoxH = 80.0f;

    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float fx = static_cast<float>(x);
            const float fy = static_cast<float>(y);

            // Stationary textured background with rich multi-frequency detail
            float r = 0.25f + 0.18f * std::sin(fx * 0.09f) + 0.14f * std::cos(fy * 0.11f);
            float g = 0.42f + 0.18f * std::cos(fx * 0.07f + 0.4f) + 0.14f * std::sin(fy * 0.08f);
            float b = 0.62f + 0.16f * std::sin((fx + fy) * 0.06f);

            // Opaque cel-shaded foreground rectangle with dark outline
            if (fx >= fg_x && fx < fg_x + kBoxW && fy >= fg_y && fy < fg_y + kBoxH) {
                bool outline = (fx < fg_x + 3.0f || fx >= fg_x + kBoxW - 3.0f ||
                                fy < fg_y + 3.0f || fy >= fg_y + kBoxH - 3.0f);
                if (outline) {
                    r = 0.08f;
                    g = 0.07f;
                    b = 0.10f;
                } else {
                    float band = ((fx - fg_x) + (fy - fg_y)) > 68.0f ? 0.85f : 0.96f;
                    r = 0.96f * band;
                    g = 0.52f * band;
                    b = 0.14f * band;
                }
            }

            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            buf[idx + 0] = static_cast<uint8_t>(std::clamp(r * 255.0f, 0.0f, 255.0f));
            buf[idx + 1] = static_cast<uint8_t>(std::clamp(g * 255.0f, 0.0f, 255.0f));
            buf[idx + 2] = static_cast<uint8_t>(std::clamp(b * 255.0f, 0.0f, 255.0f));
            buf[idx + 3] = 255;
        }
    }
    return buf;
}

double roi_psnr(
    const std::vector<uint8_t>& img,
    const std::vector<uint8_t>& gt,
    uint32_t w,
    uint32_t x0,
    uint32_t y0,
    uint32_t x1,
    uint32_t y1) {
    double sse = 0.0;
    uint64_t count = 0;
    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = x0; x < x1; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            for (int c = 0; c < 3; ++c) {
                double diff = static_cast<double>(img[idx + c]) - static_cast<double>(gt[idx + c]);
                sse += diff * diff;
                ++count;
            }
        }
    }
    double mse = sse / static_cast<double>(std::max<uint64_t>(1, count));
    if (mse <= 1e-9) return 99.0;
    return 10.0 * std::log10((255.0 * 255.0) / mse);
}

} // namespace

int main(int argc, char** argv) {
    bool force_warp = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--warp") force_warp = true;
    }

    constexpr uint32_t W = 320;
    constexpr uint32_t H = 240;
    constexpr float kFgStartX = 96.0f;
    constexpr float kFgY = 80.0f;
    constexpr float kVx = 12.0f;

    ofg::D3D11Context ctx(force_warp);
    ofg::FrameInterpolator interp(ctx.device(), ctx.context());
    interp.initialize(W, H);

    auto t0 = interp.create_input_texture(W, H);
    auto t1 = interp.create_input_texture(W, H);
    auto t2 = interp.create_input_texture(W, H);
    auto out_tex = interp.create_output_texture(W, H);

    auto f0 = make_cel_foreground_over_textured_bg(W, H, kFgStartX, kFgY);
    auto f1 = make_cel_foreground_over_textured_bg(W, H, kFgStartX + kVx, kFgY);
    auto f2 = make_cel_foreground_over_textured_bg(W, H, kFgStartX + 2.0f * kVx, kFgY);
    auto gt_mid = make_cel_foreground_over_textured_bg(W, H, kFgStartX + 1.5f * kVx, kFgY);

    interp.upload_rgba8(t0.Get(), f0, W, H);
    interp.upload_rgba8(t1.Get(), f1, W, H);
    interp.upload_rgba8(t2.Get(), f2, W, H);

    interp.push_frame(t0.Get());
    interp.push_frame(t1.Get());
    interp.push_frame(t2.Get());
    interp.render_phase(0.5f, out_tex.Get());
    auto out_px = interp.download_rgba8(out_tex.Get(), W, H);

    // Naive 50/50 blend between f1 and f2
    std::vector<uint8_t> naive_px(f1.size(), 255);
    for (size_t i = 0; i < f1.size(); i += 4) {
        for (int c = 0; c < 3; ++c) {
            naive_px[i + c] = static_cast<uint8_t>((static_cast<int>(f1[i + c]) + static_cast<int>(f2[i + c])) / 2);
        }
    }

    // Disocclusion wake: trailing edge where f1 had foreground [108..114) and gt_mid/f2 have background
    const uint32_t wake_x0 = static_cast<uint32_t>(kFgStartX + kVx);
    const uint32_t wake_x1 = static_cast<uint32_t>(kFgStartX + 1.5f * kVx);
    const uint32_t wake_y0 = static_cast<uint32_t>(kFgY) + 4;
    const uint32_t wake_y1 = static_cast<uint32_t>(kFgY) + 76;

    const double wake_psnr_ofg = roi_psnr(out_px, gt_mid, W, wake_x0, wake_y0, wake_x1, wake_y1);
    const double wake_psnr_naive = roi_psnr(naive_px, gt_mid, W, wake_x0, wake_y0, wake_x1, wake_y1);

    // Leading occlusion zone: where f2 has foreground [184..190) and gt_mid/f1 have background
    const uint32_t occ_x0 = static_cast<uint32_t>(kFgStartX + 1.5f * kVx + 64.0f);
    const uint32_t occ_x1 = static_cast<uint32_t>(kFgStartX + 2.0f * kVx + 64.0f);
    const double occ_psnr_ofg = roi_psnr(out_px, gt_mid, W, occ_x0, wake_y0, occ_x1, wake_y1);
    const double occ_psnr_naive = roi_psnr(naive_px, gt_mid, W, occ_x0, wake_y0, occ_x1, wake_y1);

    std::cout << "Disocclusion wake PSNR: OFG=" << wake_psnr_ofg << " dB vs Naive 50/50=" << wake_psnr_naive << " dB\n";
    std::cout << "Leading occlusion PSNR: OFG=" << occ_psnr_ofg << " dB vs Naive 50/50=" << occ_psnr_naive << " dB\n";

    if (wake_psnr_ofg < wake_psnr_naive + 3.0) {
        std::cerr << "FAIL: Disocclusion wake PSNR did not beat naive 50/50 blend by >= 3 dB\n";
        return 1;
    }
    if (occ_psnr_ofg < occ_psnr_naive + 3.0) {
        std::cerr << "FAIL: Leading occlusion PSNR did not beat naive 50/50 blend by >= 3 dB\n";
        return 1;
    }

    // Verify optional VRAM-resident FPS overlay renders visibly without touching alpha=0.5 test above
    interp.render_fps_overlay(out_tex.Get(), "OFG 60->144 FPS | HLSL | 6.9ms");
    auto hud_px = interp.download_rgba8(out_tex.Get(), W, H);
    if (hud_px == out_px) {
        std::cerr << "FAIL: render_fps_overlay produced no pixel changes\n";
        return 1;
    }

    std::cout << "test_disocclusion passed (" << (ctx.adapter_info().is_warp ? "WARP" : "GPU") << ")\n";
    return 0;
}
