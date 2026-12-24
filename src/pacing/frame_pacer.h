#pragma once

#include "core/config.h"

#include <cstdint>
#include <deque>
#include <vector>

namespace ofg {

struct ScheduledOutputFrame {
    uint64_t present_deadline_us = 0;
    float alpha = 1.0f;
    bool is_passthrough_only = false;
};

class FramePacer {
public:
    explicit FramePacer(const TargetRateConfig& cfg);

    static double effective_target_fps(const TargetRateConfig& cfg, double input_fps);

    void reset();
    // The target moved to a display with another refresh rate, or its mode changed.
    void set_display_max_hz(double hz);
    // Call once per input frame. Persistent overload pauses synthesis for a few frames.
    void report_gpu_overload(bool overloaded);
    // Hand back scheduled outputs that will not be presented, starting at deadline_us, so the next
    // input window covers that time instead of leaving a gap.
    void abandon_from(uint64_t deadline_us);
    std::vector<ScheduledOutputFrame> on_input_frame(uint64_t arrival_us, uint64_t capture_ts_us = 0);

    double estimated_input_period_us() const { return t_in_us_; }
    double estimated_input_fps() const { return t_in_us_ > 0.0 ? (1000000.0 / t_in_us_) : 60.0; }
    double current_output_period_us() const;
    bool exact_2x_active() const { return exact_2x_active_; }
    bool overload_active() const { return overload_cooldown_frames_ > 0; }

private:
    TargetRateConfig cfg_{};
    bool has_prev_arrival_ = false;
    uint64_t prev_arrival_us_ = 0;
    uint64_t input_frames_seen_ = 0;
    double t_in_us_ = 1000000.0 / 60.0;
    double next_present_us_ = 0.0;
    bool clock_initialized_ = false;
    bool exact_2x_active_ = false;
    uint32_t overload_cooldown_frames_ = 0;
    uint32_t overload_strikes_ = 0;
    std::deque<double> recent_dt_us_;
    double anchor_us_ = 0.0;  // smoothed arrival time of the newest input frame
    bool anchor_valid_ = false;
    // Extra holdback while the source is uneven, so a slightly late frame does not leave a gap.
    void update_cushion(double late_us, bool exact_2x);
    std::deque<double> recent_late_us_;
    double cushion_us_ = 0.0;

    static constexpr size_t kPeriodWindow = 24;
    static constexpr uint32_t kOverloadStrikes = 3;
    static constexpr double kAnchorGain = 0.2;
    static constexpr double kCushionQuantile = 0.95;
    static constexpr double kCushionIgnore = 0.10;  // input periods; mostly refresh rounding
    static constexpr double kCushionMax = 0.40;     // input periods
    static constexpr double kCushionGain = 0.1;
};

} // namespace ofg
