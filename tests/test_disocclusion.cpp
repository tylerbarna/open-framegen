#include "gpu_test_harness.h"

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

// Fills a square with random coloured cells, new ones for every seed: like flames, no motion fits it.
void add_unmatchable_patch(std::vector<uint8_t>& buf, uint32_t w, uint32_t x0, uint32_t y0, uint32_t size, uint32_t seed) {
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            uint32_t v = (x / 12u) * 374761393u + (y / 12u) * 668265263u + seed * 2246822519u;
            v = (v ^ (v >> 13)) * 1274126177u;
            v ^= v >> 16;
            const size_t idx = (static_cast<size_t>(y0 + y) * w + x0 + x) * 4u;
            for (uint32_t c = 0; c < 3u; ++c) buf[idx + c] = static_cast<uint8_t>(v >> (8u * c));
        }
    }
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

    ofg_test::GpuTestSession gpu(force_warp);
    gpu.initialize(W, H);

    auto t0 = gpu.create_input(W, H);
    auto t1 = gpu.create_input(W, H);
    auto t2 = gpu.create_input(W, H);
    auto out_tex = gpu.create_output(W, H);

    auto f0 = make_cel_foreground_over_textured_bg(W, H, kFgStartX, kFgY);
    auto f1 = make_cel_foreground_over_textured_bg(W, H, kFgStartX + kVx, kFgY);
    auto f2 = make_cel_foreground_over_textured_bg(W, H, kFgStartX + 2.0f * kVx, kFgY);
    auto gt_mid = make_cel_foreground_over_textured_bg(W, H, kFgStartX + 1.5f * kVx, kFgY);

    gpu.upload_rgba8(t0, f0, W, H);
    gpu.upload_rgba8(t1, f1, W, H);
    gpu.upload_rgba8(t2, f2, W, H);

    gpu.push_frame(t0);
    gpu.push_frame(t1);
    gpu.push_frame(t2);
    gpu.render_phase(0.5f, out_tex);
    auto out_px = gpu.download_rgba8(out_tex, W, H);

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

    // Object and background have nearly equal luma here, so this also needs colour-aware matching.
    // Leading occlusion zone: where f2 has foreground [184..190) and gt_mid/f1 have background
    const uint32_t occ_x0 = static_cast<uint32_t>(kFgStartX + 1.5f * kVx + 64.0f);
    const uint32_t occ_x1 = static_cast<uint32_t>(kFgStartX + 2.0f * kVx + 64.0f);
    const double occ_psnr_ofg = roi_psnr(out_px, gt_mid, W, occ_x0, wake_y0, occ_x1, wake_y1);
    const double occ_psnr_naive = roi_psnr(naive_px, gt_mid, W, occ_x0, wake_y0, occ_x1, wake_y1);

    std::cout << "Disocclusion wake PSNR: OFG=" << wake_psnr_ofg << " dB vs Naive 50/50=" << wake_psnr_naive << " dB\n";
    std::cout << "Leading occlusion PSNR: OFG=" << occ_psnr_ofg << " dB vs Naive 50/50=" << occ_psnr_naive << " dB\n";

    if (wake_psnr_ofg < wake_psnr_naive + 10.0) {
        std::cerr << "FAIL: Disocclusion wake PSNR did not beat naive 50/50 blend by >= 10 dB\n";
        return 1;
    }
    if (occ_psnr_ofg < occ_psnr_naive + 10.0) {
        std::cerr << "FAIL: Leading occlusion PSNR did not beat naive 50/50 blend by >= 10 dB\n";
        return 1;
    }

    // Verify optional VRAM-resident FPS overlay renders visibly without touching alpha=0.5 test above
    gpu.render_fps_overlay(out_tex, "OFG 60->144 FPS | HLSL | 6.9ms");
    auto hud_px = gpu.download_rgba8(out_tex, W, H);
    if (hud_px == out_px) {
        std::cerr << "FAIL: render_fps_overlay produced no pixel changes\n";
        return 1;
    }

    // The same two zones with shader flow in every preset: Auto alone would test only the one this machine gets.
    for (auto quality : {ofg::QualityPreset::Quality, ofg::QualityPreset::Balanced, ofg::QualityPreset::Performance}) {
        ofg_test::GpuTestSession preset(force_warp, ofg::BackendKind::Hlsl, quality);
        preset.initialize(W, H);
        auto in = preset.create_input(W, H);
        auto out = preset.create_output(W, H);
        for (const auto* frame : {&f0, &f1, &f2}) {
            preset.upload_rgba8(in, *frame, W, H);
            preset.push_frame(in);
        }
        preset.render_phase(0.5f, out);
        const auto px = preset.download_rgba8(out, W, H);
        const double wake = roi_psnr(px, gt_mid, W, wake_x0, wake_y0, wake_x1, wake_y1);
        const double lead = roi_psnr(px, gt_mid, W, occ_x0, wake_y0, occ_x1, wake_y1);
        std::cout << "Shader preset " << static_cast<int>(quality) << ": wake " << wake << " dB, leading " << lead << " dB\n";
        // Measured gains: wake 15.5 to 20 dB; leading edge 19 to 20 dB, or 12 dB in Performance.
        const double min_lead_gain = (quality == ofg::QualityPreset::Performance) ? 10.0 : 17.0;
        if (wake < wake_psnr_naive + 14.0 || lead < occ_psnr_naive + min_lead_gain) {
            std::cerr << "FAIL: Preset lost accuracy next to the moving object\n";
            return 1;
        }
    }

    // Where nothing matches, the result should stay close to a plain mix of both frames, not a scramble of fragments.
    // Uses shader flow on every machine: hardware flow returns other vectors here and needs another limit.
    constexpr uint32_t kPatchX = 200, kPatchY = 60, kPatchSize = 96;
    std::vector<uint8_t> chaos[3];
    for (uint32_t i = 0; i < 3u; ++i) {
        chaos[i] = make_cel_foreground_over_textured_bg(W, H, 20.0f, kFgY);
        add_unmatchable_patch(chaos[i], W, kPatchX, kPatchY, kPatchSize, i + 1u);
    }
    std::vector<uint8_t> chaos_mix(chaos[1].size(), 255);
    for (size_t i = 0; i < chaos_mix.size(); ++i) {
        chaos_mix[i] = static_cast<uint8_t>((static_cast<int>(chaos[1][i]) + static_cast<int>(chaos[2][i])) / 2);
    }
    ofg_test::GpuTestSession shader_gpu(force_warp, ofg::BackendKind::Hlsl);
    shader_gpu.initialize(W, H);
    auto s0 = shader_gpu.create_input(W, H);
    auto s1 = shader_gpu.create_input(W, H);
    auto s2 = shader_gpu.create_input(W, H);
    auto shader_out = shader_gpu.create_output(W, H);
    shader_gpu.upload_rgba8(s0, chaos[0], W, H);
    shader_gpu.upload_rgba8(s1, chaos[1], W, H);
    shader_gpu.upload_rgba8(s2, chaos[2], W, H);
    shader_gpu.push_frame(s0);
    shader_gpu.push_frame(s1);
    shader_gpu.push_frame(s2);
    shader_gpu.render_phase(0.5f, shader_out);
    const auto chaos_px = shader_gpu.download_rgba8(shader_out, W, H);
    const double chaos_psnr = roi_psnr(
        chaos_px, chaos_mix, W, kPatchX + 12u, kPatchY + 12u, kPatchX + kPatchSize - 12u, kPatchY + kPatchSize - 12u);
    std::cout << "Unmatchable patch vs plain mix: " << chaos_psnr << " dB\n";
    if (chaos_psnr < 25.0) {  // 41 when the area is mixed as a whole, 13 when each pixel decides on its own
        std::cerr << "FAIL: Area without matching motion was torn into fragments instead of fading\n";
        return 1;
    }

#ifdef _WIN32
    // A minimum score above the frame's own repeats the last real frame, and one below it changes nothing.
    bool repeating = false;
    const double chaos_score = shader_gpu.interp.read_frame_score(&repeating);
    const double clean_score = gpu.interp.read_frame_score();
    std::cout << "Frame score: clean " << clean_score << ", unmatchable patch " << chaos_score << "\n";
    if (repeating || chaos_score > clean_score - 5.0 || chaos_score < 10.0) {
        std::cerr << "FAIL: Frame score does not tell a clean frame from a torn one\n";
        return 1;
    }
    for (const double offset : {-3.0, 3.0}) {
        ofg_test::GpuTestSession picky(force_warp, ofg::BackendKind::Hlsl);
        ofg::ShaderParamsConfig params{};
        params.min_frame_score = static_cast<float>(chaos_score + offset);
        picky.interp.set_shader_params(params);
        picky.initialize(W, H);
        auto in = picky.create_input(W, H);
        auto out = picky.create_output(W, H);
        for (const auto& frame : chaos) {
            picky.upload_rgba8(in, frame, W, H);
            picky.push_frame(in);
        }
        picky.render_phase(0.5f, out);
        const auto px = picky.download_rgba8(out, W, H);
        if (px != (offset > 0.0 ? chaos[1] : chaos_px)) {
            std::cerr << "FAIL: Minimum score " << params.min_frame_score << " did not pick the right frame\n";
            return 1;
        }
        picky.render_phase(1.0f, out);
        if (picky.download_rgba8(out, W, H) != chaos[2]) {
            std::cerr << "FAIL: A real frame was replaced by a repeat\n";
            return 1;
        }
        // Going back to generated frames takes two good ones in a row.
        for (const bool expected : {offset > 0.0, false}) {
            picky.push_frame(in);
            picky.interp.read_frame_score(&repeating);
            if (repeating != expected) {
                std::cerr << "FAIL: Repeating did not end after exactly two good frames\n";
                return 1;
            }
        }
    }
#endif

    std::cout << "test_disocclusion passed (" << gpu.backend_tag() << ")\n";
    return 0;
}
