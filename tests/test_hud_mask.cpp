#include "gpu_test_harness.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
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

// Still HUD: a crosshair of four 10x2 px arms in the middle, a bar further down, and a scale with ticks 12 px apart above.
bool on_crosshair(int x, int y) {
    const int dx = std::abs(x - 160), dy = std::abs(y - 120);
    return ((y == 119 || y == 120) && dx >= 5 && dx < 15) || ((x == 159 || x == 160) && dy >= 5 && dy < 15);
}
bool on_bar(int x, int y) { return x >= 120 && x < 200 && y >= 180 && y < 182; }
bool on_scale(int x, int y) { return x >= 100 && x < 220 && y >= 60 && y < 70 && (x - 100) % 12 < 2; }

std::vector<uint8_t> make_marks(uint32_t w, uint32_t h, float shift_x, float shift_y, int brightness = 250) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u, 255);
    for (int y = 0; y < static_cast<int>(h); ++y) {
        for (int x = 0; x < static_cast<int>(w); ++x) {
            const float u = static_cast<float>(x) - shift_x;
            const float v = static_cast<float>(y) - shift_y;
            const float scene[3] = {0.40f + 0.3f * std::sin(u * 0.19f) * std::cos(v * 0.13f) + 0.12f * std::sin(u * 0.05f + v * 0.31f),
                                    0.45f + 0.3f * std::cos(u * 0.11f + v * 0.17f), 0.35f + 0.2f * std::sin((u + v) * 0.23f)};
            uint8_t* p = &buf[(static_cast<size_t>(y) * w + static_cast<size_t>(x)) * 4u];
            for (int c = 0; c < 3; ++c) {
                p[c] = brightness > 0 && (on_crosshair(x, y) || on_bar(x, y) || on_scale(x, y)) ? static_cast<uint8_t>(brightness) : static_cast<uint8_t>(std::clamp(scene[c] * 255.0f, 0.0f, 255.0f));
            }
        }
    }
    return buf;
}

bool is_ink(uint32_t x, uint32_t y) {
    const uint32_t row = y % 20u;
    const uint32_t col = x % 9u;
    uint32_t v = (x / 9u) * 374761393u + (y / 20u) * 668265263u;
    v = (v ^ (v >> 13)) * 1274126177u;
    v ^= v >> 16;
    if (row < 3u || row >= 15u || col >= 7u) return false;
    // Each letter is made of some of four strokes: left, right, top, bottom
    return ((v & 1u) && col < 2u) || ((v & 2u) && col >= 5u) || ((v & 4u) && row < 5u) || ((v & 8u) && row >= 13u);
}

// A railing in front of soft scenery, sliding sideways: its rails lie exactly along the motion.
std::vector<uint8_t> make_railing(uint32_t w, uint32_t h, float shift_x) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u, 255);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float u = static_cast<float>(x) - shift_x + 4000.0f;
            const float v = static_cast<float>(y);
            const float scene[3] = {0.40f + 0.2f * std::sin(u * 0.09f) * std::cos(v * 0.07f), 0.45f + 0.2f * std::cos(u * 0.06f + v * 0.05f),
                                    0.50f + 0.15f * std::sin((u + v) * 0.08f)};
            const bool rail = y >= 80 && y < 160 && y % 12 < 3;
            const bool post = y >= 76 && y < 164 && static_cast<uint32_t>(u) % 40 < 4;
            uint8_t* p = &buf[(static_cast<size_t>(y) * w + x) * 4u];
            for (int c = 0; c < 3; ++c) p[c] = rail || post ? uint8_t{38} : static_cast<uint8_t>(scene[c] * 255.0f);
        }
    }
    return buf;
}

// Rows of small dark letters with soft edges on light paper, like the text of a menu.
std::vector<uint8_t> make_text(uint32_t w, uint32_t h, uint32_t scrolled) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u, 255);
    const int paper[3] = {236, 229, 216};
    const int ink[3] = {74, 83, 103};
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            int cover = 0;  // of 16
            for (uint32_t j = 0; j < 3u; ++j) {
                for (uint32_t i = 0; i < 3u; ++i) {
                    if (is_ink(x + i + 8u, y + j + scrolled + 19u)) cover += (i == 1u ? 2 : 1) * (j == 1u ? 2 : 1);
                }
            }
            const size_t p = (static_cast<size_t>(y) * w + x) * 4u;
            for (size_t c = 0; c < 3u; ++c) buf[p + c] = static_cast<uint8_t>(paper[c] + (ink[c] - paper[c]) * cover / 16);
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
    if (held_pct < 60.0) {  // about 70 with the edge memory, 41 without
        std::cerr << "FAIL: Faint HUD over busy scenery was not recognised\n";
        return 1;
    }
    if (stale_pct > 10.0) {
        std::cerr << "FAIL: The HUD mask kept covering a HUD that had disappeared\n";
        return 1;
    }

    // In a camera turn one arm of a crosshair or one tick of a scale can land on another, and a bar slides along itself.
    // All of them must stay HUD.
    {
        ofg_test::GpuTestSession marks(force_warp, ofg::BackendKind::Hlsl, ofg::QualityPreset::Quality);
        marks.initialize(W, H);
        auto in = marks.create_input(W, H);
        auto out = marks.create_output(W, H);
        int broken = 0;
        int broken_ticks = 0;
        size_t bar_px = 0;
        size_t bar_held = 0;
        for (const auto& [vx, vy] : {std::pair{20.0f, 0.0f}, std::pair{0.0f, 20.0f}, std::pair{0.0f, 21.0f}, std::pair{12.0f, 0.0f}, std::pair{13.0f, 0.0f}}) {
            for (int i = 0; i < 5; ++i) {
                marks.upload_rgba8(in, make_marks(W, H, vx * static_cast<float>(i), vy * static_cast<float>(i)), W, H);
                marks.push_frame(in);
            }
            marks.render_phase(0.5f, out);
            const auto px = marks.download_rgba8(out, W, H);
            const auto mask = marks.download_hud_mask_r8();
            for (int y = 0; y < static_cast<int>(H); ++y) {
                for (int x = 0; x < static_cast<int>(W); ++x) {
                    const size_t i = static_cast<size_t>(y) * W + static_cast<size_t>(x);
                    if (on_crosshair(x, y) && px[i * 4u] < 220) ++broken;
                    if (on_scale(x, y) && px[i * 4u] < 220) ++broken_ticks;
                    if (!on_bar(x, y)) continue;
                    ++bar_px;
                    if (mask[i] >= 250) ++bar_held;
                }
            }
        }
        const double bar_pct = 100.0 * static_cast<double>(bar_held) / static_cast<double>(bar_px);
        std::cout << "In camera turns: " << broken << " of 400 crosshair pixels and " << broken_ticks << " of 1000 scale pixels broken, bar "
                  << bar_pct << "% held\n";
        if (broken > 0 || broken_ticks > 0 || bar_pct < 95.0) {
            std::cerr << "FAIL: Still HUD was taken for scrolling content\n";
            return 1;
        }
    }

    // Grey HUD in front of grey scenery cannot be told from it within a few frames. In a longer turn it proves itself by
    // staying while everything else moves. When it disappears it must be let go at once.
    {
        ofg_test::GpuTestSession grey(force_warp, ofg::BackendKind::Hlsl, ofg::QualityPreset::Quality);
        grey.initialize(W, H);
        auto in = grey.create_input(W, H);
        auto out = grey.create_output(W, H);
        int broken = 0;
        int all = 0;
        for (int i = 0; i <= 20; ++i) {
            grey.upload_rgba8(in, make_marks(W, H, 11.0f * static_cast<float>(i), 0.0f, i < 20 ? 158 : 0), W, H);
            grey.push_frame(in);
            if (i < 12 || i == 20) continue;
            grey.render_phase(0.5f, out);
            const auto px = grey.download_rgba8(out, W, H);
            for (int y = 0; y < static_cast<int>(H); ++y) {
                for (int x = 0; x < static_cast<int>(W); ++x) {
                    if (!on_crosshair(x, y) && !on_scale(x, y)) continue;
                    ++all;
                    if (std::abs(static_cast<int>(px[(static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4u]) - 158) > 30) ++broken;
                }
            }
        }
        const auto mask = grey.download_hud_mask_r8();
        int stale = 0;
        for (int y = 0; y < static_cast<int>(H); ++y) {
            for (int x = 0; x < static_cast<int>(W); ++x) {
                if ((on_crosshair(x, y) || on_scale(x, y)) && mask[static_cast<size_t>(y) * W + static_cast<size_t>(x)] > 127) ++stale;
            }
        }
        const double broken_pct = 100.0 * broken / all;
        const double left_pct = 100.0 * stale / (all / 8);
        std::cout << "Grey HUD in a long camera turn: " << broken_pct << "% broken, " << left_pct << "% still masked after it is gone\n";
        if (broken_pct > 3.0 || left_pct > 10.0) {
            std::cerr << "FAIL: Grey HUD did not hold, or was held after it disappeared\n";
            return 1;
        }
    }

    // A railing in a level pan slides along itself and keeps its colour, but it is no HUD.
    {
        ofg_test::GpuTestSession pan(force_warp, ofg::BackendKind::Hlsl, ofg::QualityPreset::Quality);
        pan.initialize(W, H);
        auto in = pan.create_input(W, H);
        auto out = pan.create_output(W, H);
        for (int i = 0; i < 14; ++i) {
            pan.upload_rgba8(in, make_railing(W, H, 8.0f * static_cast<float>(i)), W, H);
            pan.push_frame(in);
        }
        pan.render_phase(0.5f, out);
        const auto px = pan.download_rgba8(out, W, H);
        const auto real = make_railing(W, H, 8.0f * 12.5f);
        int wrong = 0;
        for (uint32_t y = 60; y < 180; ++y) {
            for (uint32_t x = 30; x < W - 30; ++x) {
                const size_t i = (static_cast<size_t>(y) * W + x) * 4u;
                int diff = 0;
                for (size_t c = 0; c < 3u; ++c) diff = std::max(diff, std::abs(static_cast<int>(px[i + c]) - static_cast<int>(real[i + c])));
                if (diff > 30) ++wrong;
            }
        }
        const double wrong_pct = 100.0 * wrong / (120.0 * (W - 60.0));
        std::cout << "Railing in a level pan: " << wrong_pct << "% wrong\n";
        if (wrong_pct > 1.5) {
            std::cerr << "FAIL: Scenery that slides along itself was held in place\n";
            return 1;
        }
    }

    // Text that stood still and now scrolls is no HUD, although the memory still knows it and letters keep landing on letters.
    {
        ofg_test::GpuTestSession menu(force_warp, ofg::BackendKind::Hlsl, ofg::QualityPreset::Quality);
        menu.initialize(W, H);
        auto page = menu.create_input(W, H);
        double worst_pct = 0.0;
        for (uint32_t i = 0; i < 20u; ++i) {
            const uint32_t moved = i < 12u ? 0u : i - 11u;
            menu.upload_rgba8(page, make_text(W, H, 7u * moved), W, H);
            menu.push_frame(page);
            if (moved < 3u) continue;
            const auto mask = menu.download_hud_mask_r8();
            size_t held = 0;
            for (uint32_t y = 40; y < H - 40; ++y) {
                for (uint32_t x = 40; x < W - 40; ++x) held += mask[static_cast<size_t>(y) * W + x] > 127 ? 1u : 0u;
            }
            worst_pct = std::max(worst_pct, 100.0 * static_cast<double>(held) / ((W - 80.0) * (H - 80.0)));
        }
        std::cout << "Scrolling text taken for HUD: " << worst_pct << "%\n";
        if (worst_pct > 4.0) {  // about 1 with the check for scrolling text, 12 without
            std::cerr << "FAIL: Scrolling text was held in place\n";
            return 1;
        }
    }

    return 0;
}
