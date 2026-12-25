#include "gpu_test_harness.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool in_glass_outline(uint32_t x, uint32_t y) {
    const bool inside = x >= 180 && x <= 270 && y >= 120 && y <= 190;
    return inside && (x <= 181 || x >= 269 || y <= 121 || y >= 189);
}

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

            // See-through panel outline: half white, half whatever scrolls past behind it.
            const bool on_glass = in_glass_outline(x, y);
            if (on_glass) {
                for (int c = 0; c < 3; ++c) buf[idx + c] = static_cast<uint8_t>((buf[idx + c] + 255) / 2);
            }
        }
    }
    return buf;
}

// Busy, high-contrast scenery sliding past, with or without a faint see-through panel outline on top.
std::vector<uint8_t> make_busy_pan(uint32_t w, uint32_t h, uint32_t shift, bool with_outline) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u, 255);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t v = ((x + 4096u - shift) / 4u) * 374761393u + (y / 4u) * 668265263u;
            v = (v ^ (v >> 13)) * 1274126177u;
            v ^= v >> 16;
            const size_t i = (static_cast<size_t>(y) * w + x) * 4u;
            for (uint32_t c = 0; c < 3u; ++c) {
                uint32_t value = 20u + ((v >> (8u * c)) & 255u) * 150u / 255u;
                if (with_outline && in_glass_outline(x, y)) value = (value * 55u + 255u * 45u) / 100u;
                buf[i + c] = static_cast<uint8_t>(value);
            }
        }
    }
    return buf;
}

constexpr uint32_t kBarTop = 205;
constexpr uint32_t kBarBottom = 217;

// Scenery sliding up behind a solid green bar near the lower edge of the screen.
std::vector<uint8_t> make_bar_over_pan(uint32_t w, uint32_t h, float shift_y) {
    auto buf = make_pan_with_hud(w, h, 0.0f, shift_y);
    for (uint32_t y = kBarTop; y < kBarBottom; ++y) {
        for (uint32_t x = 60; x < 260; ++x) {
            const size_t i = (static_cast<size_t>(y) * w + x) * 4u;
            buf[i + 0] = 150;
            buf[i + 1] = 235;
            buf[i + 2] = 35;
        }
    }
    return buf;
}

// Share of the outline that the HUD mask covers, in percent.
template <typename Session>
double outline_coverage(Session& gpu, uint32_t w, uint32_t h) {
    const auto mask = gpu.interp.download_hud_mask_r8();
    uint32_t total = 0, covered = 0;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            if (!in_glass_outline(x, y)) continue;
            ++total;
            if (mask[static_cast<size_t>(y) * w + x] > 127) ++covered;
        }
    }
    return 100.0 * covered / total;
}

} // namespace

int main(int argc, char** argv) {
    bool force_warp = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--warp") force_warp = true;
    }

    constexpr uint32_t W = 320;
    constexpr uint32_t H = 240;

    ofg_test::GpuTestSession gpu(force_warp);
    gpu.initialize(W, H);

    auto t0 = gpu.create_input(W, H);
    auto t1 = gpu.create_input(W, H);
    auto t2 = gpu.create_input(W, H);
    auto out_tex = gpu.create_output(W, H);

    auto f0 = make_pan_with_hud(W, H, 0.0f, 0.0f);
    auto f1 = make_pan_with_hud(W, H, 12.0f, 4.0f);
    auto f2 = make_pan_with_hud(W, H, 24.0f, 8.0f);

    gpu.upload_rgba8(t0, f0, W, H);
    gpu.upload_rgba8(t1, f1, W, H);
    gpu.upload_rgba8(t2, f2, W, H);

    gpu.push_frame(t0);
    gpu.push_frame(t1);
    gpu.push_frame(t2);
    gpu.render_phase(0.5f, out_tex);

    auto out_px = gpu.download_rgba8(out_tex, W, H);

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
              << gpu.backend_tag() << ")\n";

    if (psnr < 45.0 || max_err > 2) {
        std::cerr << "FAIL: Static HUD smeared across fast panning background\n";
        return 1;
    }

    // The outline must stay where it is: brighter than the scenery on both sides of it.
    int glass_total = 0;
    int glass_kept = 0;
    auto luma = [&](uint32_t x, uint32_t y) {
        const size_t i = (static_cast<size_t>(y) * W + x) * 4u;
        return 0.2126 * out_px[i] + 0.7152 * out_px[i + 1] + 0.0722 * out_px[i + 2];
    };
    for (uint32_t y = 126; y <= 184; ++y) {
        for (uint32_t x : {180u, 181u, 269u, 270u}) {
            ++glass_total;
            if (luma(x, y) > 0.5 * (luma(x < 200 ? 177 : 266, y) + luma(x < 200 ? 184 : 273, y)) + 40.0) ++glass_kept;
        }
    }
    const double kept_pct = 100.0 * glass_kept / glass_total;
    std::cout << "See-through outline kept: " << kept_pct << "%\n";
    if (kept_pct < 90.0) {
        std::cerr << "FAIL: See-through HUD outline was dragged along with the background\n";
        return 1;
    }

    // Just above the lower edge of the screen, one of the two samples lies outside. The other one must not copy the bar.
    {
        ofg_test::GpuTestSession bar(force_warp, ofg::BackendKind::Hlsl, ofg::QualityPreset::Performance);
        bar.initialize(W, H);
        auto bar_in = bar.create_input(W, H);
        auto bar_out = bar.create_output(W, H);
        for (int i = 0; i < 4; ++i) {
            bar.upload_rgba8(bar_in, make_bar_over_pan(W, H, -30.0f * static_cast<float>(i)), W, H);
            bar.push_frame(bar_in);
        }
        bar.render_phase(0.5f, bar_out);
        const auto px = bar.download_rgba8(bar_out, W, H);
        int copied = 0;
        for (uint32_t y = kBarBottom + 3; y < H; ++y) {
            for (uint32_t x = 64; x < 256; ++x) {
                const size_t i = (static_cast<size_t>(y) * W + x) * 4u;
                if (px[i + 1] > 215 && px[i + 2] < 60) ++copied;
            }
        }
        std::cout << "HUD bar near the screen edge: " << copied << " pixels copied below it\n";
        if (copied > 70) {  // 111 when a single sample is taken as it is, 44 when still HUD is left out
            std::cerr << "FAIL: HUD bar was copied into the scenery\n";
            return 1;
        }
    }

    // Over busy scenery three frames are not enough to tell HUD from clutter. The edge memory needs a few more, and
    // must let go as soon as the HUD is gone.
    ofg_test::GpuTestSession busy(force_warp, ofg::BackendKind::Hlsl, ofg::QualityPreset::Quality);
    busy.initialize(W, H);
    auto tex = busy.create_input(W, H);
    constexpr uint32_t kFrames = 16;
    for (uint32_t i = 0; i < kFrames; ++i) {
        busy.upload_rgba8(tex, make_busy_pan(W, H, 7u * i, true), W, H);
        busy.push_frame(tex);
    }
    const double held_pct = outline_coverage(busy, W, H);
    busy.upload_rgba8(tex, make_busy_pan(W, H, 7u * kFrames, false), W, H);
    busy.push_frame(tex);
    const double stale_pct = outline_coverage(busy, W, H);
    std::cout << "Faint outline over busy scenery: " << held_pct << "% masked, " << stale_pct << "% one frame after it is gone\n";
    if (held_pct < 60.0) {  // about 75 with the edge memory, 41 without
        std::cerr << "FAIL: Faint HUD over busy scenery was not recognised\n";
        return 1;
    }
    if (stale_pct > 10.0) {
        std::cerr << "FAIL: The HUD mask kept covering a HUD that had disappeared\n";
        return 1;
    }

    return 0;
}
