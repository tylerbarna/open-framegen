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
    void report_gpu_overload(bool overloaded);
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
    std::deque<double> recent_dt_us_;
};

} // namespace ofg
