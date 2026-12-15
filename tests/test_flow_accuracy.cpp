#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> make_textured_scene(uint32_t w, uint32_t h, float shift_x, float shift_y) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            float sx = static_cast<float>(x) - shift_x;
            float sy = static_cast<float>(y) - shift_y;
            float r = 0.5f + 0.25f * std::sin(sx * 0.06f) + 0.15f * std::cos(sy * 0.09f) + 0.08f * std::sin((sx + sy) * 0.17f);
            float g = 0.5f + 0.22f * std::cos(sx * 0.05f) + 0.18f * std::sin(sy * 0.08f) + 0.08f * std::cos((sx - sy) * 0.14f);
            float b = 0.5f + 0.20f * std::sin(sx * 0.07f + 1.0f) + 0.18f * std::cos(sy * 0.06f + 0.5f);
            size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            buf[idx + 0] = static_cast<uint8_t>(std::clamp(r * 255.0f, 0.0f, 255.0f));
            buf[idx + 1] = static_cast<uint8_t>(std::clamp(g * 255.0f, 0.0f, 255.0f));
            buf[idx + 2] = static_cast<uint8_t>(std::clamp(b * 255.0f, 0.0f, 255.0f));
            buf[idx + 3] = 255;
        }
    }
    return buf;
}

double compute_interior_psnr(
    const std::vector<uint8_t>& a,
    const std::vector<uint8_t>& b,
    uint32_t w,
    uint32_t h,
    uint32_t margin) {
    double sse = 0.0;
    uint64_t count = 0;
    for (uint32_t y = margin; y < h - margin; ++y) {
        for (uint32_t x = margin; x < w - margin; ++x) {
            size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            for (int c = 0; c < 3; ++c) {
                double diff = static_cast<double>(a[idx + c]) - static_cast<double>(b[idx + c]);
                sse += diff * diff;
                ++count;
            }
        }
    }
    double mse = sse / static_cast<double>(count);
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
    constexpr float kVx = 6.0f;
    constexpr float kVy = 4.0f;

    ofg::D3D11Context ctx(force_warp);
    ofg::FrameInterpolator interp(ctx.device(), ctx.context());
    interp.initialize(W, H);

    auto t0 = interp.create_input_texture(W, H);
    auto t1 = interp.create_input_texture(W, H);
    auto t2 = interp.create_input_texture(W, H);
    auto out_tex = interp.create_output_texture(W, H);

    auto f0 = make_textured_scene(W, H, 0.0f, 0.0f);
    auto f1 = make_textured_scene(W, H, kVx, kVy);
    auto f2 = make_textured_scene(W, H, 2.0f * kVx, 2.0f * kVy);

    interp.upload_rgba8(t0.Get(), f0, W, H);
    interp.upload_rgba8(t1.Get(), f1, W, H);
    interp.upload_rgba8(t2.Get(), f2, W, H);

    interp.push_frame(t0.Get());
    interp.push_frame(t1.Get());
    interp.push_frame(t2.Get());

    uint32_t fw = 0, fh = 0;
    auto flow = interp.download_flow_rg32f(&fw, &fh);
    double sum_epe = 0.0;
    uint64_t flow_samples = 0;
    for (uint32_t y = 8; y < fh - 8; ++y) {
        for (uint32_t x = 8; x < fw - 8; ++x) {
            size_t idx = (static_cast<size_t>(y) * fw + x) * 2u;
            double dx = static_cast<double>(flow[idx + 0]) - kVx;
            double dy = static_cast<double>(flow[idx + 1]) - kVy;
            sum_epe += std::sqrt(dx * dx + dy * dy);
            ++flow_samples;
        }
    }
    double mean_epe = sum_epe / static_cast<double>(flow_samples);

    // Check both 120 Hz midpoint (0.5) and 144 Hz fractional phase (5/12)
    const float phases[2] = {0.5f, 5.0f / 12.0f};
    for (float alpha : phases) {
        interp.render_phase(alpha, out_tex.Get());
        auto out_px = interp.download_rgba8(out_tex.Get(), W, H);
        auto gt = make_textured_scene(W, H, (1.0f + alpha) * kVx, (1.0f + alpha) * kVy);
        double psnr = compute_interior_psnr(out_px, gt, W, H, 32);
        std::cout << "alpha=" << alpha << " mean_EPE=" << mean_epe << " px, PSNR=" << psnr << " dB\n";
        if (psnr < 36.0) {
            std::cerr << "FAIL: Interpolated PSNR below 36 dB (" << psnr << " dB)\n";
            return 1;
        }
    }

    if (mean_epe > 0.50) {
        std::cerr << "FAIL: Flow endpoint error above 0.50 px (" << mean_epe << " px)\n";
        return 1;
    }

    // Verify Balanced and Performance HLSL presets also maintain solid flow accuracy
    for (ofg::QualityPreset qp : {ofg::QualityPreset::Balanced, ofg::QualityPreset::Performance}) {
        ofg::FrameInterpolator qinterp(ctx.device(), ctx.context(), {}, {}, ofg::BackendKind::Hlsl, qp);
        qinterp.initialize(W, H);
        qinterp.upload_rgba8(t0.Get(), f0, W, H);
        qinterp.upload_rgba8(t1.Get(), f1, W, H);
        qinterp.upload_rgba8(t2.Get(), f2, W, H);
        qinterp.push_frame(t0.Get());
        qinterp.push_frame(t1.Get());
        qinterp.push_frame(t2.Get());
        qinterp.render_phase(0.5f, out_tex.Get());
        auto qout = qinterp.download_rgba8(out_tex.Get(), W, H);
        auto qgt = make_textured_scene(W, H, 1.5f * kVx, 1.5f * kVy);
        double qpsnr = compute_interior_psnr(qout, qgt, W, H, 32);
        std::cout << "preset=" << (qp == ofg::QualityPreset::Balanced ? "Balanced" : "Performance")
                  << " alpha=0.5 PSNR=" << qpsnr << " dB\n";
        if (qpsnr < 33.0) {
            std::cerr << "FAIL: Preset PSNR below 33 dB (" << qpsnr << " dB)\n";
            return 1;
        }
    }

    std::cout << "test_flow_accuracy passed (" << (ctx.adapter_info().is_warp ? "WARP" : "GPU") << ")\n";
    return 0;
}
