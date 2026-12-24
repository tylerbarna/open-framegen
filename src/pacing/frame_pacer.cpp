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
    overload_strikes_ = 0;
    recent_dt_us_.clear();
    anchor_valid_ = false;
    recent_late_us_.clear();
    cushion_us_ = 0.0;
}

void FramePacer::update_cushion(double late_us, bool exact_2x) {
    recent_late_us_.push_back(std::max(late_us, 0.0));
    if (recent_late_us_.size() > kPeriodWindow) {
        recent_late_us_.pop_front();
    }
    std::vector<double> late(recent_late_us_.begin(), recent_late_us_.end());
    const auto nth = late.begin() + static_cast<std::ptrdiff_t>(kCushionQuantile * static_cast<double>(late.size() - 1));
    std::nth_element(late.begin(), nth, late.end());
    // Exact 2x stays locked to raw arrivals and has half an input period to spare.
    const double wanted = exact_2x ? 0.0 : std::clamp(*nth - kCushionIgnore * t_in_us_, 0.0, kCushionMax * t_in_us_);
    cushion_us_ += kCushionGain * (wanted - cushion_us_);
}

void FramePacer::set_display_max_hz(double hz) {
    if (hz > 0.0 && hz != cfg_.display_max_hz) {
        cfg_.display_max_hz = hz;
        clock_initialized_ = false;
    }
}

void FramePacer::report_gpu_overload(bool overloaded) {
    if (!overloaded) {
        overload_strikes_ -= std::min<uint32_t>(overload_strikes_, 1u);
        return;
    }
    // One late cycle is just a late cycle; pausing synthesis for it would turn a single missed slot
    // into several. Back off only when lateness persists.
    if (++overload_strikes_ >= kOverloadStrikes) {
        overload_strikes_ = 0;
        overload_cooldown_frames_ = std::max<uint32_t>(overload_cooldown_frames_, 4u);
        clock_initialized_ = false;
    }
}

void FramePacer::abandon_from(uint64_t deadline_us) {
    if (clock_initialized_) {
        next_present_us_ = std::min(next_present_us_, static_cast<double>(deadline_us));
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
        anchor_valid_ = false;
        if (dt_us >= 2000.0 && dt_us <= 100000.0) {
            t_in_us_ = dt_us;
        }
        out.push_back(ScheduledOutputFrame{arrival_us, 1.0f, true});
        return out;
    }

    recent_dt_us_.push_back(dt_us);
    if (recent_dt_us_.size() > kPeriodWindow) {
        recent_dt_us_.pop_front();
    }
    // Compositor timestamps are rounded to whole refreshes, so e.g. 120 FPS on 144 Hz arrives as a mix
    // of 1- and 2-refresh intervals. A median or trimmed mean discards the minority interval and
    // misreads the rate; average everything except true outliers.
    std::vector<double> sorted(recent_dt_us_.begin(), recent_dt_us_.end());
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2), sorted.end());
    const double median = sorted[sorted.size() / 2];
    double sum = 0.0;
    size_t kept = 0;
    for (double d : recent_dt_us_) {
        if (d >= 0.4 * median && d <= 2.2 * median) {
            sum += d;
            ++kept;
        }
    }
    t_in_us_ = sum / static_cast<double>(std::max<size_t>(kept, 1));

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
        if (dist_half > 0.0045) {
            exact_2x_active_ = false;
        }
    } else {
        if (dist_half < 0.003) {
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

    // Recover the source's own cadence from refresh-rounded arrivals: predict, then correct a fraction
    // of the error. Content phases are computed against this smoothed timeline, not raw arrivals.
    double prev_anchor_us = arr_d - t_in_us_;
    double anchor_us = arr_d;
    if (anchor_valid_) {
        const double predicted = anchor_us_ + t_in_us_;
        const double err = arr_d - predicted;
        if (std::abs(err) < 0.75 * t_in_us_) {
            prev_anchor_us = anchor_us_;
            anchor_us = predicted + kAnchorGain * err;
        }
    }
    anchor_us_ = anchor_us;
    anchor_valid_ = true;
    const double prev_cushion_us = cushion_us_;
    update_cushion(arr_d - anchor_us, exact_2x);
    const double content_span_us =
        exact_2x ? t_in_us_
                 : std::max((anchor_us + cushion_us_) - (prev_anchor_us + prev_cushion_us), 0.25 * t_in_us_);

    if (!clock_initialized_) {
        if (exact_2x && !prev_exact_2x && was_initialized) {
            // Previous non-2x window already scheduled up to arr_d; continue smoothly at arr_d + t_out_us.
            next_present_us_ = arr_d + t_out_us;
        } else {
            next_present_us_ = arr_d + (exact_2x ? 0.0 : t_out_us);
        }
        clock_initialized_ = true;
    } else {
        // Pull forward when capture slips behind, and gently pull back in exact_2x when an
        // early frame arrives slightly before next_present_us_ so real frames stay anchored at alpha=1.0.
        const double pull_thresh_us = exact_2x ? (0.02 * t_out_us) : (0.25 * t_out_us);
        if (arr_d - next_present_us_ > pull_thresh_us) {
            next_present_us_ = arr_d;
        } else if (exact_2x && (next_present_us_ - arr_d > pull_thresh_us) &&
                   (next_present_us_ - arr_d < 0.45 * t_out_us)) {
            next_present_us_ = arr_d;
        }
        // Re-anchor if presentation clock drifted ahead of current input window
        if (next_present_us_ > arr_d + holdback_us + cushion_us_ + t_out_us) {
            next_present_us_ = arr_d + (exact_2x ? 0.0 : t_out_us);
        }
    }

    // Exact 2x alternates untouched real frames with midpoints, so it stays locked to raw arrivals.
    const double window_end_us = (exact_2x ? arr_d : anchor_us + cushion_us_) + holdback_us;
    const double window_start_us = window_end_us - content_span_us;

    while (next_present_us_ <= window_end_us + 0.05 * t_out_us) {
        double alpha = std::clamp((next_present_us_ - window_start_us) / content_span_us, 0.0, 1.0);
        const double snap_eps = exact_2x ? 0.06 : 0.04;
        if (alpha >= 1.0 - snap_eps) alpha = 1.0;
        else if (alpha <= snap_eps) alpha = 0.0;
        uint64_t deadline = std::max(arrival_us, static_cast<uint64_t>(std::llround(next_present_us_)));
        bool passthrough = (alpha >= 0.999) || (alpha <= 0.001);
        out.push_back(ScheduledOutputFrame{deadline, static_cast<float>(alpha), passthrough});
        next_present_us_ += t_out_us;
    }

    return out;
}

} // namespace ofg
