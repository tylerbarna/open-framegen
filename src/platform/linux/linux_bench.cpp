#include "core/config.h"
#include "platform/linux/vulkan_interpolator.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifndef OFG_VERSION_STRING
#define OFG_VERSION_STRING "0.2.0"
#endif

namespace {

struct LoadedImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

bool has_ppm_ext(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return ext == ".ppm";
}

LoadedImage load_ppm_rgba(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) throw std::runtime_error("Failed to open PPM: " + path.string());
    std::string magic;
    ifs >> magic;
    if (magic != "P6") throw std::runtime_error("Only binary P6 PPM supported: " + path.string());
    auto skip_ws_comments = [&]() {
        while (ifs >> std::ws && ifs.peek() == '#') {
            std::string dummy;
            std::getline(ifs, dummy);
        }
    };
    skip_ws_comments();
    uint32_t w = 0, h = 0, maxv = 255;
    ifs >> w;
    skip_ws_comments();
    ifs >> h;
    skip_ws_comments();
    ifs >> maxv;
    ifs.get(); // single whitespace byte
    if (w == 0 || h == 0 || maxv != 255) throw std::runtime_error("Invalid PPM header");
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3u);
    ifs.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    LoadedImage out{w, h, std::vector<uint8_t>(static_cast<size_t>(w) * h * 4u, 255u)};
    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
        out.rgba[i * 4 + 0] = rgb[i * 3 + 0];
        out.rgba[i * 4 + 1] = rgb[i * 3 + 1];
        out.rgba[i * 4 + 2] = rgb[i * 3 + 2];
    }
    return out;
}

double compute_psnr_rgb(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    double sse = 0.0;
    uint64_t count = 0;
    for (size_t i = 0; i < a.size(); i += 4) {
        for (int c = 0; c < 3; ++c) {
            double diff = static_cast<double>(a[i + c]) - static_cast<double>(b[i + c]);
            sse += diff * diff;
            ++count;
        }
    }
    double mse = sse / static_cast<double>(std::max<uint64_t>(1, count));
    return (mse <= 1e-9) ? 99.0 : (10.0 * std::log10((255.0 * 255.0) / mse));
}

std::vector<uint8_t> make_synthetic_frame(uint32_t w, uint32_t h, float shift_x, float shift_y) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            float sx = static_cast<float>(x) - shift_x;
            float sy = static_cast<float>(y) - shift_y;
            float v1 = 0.5f + 0.35f * std::sin(sx * 0.045f) * std::cos(sy * 0.045f);
            float v2 = 0.5f + 0.35f * std::sin((sx + sy) * 0.025f);
            float v3 = 0.5f + 0.35f * std::cos((sx - sy) * 0.035f);
            size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            buf[idx + 0] = static_cast<uint8_t>(std::clamp(v1 * 255.0f, 0.0f, 255.0f));
            buf[idx + 1] = static_cast<uint8_t>(std::clamp(v2 * 255.0f, 0.0f, 255.0f));
            buf[idx + 2] = static_cast<uint8_t>(std::clamp(v3 * 255.0f, 0.0f, 255.0f));
            buf[idx + 3] = 255;
        }
    }
    return buf;
}

double median(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    return vals[vals.size() / 2];
}

double p99(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    size_t idx = std::min(vals.size() - 1, (vals.size() * 99) / 100);
    return vals[idx];
}

} // namespace

int main(int argc, char** argv) {
    uint32_t width = 1280;
    uint32_t height = 720;
    double target_fps = 144.0;
    double input_fps = 60.0;
    int iters = 20;
    bool force_sw = false;
    ofg::QualityPreset quality = ofg::QualityPreset::Auto;
    int adapter_index = -1;
    std::string adapter_filter;
    std::filesystem::path frames_dir;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            std::cout
                << "ofg-bench v" << OFG_VERSION_STRING << " - Offline Vulkan frame-generation GPU pass profiler\n"
                << "Usage:\n"
                << "  ofg-bench [--width 1280 --height 720 --target-fps 144 --input-fps 60 --iters 20 --quality auto|quality|balanced|performance --adapter auto|idx|name --software]\n"
                << "  ofg-bench --frames-dir <dir_of_ppm> [--quality auto|quality|balanced|performance --software]\n";
            return 0;
        } else if (arg == "--version" || arg == "-v") {
            std::cout << "ofg-bench " << OFG_VERSION_STRING << "\n";
            return 0;
        } else if (arg == "--width" && i + 1 < argc) width = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--height" && i + 1 < argc) height = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--target-fps" && i + 1 < argc) target_fps = std::stod(argv[++i]);
        else if (arg == "--input-fps" && i + 1 < argc) input_fps = std::stod(argv[++i]);
        else if (arg == "--iters" && i + 1 < argc) iters = std::stoi(argv[++i]);
        else if (arg == "--frames-dir" && i + 1 < argc) frames_dir = argv[++i];
        else if (arg == "--software" || arg == "--warp") force_sw = true;
        else if (arg == "--quality" && i + 1 < argc) {
            std::string q = argv[++i];
            if (q == "quality" || q == "high") quality = ofg::QualityPreset::Quality;
            else if (q == "balanced" || q == "medium") quality = ofg::QualityPreset::Balanced;
            else if (q == "performance" || q == "fast") quality = ofg::QualityPreset::Performance;
            else quality = ofg::QualityPreset::Auto;
        } else if (arg == "--adapter" && i + 1 < argc) {
            std::string a = argv[++i];
            if (a != "auto" && a != "Auto") {
                bool digits = !a.empty() && std::all_of(a.begin(), a.end(), [](unsigned char c) { return std::isdigit(c); });
                if (digits) adapter_index = std::stoi(a);
                else adapter_filter = a;
            }
        }
    }

    try {
        ofg::VulkanContext ctx(force_sw, adapter_index, adapter_filter);
        const auto& info = ctx.adapter_info();
        std::cout << "Adapter: " << info.name << " (" << info.vendor
                  << ", SW=" << (info.is_software ? "yes" : "no") << ")\n";

        if (!frames_dir.empty()) {
            std::vector<std::filesystem::path> files;
            for (const auto& entry : std::filesystem::directory_iterator(frames_dir)) {
                if (entry.is_regular_file() && has_ppm_ext(entry.path())) {
                    files.push_back(entry.path());
                }
            }
            std::sort(files.begin(), files.end());
            if (files.size() < 3) {
                std::cerr << "Need at least 3 P6 PPM frames in " << frames_dir << "\n";
                return 1;
            }
            auto f0 = load_ppm_rgba(files[0]);
            ofg::VulkanFrameInterpolator interp(ctx, {}, {}, ofg::BackendKind::Vulkan, quality);
            interp.initialize(f0.width, f0.height);
            auto in_tex = interp.create_input_texture(f0.width, f0.height);
            auto out_tex = interp.create_output_texture(f0.width, f0.height);
            std::vector<double> psnrs;
            for (size_t i = 0; i + 2 < files.size(); i += 2) {
                auto a = load_ppm_rgba(files[i]);
                auto mid_gt = load_ppm_rgba(files[i + 1]);
                auto b = load_ppm_rgba(files[i + 2]);
                interp.upload_rgba8(in_tex, a.rgba, f0.width, f0.height);
                interp.push_frame(in_tex);
                interp.upload_rgba8(in_tex, b.rgba, f0.width, f0.height);
                interp.push_frame(in_tex);
                interp.render_phase(0.5f, out_tex);
                auto pred = interp.download_rgba8(out_tex, f0.width, f0.height);
                psnrs.push_back(compute_psnr_rgb(pred, mid_gt.rgba));
            }
            std::cout << std::fixed << std::setprecision(2)
                      << "Sequence eval (" << files.size() << " frames, " << f0.width << "x" << f0.height
                      << "): median PSNR=" << median(psnrs) << " dB\n";
            return 0;
        }

        ofg::VulkanFrameInterpolator interp(ctx, {}, {}, ofg::BackendKind::Vulkan, quality);
        interp.initialize(width, height);
        interp.set_profiling_enabled(true);

        auto tex_a = interp.create_input_texture(width, height);
        auto tex_b = interp.create_input_texture(width, height);
        auto out_tex = interp.create_output_texture(width, height);

        interp.upload_rgba8(tex_a, make_synthetic_frame(width, height, 0.0f, 0.0f), width, height);
        interp.upload_rgba8(tex_b, make_synthetic_frame(width, height, 6.0f, 4.0f), width, height);

        for (int w = 0; w < 3; ++w) {
            interp.push_frame((w % 2 == 0) ? tex_a : tex_b);
            interp.render_phase(0.5f, out_tex);
        }

        std::vector<double> copy_ms, p0_ms, p1_ms, p2_ms, p3_ms, p4_ms, total_ms;
        for (int i = 0; i < iters; ++i) {
            interp.push_frame((i % 2 == 0) ? tex_a : tex_b);
            interp.render_phase(5.0f / 12.0f, out_tex);
            const auto& tm = interp.last_timings();
            copy_ms.push_back(tm.copy_ms);
            p0_ms.push_back(tm.pass0_pyramid_cut_ms);
            p1_ms.push_back(tm.pass1_flow_ms);
            p2_ms.push_back(tm.pass2_disocclusion_ms);
            p3_ms.push_back(tm.pass3_hud_mask_ms);
            p4_ms.push_back(tm.pass4_warp_ms);
            total_ms.push_back(tm.analysis_total_ms() + tm.pass4_warp_ms);
        }

        const double out_budget_ms = 1000.0 / target_fps;
        const double in_budget_ms = 1000.0 / input_fps;
        std::cout << std::fixed << std::setprecision(3)
                  << "Resolution: " << width << "x" << height
                  << " | Backend: Vulkan | Target: " << input_fps << " -> " << target_fps << " Hz"
                  << " (in budget " << in_budget_ms << " ms, out budget " << out_budget_ms << " ms)\n"
                  << "  Copy          : median " << median(copy_ms) << " ms\n"
                  << "  Pass 0 Pyr+Cut: median " << median(p0_ms) << " ms\n"
                  << "  Pass 1 Flow   : median " << median(p1_ms) << " ms\n"
                  << "  Pass 2 Disocc : median " << median(p2_ms) << " ms\n"
                  << "  Pass 3 HUD    : median " << median(p3_ms) << " ms\n"
                  << "  Pass 4 Warp   : median " << median(p4_ms) << " ms\n"
                  << "  Total Cycle   : median " << median(total_ms) << " ms | p99 " << p99(total_ms) << " ms\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "ofg-bench error: " << ex.what() << "\n";
        return 1;
    }
}
