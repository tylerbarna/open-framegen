#pragma once

// Deterministic model of the live present loop (src/app/live_session.cpp) driven by FramePacer.
// Arrivals are snapped to display refreshes, as DWM does before handing frames to capture.

#include "pacing/frame_pacer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace ofg_test {

struct PacerSimCase {
    double source_fps = 60.0;
    double display_hz = 144.0;
    double target_fps = 120.0;
    double jitter_pct = 0.0;
    double seconds = 10.0;
};

struct PacerSimResult {
    double output_fps = 0.0;
    double hitches_per_s = 0.0;       // present gaps > 2.5 output periods
    double max_gap_ms = 0.0;
    double judder_ms = 0.0;           // RMS of (content-time step - present-time step)
    double mean_latency_ms = 0.0;     // present time - content time
    int backwards_steps = 0;          // content time moved backwards
    double synthesized_ratio = 0.0;
};

// Runs the present loop over given arrival times; sources holds the moment each frame shows (both in microseconds).
inline PacerSimResult replay_pacer(
    const PacerSimCase& c, const std::vector<double>& arrivals, const std::vector<double>& sources) {
    ofg::TargetRateConfig cfg{};
    cfg.target_fps = c.target_fps;
    ofg::FramePacer pacer(cfg);

    struct Present { double at; double content; bool synth; };
    std::vector<Present> presents;
    double now = 0.0;
    double prev_src = -1.0;
    size_t i = 0;
    while (i < arrivals.size()) {
        now = std::max(now, arrivals[i]);
        while (i + 1 < arrivals.size() && arrivals[i + 1] <= now) ++i;  // capture keeps only the newest
        const double cur_src = sources[i];
        const auto jobs = pacer.on_input_frame(
            static_cast<uint64_t>(arrivals[i]), static_cast<uint64_t>(arrivals[i]));
        ++i;
        const double next_arrival = (i < arrivals.size()) ? arrivals[i] : 1e18;
        const double t_out = pacer.current_output_period_us();
        const double break_thresh = std::max(2000.0, std::max(t_out, 0.6 * pacer.estimated_input_period_us()));
        for (const auto& job : jobs) {
            const double deadline = static_cast<double>(job.present_deadline_us);
            const double seen_at = std::max(now, next_arrival);
            if (next_arrival < deadline && deadline > seen_at + break_thresh) {
                pacer.abandon_from(job.present_deadline_us);
                now = seen_at;
                break;
            }
            now = std::max(now, deadline);
            const double a = static_cast<double>(job.alpha);
            const double content = (prev_src < 0.0) ? cur_src : prev_src + a * (cur_src - prev_src);
            presents.push_back({now, content, !job.is_passthrough_only});
        }
        prev_src = cur_src;
    }

    PacerSimResult r{};
    const size_t skip = presents.size() / 5;  // ignore start-up
    double sum_sq = 0.0, sum_lat = 0.0;
    size_t n = 0, synth = 0;
    for (size_t k = skip + 1; k < presents.size(); ++k) {
        const double gap = presents[k].at - presents[k - 1].at;
        const double step = presents[k].content - presents[k - 1].content;
        r.max_gap_ms = std::max(r.max_gap_ms, gap / 1000.0);
        if (gap > 2.5 * 1e6 / c.target_fps) r.hitches_per_s += 1.0;
        if (step < -1.0) ++r.backwards_steps;
        sum_sq += (step - gap) * (step - gap);
        sum_lat += presents[k].at - presents[k].content;
        synth += presents[k].synth ? 1u : 0u;
        ++n;
    }
    if (n > 0) {
        const double span_s = (presents.back().at - presents[skip].at) / 1e6;
        r.output_fps = static_cast<double>(n) / span_s;
        r.hitches_per_s /= span_s;
        r.judder_ms = std::sqrt(sum_sq / static_cast<double>(n)) / 1000.0;
        r.mean_latency_ms = sum_lat / static_cast<double>(n) / 1000.0;
        r.synthesized_ratio = static_cast<double>(synth) / static_cast<double>(n);
    }
    return r;
}

inline PacerSimResult simulate_pacer(const PacerSimCase& c) {
    const double vsync_us = 1e6 / c.display_hz;
    const double period_us = 1e6 / c.source_fps;
    uint32_t rng = 0x9E3779B9u;
    std::vector<double> arrivals;
    std::vector<double> sources;
    double t = 1e6;
    double last_vsync = -1.0;
    while (t < 1e6 + c.seconds * 1e6) {
        const double vs = std::ceil(t / vsync_us) * vsync_us;
        if (vs > last_vsync) {
            arrivals.push_back(vs);
            sources.push_back(t);
            last_vsync = vs;
        } else {
            sources.back() = t;  // a newer frame replaced this one before the refresh
        }
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        const double u = static_cast<double>(rng) / 4294967295.0 * 2.0 - 1.0;
        t += period_us * (1.0 + u * c.jitter_pct / 100.0);
    }
    return replay_pacer(c, arrivals, sources);
}

} // namespace ofg_test
