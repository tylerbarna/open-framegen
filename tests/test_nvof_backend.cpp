#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"
#include "gpu/nvof_probe.h"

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
    auto probe = ofg::probe_nvof_support(ctx.device());

    ofg::FrameInterpolator interp(ctx.device(), ctx.context(), {}, {}, ofg::BackendKind::NvOf);
    interp.initialize(W, H);

    if (ctx.adapter_info().is_warp || !probe.hardware_available) {
        if (interp.active_backend() != ofg::BackendKind::Hlsl) {
            std::cerr << "Expected HLSL fallback when NVOFA is unavailable\n";
            return 1;
        }
        std::cout << "test_nvof_backend verified clean HLSL fallback on non-NVOFA adapter\n";
        return 0;
    }

    if (interp.active_backend() != ofg::BackendKind::NvOf) {
        std::cerr << "Expected NVOFA backend to activate on NVIDIA adapter\n";
        return 1;
    }

    auto t0 = interp.create_input_texture(W, H);
    auto t1 = interp.create_input_texture(W, H);
    auto t2 = interp.create_input_texture(W, H);
    auto out_tex = interp.create_output_texture(W, H);

    interp.upload_rgba8(t0.Get(), make_textured_scene(W, H, 0.0f, 0.0f), W, H);
    interp.upload_rgba8(t1.Get(), make_textured_scene(W, H, kVx, kVy), W, H);
    interp.upload_rgba8(t2.Get(), make_textured_scene(W, H, 2.0f * kVx, 2.0f * kVy), W, H);

    interp.push_frame(t0.Get());
    interp.push_frame(t1.Get());
    interp.push_frame(t2.Get());

    uint32_t fw = 0, fh = 0;
    auto flow = interp.download_flow_rg32f(&fw, &fh);
    double sum_epe = 0.0;
    uint64_t samples = 0;
    for (uint32_t y = 8; y < fh - 8; ++y) {
        for (uint32_t x = 8; x < fw - 8; ++x) {
            size_t idx = (static_cast<size_t>(y) * fw + x) * 2u;
            double dx = static_cast<double>(flow[idx + 0]) - kVx;
            double dy = static_cast<double>(flow[idx + 1]) - kVy;
            sum_epe += std::sqrt(dx * dx + dy * dy);
            ++samples;
        }
    }
    double mean_epe = sum_epe / static_cast<double>(samples);

    interp.render_phase(5.0f / 12.0f, out_tex.Get());
    auto out_px = interp.download_rgba8(out_tex.Get(), W, H);
    auto gt = make_textured_scene(W, H, (1.0f + 5.0f / 12.0f) * kVx, (1.0f + 5.0f / 12.0f) * kVy);
    double psnr = compute_interior_psnr(out_px, gt, W, H, 32);

    std::cout << "NVOFA 144Hz-phase (5/12) mean_EPE=" << mean_epe << " px, PSNR=" << psnr << " dB\n";
    if (mean_epe > 0.75 || psnr < 35.0) {
        std::cerr << "FAIL: NVOFA quality outside bounds\n";
        return 1;
    }
    return 0;
}
