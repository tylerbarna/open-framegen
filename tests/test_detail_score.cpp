#include "../tools/ofg_bench/detail_score.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr int kW = 640;
constexpr int kH = 480;
using Image = std::vector<uint8_t>;

uint8_t* at(Image& img, int x, int y) { return &img[(static_cast<size_t>(y) * kW + static_cast<size_t>(x)) * 4u]; }

// Soft ground with rows of small dark strokes (text) and one icon at (300, 200).
Image make_scene(bool with_icon = true, int shift = 0) {
    Image img(static_cast<size_t>(kW) * kH * 4u, 255u);
    for (int y = 0; y < kH; ++y) {
        for (int sx = 0; sx < kW; ++sx) {
            const int x = sx - shift;
            double v = 170.0 + 20.0 * std::sin(x * 0.02) + 15.0 * std::cos(y * 0.03);
            double red = v;
            if (y > 320 && (y / 6) % 4 == 0 && ((x + 640) / 5) % 3 != 0) red = v = 60.0;
            const int dx = x - 300, dy = y - 200;
            if (with_icon && dx * dx + dy * dy < 24 * 24) {
                v = 40.0;
                red = (dx * dx + dy * dy < 12 * 12) ? 230.0 : 40.0;
            }
            uint8_t* p = at(img, sx, y);
            p[0] = static_cast<uint8_t>(red);
            p[1] = p[2] = static_cast<uint8_t>(v);
        }
    }
    return img;
}

double psnr(const Image& a, const Image& b) {
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); ++i) sum += (i % 4u == 3u) ? 0.0 : std::pow(static_cast<double>(a[i]) - b[i], 2.0);
    return 10.0 * std::log10(255.0 * 255.0 / std::max(1e-9, sum / (static_cast<double>(a.size()) * 0.75)));
}

int failures = 0;
void check(bool ok, const std::string& what, const ofg::DetailScore& s) {
    std::cout << (ok ? "ok    " : "FAIL  ") << what << ": damage " << s.damage << ", spots " << s.spots.size() << ", specks " << s.specks << "\n";
    if (!ok) ++failures;
}

} // namespace

int main() {
    const Image real = make_scene();
    auto score = [&](const Image& img) { return ofg::compute_detail_score(img, real, kW, kH); };

    auto s = score(real);
    check(s.damage == 0.0 && s.specks == 0, "the same frame", s);

    // Harmless
    const Image moved = make_scene(true, 1);
    s = score(moved);
    check(s.damage == 0.0 && s.specks == 0, "everything moved by 1 px", s);
    Image bright = real;
    for (size_t i = 0; i < bright.size(); ++i) {
        if (i % 4u != 3u) bright[i] = static_cast<uint8_t>(std::min(255, bright[i] + 4));
    }
    s = score(bright);
    check(s.damage == 0.0 && s.specks == 0, "a little brighter", s);

    // An icon is gone. It hardly moves PSNR, but it is one clear spot, in the right place.
    const Image gone = make_scene(false);
    s = score(gone);
    std::cout << "PSNR: icon missing " << psnr(gone, real) << " dB, everything moved by 1 px " << psnr(moved, real) << " dB\n";
    check(s.spots.size() == 1u && s.damage > 1.0 && std::abs(s.spots[0].x - 300) < 12 && std::abs(s.spots[0].y - 200) < 12, "an icon is missing", s);

    // Where everything around it is broken as well, less of the surroundings is intact.
    Image chaos = gone;
    for (int y = 100; y < 300; ++y) {
        for (int x = 200; x < 400; ++x) {
            if (((x / 24) + (y / 24)) % 2 == 0) at(chaos, x, y)[0] = at(chaos, x, y)[1] = at(chaos, x, y)[2] = 20u;
        }
    }
    const auto c = score(chaos);
    check(!c.spots.empty() && c.spots[0].intact < s.spots[0].intact, "an icon is missing in the middle of chaos", c);

    // Everything broken is the worst case, not a perfect score.
    const Image black(real.size(), 0u);
    s = score(black);
    check(s.damage > 40.0, "a black picture", s);  // one spot can reach 41.6 at this size

    // Dots on empty ground: no broken spot, but each of them counts.
    Image dotted = real;
    for (int k = 0; k < 12; ++k) {
        for (int i = 0; i < 4; ++i) {
            uint8_t* p = at(dotted, 40 + k * 45 + i % 2, 60 + i / 2);
            p[0] = p[1] = p[2] = 60u;
        }
    }
    s = score(dotted);
    check(s.spots.empty() && s.specks == 12, "twelve specks", s);

    check(ofg::compute_detail_score({}, {}, 0u, 0u).damage == 0.0, "no picture", {});
    std::cout << (failures == 0 ? "test_detail_score passed\n" : "test_detail_score FAILED\n");
    return failures == 0 ? 0 : 1;
}
