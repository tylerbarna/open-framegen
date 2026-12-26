#pragma once

// Finds small things that look clearly wrong, however good the rest of the picture is. PSNR averages over the frame, so a
// destroyed icon costs less than a sharp picture that is one pixel off.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace ofg {

struct BrokenSpot {
    double severity = 0.0;  // how far above the visible, 1 = just visible
    int cells = 0;          // size in cells of 8x8 px
    int x = 0, y = 0;       // centre in px
    double intact = 0.0;    // share of the surroundings that looks right
    double share = 0.0;     // share of the whole picture

    // How bad, times the width instead of the area, so that a large smear does not drown out an icon. Counts more where
    // the surroundings are fine, but at least by the share of the picture, or a picture that is broken everywhere would be
    // perfect.
    double worth() const {
        return std::min(severity, 6.0) * std::sqrt(static_cast<double>(cells)) * std::max(intact * intact, share) / 10.0;
    }
};

struct DetailScore {
    double damage = 0.0;            // sum over all spots, 0 = nothing broken
    int specks = 0;                 // dots and dashes of 2 to 150 px that the real frame does not have
    std::vector<BrokenSpot> spots;  // worst first
};

namespace detail_score {

struct Plane {
    int w = 0, h = 0;
    std::vector<float> v;
    Plane(int width, int height) : w(width), h(height), v(static_cast<size_t>(width) * static_cast<size_t>(height)) {}
    float& at(int x, int y) { return v[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)]; }
    float at(int x, int y) const { return v[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)]; }
};

// Mean over (2 * reach + 1)^2 pixels, cut off at the border.
inline Plane box_mean(const Plane& in, int reach) {
    Plane rows(in.w, in.h), out(in.w, in.h);
    for (int y = 0; y < in.h; ++y) {
        double sum = 0.0;
        for (int x = 0; x < std::min(reach, in.w); ++x) sum += in.at(x, y);
        for (int x = 0; x < in.w; ++x) {
            if (x + reach < in.w) sum += in.at(x + reach, y);
            if (x - reach - 1 >= 0) sum -= in.at(x - reach - 1, y);
            rows.at(x, y) = static_cast<float>(sum / (std::min(x + reach, in.w - 1) - std::max(x - reach, 0) + 1));
        }
    }
    std::vector<double> sums(static_cast<size_t>(in.w), 0.0);
    auto add = [&](int y, double sign) {
        for (int x = 0; x < in.w; ++x) sums[static_cast<size_t>(x)] += sign * rows.at(x, y);
    };
    for (int y = 0; y < std::min(reach, in.h); ++y) add(y, 1.0);
    for (int y = 0; y < in.h; ++y) {
        if (y + reach < in.h) add(y + reach, 1.0);
        if (y - reach - 1 >= 0) add(y - reach - 1, -1.0);
        const double count = std::min(y + reach, in.h - 1) - std::max(y - reach, 0) + 1;
        for (int x = 0; x < in.w; ++x) out.at(x, y) = static_cast<float>(sums[static_cast<size_t>(x)] / count);
    }
    return out;
}

// Largest or smallest value within `reach` pixels.
template <typename Pick>
Plane extreme(const Plane& in, int reach, Pick pick) {
    Plane rows(in.w, in.h), out(in.w, in.h);
    for (int y = 0; y < in.h; ++y) {
        for (int x = 0; x < in.w; ++x) {
            float best = in.at(x, y);
            for (int i = std::max(0, x - reach); i <= std::min(in.w - 1, x + reach); ++i) best = pick(best, in.at(i, y));
            rows.at(x, y) = best;
        }
    }
    for (int y = 0; y < in.h; ++y) {
        for (int x = 0; x < in.w; ++x) out.at(x, y) = rows.at(x, y);
        for (int j = std::max(0, y - reach); j <= std::min(in.h - 1, y + reach); ++j) {
            for (int x = 0; x < in.w; ++x) out.at(x, y) = pick(out.at(x, y), rows.at(x, j));
        }
    }
    return out;
}

// Groups of touching pixels (8 neighbours) that are marked: calls found(list of {x, y}) for each.
template <typename Found>
void groups(std::vector<uint8_t> marked, int w, int h, Found found) {
    std::vector<std::pair<int, int>> group;
    for (int y0 = 0; y0 < h; ++y0) {
        for (int x0 = 0; x0 < w; ++x0) {
            if (!marked[static_cast<size_t>(y0) * static_cast<size_t>(w) + static_cast<size_t>(x0)]) continue;
            group.assign(1, {x0, y0});
            marked[static_cast<size_t>(y0) * static_cast<size_t>(w) + static_cast<size_t>(x0)] = 0u;
            for (size_t k = 0; k < group.size(); ++k) {
                const auto [cx, cy] = group[k];
                for (int y = std::max(0, cy - 1); y <= std::min(h - 1, cy + 1); ++y) {
                    for (int x = std::max(0, cx - 1); x <= std::min(w - 1, cx + 1); ++x) {
                        uint8_t& m = marked[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
                        if (!m) continue;
                        m = 0u;
                        group.emplace_back(x, y);
                    }
                }
            }
            found(group);
        }
    }
}

// How far each cell of 8x8 px is above what the eye forgives. 1 = just visible.
inline Plane visible_error(const std::vector<uint8_t>& pred, const std::vector<uint8_t>& real, int w, int h) {
    const int hw = w / 2, hh = h / 2;
    auto halve = [&](const std::vector<uint8_t>& img, int channel) {
        Plane out(hw, hh);
        for (int y = 0; y < hh; ++y) {
            for (int x = 0; x < hw; ++x) {
                const size_t p = (static_cast<size_t>(y) * 2u * static_cast<size_t>(w) + static_cast<size_t>(x) * 2u) * 4u + static_cast<size_t>(channel);
                const size_t row = static_cast<size_t>(w) * 4u;
                out.at(x, y) = 0.25f * static_cast<float>(img[p] + img[p + 4u] + img[p + row] + img[p + row + 4u]);
            }
        }
        return out;
    };
    const std::array<Plane, 3> p{halve(pred, 0), halve(pred, 1), halve(pred, 2)};
    const std::array<Plane, 3> r{halve(real, 0), halve(real, 1), halve(real, 2)};

    // Shifts of up to 4 px are forgiven: the best match nearby counts.
    Plane best(hw, hh);
    std::fill(best.v.begin(), best.v.end(), 1e9f);
    Plane diff(hw, hh);
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            for (int y = 0; y < hh; ++y) {
                const int ry = std::clamp(y + dy, 0, hh - 1);
                for (int x = 0; x < hw; ++x) {
                    const int rx = std::clamp(x + dx, 0, hw - 1);
                    diff.at(x, y) = std::max({std::abs(p[0].at(x, y) - r[0].at(rx, ry)), std::abs(p[1].at(x, y) - r[1].at(rx, ry)),
                                              std::abs(p[2].at(x, y) - r[2].at(rx, ry))});
                }
            }
            const Plane mean = box_mean(diff, 2);
            for (size_t i = 0; i < best.v.size(); ++i) best.v[i] = std::min(best.v[i], mean.v[i]);
        }
    }

    // Busy areas hide errors.
    Plane luma(hw, hh), squares(hw, hh);
    for (size_t i = 0; i < luma.v.size(); ++i) {
        luma.v[i] = 0.2126f * r[0].v[i] + 0.7152f * r[1].v[i] + 0.0722f * r[2].v[i];
        squares.v[i] = luma.v[i] * luma.v[i];
    }
    const Plane mean = box_mean(luma, 4), mean_squares = box_mean(squares, 4);
    Plane cells(hw / 4, hh / 4);
    for (int y = 0; y < cells.h; ++y) {
        for (int x = 0; x < cells.w; ++x) {
            float sum = 0.0f;
            for (int j = y * 4; j < y * 4 + 4; ++j) {
                for (int i = x * 4; i < x * 4 + 4; ++i) {
                    const float contrast = std::sqrt(std::max(0.0f, mean_squares.at(i, j) - mean.at(i, j) * mean.at(i, j)));
                    sum += best.at(i, j) / (5.0f + 0.25f * contrast);
                }
            }
            cells.at(x, y) = sum / 16.0f;
        }
    }
    return cells;
}

} // namespace detail_score

// pred, real: RGBA8, w x h.
inline DetailScore compute_detail_score(const std::vector<uint8_t>& pred, const std::vector<uint8_t>& real, uint32_t width, uint32_t height) {
    using namespace detail_score;
    constexpr float kBroken = 2.0f;     // clearly visible
    constexpr size_t kLeastCells = 6u;  // about 20x20 px
    constexpr int kAround = 10;         // cells of surroundings to look at
    constexpr float kSpeck = 24.0f;     // of 255
    constexpr int kSpeckReach = 3;      // px

    DetailScore score;
    const int w = static_cast<int>(width), h = static_cast<int>(height);
    if (w < 16 || h < 16 || pred.size() != real.size() || pred.size() != static_cast<size_t>(width) * height * 4u) return score;

    const Plane error = visible_error(pred, real, w, h);
    std::vector<uint8_t> marked(error.v.size());
    for (size_t i = 0; i < marked.size(); ++i) marked[i] = error.v[i] > kBroken ? 1u : 0u;
    std::vector<uint8_t> in_spot(marked.size(), 0u);  // with one cell of margin
    std::vector<uint8_t> own(marked.size(), 0u);
    groups(marked, error.w, error.h, [&](const std::vector<std::pair<int, int>>& cells) {
        if (cells.size() < kLeastCells) return;
        BrokenSpot spot;
        int x0 = error.w, x1 = 0, y0 = error.h, y1 = 0;
        double sx = 0.0, sy = 0.0;
        for (const auto& [x, y] : cells) {
            spot.severity += error.at(x, y) / static_cast<double>(cells.size());
            sx += x;
            sy += y;
            x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
            own[static_cast<size_t>(y) * static_cast<size_t>(error.w) + static_cast<size_t>(x)] = 1u;
            for (int j = std::max(0, y - 1); j <= std::min(error.h - 1, y + 1); ++j) {
                for (int i = std::max(0, x - 1); i <= std::min(error.w - 1, x + 1); ++i) {
                    in_spot[static_cast<size_t>(j) * static_cast<size_t>(error.w) + static_cast<size_t>(i)] = 1u;
                }
            }
        }
        int fine = 0, all = 0;
        for (int y = std::max(0, y0 - kAround); y <= std::min(error.h - 1, y1 + kAround); ++y) {
            for (int x = std::max(0, x0 - kAround); x <= std::min(error.w - 1, x1 + kAround); ++x) {
                if (own[static_cast<size_t>(y) * static_cast<size_t>(error.w) + static_cast<size_t>(x)]) continue;
                ++all;
                if (error.at(x, y) < 1.0f) ++fine;
            }
        }
        for (const auto& [x, y] : cells) own[static_cast<size_t>(y) * static_cast<size_t>(error.w) + static_cast<size_t>(x)] = 0u;
        spot.cells = static_cast<int>(cells.size());
        spot.share = static_cast<double>(cells.size()) / static_cast<double>(error.v.size());
        spot.x = static_cast<int>((sx / static_cast<double>(cells.size()) + 0.5) * 8.0);
        spot.y = static_cast<int>((sy / static_cast<double>(cells.size()) + 0.5) * 8.0);
        spot.intact = all > 0 ? static_cast<double>(fine) / all : 0.0;
        score.damage += spot.worth();
        score.spots.push_back(spot);
    });
    std::sort(score.spots.begin(), score.spots.end(), [](const BrokenSpot& a, const BrokenSpot& b) { return a.worth() > b.worth(); });

    // Specks: colours that the real frame shows nowhere within 3 px. Edges that are soft or a little off stay within that
    // range, a dot on empty paper does not. Inside a broken spot they would count twice.
    std::vector<uint8_t> stray(static_cast<size_t>(width) * height, 0u);
    for (int c = 0; c < 3; ++c) {
        Plane plane(w, h);
        for (size_t i = 0; i < stray.size(); ++i) plane.v[i] = real[i * 4u + static_cast<size_t>(c)];
        const Plane high = extreme(plane, kSpeckReach, [](float a, float b) { return std::max(a, b); });
        const Plane low = extreme(plane, kSpeckReach, [](float a, float b) { return std::min(a, b); });
        for (size_t i = 0; i < stray.size(); ++i) {
            const float v = pred[i * 4u + static_cast<size_t>(c)];
            if (v > high.v[i] + kSpeck || v < low.v[i] - kSpeck) stray[i] = 1u;
        }
    }
    groups(stray, w, h, [&](const std::vector<std::pair<int, int>>& px) {
        if (px.size() < 2u || px.size() > 150u) return;
        const int x = std::min(px[0].first / 8, error.w - 1), y = std::min(px[0].second / 8, error.h - 1);
        if (!in_spot[static_cast<size_t>(y) * static_cast<size_t>(error.w) + static_cast<size_t>(x)]) ++score.specks;
    });
    return score;
}

} // namespace ofg
