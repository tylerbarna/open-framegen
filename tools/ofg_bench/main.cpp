#include "detail_score.h"

#include "app/test_viewport.h"
#include "core/config.h"
#include "core/hr_check.h"
#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"
#include "pacing/frame_pacer.h"

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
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

// Edges that survive averaging a whole clip belong to things that never move, i.e. the HUD, including see-through
// parts whose colour changes with the scene behind them. Independent of the shader's own HUD mask.
std::vector<uint8_t> build_static_edge_mask(const std::vector<float>& mean_luma, uint32_t w, uint32_t h) {
    constexpr float kEdge = 10.0f;
    std::vector<uint8_t> mask(mean_luma.size(), 0u);
    for (uint32_t y = 1; y + 1 < h; ++y) {
        for (uint32_t x = 1; x + 1 < w; ++x) {
            const size_t p = static_cast<size_t>(y) * w + x;
            const float c = mean_luma[p];
            const float d = std::max({std::abs(c - mean_luma[p - 1]), std::abs(c - mean_luma[p + 1]),
                                      std::abs(c - mean_luma[p - w]), std::abs(c - mean_luma[p + w])});
            if (d < kEdge) continue;
            for (int oy = -1; oy <= 1; ++oy) {
                for (int ox = -1; ox <= 1; ++ox) mask[p + static_cast<ptrdiff_t>(oy) * w + ox] = 255u;
            }
        }
    }
    return mask;
}

// Mean luma gradient of `a` relative to `b`: below 1 means softer than the real frame.
double compute_sharpness_ratio(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, uint32_t w, uint32_t h) {
    auto detail = [w, h](const std::vector<uint8_t>& img) {
        auto luma = [&img](size_t p) {
            return 0.2126 * img[p * 4u] + 0.7152 * img[p * 4u + 1u] + 0.0722 * img[p * 4u + 2u];
        };
        double sum = 0.0;
        for (uint32_t y = 0; y + 1 < h; y += 2) {
            for (uint32_t x = 0; x + 1 < w; ++x) {
                const size_t p = static_cast<size_t>(y) * w + x;
                sum += std::abs(luma(p + 1) - luma(p)) + std::abs(luma(p + w) - luma(p));
            }
        }
        return sum;
    };
    return detail(a) / std::max(detail(b), 1e-9);
}

// Share of 8x8 blocks (%) with far more edges than the real frame has anywhere within 16 px. Torn motion adds edges that
// exist in no real frame. PSNR hardly notices them, the eye does. Edges that are only a little out of place don't count.
double compute_torn_pct(const std::vector<uint8_t>& pred, const std::vector<uint8_t>& real, uint32_t w, uint32_t h) {
    const int bw = static_cast<int>(w / 8u);
    const int bh = static_cast<int>(h / 8u);
    if (pred.size() != real.size() || bw < 1 || bh < 1) return 0.0;
    auto block_detail = [&](const std::vector<uint8_t>& img) {
        auto luma = [&img](size_t p) {
            return 0.2126f * img[p * 4u] + 0.7152f * img[p * 4u + 1u] + 0.0722f * img[p * 4u + 2u];
        };
        std::vector<float> out(static_cast<size_t>(bw) * bh, 0.0f);
        for (int y = 0; y < bh * 8 - 1; ++y) {
            for (int x = 0; x < bw * 8 - 1; ++x) {
                const size_t p = static_cast<size_t>(y) * w + x;
                const float l = luma(p);
                out[static_cast<size_t>(y / 8) * bw + x / 8] +=
                    (std::abs(luma(p + 1) - l) + std::abs(luma(p + w) - l)) / 64.0f;
            }
        }
        return out;
    };
    const auto dp = block_detail(pred);
    const auto dr = block_detail(real);
    uint64_t torn = 0;
    for (int y = 0; y < bh; ++y) {
        for (int x = 0; x < bw; ++x) {
            float near_real = 0.0f;
            for (int j = std::max(0, y - 2); j <= std::min(bh - 1, y + 2); ++j) {
                for (int i = std::max(0, x - 2); i <= std::min(bw - 1, x + 2); ++i) {
                    near_real = std::max(near_real, dr[static_cast<size_t>(j) * bw + i]);
                }
            }
            if (dp[static_cast<size_t>(y) * bw + x] > 1.4f * near_real + 3.0f) ++torn;
        }
    }
    return 100.0 * static_cast<double>(torn) / (static_cast<double>(bw) * bh);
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

// Stands in for a game that is limited by the GPU: draws the same heavy frame as fast as it can, on its own device.
class GameLoad {
public:
    GameLoad(bool warp, int adapter_index, const std::string& adapter_filter) : ctx_(warp, adapter_index, adapter_filter) {
        static const char kShader[] =
            "Texture2D<float4> Src : register(t0); RWTexture2D<unorm float4> Dst : register(u0);\n"
            "[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
            "  float4 c = 0; uint2 p = id.xy;\n"
            "  [loop] for (int i = 0; i < 24; ++i) { c = c * 0.9 + Src.Load(int3(p, 0)); p = (p * 5 + uint2(c.xy * 7) + 11) & 2047; }\n"
            "  Dst[id.xy] = frac(c); }\n";
        Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
        ofg::throw_if_failed(
            D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors),
            "D3DCompile(GameLoad) failed");
        auto* dev = ctx_.device();
        ofg::throw_if_failed(
            dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader_), "CreateComputeShader(GameLoad) failed");
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = 2048;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        for (int k = 0; k < 2; ++k) {
            Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
            ofg::throw_if_failed(dev->CreateTexture2D(&td, nullptr, &tex), "CreateTexture2D(GameLoad) failed");
            ofg::throw_if_failed(dev->CreateShaderResourceView(tex.Get(), nullptr, &srv_[k]), "CreateSRV(GameLoad) failed");
            ofg::throw_if_failed(dev->CreateUnorderedAccessView(tex.Get(), nullptr, &uav_[k]), "CreateUAV(GameLoad) failed");
        }
        D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
        for (auto& q : done_) {
            ofg::throw_if_failed(dev->CreateQuery(&qd, &q), "CreateQuery(GameLoad) failed");
        }
        thread_ = std::thread([this] { run(); });
    }
    ~GameLoad() {
        stop_.store(true);
        thread_.join();
    }
    uint64_t frames() const { return frames_.load(); }

private:
    void run() {
        auto* dc = ctx_.context();
        dc->CSSetShader(shader_.Get(), nullptr, 0);
        for (uint64_t n = 0; !stop_.load(); ++n) {
            // Short frames, so that counting them resolves small slowdowns, and enough of them queued to leave no gaps.
            ID3D11Query* q = done_[n % kQueued].Get();
            if (n >= kQueued) {
                while (!stop_.load() && dc->GetData(q, nullptr, 0, 0) == S_FALSE) {
                    std::this_thread::yield();
                }
                frames_.fetch_add(1);
            }
            ID3D11ShaderResourceView* no_srv = nullptr;
            dc->CSSetShaderResources(0, 1, &no_srv);
            dc->CSSetUnorderedAccessViews(0, 1, uav_[n % 2].GetAddressOf(), nullptr);
            dc->CSSetShaderResources(0, 1, srv_[1 - n % 2].GetAddressOf());
            dc->Dispatch(256, 256, 1);
            dc->End(q);
            dc->Flush();
        }
    }

    static constexpr uint64_t kQueued = 10;
    ofg::D3D11Context ctx_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_[2];
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav_[2];
    Microsoft::WRL::ComPtr<ID3D11Query> done_[kQueued];
    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> frames_{0};
    std::thread thread_;
};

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

std::vector<uint8_t> bgra_to_rgba_copy(const std::vector<uint8_t>& src) {
    std::vector<uint8_t> out = src;
    for (size_t i = 0; i + 3 < out.size(); i += 4) {
        std::swap(out[i + 0], out[i + 2]);
    }
    return out;
}

void save_rgba_png_wic(
    IWICImagingFactory* factory,
    const std::filesystem::path& path,
    const std::vector<uint8_t>& rgba,
    uint32_t width,
    uint32_t height) {
    std::vector<uint8_t> bgra = bgra_to_rgba_copy(rgba);

    Microsoft::WRL::ComPtr<IWICStream> stream;
    ofg::throw_if_failed(factory->CreateStream(&stream), "WIC CreateStream failed");
    ofg::throw_if_failed(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "WIC InitializeFromFilename failed");

    Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
    ofg::throw_if_failed(
        factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder),
        "WIC CreateEncoder(PNG) failed");
    ofg::throw_if_failed(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "WIC encoder Initialize failed");

    Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    ofg::throw_if_failed(encoder->CreateNewFrame(&frame, nullptr), "WIC CreateNewFrame failed");
    ofg::throw_if_failed(frame->Initialize(nullptr), "WIC frame Initialize failed");
    ofg::throw_if_failed(frame->SetSize(width, height), "WIC frame SetSize failed");

    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    ofg::throw_if_failed(frame->SetPixelFormat(&fmt), "WIC frame SetPixelFormat failed");
    ofg::throw_if_failed(
        frame->WritePixels(height, width * 4u, static_cast<UINT>(bgra.size()), bgra.data()),
        "WIC frame WritePixels failed");
    ofg::throw_if_failed(frame->Commit(), "WIC frame Commit failed");
    ofg::throw_if_failed(encoder->Commit(), "WIC encoder Commit failed");
}

void hsv_to_rgb(float h, float s, float v, uint8_t& r, uint8_t& g, uint8_t& b) {
    float c = v * s;
    float hp = h * 6.0f;
    float x = c * (1.0f - std::abs(std::fmod(hp, 2.0f) - 1.0f));
    float m = v - c;
    float rf = 0.0f, gf = 0.0f, bf = 0.0f;
    if (hp < 1.0f) { rf = c; gf = x; }
    else if (hp < 2.0f) { rf = x; gf = c; }
    else if (hp < 3.0f) { gf = c; bf = x; }
    else if (hp < 4.0f) { gf = x; bf = c; }
    else if (hp < 5.0f) { rf = x; bf = c; }
    else { rf = c; bf = x; }
    r = static_cast<uint8_t>(std::clamp((rf + m) * 255.0f, 0.0f, 255.0f));
    g = static_cast<uint8_t>(std::clamp((gf + m) * 255.0f, 0.0f, 255.0f));
    b = static_cast<uint8_t>(std::clamp((bf + m) * 255.0f, 0.0f, 255.0f));
}

void blit_quad(
    std::vector<uint8_t>& canvas,
    uint32_t canvas_w,
    uint32_t dst_x,
    uint32_t dst_y,
    const std::vector<uint8_t>& tile,
    uint32_t tile_w,
    uint32_t tile_h) {
    for (uint32_t y = 0; y < tile_h; ++y) {
        const size_t src_off = static_cast<size_t>(y) * tile_w * 4u;
        const size_t dst_off = (static_cast<size_t>(dst_y + y) * canvas_w + dst_x) * 4u;
        std::memcpy(canvas.data() + dst_off, tile.data() + src_off, static_cast<size_t>(tile_w) * 4u);
    }
}

void build_diag_maps(
    const std::vector<uint8_t>& pred,
    const std::vector<uint8_t>& gt,
    const std::vector<float>& flow,
    uint32_t fw,
    uint32_t fh,
    const std::vector<uint8_t>& hud_mask,
    uint32_t width,
    uint32_t height,
    std::vector<uint8_t>& out_grid,
    int& out_p99_err,
    double& out_bad_pct) {
    const size_t total_px = static_cast<size_t>(width) * height;
    std::vector<int> errs;
    errs.reserve(total_px);
    size_t bad_px = 0;

    std::vector<uint8_t> err_vis(total_px * 4u, 255u);
    for (size_t p = 0; p < total_px; ++p) {
        const size_t i = p * 4u;
        const int dr = std::abs(static_cast<int>(pred[i + 0]) - static_cast<int>(gt[i + 0]));
        const int dg = std::abs(static_cast<int>(pred[i + 1]) - static_cast<int>(gt[i + 1]));
        const int db = std::abs(static_cast<int>(pred[i + 2]) - static_cast<int>(gt[i + 2]));
        const int mx = std::max(dr, std::max(dg, db));
        errs.push_back(mx);
        if (mx >= 24) {
            ++bad_px;
        }
        const float e = std::clamp(static_cast<float>(mx) * 6.0f / 255.0f, 0.0f, 1.0f);
        err_vis[i + 0] = static_cast<uint8_t>(std::clamp(e * 3.0f, 0.0f, 1.0f) * 255.0f);
        err_vis[i + 1] = static_cast<uint8_t>(std::clamp((e - 0.33f) * 3.0f, 0.0f, 1.0f) * 255.0f);
        err_vis[i + 2] = static_cast<uint8_t>(std::clamp((e - 0.66f) * 3.0f, 0.0f, 1.0f) * 255.0f);
    }
    std::sort(errs.begin(), errs.end());
    out_p99_err = errs[std::min(errs.size() - 1, (errs.size() * 99) / 100)];
    out_bad_pct = 100.0 * static_cast<double>(bad_px) / static_cast<double>(total_px);

    std::vector<uint8_t> flow_vis(total_px * 4u, 255u);
    if (fw > 0 && fh > 0 && flow.size() >= static_cast<size_t>(fw) * fh * 2u) {
        for (uint32_t y = 0; y < height; ++y) {
            const uint32_t fy = std::min(fh - 1u, (y * fh) / height);
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t fx = std::min(fw - 1u, (x * fw) / width);
                const size_t fidx = (static_cast<size_t>(fy) * fw + fx) * 2u;
                const float vx = flow[fidx + 0];
                const float vy = flow[fidx + 1];
                const float mag = std::sqrt(vx * vx + vy * vy);
                float ang = std::atan2(vy, vx) / 6.2831853f;
                if (ang < 0.0f) ang += 1.0f;
                const size_t p = static_cast<size_t>(y) * width + x;
                const size_t i = p * 4u;
                const float val = std::clamp(mag / 20.0f, 0.08f, 1.0f);
                hsv_to_rgb(ang, std::clamp(mag / 3.0f, 0.0f, 1.0f), val, flow_vis[i + 0], flow_vis[i + 1], flow_vis[i + 2]);
                if (p < hud_mask.size() && hud_mask[p] >= 128u) {
                    flow_vis[i + 0] = static_cast<uint8_t>(std::min(255, flow_vis[i + 0] / 3 + 170));
                    flow_vis[i + 1] = static_cast<uint8_t>(flow_vis[i + 1] / 3);
                    flow_vis[i + 2] = static_cast<uint8_t>(std::min(255, flow_vis[i + 2] / 3 + 170));
                }
            }
        }
    }

    out_grid.assign(static_cast<size_t>(width * 2u) * (height * 2u) * 4u, 255u);
    blit_quad(out_grid, width * 2u, 0, 0, gt, width, height);
    blit_quad(out_grid, width * 2u, width, 0, pred, width, height);
    blit_quad(out_grid, width * 2u, 0, height, err_vis, width, height);
    blit_quad(out_grid, width * 2u, width, height, flow_vis, width, height);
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

// Saves the resolved motion for the training examples of tools/neural: reads <part>.yuv and <part>.examples (see
// prepare.py), writes <part>.flow with one 1/4-size field of int16 pairs per example, in 1/32 px.
static int dump_training_flow(ofg::D3D11Context& ctx, const ofg::ShaderParamsConfig& shader_cfg, const std::filesystem::path& part,
                       ofg::BackendKind backend, ofg::QualityPreset quality) {
    constexpr uint32_t w = 1280, h = 720;  // the stored half size; the interpolator runs at twice that
    constexpr size_t frame_bytes = size_t{w} * h * 3u / 2u;
    struct Example { uint32_t first; float phase; float time; };

    auto with_ext = [&](const wchar_t* ext) { auto p = part; p += ext; return p; };
    std::ifstream frames(with_ext(L".yuv"), std::ios::binary), list(with_ext(L".examples"), std::ios::binary);
    std::ofstream out(with_ext(L".flow"), std::ios::binary | std::ios::trunc);
    if (!frames || !list || !out) {
        std::cerr << "Cannot open the .yuv, .examples or .flow file of " << wide_to_utf8(part.wstring()) << "\n";
        return 1;
    }

    ofg::FrameInterpolator interp(ctx.device(), ctx.context(), shader_cfg, {}, backend, quality);
    interp.initialize(w * 2u, h * 2u);
    auto tex = interp.create_input_texture(w * 2u, h * 2u);
    std::vector<uint8_t> yuv(frame_bytes), rgba(size_t{w} * h * 16u);

    auto push = [&](uint32_t index) {
        frames.seekg(static_cast<std::streamoff>(index * frame_bytes));
        if (!frames.read(reinterpret_cast<char*>(yuv.data()), static_cast<std::streamsize>(frame_bytes))) {
            throw std::runtime_error("The .yuv file is shorter than its .examples file says");
        }
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t* row = rgba.data() + size_t{y} * w * 16u;
            const uint8_t* cb = yuv.data() + size_t{w} * h + size_t{y / 2u} * (w / 2u);
            const uint8_t* cr = cb + size_t{w} * h / 4u;
            for (uint32_t x = 0; x < w; ++x) {
                const float l = 1.16438f * (yuv[size_t{y} * w + x] - 16.0f);
                const float u = cb[x / 2u] - 128.0f, v = cr[x / 2u] - 128.0f;
                const float rgb[3] = {l + 1.59603f * v, l - 0.39176f * u - 0.81297f * v, l + 2.01723f * u};
                for (uint32_t c = 0; c < 3u; ++c) {
                    row[x * 8u + c] = row[x * 8u + 4u + c] = static_cast<uint8_t>(std::clamp(rgb[c] + 0.5f, 0.0f, 255.0f));
                }
                row[x * 8u + 3u] = row[x * 8u + 7u] = 255u;
            }
            std::copy_n(row, size_t{w} * 8u, row + size_t{w} * 8u);
        }
        interp.upload_rgba8(tex.Get(), rgba, w * 2u, h * 2u);
        interp.push_frame(tex.Get());
    };

    Example e{};
    uint32_t last = UINT32_MAX;
    size_t count = 0;
    std::vector<int16_t> packed;
    while (list.read(reinterpret_cast<char*>(&e), sizeof(e))) {
        if (e.first != last) push(e.first);
        last = e.first + 2u;
        push(last);
        uint32_t fw = 0, fh = 0;
        const auto flow = interp.download_flow_rg32f(&fw, &fh);
        packed.resize(flow.size());
        std::transform(flow.begin(), flow.end(), packed.begin(),
                       [](float v) { return static_cast<int16_t>(std::lround(std::clamp(v * 32.0f, -32767.0f, 32767.0f))); });
        out.write(reinterpret_cast<const char*>(packed.data()), static_cast<std::streamsize>(packed.size() * sizeof(int16_t)));
        ++count;
    }
    std::cout << "ofg-bench dump-flow: " << count << " examples\n";
    return out ? 0 : 1;
}

int wmain(int argc, wchar_t** argv) {
    SetDllDirectoryW(L"");
    SetConsoleOutputCP(CP_UTF8);
    uint32_t width = 2560;
    uint32_t height = 1440;
    double target_fps = 144.0;
    double input_fps = 60.0;
    bool width_explicit = false;
    bool height_explicit = false;
    bool input_fps_explicit = false;
    int iters = 30;
    bool force_warp = false;
    ofg::BackendKind backend = ofg::BackendKind::Auto;
    ofg::QualityPreset quality = ofg::QualityPreset::Auto;
    int adapter_index = -1;
    std::string adapter_filter;
    std::filesystem::path frames_dir;
    std::filesystem::path eval_scenes_dir;
    std::filesystem::path eval_frames_dir;
    std::filesystem::path eval_times;
    std::filesystem::path dump_flow_part;
    std::filesystem::path timing_frames_dir;
    std::filesystem::path eval_csv;
    std::filesystem::path out_dir;
    std::string eval_mode = "gt";
    int save_diag_every = 15;
    ofg::ShaderParamsConfig shader_cfg{};
    // Keep every Nth frame and rebuild the N - 1 between. 2 only tests the midpoint; 3 tests 1/3 and 2/3.
    int eval_step = 2;
    bool save_frames = false;
    // Extra work between timed cycles. Without it the GPU idles, drops its clocks and every pass reads slow.
    int gpu_stress = 6;
    bool game_load = false;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--help" || arg == L"-h") {
            std::cout
                << "ofg-bench v" << OFG_VERSION_STRING << " - Offline frame-generation GPU pass profiler & sequence evaluator\n"
                << "Usage:\n"
                << "  ofg-bench [--width 2560 --height 1440 --target-fps 144 --input-fps 60 --iters 30 --gpu-stress 6 --game-load --backend auto|nvof|hlsl --quality auto|quality|balanced|performance --timing-frames <dir> --adapter auto|idx|name --warp]\n"
                << "  ofg-bench --frames-dir <dir> [--backend auto|nvof|hlsl --quality auto|quality|balanced|performance --warp]\n"
                << "  ofg-bench --eval-scenes <out_dir> [--width 960 --height 540 --input-fps 48 --backend auto|nvof|hlsl --quality auto|quality|balanced|performance --warp]\n"
                << "  ofg-bench --eval-frames <in_dir> [--out-dir <dir>] [--eval-mode gt|double] [--eval-step 2] [--eval-csv <per_frame.csv>] [--eval-times <file>] [--save-diag-every 15] [--save-frames] [--min-score 0-95] [--neural] [--backend auto|nvof|hlsl --quality auto|quality|balanced|performance --warp]\n"
                << "  ofg-bench --dump-flow <part>   (training data for tools/neural)\n";
            return 0;
        }
        else if (arg == L"--version" || arg == L"-v") {
            std::cout << "ofg-bench " << OFG_VERSION_STRING << "\n";
            return 0;
        }
        else if (arg == L"--width" && i + 1 < argc) {
            width = static_cast<uint32_t>(std::stoul(argv[++i]));
            width_explicit = true;
        }
        else if (arg == L"--height" && i + 1 < argc) {
            height = static_cast<uint32_t>(std::stoul(argv[++i]));
            height_explicit = true;
        }
        else if (arg == L"--target-fps" && i + 1 < argc) target_fps = std::stod(argv[++i]);
        else if (arg == L"--input-fps" && i + 1 < argc) {
            input_fps = std::stod(argv[++i]);
            input_fps_explicit = true;
        }
        else if (arg == L"--iters" && i + 1 < argc) iters = std::stoi(argv[++i]);
        else if (arg == L"--frames-dir" && i + 1 < argc) frames_dir = argv[++i];
        else if (arg == L"--eval-scenes" && i + 1 < argc) eval_scenes_dir = argv[++i];
        else if (arg == L"--eval-times" && i + 1 < argc) eval_times = argv[++i];
        else if (arg == L"--dump-flow" && i + 1 < argc) dump_flow_part = argv[++i];
        else if (arg == L"--eval-frames" && i + 1 < argc) eval_frames_dir = argv[++i];
        else if (arg == L"--timing-frames" && i + 1 < argc) timing_frames_dir = argv[++i];
        else if (arg == L"--eval-csv" && i + 1 < argc) eval_csv = argv[++i];
        else if (arg == L"--out-dir" && i + 1 < argc) out_dir = argv[++i];
        else if (arg == L"--eval-mode" && i + 1 < argc) eval_mode = wide_to_utf8(argv[++i]);
        else if (arg == L"--eval-step" && i + 1 < argc) eval_step = std::max(2, std::stoi(argv[++i]));
        else if (arg == L"--save-diag-every" && i + 1 < argc) save_diag_every = std::max(1, std::stoi(argv[++i]));
        else if (arg == L"--save-frames") save_frames = true;
        else if (arg == L"--game-load") game_load = true;
        else if (arg == L"--gpu-stress" && i + 1 < argc) gpu_stress = std::max(0, std::stoi(argv[++i]));
        else if (arg == L"--neural") shader_cfg.neural = true;
        else if (arg == L"--min-score" && i + 1 < argc) shader_cfg.min_frame_score = std::clamp(std::stof(argv[++i]), 0.0f, 95.0f);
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

        if (!dump_flow_part.empty()) return dump_training_flow(ctx, shader_cfg, dump_flow_part, backend, quality);

        if (!eval_scenes_dir.empty()) {
            if (!width_explicit) width = 960;
            if (!height_explicit) height = 540;
            if (!input_fps_explicit) input_fps = 48.0;

            std::filesystem::create_directories(eval_scenes_dir);
            ofg::throw_if_failed(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx failed");
            struct CoUninitGuard {
                ~CoUninitGuard() { CoUninitialize(); }
            } co_guard;

            Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
            ofg::throw_if_failed(
                CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)),
                "CoCreateInstance(WICImagingFactory) failed");

            ofg::FrameInterpolator interp(ctx.device(), ctx.context(), shader_cfg, {}, backend, quality);
            interp.initialize(width, height);
            interp.set_profiling_enabled(true);

            const char* backend_tag = (interp.active_backend() == ofg::BackendKind::NvOf) ? "nvof" : "hlsl";
            std::cout << "ofg-bench eval-scenes: " << wide_to_utf8(ctx.adapter_info().description)
                      << " (" << width << "x" << height << ", input=" << input_fps
                      << " Hz, backend=" << ((interp.active_backend() == ofg::BackendKind::NvOf) ? "NVOFA" : "HLSL")
                      << ", quality=" << qlabel(interp.active_quality()) << ")\n";

            struct EvalCase {
                const char* name;
                ofg::TestSceneKind scene;
                ofg::TestHudKind hud;
                float t0;
            };
            const EvalCase cases[] = {
                {"parallax2d_arpg", ofg::TestSceneKind::Parallax2D, ofg::TestHudKind::ActionRpg, 1.20f},
                {"orbital3d_arpg", ofg::TestSceneKind::Orbital3D, ofg::TestHudKind::ActionRpg, 1.40f},
                {"corridor3d_shooter", ofg::TestSceneKind::Corridor3D, ofg::TestHudKind::Shooter, 1.60f},
                {"motiongrid2d_openworld", ofg::TestSceneKind::MotionGrid2D, ofg::TestHudKind::OpenWorld, 1.10f},
            };

            auto in_tex = interp.create_input_texture(width, height);
            auto out_tex = interp.create_output_texture(width, height);
            const float dt = 1.0f / static_cast<float>(std::max(1.0, input_fps));

            double sum_psnr = 0.0, sum_ssim = 0.0, sum_bad_pct = 0.0, sum_hud_psnr = 0.0;
            int hud_cases = 0;

            std::cout << std::fixed << std::setprecision(3);
            for (const auto& c : cases) {
                interp.reset_temporal_state();

                auto f0 = bgra_to_rgba_copy(ofg::TestViewport::render_offscreen_frame_for_test(
                    width, height, c.scene, c.hud, c.t0, force_warp));
                auto f1 = bgra_to_rgba_copy(ofg::TestViewport::render_offscreen_frame_for_test(
                    width, height, c.scene, c.hud, c.t0 + dt, force_warp));
                auto f2 = bgra_to_rgba_copy(ofg::TestViewport::render_offscreen_frame_for_test(
                    width, height, c.scene, c.hud, c.t0 + 2.0f * dt, force_warp));
                auto gt = bgra_to_rgba_copy(ofg::TestViewport::render_offscreen_frame_for_test(
                    width, height, c.scene, c.hud, c.t0 + 1.5f * dt, force_warp));
                auto gt_no_hud = bgra_to_rgba_copy(ofg::TestViewport::render_offscreen_frame_for_test(
                    width, height, c.scene, ofg::TestHudKind::None, c.t0 + 1.5f * dt, force_warp));

                interp.upload_rgba8(in_tex.Get(), f0, width, height);
                interp.push_frame(in_tex.Get());
                interp.upload_rgba8(in_tex.Get(), f1, width, height);
                interp.push_frame(in_tex.Get());
                interp.upload_rgba8(in_tex.Get(), f2, width, height);
                interp.push_frame(in_tex.Get());
                interp.render_phase(0.5f, out_tex.Get());

                auto pred = interp.download_rgba8(out_tex.Get(), width, height);
                uint32_t fw = 0, fh = 0;
                auto flow = interp.download_flow_rg32f(&fw, &fh);
                auto hud_mask = interp.download_hud_mask_r8();

                const double psnr = compute_psnr_rgb(pred, gt);
                const double ssim = compute_luma_ssim(pred, gt, width, height);

                std::vector<uint8_t> grid;
                int p99_err = 0;
                double bad_pct = 0.0;
                build_diag_maps(pred, gt, flow, fw, fh, hud_mask, width, height, grid, p99_err, bad_pct);

                const size_t total_px = static_cast<size_t>(width) * height;
                double hud_sse = 0.0;
                uint64_t hud_count = 0;
                int hud_max_err = 0;
                for (size_t p = 0; p < total_px; ++p) {
                    const size_t i = p * 4u;
                    const int hdiff = std::max(
                        std::abs(static_cast<int>(gt[i + 0]) - static_cast<int>(gt_no_hud[i + 0])),
                        std::max(
                            std::abs(static_cast<int>(gt[i + 1]) - static_cast<int>(gt_no_hud[i + 1])),
                            std::abs(static_cast<int>(gt[i + 2]) - static_cast<int>(gt_no_hud[i + 2]))));
                    if (hdiff >= 8) {
                        const int dr = std::abs(static_cast<int>(pred[i + 0]) - static_cast<int>(gt[i + 0]));
                        const int dg = std::abs(static_cast<int>(pred[i + 1]) - static_cast<int>(gt[i + 1]));
                        const int db = std::abs(static_cast<int>(pred[i + 2]) - static_cast<int>(gt[i + 2]));
                        const int mx = std::max(dr, std::max(dg, db));
                        hud_sse += static_cast<double>(dr * dr + dg * dg + db * db);
                        hud_count += 3;
                        hud_max_err = std::max(hud_max_err, mx);
                    }
                }
                double hud_psnr = 99.0;
                if (hud_count > 0) {
                    const double hmse = hud_sse / static_cast<double>(hud_count);
                    hud_psnr = (hmse <= 1e-9) ? 99.0 : (10.0 * std::log10((255.0 * 255.0) / hmse));
                    sum_hud_psnr += hud_psnr;
                    ++hud_cases;
                }

                const std::string fname = std::string(backend_tag) + "_" + c.name + ".png";
                save_rgba_png_wic(wic.Get(), eval_scenes_dir / fname, grid, width * 2u, height * 2u);

                const auto& t = interp.last_timings();
                sum_psnr += psnr;
                sum_ssim += ssim;
                sum_bad_pct += bad_pct;
                std::cout << "  [" << c.name << "] PSNR=" << psnr << " dB, SSIM=" << ssim
                          << ", P99_err=" << p99_err << ", bad_px(>24)=" << bad_pct << "%"
                          << ", hud_PSNR=" << hud_psnr << " dB (max=" << hud_max_err << ")"
                          << ", analysis=" << t.analysis_total_ms() << " ms, warp=" << t.pass4_warp_ms << " ms\n";
            }

            std::cout << "  [MEAN] PSNR=" << (sum_psnr / 4.0) << " dB, SSIM=" << (sum_ssim / 4.0)
                      << ", bad_px=" << (sum_bad_pct / 4.0) << "%, hud_PSNR="
                      << (hud_cases > 0 ? sum_hud_psnr / hud_cases : 0.0) << " dB\n";
            return 0;
        }

        if (!eval_frames_dir.empty()) {
            ofg::throw_if_failed(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx failed");
            struct CoUninitGuard {
                ~CoUninitGuard() { CoUninitialize(); }
            } co_guard;

            Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
            ofg::throw_if_failed(
                CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)),
                "CoCreateInstance(WICImagingFactory) failed");

            std::vector<std::filesystem::path> files;
            for (const auto& entry : std::filesystem::directory_iterator(eval_frames_dir)) {
                if (entry.is_regular_file() && has_image_ext(entry.path())) {
                    files.push_back(entry.path());
                }
            }
            std::sort(files.begin(), files.end());
            if (files.size() < static_cast<size_t>(eval_step) + 1u) {
                std::cerr << "ofg-bench --eval-frames requires at least " << eval_step + 1 << " image frames.\n";
                return 1;
            }

            LoadedImage first_img = load_image_rgba_wic(wic.Get(), files[0]);
            width = first_img.width;
            height = first_img.height;
            ofg::FrameInterpolator interp(ctx.device(), ctx.context(), shader_cfg, {}, backend, quality);
            interp.initialize(width, height);
            interp.set_profiling_enabled(true);

            auto in_tex = interp.create_input_texture(width, height);
            auto out_tex = interp.create_output_texture(width, height);
            const char* active_name = (interp.active_backend() == ofg::BackendKind::NvOf) ? "NVOFA" : "HLSL";
            const char* backend_tag = (interp.active_backend() == ofg::BackendKind::NvOf) ? "nvof" : "hlsl";

            if (!out_dir.empty()) {
                std::filesystem::create_directories(out_dir);
            }

            if (eval_mode == "double") {
                if (out_dir.empty()) {
                    std::cerr << "ofg-bench --eval-mode double requires --out-dir.\n";
                    return 1;
                }
                auto fmt_name = [](size_t n) {
                    char buf[32]{};
                    std::snprintf(buf, sizeof(buf), "frame_%05zu.png", n);
                    return std::string(buf);
                };

                interp.upload_rgba8(in_tex.Get(), first_img.rgba, width, height);
                interp.push_frame(in_tex.Get());
                size_t out_idx = 0;
                save_rgba_png_wic(wic.Get(), out_dir / fmt_name(out_idx++), first_img.rgba, width, height);
                first_img.rgba.clear();

                std::vector<double> analysis_ms, warp_ms;
                for (size_t idx = 1; idx < files.size(); ++idx) {
                    auto curr_img = load_image_rgba_wic(wic.Get(), files[idx]);
                    if (curr_img.width != width || curr_img.height != height) {
                        std::cerr << "Frame dimensions mismatch near " << wide_to_utf8(files[idx].wstring()) << "\n";
                        return 1;
                    }
                    interp.upload_rgba8(in_tex.Get(), curr_img.rgba, width, height);
                    interp.push_frame(in_tex.Get());
                    interp.render_phase(0.5f, out_tex.Get());
                    auto synth = interp.download_rgba8(out_tex.Get(), width, height);
                    save_rgba_png_wic(wic.Get(), out_dir / fmt_name(out_idx++), synth, width, height);
                    save_rgba_png_wic(wic.Get(), out_dir / fmt_name(out_idx++), curr_img.rgba, width, height);
                    analysis_ms.push_back(interp.last_timings().analysis_total_ms());
                    warp_ms.push_back(interp.last_timings().pass4_warp_ms);
                }
                std::cout << std::fixed << std::setprecision(3)
                          << "ofg-bench eval-frames(double): " << width << "x" << height
                          << ", in=" << files.size() << ", out=" << out_idx
                          << ", backend=" << active_name << ", quality=" << qlabel(interp.active_quality())
                          << ", median analysis=" << median(analysis_ms) << " ms, warp=" << median(warp_ms) << " ms\n";
                return 0;
            }

            std::vector<double> psnrs, ssims, bad_pcts, hud_psnrs, analysis_ms, warp_ms;
            std::vector<uint8_t> worst_grid, worst_gt, worst_pred;
            double worst_psnr = 1e9;
            size_t worst_idx = 0;
            size_t cut_count = 0;

            // Recorded gameplay is rarely evenly spaced, so the held-out frame may not be the true midpoint. The CSV
            // also scores 1/6 earlier and later (1/3 and 2/3 for the midpoint): rows where one of those does better
            // should be left out of comparisons.
            std::ofstream csv;
            std::vector<uint8_t> ui_mask;
            std::vector<uint8_t> csv_prev = eval_csv.empty() ? std::vector<uint8_t>{} : first_img.rgba;
            if (!eval_csv.empty()) {
                std::vector<float> mean_luma(static_cast<size_t>(width) * height, 0.0f);
                const size_t samples = (files.size() + 2) / 3;
                for (size_t k = 0; k < files.size(); k += 3) {
                    const auto img = load_image_rgba_wic(wic.Get(), files[k]);
                    if (img.rgba.size() != mean_luma.size() * 4u) continue;
                    for (size_t p = 0; p < mean_luma.size(); ++p) {
                        mean_luma[p] += (0.2126f * img.rgba[p * 4u] + 0.7152f * img.rgba[p * 4u + 1u] +
                                         0.0722f * img.rgba[p * 4u + 2u]) / static_cast<float>(samples);
                    }
                }
                ui_mask = build_static_edge_mask(mean_luma, width, height);
                csv.open(eval_csv, std::ios::trunc);
                if (!csv) {
                    std::cerr << "Cannot write " << wide_to_utf8(eval_csv.wstring()) << "\n";
                    return 1;
                }
                csv << "file,cut,psnr,ssim,bad_pct,hud_psnr,psnr_third,psnr_two_thirds,ui_psnr,repeat_psnr,sharpness,torn_pct,damage,specks,score,repeated\n";
            }

            // Better than guessing: a text file with "<file number, from 1> <phase>" per line says when each held-out frame
            // really happened. Frames that are not listed keep the even spacing.
            std::map<size_t, float> known_times;
            if (!eval_times.empty()) {
                std::ifstream list(eval_times);
                size_t number = 0;
                float at = 0.0f;
                while (list >> number >> at) known_times[number] = std::clamp(at, 0.0f, 1.0f);
                if (known_times.empty()) {
                    std::cerr << "No times in " << wide_to_utf8(eval_times.wstring()) << "\n";
                    return 1;
                }
            }

            interp.upload_rgba8(in_tex.Get(), first_img.rgba, width, height);
            interp.push_frame(in_tex.Get());
            first_img.rgba.clear();

            const size_t step = static_cast<size_t>(eval_step);
            for (size_t idx = step; idx < files.size(); idx += step) {
                auto curr_even = load_image_rgba_wic(wic.Get(), files[idx]);
                if (curr_even.width != width || curr_even.height != height) {
                    std::cerr << "Frame dimensions mismatch near " << wide_to_utf8(files[idx].wstring()) << "\n";
                    return 1;
                }

                interp.upload_rgba8(in_tex.Get(), curr_even.rgba, width, height);
                interp.push_frame(in_tex.Get());
                const bool is_cut = interp.read_cut_flag() != 0u;
                if (is_cut) {
                    ++cut_count;
                }
                for (size_t odd_num = idx - step + 1; odd_num < idx; ++odd_num) {
                    const auto known = known_times.find(odd_num + 1u);
                    const float phase = known != known_times.end()
                        ? known->second
                        : static_cast<float>(odd_num + step - idx) / static_cast<float>(step);
                    auto gt_odd = load_image_rgba_wic(wic.Get(), files[odd_num]);
                    if (gt_odd.width != width || gt_odd.height != height) {
                        std::cerr << "Frame dimensions mismatch near " << wide_to_utf8(files[odd_num].wstring()) << "\n";
                        return 1;
                    }
                    interp.render_phase(phase, out_tex.Get());

                    auto pred = interp.download_rgba8(out_tex.Get(), width, height);
                    uint32_t fw = 0, fh = 0;
                    auto flow = interp.download_flow_rg32f(&fw, &fh);
                    auto hud_mask = interp.download_hud_mask_r8();

                    const double psnr = compute_psnr_rgb(pred, gt_odd.rgba);
                    const double ssim = compute_luma_ssim(pred, gt_odd.rgba, width, height);
                    double hud_psnr = 0.0;
                    const bool has_hud = interp.frame_count() >= 3 &&
                                         compute_hud_roi_psnr_rgb(pred, gt_odd.rgba, hud_mask, hud_psnr);
                    if (has_hud) {
                        hud_psnrs.push_back(hud_psnr);
                    }

                    std::vector<uint8_t> grid;
                    int p99_err = 0;
                    double bad_pct = 0.0;
                    build_diag_maps(pred, gt_odd.rgba, flow, fw, fh, hud_mask, width, height, grid, p99_err, bad_pct);

                    double ui_psnr = 0.0;
                    const bool has_ui = !ui_mask.empty() && compute_hud_roi_psnr_rgb(pred, gt_odd.rgba, ui_mask, ui_psnr);
                    const double sharpness = csv.is_open() ? compute_sharpness_ratio(pred, gt_odd.rgba, width, height) : 0.0;
                    const double torn_pct = csv.is_open() ? compute_torn_pct(pred, gt_odd.rgba, width, height) : 0.0;
                    const auto detail = csv.is_open() ? ofg::compute_detail_score(pred, gt_odd.rgba, width, height) : ofg::DetailScore{};
                    const std::vector<uint8_t> csv_curr = csv.is_open() ? curr_even.rgba : std::vector<uint8_t>{};
                    const std::vector<uint8_t> csv_gt = csv.is_open() ? gt_odd.rgba : std::vector<uint8_t>{};
                    if (!out_dir.empty()) {
                        if (save_frames) {
                            char gname[48]{}, pname[48]{};
                            std::snprintf(gname, sizeof(gname), "%s_gt_%05zu.png", backend_tag, odd_num);
                            std::snprintf(pname, sizeof(pname), "%s_pred_%05zu.png", backend_tag, odd_num);
                            save_rgba_png_wic(wic.Get(), out_dir / gname, gt_odd.rgba, width, height);
                            save_rgba_png_wic(wic.Get(), out_dir / pname, pred, width, height);
                        }
                        const size_t eval_count = psnrs.size();
                        if (save_diag_every > 0 && (eval_count % static_cast<size_t>(save_diag_every) == 0)) {
                            char dname[48]{};
                            std::snprintf(dname, sizeof(dname), "%s_diag_%05zu.png", backend_tag, odd_num);
                            save_rgba_png_wic(wic.Get(), out_dir / dname, grid, width * 2u, height * 2u);
                        }
                        if (psnr < worst_psnr) {
                            worst_psnr = psnr;
                            worst_idx = odd_num;
                            worst_grid = std::move(grid);
                            worst_gt = std::move(gt_odd.rgba);
                            worst_pred = std::move(pred);
                        }
                    }

                    psnrs.push_back(psnr);
                    ssims.push_back(ssim);
                    bad_pcts.push_back(bad_pct);
                    analysis_ms.push_back(interp.last_timings().analysis_total_ms());
                    warp_ms.push_back(interp.last_timings().pass4_warp_ms);

                    if (csv.is_open()) {
                        auto psnr_at = [&](float at) {
                            interp.render_phase(at, out_tex.Get());
                            return compute_psnr_rgb(interp.download_rgba8(out_tex.Get(), width, height), csv_gt);
                        };
                        const double third = psnr_at(phase - 1.0f / 6.0f);
                        const double two_thirds = psnr_at(phase + 1.0f / 6.0f);
                        csv << wide_to_utf8(files[odd_num].filename().wstring()) << ',' << (is_cut ? 1 : 0) << ','
                            << psnr << ',' << ssim << ',' << bad_pct << ',';
                        if (has_hud) csv << hud_psnr;
                        csv << ',' << third << ',' << two_thirds << ',';
                        if (has_ui) csv << ui_psnr;
                        // Very high when the recording stored the same frame twice: nothing to interpolate, so skip those rows.
                        csv << ',' << std::max(compute_psnr_rgb(csv_prev, csv_gt), compute_psnr_rgb(csv_curr, csv_gt)) << ',' << sharpness << ',' << torn_pct
                            << ',' << detail.damage << ',' << detail.specks;
                        bool repeating = false;
                        const double score = interp.read_frame_score(&repeating);
                        csv << ',' << score << ',' << (repeating ? 1 : 0) << '\n';
                    }
                }
                if (csv.is_open()) csv_prev = std::move(curr_even.rgba);
            }

            if (!out_dir.empty() && !worst_grid.empty()) {
                save_rgba_png_wic(
                    wic.Get(), out_dir / (std::string(backend_tag) + "_worst_diag.png"), worst_grid, width * 2u, height * 2u);
                if (save_frames) {
                    save_rgba_png_wic(wic.Get(), out_dir / (std::string(backend_tag) + "_worst_gt.png"), worst_gt, width, height);
                    save_rgba_png_wic(wic.Get(), out_dir / (std::string(backend_tag) + "_worst_pred.png"), worst_pred, width, height);
                }
            }

            const double mean_psnr = std::accumulate(psnrs.begin(), psnrs.end(), 0.0) / std::max<size_t>(1, psnrs.size());
            const double mean_ssim = std::accumulate(ssims.begin(), ssims.end(), 0.0) / std::max<size_t>(1, ssims.size());
            const double mean_bad = std::accumulate(bad_pcts.begin(), bad_pcts.end(), 0.0) / std::max<size_t>(1, bad_pcts.size());
            std::vector<double> psnrs_sorted = psnrs;
            std::sort(psnrs_sorted.begin(), psnrs_sorted.end());
            const double min_psnr = psnrs_sorted.empty() ? 0.0 : psnrs_sorted.front();
            const double p10_psnr = psnrs_sorted.empty() ? 0.0 : psnrs_sorted[psnrs_sorted.size() / 10];

            std::cout << std::fixed << std::setprecision(3);
            std::cout << "ofg-bench eval-frames: " << wide_to_utf8(ctx.adapter_info().description)
                      << " (" << width << "x" << height << ", " << files.size()
                      << " in, eval_odd=" << psnrs.size() << ", backend=" << active_name
                      << ", quality=" << qlabel(interp.active_quality()) << ")\n";
            std::cout << "  PSNR mean/p10/min = " << mean_psnr << " / " << p10_psnr << " / " << min_psnr
                      << " dB (worst_idx=" << worst_idx << ")\n";
            std::cout << "  SSIM mean = " << mean_ssim << ", bad_px(>24) mean = " << mean_bad
                      << "%, cuts = " << cut_count << "/" << psnrs.size() << "\n";
            if (!hud_psnrs.empty()) {
                double mean_hud = std::accumulate(hud_psnrs.begin(), hud_psnrs.end(), 0.0) / static_cast<double>(hud_psnrs.size());
                std::cout << "  HUD-ROI PSNR mean = " << mean_hud << " dB\n";
            }
            std::cout << "  GPU analysis med/P99 = " << median(analysis_ms) << " / " << p99(analysis_ms)
                      << " ms, warp med/P99 = " << median(warp_ms) << " / " << p99(warp_ms) << " ms\n";
            return 0;
        }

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
            ofg::FrameInterpolator interp(ctx.device(), ctx.context(), shader_cfg, {}, backend, quality);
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

        // Some passes are faster on easy content, so the smooth synthetic pattern can flatter them.
        std::vector<LoadedImage> timing_imgs;
        if (!timing_frames_dir.empty()) {
            ofg::throw_if_failed(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx failed");
            struct CoUninitGuard {
                ~CoUninitGuard() { CoUninitialize(); }
            } co_guard;
            Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
            ofg::throw_if_failed(
                CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)),
                "CoCreateInstance(WICImagingFactory) failed");
            std::vector<std::filesystem::path> files;
            for (const auto& entry : std::filesystem::directory_iterator(timing_frames_dir)) {
                if (entry.is_regular_file() && has_image_ext(entry.path())) files.push_back(entry.path());
            }
            if (files.size() < 3) {
                std::cerr << "ofg-bench --timing-frames requires at least 3 image frames.\n";
                return 1;
            }
            std::sort(files.begin(), files.end());
            // Consecutive frames, so that only one step in twelve jumps back to the start.
            const size_t count = std::min<size_t>(files.size(), 12);
            const size_t first = (files.size() - count) / 2;
            for (size_t k = 0; k < count; ++k) {
                timing_imgs.push_back(load_image_rgba_wic(wic.Get(), files[first + k]));
                if (timing_imgs[k].width != timing_imgs[0].width || timing_imgs[k].height != timing_imgs[0].height) {
                    std::cerr << "ofg-bench --timing-frames: frame dimensions differ.\n";
                    return 1;
                }
            }
            width = timing_imgs[0].width;
            height = timing_imgs[0].height;
        }

        ofg::FrameInterpolator interp(ctx.device(), ctx.context(), shader_cfg, {}, backend, quality);
        interp.initialize(width, height);
        interp.set_profiling_enabled(true);

        const char* active_name = (interp.active_backend() == ofg::BackendKind::NvOf) ? "NVOFA" : "HLSL";
        std::cout << "ofg-bench adapter: " << wide_to_utf8(ctx.adapter_info().description)
                  << " (" << width << "x" << height << ", "
                  << input_fps << " -> " << target_fps << " Hz, " << iters << " cycles, backend="
                  << active_name << ", quality=" << qlabel(interp.active_quality()) << ")\n";

        const size_t source_count = timing_imgs.empty() ? 3 : timing_imgs.size();
        std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> source_tex(source_count);
        auto out_tex = interp.create_output_texture(width, height);

        for (size_t k = 0; k < source_count; ++k) {
            source_tex[k] = interp.create_input_texture(width, height);
            const float step = static_cast<float>(k);
            const auto px = timing_imgs.empty() ? make_synthetic_frame(width, height, 6.0f * step, 2.0f * step)
                                                : std::move(timing_imgs[k].rgba);
            interp.upload_rgba8(source_tex[k].Get(), px, width, height);
        }

        // Warm up 3 frames
        for (size_t k = 0; k < 3; ++k) {
            interp.push_frame(source_tex[k].Get());
        }
        interp.render_phase(0.5f, out_tex.Get());
        ctx.context()->Flush();

        if (game_load) {
            // Pass times include waiting for the flow hardware, which leaves the GPU free for the game meanwhile.
            // So measure what counts: how much a game slows down.
            using clock = std::chrono::steady_clock;
            interp.set_profiling_enabled(false);
            GameLoad game(force_warp, adapter_index, adapter_filter);
            ofg::TargetRateConfig rcfg{};
            rcfg.target_fps = target_fps;
            ofg::FramePacer pacer(rcfg);
            const auto step = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1.0 / input_fps));
            uint64_t input = 0;
            // The game keeps the GPU full, so our work has to wait its turn. Time until it is done, from a fence that wakes
            // this thread: polling a query only noticed at the next 15.6 ms system clock tick.
            Microsoft::WRL::ComPtr<ID3D11Device5> device5;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context4;
            Microsoft::WRL::ComPtr<ID3D11Fence> fence;
            ofg::throw_if_failed(ctx.device()->QueryInterface(IID_PPV_ARGS(&device5)), "ID3D11Device5 unavailable");
            ofg::throw_if_failed(ctx.context()->QueryInterface(IID_PPV_ARGS(&context4)), "ID3D11DeviceContext4 unavailable");
            ofg::throw_if_failed(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence failed");
            Microsoft::WRL::Wrappers::Event fence_event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
            uint64_t fence_value = 0;
            std::vector<double> ready_ms;
            auto game_rate = [&](double seconds, bool generate) {
                const auto begin = clock::now();
                const auto end = begin + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(seconds));
                const uint64_t before = game.frames();
                for (auto next = begin; next < end; next += step) {
                    std::this_thread::sleep_until(next);
                    if (!generate) continue;
                    const auto submitted = clock::now();
                    const auto jobs = pacer.on_input_frame(static_cast<uint64_t>(static_cast<double>(input) * 1e6 / input_fps));
                    interp.push_frame(source_tex[input % source_count].Get());
                    for (const auto& j : jobs) {
                        if (!j.is_passthrough_only) interp.render_phase(j.alpha, out_tex.Get());
                    }
                    ofg::throw_if_failed(context4->Signal(fence.Get(), ++fence_value), "Signal failed");
                    ctx.context()->Flush();
                    ofg::throw_if_failed(fence->SetEventOnCompletion(fence_value, fence_event.Get()), "SetEventOnCompletion failed");
                    WaitForSingleObject(fence_event.Get(), 1000);
                    ready_ms.push_back(std::chrono::duration<double, std::milli>(clock::now() - submitted).count());
                    ++input;
                }
                const double elapsed = std::chrono::duration<double>(clock::now() - begin).count();
                return static_cast<double>(game.frames() - before) / elapsed;
            };
            game_rate(3.0, true);  // a cool GPU reads lower
            ready_ms.clear();
            // Each window with frame generation is compared with the quiet ones around it, which cancels slow drift.
            constexpr int kRounds = 10;
            std::vector<double> alone_fps{game_rate(1.0, false)}, with_fps, cost_ms;
            for (int round = 0; round < kRounds; ++round) {
                with_fps.push_back(game_rate(1.0, true));
                alone_fps.push_back(game_rate(1.0, false));
                const double quiet = 0.5 * (alone_fps[alone_fps.size() - 2] + alone_fps.back());
                if (quiet <= 0.0 || with_fps.back() <= 0.0) {
                    std::cerr << "ofg-bench --game-load: the stand-in game stalled.\n";
                    return 1;
                }
                cost_ms.push_back((1.0 - with_fps.back() / quiet) * 1000.0 / input_fps);
            }
            const double mean = std::accumulate(cost_ms.begin(), cost_ms.end(), 0.0) / kRounds;
            double var = 0.0;
            for (double c : cost_ms) var += (c - mean) * (c - mean);
            const double error = std::sqrt(var / (kRounds - 1) / kRounds);
            std::cout << std::fixed << std::setprecision(2) << "Backend:              " << active_name << "\n"
                      << "Game load:            " << median(alone_fps) << " fps alone, " << median(with_fps)
                      << " fps while generating frames\n"
                      << "Cost to the game:     " << mean << " +/- " << error
                      << " ms per game frame (scatter within this run; separate runs differ by more)\n"
                      << "Frames ready after:   " << median(ready_ms) << " ms (P99=" << p99(ready_ms) << " ms)\n";
            return 0;
        }

        std::unique_ptr<ofg::FrameInterpolator> stress_interp;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> stex0, stex1, stex2;
        if (gpu_stress > 0) {
            stress_interp = std::make_unique<ofg::FrameInterpolator>(
                ctx.device(), ctx.context(), ofg::ShaderParamsConfig{}, std::wstring{}, ofg::BackendKind::Hlsl, ofg::QualityPreset::Quality);
            stress_interp->initialize(width, height);
            stex0 = stress_interp->create_input_texture(width, height);
            stex1 = stress_interp->create_input_texture(width, height);
            stex2 = stress_interp->create_input_texture(width, height);
            ctx.context()->CopyResource(stex0.Get(), source_tex[0].Get());
            ctx.context()->CopyResource(stex1.Get(), source_tex[1].Get());
            ctx.context()->CopyResource(stex2.Get(), source_tex[2].Get());
            stress_interp->push_frame(stex0.Get());
            stress_interp->push_frame(stex1.Get());
        }

        ofg::TargetRateConfig rcfg{};
        rcfg.target_fps = target_fps;
        ofg::FramePacer pacer(rcfg);

        const uint64_t t_in_us = static_cast<uint64_t>(std::llround(1000000.0 / input_fps));
        std::vector<double> copy_ms, p0_ms, p1_ms, p2_ms, p3_ms, p4_ms, cycle_ms;

        ID3D11Texture2D* stress_inputs[3] = {stex0.Get(), stex1.Get(), stex2.Get()};
        for (int i = 0; i < iters + 2; ++i) {
            if (stress_interp) {
                for (int s = 0; s < gpu_stress; ++s) {
                    stress_interp->push_frame(stress_inputs[(i + s) % 3]);
                }
                ctx.context()->Flush();
            }
            uint64_t arrival = static_cast<uint64_t>(i) * t_in_us;
            auto jobs = pacer.on_input_frame(arrival);
            interp.push_frame(source_tex[static_cast<size_t>(i) % source_count].Get());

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

        std::vector<double> cycle_sorted = cycle_ms;
        std::sort(cycle_sorted.begin(), cycle_sorted.end());
        const double p95_cycle = cycle_sorted.empty() ? 0.0 : cycle_sorted[std::min(cycle_sorted.size() - 1, (cycle_sorted.size() * 95) / 100)];

        std::cout << std::fixed << std::setprecision(3);
        std::cout << "Backend:              " << active_name << (gpu_stress > 0 ? " (gpu_stress=" + std::to_string(gpu_stress) + ")" : "") << "\n";
        std::cout << "Median Copy:          " << median(copy_ms) << " ms\n";
        std::cout << "Median Pass 0 (Cut):  " << median(p0_ms) << " ms\n";
        std::cout << "Median Pass 1 (Flow): " << median(p1_ms) << " ms\n";
        std::cout << "Median Pass 2 (Occ):  " << median(p2_ms) << " ms\n";
        std::cout << "Median Pass 3 (HUD):  " << median(p3_ms) << " ms\n";
        std::cout << "Median Pass 4 (Warp): " << median(p4_ms) << " ms / synthetic frame\n";
        std::cout << "Median Full Cycle:    " << median(cycle_ms) << " ms (P95=" << p95_cycle << ", P99=" << p99(cycle_ms) << " ms)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "ofg-bench failed: " << ex.what() << "\n";
        return 1;
    }
}
