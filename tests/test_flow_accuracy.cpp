#include "gpu_test_harness.h"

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

// Random blobs in three sizes. Nothing repeats, so only the true motion fits.
std::vector<uint8_t> make_noise_scene(uint32_t w, uint32_t h, int shift_x) {
    auto lattice = [](int x, int y, int seed) {
        uint32_t v = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u + static_cast<uint32_t>(seed) * 2147483647u;
        v = (v ^ (v >> 13)) * 1274126177u;
        return static_cast<float>((v ^ (v >> 16)) & 0xFFFFu) / 65535.0f;
    };
    auto noise = [&](float x, float y, float cell, int seed) {
        const float gx = x / cell;
        const float gy = y / cell;
        const int ix = static_cast<int>(std::floor(gx));
        const int iy = static_cast<int>(std::floor(gy));
        const float fx = gx - std::floor(gx);
        const float fy = gy - std::floor(gy);
        const float top = lattice(ix, iy, seed) * (1.0f - fx) + lattice(ix + 1, iy, seed) * fx;
        const float bottom = lattice(ix, iy + 1, seed) * (1.0f - fx) + lattice(ix + 1, iy + 1, seed) * fx;
        return top * (1.0f - fy) + bottom * fy;
    };
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u, 255);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float sx = static_cast<float>(static_cast<int>(x) - shift_x);
            const float sy = static_cast<float>(y);
            for (int c = 0; c < 3; ++c) {
                const float v = 0.5f * noise(sx, sy, 90.0f, c) + 0.3f * noise(sx, sy, 34.0f, c + 3) + 0.2f * noise(sx, sy, 13.0f, c + 6);
                buf[(static_cast<size_t>(y) * w + x) * 4u + c] = static_cast<uint8_t>(std::clamp(v * 255.0f, 0.0f, 255.0f));
            }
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

    ofg_test::GpuTestSession gpu(force_warp);
    gpu.initialize(W, H);

    auto t0 = gpu.create_input(W, H);
    auto t1 = gpu.create_input(W, H);
    auto t2 = gpu.create_input(W, H);
    auto out_tex = gpu.create_output(W, H);

    auto f0 = make_textured_scene(W, H, 0.0f, 0.0f);
    auto f1 = make_textured_scene(W, H, kVx, kVy);
    auto f2 = make_textured_scene(W, H, 2.0f * kVx, 2.0f * kVy);

    gpu.upload_rgba8(t0, f0, W, H);
    gpu.upload_rgba8(t1, f1, W, H);
    gpu.upload_rgba8(t2, f2, W, H);

    gpu.push_frame(t0);
    gpu.push_frame(t1);
    gpu.push_frame(t2);

    uint32_t fw = 0, fh = 0;
    auto flow = gpu.download_flow_rg32f(&fw, &fh);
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
        gpu.render_phase(alpha, out_tex);
        auto out_px = gpu.download_rgba8(out_tex, W, H);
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

    // Verify Balanced and Performance shader presets also maintain solid flow accuracy
    for (ofg::QualityPreset qp : {ofg::QualityPreset::Balanced, ofg::QualityPreset::Performance}) {
        ofg_test::GpuTestSession qgpu(force_warp, ofg::BackendKind::Auto, qp);
        qgpu.initialize(W, H);
        auto qt0 = qgpu.create_input(W, H);
        auto qt1 = qgpu.create_input(W, H);
        auto qt2 = qgpu.create_input(W, H);
        auto qout_tex = qgpu.create_output(W, H);
        qgpu.upload_rgba8(qt0, f0, W, H);
        qgpu.upload_rgba8(qt1, f1, W, H);
        qgpu.upload_rgba8(qt2, f2, W, H);
        qgpu.push_frame(qt0);
        qgpu.push_frame(qt1);
        qgpu.push_frame(qt2);
        qgpu.render_phase(0.5f, qout_tex);
        auto qout = qgpu.download_rgba8(qout_tex, W, H);
        auto qgt = make_textured_scene(W, H, 1.5f * kVx, 1.5f * kVy);
        double qpsnr = compute_interior_psnr(qout, qgt, W, H, 32);
        std::cout << "preset=" << (qp == ofg::QualityPreset::Balanced ? "Balanced" : "Performance")
                  << " alpha=0.5 PSNR=" << qpsnr << " dB\n";
        if (qpsnr < 33.0) {
            std::cerr << "FAIL: Preset PSNR below 33 dB (" << qpsnr << " dB)\n";
            return 1;
        }
    }

#ifdef _WIN32
    // Very fast camera turns: 200 px per frame is twice the reach of the 1/16 level, and the flow hardware loses 320 px.
    struct PanCase {
        ofg::BackendKind backend;
        ofg::QualityPreset quality;
        int shift;
    };
    const PanCase pan_cases[] = {
        {ofg::BackendKind::Hlsl, ofg::QualityPreset::Quality, 200},
        {ofg::BackendKind::Hlsl, ofg::QualityPreset::Balanced, 200},
        {ofg::BackendKind::Hlsl, ofg::QualityPreset::Performance, 200},
        {ofg::BackendKind::NvOf, ofg::QualityPreset::Quality, 320},  // falls back to HLSL without the hardware
    };
    for (const PanCase& pc : pan_cases) {
        constexpr uint32_t kPanW = 1280;
        constexpr uint32_t kPanH = 720;
        const int kPan = pc.shift;
        ofg_test::GpuTestSession pan(force_warp, pc.backend, pc.quality);
        pan.initialize(kPanW, kPanH);
        for (int i = 0; i < 3; ++i) {
            auto tex = pan.create_input(kPanW, kPanH);
            pan.upload_rgba8(tex, make_noise_scene(kPanW, kPanH, i * kPan), kPanW, kPanH);
            pan.push_frame(tex);
        }
        auto pan_out = pan.create_output(kPanW, kPanH);
        pan.render_phase(0.5f, pan_out);
        const double pan_psnr = compute_interior_psnr(
            pan.download_rgba8(pan_out, kPanW, kPanH), make_noise_scene(kPanW, kPanH, kPan + kPan / 2), kPanW, kPanH, 240);
        std::cout << "backend=" << static_cast<int>(pan.interp.active_backend()) << " preset=" << static_cast<int>(pc.quality) << " fast pan of " << kPan << " px PSNR=" << pan_psnr << " dB\n";
        if (pan_psnr < 30.0) {
            std::cerr << "FAIL: Fast pan was not followed (" << pan_psnr << " dB)\n";
            return 1;
        }
    }
#endif

    std::cout << "test_flow_accuracy passed (" << gpu.backend_tag() << ")\n";
    return 0;
}
