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

std::vector<uint8_t> make_cel_box_over_bg(uint32_t w, uint32_t h, float fg_x, float fg_y) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u);
    constexpr float kBoxW = 64.0f;
    constexpr float kBoxH = 80.0f;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float fx = static_cast<float>(x);
            const float fy = static_cast<float>(y);
            float r = 0.25f + 0.18f * std::sin(fx * 0.09f) + 0.14f * std::cos(fy * 0.11f);
            float g = 0.42f + 0.18f * std::cos(fx * 0.07f + 0.4f) + 0.14f * std::sin(fy * 0.08f);
            float b = 0.62f + 0.16f * std::sin((fx + fy) * 0.06f);
            if (fx >= fg_x && fx < fg_x + kBoxW && fy >= fg_y && fy < fg_y + kBoxH) {
                bool outline = (fx < fg_x + 3.0f || fx >= fg_x + kBoxW - 3.0f ||
                                fy < fg_y + 3.0f || fy >= fg_y + kBoxH - 3.0f);
                if (outline) { r = 0.08f; g = 0.07f; b = 0.10f; }
                else { r = 0.92f; g = 0.48f; b = 0.14f; }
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

double compute_roi_psnr(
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
        // The network only works on NVIDIA's motion. Switched on here, it must change nothing.
        auto render = [&](bool neural) {
            ofg::ShaderParamsConfig params{};
            params.neural = neural;
            ofg::FrameInterpolator one(ctx.device(), ctx.context(), params, {}, ofg::BackendKind::NvOf);
            one.initialize(W, H);
            auto in = one.create_input_texture(W, H);
            auto out = one.create_output_texture(W, H);
            for (int i = 0; i < 3; ++i) {
                const float k = static_cast<float>(i);
                one.upload_rgba8(in.Get(), make_textured_scene(W, H, k * kVx, k * kVy), W, H);
                one.push_frame(in.Get());
            }
            one.render_phase(0.5f, out.Get());
            return one.neural_active() ? std::vector<uint8_t>{} : one.download_rgba8(out.Get(), W, H);
        };
        if (render(true).empty() || render(true) != render(false)) {
            std::cerr << "FAIL: The motion network changes the picture without NVIDIA's motion\n";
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

    // Fast moving foreground box (20 px/frame) occlusion & disocclusion midpoint accuracy check
    {
        constexpr float kStartX = 80.0f;
        constexpr float kBoxY = 80.0f;
        constexpr float kFastVx = 20.0f;
        interp.reset_temporal_state();

        auto bf0 = make_cel_box_over_bg(W, H, kStartX, kBoxY);
        auto bf1 = make_cel_box_over_bg(W, H, kStartX + kFastVx, kBoxY);
        auto bf2 = make_cel_box_over_bg(W, H, kStartX + 2.0f * kFastVx, kBoxY);
        auto bgt = make_cel_box_over_bg(W, H, kStartX + 1.5f * kFastVx, kBoxY);

        interp.upload_rgba8(t0.Get(), bf0, W, H);
        interp.push_frame(t0.Get());
        interp.upload_rgba8(t1.Get(), bf1, W, H);
        interp.push_frame(t1.Get());
        interp.upload_rgba8(t2.Get(), bf2, W, H);
        interp.push_frame(t2.Get());
        interp.render_phase(0.5f, out_tex.Get());
        auto bout = interp.download_rgba8(out_tex.Get(), W, H);

        std::vector<uint8_t> naive_px(bf1.size(), 255);
        for (size_t i = 0; i < bf1.size(); i += 4) {
            for (int c = 0; c < 3; ++c) {
                naive_px[i + c] = static_cast<uint8_t>((static_cast<int>(bf1[i + c]) + static_cast<int>(bf2[i + c])) / 2);
            }
        }

        const uint32_t wy0 = static_cast<uint32_t>(kBoxY) + 4;
        const uint32_t wy1 = static_cast<uint32_t>(kBoxY) + 76;
        const uint32_t wx0 = static_cast<uint32_t>(kStartX + kFastVx);
        const uint32_t wx1 = static_cast<uint32_t>(kStartX + 1.5f * kFastVx);
        const uint32_t ox0 = static_cast<uint32_t>(kStartX + 1.5f * kFastVx + 64.0f);
        const uint32_t ox1 = static_cast<uint32_t>(kStartX + 2.0f * kFastVx + 64.0f);

        const double wake_nvof = compute_roi_psnr(bout, bgt, W, wx0, wy0, wx1, wy1);
        const double wake_naive = compute_roi_psnr(naive_px, bgt, W, wx0, wy0, wx1, wy1);
        const double occ_nvof = compute_roi_psnr(bout, bgt, W, ox0, wy0, ox1, wy1);
        const double occ_naive = compute_roi_psnr(naive_px, bgt, W, ox0, wy0, ox1, wy1);
        std::cout << "NVOFA fast-fg (20px) wake=" << wake_nvof << " dB (naive=" << wake_naive
                  << "), occ=" << occ_nvof << " dB (naive=" << occ_naive << ")\n";
        if (wake_nvof < wake_naive + 6.0 || occ_nvof < occ_naive + 6.0) {
            std::cerr << "FAIL: NVOFA midpoint occlusion/disocclusion below threshold\n";
            return 1;
        }
    }

    // The same smooth motion with the network on: it has to run, and must not spoil what the hardware gets right
    {
        ofg::ShaderParamsConfig params{};
        params.neural = true;
        ofg::FrameInterpolator with_network(ctx.device(), ctx.context(), params, {}, ofg::BackendKind::NvOf);
        with_network.initialize(W + 37, H + 21);  // a size change must not get in the way
        with_network.initialize(W, H);
        if (!with_network.neural_active()) {
            std::cerr << "FAIL: The motion network is not running\n";
            return 1;
        }
        for (int i = 0; i < 3; ++i) {
            const float k = static_cast<float>(i);
            with_network.upload_rgba8(t0.Get(), make_textured_scene(W, H, k * kVx, k * kVy), W, H);
            with_network.push_frame(t0.Get());
        }
        with_network.render_phase(5.0f / 12.0f, out_tex.Get());
        const double psnr_network = compute_interior_psnr(with_network.download_rgba8(out_tex.Get(), W, H), gt, W, H, 32);
        std::cout << "NVOFA with network PSNR=" << psnr_network << " dB\n";
        if (psnr_network < 50.0) {
            std::cerr << "FAIL: The motion network spoils smooth motion\n";
            return 1;
        }
    }
    return 0;
}
