#include "core/config.h"
#include "core/hr_check.h"
#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"
#include "pacing/frame_pacer.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

namespace {

struct LoadedImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

bool has_image_ext(const std::filesystem::path& p) {
    std::wstring ext = p.extension().wstring();
    for (wchar_t& ch : ext) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    return ext == L".png" || ext == L".bmp" || ext == L".jpg" || ext == L".jpeg";
}

LoadedImage load_image_rgba_wic(IWICImagingFactory* factory, const std::filesystem::path& path) {
    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    ofg::throw_if_failed(
        factory->CreateDecoderFromFilename(
            path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder),
        "WIC CreateDecoderFromFilename failed");

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    ofg::throw_if_failed(decoder->GetFrame(0, &frame), "WIC GetFrame(0) failed");

    UINT w = 0;
    UINT h = 0;
    ofg::throw_if_failed(frame->GetSize(&w, &h), "WIC GetSize failed");

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    ofg::throw_if_failed(factory->CreateFormatConverter(&converter), "WIC CreateFormatConverter failed");
    ofg::throw_if_failed(
        converter->Initialize(
            frame.Get(),
            GUID_WICPixelFormat32bppRGBA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom),
        "WIC FormatConverter Initialize failed");

    LoadedImage img{};
    img.width = w;
    img.height = h;
    img.rgba.resize(static_cast<size_t>(w) * h * 4u);
    ofg::throw_if_failed(
        converter->CopyPixels(nullptr, w * 4u, static_cast<UINT>(img.rgba.size()), img.rgba.data()),
        "WIC CopyPixels failed");
    return img;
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
    if (mse <= 1e-9) return 99.0;
    return 10.0 * std::log10((255.0 * 255.0) / mse);
}

bool compute_hud_roi_psnr_rgb(
    const std::vector<uint8_t>& a,
    const std::vector<uint8_t>& b,
    const std::vector<uint8_t>& hud_mask,
    double& out_psnr) {
    if (a.size() != b.size() || a.size() != hud_mask.size() * 4u) return false;
    double sse = 0.0;
    uint64_t count = 0;
    for (size_t p = 0; p < hud_mask.size(); ++p) {
        if (hud_mask[p] < 128u) continue;
        const size_t i = p * 4u;
        for (int c = 0; c < 3; ++c) {
            double diff = static_cast<double>(a[i + c]) - static_cast<double>(b[i + c]);
            sse += diff * diff;
            ++count;
        }
    }
    if (count == 0) return false;
    double mse = sse / static_cast<double>(count);
    out_psnr = (mse <= 1e-9) ? 99.0 : (10.0 * std::log10((255.0 * 255.0) / mse));
    return true;
}

double compute_luma_ssim(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, uint32_t w, uint32_t h) {
    if (a.size() != b.size() || w < 8 || h < 8) return 0.0;
    auto luma_at = [&](const std::vector<uint8_t>& buf, uint32_t x, uint32_t y) -> double {
        const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
        return 0.2126 * buf[idx + 0] + 0.7152 * buf[idx + 1] + 0.0722 * buf[idx + 2];
    };

    constexpr double C1 = 6.5025;   // (0.01 * 255)^2
    constexpr double C2 = 58.5225;  // (0.03 * 255)^2
    double ssim_sum = 0.0;
    uint64_t blocks = 0;

    for (uint32_t by = 0; by + 8 <= h; by += 8) {
        for (uint32_t bx = 0; bx + 8 <= w; bx += 8) {
            double mu_x = 0.0, mu_y = 0.0;
            for (uint32_t dy = 0; dy < 8; ++dy) {
                for (uint32_t dx = 0; dx < 8; ++dx) {
                    mu_x += luma_at(a, bx + dx, by + dy);
                    mu_y += luma_at(b, bx + dx, by + dy);
                }
            }
            mu_x /= 64.0;
            mu_y /= 64.0;

            double var_x = 0.0, var_y = 0.0, cov_xy = 0.0;
            for (uint32_t dy = 0; dy < 8; ++dy) {
                for (uint32_t dx = 0; dx < 8; ++dx) {
                    double vx = luma_at(a, bx + dx, by + dy) - mu_x;
                    double vy = luma_at(b, bx + dx, by + dy) - mu_y;
                    var_x += vx * vx;
                    var_y += vy * vy;
                    cov_xy += vx * vy;
                }
            }
            var_x /= 63.0;
            var_y /= 63.0;
            cov_xy /= 63.0;

            double num = (2.0 * mu_x * mu_y + C1) * (2.0 * cov_xy + C2);
            double den = (mu_x * mu_x + mu_y * mu_y + C1) * (var_x + var_y + C2);
            ssim_sum += num / std::max(den, 1e-9);
            ++blocks;
        }
    }
    return blocks > 0 ? (ssim_sum / static_cast<double>(blocks)) : 0.0;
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

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

} // namespace

#ifndef OFG_VERSION_STRING
#define OFG_VERSION_STRING "0.2.0"
#endif

int wmain(int argc, wchar_t** argv) {
    SetDllDirectoryW(L"");
    SetConsoleOutputCP(CP_UTF8);
    uint32_t width = 2560;
    uint32_t height = 1440;
    double target_fps = 144.0;
    double input_fps = 60.0;
    int iters = 30;
    bool force_warp = false;
    ofg::BackendKind backend = ofg::BackendKind::Auto;
    ofg::QualityPreset quality = ofg::QualityPreset::Auto;
    int adapter_index = -1;
    std::string adapter_filter;
    std::filesystem::path frames_dir;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--help" || arg == L"-h") {
            std::cout
                << "ofg-bench v" << OFG_VERSION_STRING << " - Offline frame-generation GPU pass profiler & sequence evaluator\n"
                << "Usage:\n"
                << "  ofg-bench [--width 2560 --height 1440 --target-fps 144 --input-fps 60 --iters 30 --backend auto|nvof|hlsl --quality auto|quality|balanced|performance --adapter auto|idx|name --warp]\n"
                << "  ofg-bench --frames-dir <dir> [--backend auto|nvof|hlsl --quality auto|quality|balanced|performance --warp]\n";
            return 0;
        }
        else if (arg == L"--version" || arg == L"-v") {
            std::cout << "ofg-bench " << OFG_VERSION_STRING << "\n";
            return 0;
        }
        else if (arg == L"--width" && i + 1 < argc) width = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == L"--height" && i + 1 < argc) height = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == L"--target-fps" && i + 1 < argc) target_fps = std::stod(argv[++i]);
        else if (arg == L"--input-fps" && i + 1 < argc) input_fps = std::stod(argv[++i]);
        else if (arg == L"--iters" && i + 1 < argc) iters = std::stoi(argv[++i]);
        else if (arg == L"--frames-dir" && i + 1 < argc) frames_dir = argv[++i];
        else if (arg == L"--warp") force_warp = true;
        else if (arg == L"--backend" && i + 1 < argc) {
            std::string b = wide_to_utf8(argv[++i]);
            if (b == "hlsl") backend = ofg::BackendKind::Hlsl;
            else if (b == "nvof") backend = ofg::BackendKind::NvOf;
            else backend = ofg::BackendKind::Auto;
        }
        else if (arg == L"--quality" && i + 1 < argc) {
            std::string q = wide_to_utf8(argv[++i]);
            if (q == "quality" || q == "high") quality = ofg::QualityPreset::Quality;
            else if (q == "balanced" || q == "medium") quality = ofg::QualityPreset::Balanced;
            else if (q == "performance" || q == "fast") quality = ofg::QualityPreset::Performance;
            else quality = ofg::QualityPreset::Auto;
        }
        else if (arg == L"--adapter" && i + 1 < argc) {
            std::string a = wide_to_utf8(argv[++i]);
            if (!a.empty() && a != "auto" && a != "Auto") {
                bool digits = std::all_of(a.begin(), a.end(), [](unsigned char c) { return c >= '0' && c <= '9'; });
                if (digits) adapter_index = std::stoi(a);
                else adapter_filter = a;
            }
        }
    }

    auto qlabel = [](ofg::QualityPreset q) -> const char* {
        switch (q) {
        case ofg::QualityPreset::Quality: return "Quality";
        case ofg::QualityPreset::Balanced: return "Balanced";
        case ofg::QualityPreset::Performance: return "Performance";
        default: return "Auto";
        }
    };

    try {
        ofg::D3D11Context ctx(force_warp, adapter_index, adapter_filter);

        if (!frames_dir.empty()) {
            ofg::throw_if_failed(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx failed");
            struct CoUninitGuard {
                ~CoUninitGuard() { CoUninitialize(); }
            } co_guard;

            Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
            ofg::throw_if_failed(
                CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)),
                "CoCreateInstance(WICImagingFactory) failed");

            std::vector<std::filesystem::path> files;
            for (const auto& entry : std::filesystem::directory_iterator(frames_dir)) {
                if (entry.is_regular_file() && has_image_ext(entry.path())) {
                    files.push_back(entry.path());
                }
            }
            std::sort(files.begin(), files.end());
            if (files.size() < 3) {
                std::cerr << "ofg-bench --frames-dir requires at least 3 image frames.\n";
                return 1;
            }

            LoadedImage first_img = load_image_rgba_wic(wic.Get(), files[0]);
            width = first_img.width;
            height = first_img.height;
            ofg::FrameInterpolator interp(ctx.device(), ctx.context(), {}, {}, backend, quality);
            interp.initialize(width, height);
            interp.set_profiling_enabled(true);

            auto in_tex = interp.create_input_texture(width, height);
            auto out_tex = interp.create_output_texture(width, height);

            std::vector<double> psnrs, ssims, hud_psnrs, analysis_ms, warp_ms;
            interp.upload_rgba8(in_tex.Get(), first_img.rgba, width, height);
            interp.push_frame(in_tex.Get());
            first_img.rgba.clear();

            for (size_t idx = 2; idx < files.size(); idx += 2) {
                auto curr_even = load_image_rgba_wic(wic.Get(), files[idx]);
                auto gt_odd = load_image_rgba_wic(wic.Get(), files[idx - 1]);
                if (curr_even.width != width || curr_even.height != height ||
                    gt_odd.width != width || gt_odd.height != height) {
                    std::cerr << "Frame dimensions mismatch near " << wide_to_utf8(files[idx].wstring()) << "\n";
                    return 1;
                }

                interp.upload_rgba8(in_tex.Get(), curr_even.rgba, width, height);
                interp.push_frame(in_tex.Get());
                interp.render_phase(0.5f, out_tex.Get());

                auto pred = interp.download_rgba8(out_tex.Get(), width, height);
                psnrs.push_back(compute_psnr_rgb(pred, gt_odd.rgba));
                ssims.push_back(compute_luma_ssim(pred, gt_odd.rgba, width, height));
                if (interp.frame_count() >= 3) {
                    auto hud_mask = interp.download_hud_mask_r8();
                    double hud_psnr = 0.0;
                    if (compute_hud_roi_psnr_rgb(pred, gt_odd.rgba, hud_mask, hud_psnr)) {
                        hud_psnrs.push_back(hud_psnr);
                    }
                }
                analysis_ms.push_back(interp.last_timings().analysis_total_ms());
                warp_ms.push_back(interp.last_timings().pass4_warp_ms);
            }

            double mean_psnr = std::accumulate(psnrs.begin(), psnrs.end(), 0.0) / std::max<size_t>(1, psnrs.size());
            double mean_ssim = std::accumulate(ssims.begin(), ssims.end(), 0.0) / std::max<size_t>(1, ssims.size());
            std::cout << "ofg-bench sequence: " << wide_to_utf8(ctx.adapter_info().description)
                      << " (" << width << "x" << height << ", " << files.size()
                      << " frames, backend=" << (interp.active_backend() == ofg::BackendKind::NvOf ? "NVOFA" : "HLSL") << ")\n";
            std::cout << std::fixed << std::setprecision(3);
            std::cout << "Evaluated odd frames: " << psnrs.size() << "\n";
            std::cout << "Mean Odd-Frame PSNR:  " << mean_psnr << " dB\n";
            std::cout << "Mean Odd-Frame SSIM:  " << mean_ssim << "\n";
            if (!hud_psnrs.empty()) {
                double mean_hud_psnr = std::accumulate(hud_psnrs.begin(), hud_psnrs.end(), 0.0) / static_cast<double>(hud_psnrs.size());
                std::cout << "Mean HUD-ROI PSNR:    " << mean_hud_psnr << " dB\n";
            } else {
                std::cout << "Mean HUD-ROI PSNR:    N/A (no static HUD pixels detected)\n";
            }
            std::cout << "Median Analysis GPU:  " << median(analysis_ms) << " ms\n";
            std::cout << "Median Warp GPU:      " << median(warp_ms) << " ms" << std::endl;
            return 0;
        }

        ofg::FrameInterpolator interp(ctx.device(), ctx.context(), {}, {}, backend, quality);
        interp.initialize(width, height);
        interp.set_profiling_enabled(true);

        const char* active_name = (interp.active_backend() == ofg::BackendKind::NvOf) ? "NVOFA" : "HLSL";
        std::cout << "ofg-bench adapter: " << wide_to_utf8(ctx.adapter_info().description)
                  << " (" << width << "x" << height << ", "
                  << input_fps << " -> " << target_fps << " Hz, " << iters << " cycles, backend="
                  << active_name << ", quality=" << qlabel(interp.active_quality()) << ")\n";

        auto tex0 = interp.create_input_texture(width, height);
        auto tex1 = interp.create_input_texture(width, height);
        auto tex2 = interp.create_input_texture(width, height);
        auto out_tex = interp.create_output_texture(width, height);

        interp.upload_rgba8(tex0.Get(), make_synthetic_frame(width, height, 0.0f, 0.0f), width, height);
        interp.upload_rgba8(tex1.Get(), make_synthetic_frame(width, height, 6.0f, 2.0f), width, height);
        interp.upload_rgba8(tex2.Get(), make_synthetic_frame(width, height, 12.0f, 4.0f), width, height);

        // Warm up 3 frames
        interp.push_frame(tex0.Get());
        interp.push_frame(tex1.Get());
        interp.push_frame(tex2.Get());
        interp.render_phase(0.5f, out_tex.Get());
        ctx.context()->Flush();

        ofg::TargetRateConfig rcfg{};
        rcfg.target_fps = target_fps;
        ofg::FramePacer pacer(rcfg);

        const uint64_t t_in_us = static_cast<uint64_t>(std::llround(1000000.0 / input_fps));
        std::vector<double> copy_ms, p0_ms, p1_ms, p2_ms, p3_ms, p4_ms, cycle_ms;

        ID3D11Texture2D* inputs[3] = {tex0.Get(), tex1.Get(), tex2.Get()};
        for (int i = 0; i < iters + 2; ++i) {
            uint64_t arrival = static_cast<uint64_t>(i) * t_in_us;
            auto jobs = pacer.on_input_frame(arrival);
            interp.push_frame(inputs[i % 3]);

            if (i < 2) continue;

            const auto& t = interp.last_timings();
            double this_cycle_warp = 0.0;
            for (const auto& j : jobs) {
                if (!j.is_passthrough_only) {
                    interp.render_phase(j.alpha, out_tex.Get());
                    p4_ms.push_back(interp.last_timings().pass4_warp_ms);
                    this_cycle_warp += interp.last_timings().pass4_warp_ms;
                }
            }
            copy_ms.push_back(t.copy_ms);
            p0_ms.push_back(t.pass0_pyramid_cut_ms);
            p1_ms.push_back(t.pass1_flow_ms);
            p2_ms.push_back(t.pass2_disocclusion_ms);
            p3_ms.push_back(t.pass3_hud_mask_ms);
            cycle_ms.push_back(t.analysis_total_ms() + this_cycle_warp);
        }

        std::cout << std::fixed << std::setprecision(3);
        std::cout << "Backend:              " << active_name << "\n";
        std::cout << "Median Copy:          " << median(copy_ms) << " ms\n";
        std::cout << "Median Pass 0 (Cut):  " << median(p0_ms) << " ms\n";
        std::cout << "Median Pass 1 (Flow): " << median(p1_ms) << " ms\n";
        std::cout << "Median Pass 2 (Occ):  " << median(p2_ms) << " ms\n";
        std::cout << "Median Pass 3 (HUD):  " << median(p3_ms) << " ms\n";
        std::cout << "Median Pass 4 (Warp): " << median(p4_ms) << " ms / synthetic frame\n";
        std::cout << "Median Full Cycle:    " << median(cycle_ms) << " ms (P99=" << p99(cycle_ms) << " ms)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "ofg-bench failed: " << ex.what() << "\n";
        return 1;
    }
}
