#include "pacing/frame_pacer.h"

#include <algorithm>
#include <cmath>

namespace ofg {

FramePacer::FramePacer(const TargetRateConfig& cfg) : cfg_(cfg) {}

double FramePacer::effective_target_fps(const TargetRateConfig& cfg, double input_fps) {
    double raw = cfg.target_fps;
    if (cfg.multiplier > 0.0) {
        raw = cfg.multiplier * input_fps;
    } else if (cfg.auto_display_hz && cfg.display_max_hz > 0.0) {
        raw = cfg.display_max_hz;
    }

    if (cfg.vrr_ceiling_clamp && cfg.display_max_hz > 30.0) {
        raw = std::min(raw, cfg.display_max_hz - 3.0);
    }
    return std::max(raw, 1.0);
}

void FramePacer::reset() {
    has_prev_arrival_ = false;
    prev_arrival_us_ = 0;
    input_frames_seen_ = 0;
    t_in_us_ = 1000000.0 / 60.0;
    next_present_us_ = 0.0;
    clock_initialized_ = false;
    exact_2x_active_ = false;
    overload_cooldown_frames_ = 0;
    recent_dt_us_.clear();
}

void FramePacer::report_gpu_overload(bool overloaded) {
    if (overloaded) {
        overload_cooldown_frames_ = std::max<uint32_t>(overload_cooldown_frames_, 4u);
        clock_initialized_ = false;
    }
}

double FramePacer::current_output_period_us() const {
    const double in_fps = estimated_input_fps();
    const double out_fps = effective_target_fps(cfg_, in_fps);
    return 1000000.0 / std::max(out_fps, 1.0);
}

std::vector<ScheduledOutputFrame> FramePacer::on_input_frame(uint64_t arrival_us, uint64_t capture_ts_us) {
    std::vector<ScheduledOutputFrame> out;
    const uint64_t metric_ts = (capture_ts_us != 0) ? capture_ts_us : arrival_us;

    if (!has_prev_arrival_) {
        has_prev_arrival_ = true;
        prev_arrival_us_ = metric_ts;
        input_frames_seen_ = 1;
        out.push_back(ScheduledOutputFrame{arrival_us, 1.0f, true});
        return out;
    }

    double dt_us = metric_ts > prev_arrival_us_ ? static_cast<double>(metric_ts - prev_arrival_us_) : t_in_us_;
    prev_arrival_us_ = metric_ts;
    ++input_frames_seen_;

    // Stall / regime-shift guard: reseed t_in_us_ on valid FPS transitions (10..500 FPS)
    if (dt_us > 2.5 * t_in_us_ || dt_us < 0.25 * t_in_us_) {
        recent_dt_us_.clear();
        clock_initialized_ = false;
        exact_2x_active_ = false;
        if (dt_us >= 2000.0 && dt_us <= 100000.0) {
            t_in_us_ = dt_us;
        }
        out.push_back(ScheduledOutputFrame{arrival_us, 1.0f, true});
        return out;
    }

    recent_dt_us_.push_back(dt_us);
    if (recent_dt_us_.size() > 15) {
        recent_dt_us_.pop_front();
    }
    std::vector<double> sorted(recent_dt_us_.begin(), recent_dt_us_.end());
    std::sort(sorted.begin(), sorted.end());
    const size_t lo = sorted.size() / 4;
    const size_t hi = sorted.size() - lo;
    double sum = 0.0;
    for (size_t i = lo; i < hi; ++i) {
        sum += sorted[i];
    }
    t_in_us_ = sum / static_cast<double>(hi - lo);

    const double input_fps = 1000000.0 / std::max(t_in_us_, 100.0);
    const double target_fps = effective_target_fps(cfg_, input_fps);
    const double t_out_us = 1000000.0 / target_fps;
    const double delta_alpha = t_out_us / t_in_us_;

    if (delta_alpha >= 0.999) {
        clock_initialized_ = false;
        exact_2x_active_ = false;
        out.push_back(ScheduledOutputFrame{arrival_us, 1.0f, true});
        return out;
    }

    if (overload_cooldown_frames_ > 0) {
        --overload_cooldown_frames_;
        clock_initialized_ = false;
        out.push_back(ScheduledOutputFrame{arrival_us, 1.0f, true});
        return out;
    }

    // Exact 2.0x optimization with hysteresis: since phases stay in {0.5, 1.0}, 0.5*T_in holdback keeps all deadlines causal
    // without oscillating on +/- 0.015 Hz capture jitter.
    const bool prev_exact_2x = exact_2x_active_;
    const double dist_half = std::abs(delta_alpha - 0.5);
    if (exact_2x_active_) {
        if (dist_half > 1e-3) {
            exact_2x_active_ = false;
        }
    } else {
        if (dist_half < 2e-4) {
            exact_2x_active_ = true;
        }
    }
    const bool was_initialized = clock_initialized_;
    if (exact_2x_active_ != prev_exact_2x) {
        clock_initialized_ = false;
    }

    const bool exact_2x = exact_2x_active_;
    const double holdback_us = exact_2x ? (0.5 * t_in_us_) : t_in_us_;
    const double arr_d = static_cast<double>(arrival_us);

    if (!clock_initialized_) {
        if (exact_2x && !prev_exact_2x && was_initialized) {
            // Previous non-2x window already scheduled up to arr_d; continue smoothly at arr_d + t_out_us.
            next_present_us_ = arr_d + t_out_us;
        } else {
            next_present_us_ = arr_d + (exact_2x ? 0.0 : t_out_us);
        }
        clock_initialized_ = true;
    } else {
        // Only pull forward if capture slipped > 0.25 output periods behind
        if (arr_d - next_present_us_ > 0.25 * t_out_us) {
            next_present_us_ = arr_d;
        }
        // Re-anchor if presentation clock drifted ahead of current input window
        if (next_present_us_ > arr_d + holdback_us + t_out_us) {
            next_present_us_ = arr_d + (exact_2x ? 0.0 : t_out_us);
        }
    }

    const double window_start_us = arr_d - (t_in_us_ - holdback_us);
    const double window_end_us = arr_d + holdback_us;

    while (next_present_us_ <= window_end_us + 0.05 * t_out_us) {
        double alpha = std::clamp((next_present_us_ - window_start_us) / t_in_us_, 0.0, 1.0);
        uint64_t deadline = std::max(arrival_us, static_cast<uint64_t>(std::llround(next_present_us_)));
        bool passthrough = (alpha >= 0.999) || (alpha <= 0.001);
        out.push_back(ScheduledOutputFrame{deadline, static_cast<float>(alpha), passthrough});
        next_present_us_ += t_out_us;
    }

    return out;
}

} // namespace ofg
