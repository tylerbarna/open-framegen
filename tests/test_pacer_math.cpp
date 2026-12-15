#include "pacing/frame_pacer.h"

#include <cmath>
#include <iostream>
#include <vector>

namespace {

bool verify_constant_stream(double target_fps, double input_fps, double expected_delta_alpha, double max_jitter_us) {
    ofg::TargetRateConfig cfg{};
    cfg.target_fps = target_fps;
    ofg::FramePacer pacer(cfg);

    const double t_in_us = 1000000.0 / input_fps;
    const double t_out_us = 1000000.0 / target_fps;

    std::vector<ofg::ScheduledOutputFrame> all_outputs;
    for (int i = 0; i < 1000; ++i) {
        uint64_t arrival_us = static_cast<uint64_t>(std::llround(static_cast<double>(i) * t_in_us));
        auto jobs = pacer.on_input_frame(arrival_us);
        for (const auto& j : jobs) {
            if (j.present_deadline_us < arrival_us) {
                std::cerr << "CAUSALITY VIOLATION at input " << i << ": deadline="
                          << j.present_deadline_us << " < arrival=" << arrival_us << "\n";
                return false;
            }
            if (j.alpha < 0.0f || j.alpha > 1.0001f) {
                std::cerr << "ALPHA OUT OF RANGE: " << j.alpha << "\n";
                return false;
            }
            if (i >= 5) {
                all_outputs.push_back(j);
            }
        }
    }

    if (all_outputs.size() < 500) {
        std::cerr << "Too few scheduled outputs: " << all_outputs.size() << "\n";
        return false;
    }

    for (size_t k = 1; k < all_outputs.size(); ++k) {
        double dt = static_cast<double>(all_outputs[k].present_deadline_us - all_outputs[k - 1].present_deadline_us);
        if (std::abs(dt - t_out_us) > max_jitter_us) {
            std::cerr << "JITTER VIOLATION for " << target_fps << " Hz at k=" << k
                      << ": dt=" << dt << " us vs expected " << t_out_us << " us\n";
            return false;
        }
    }

    // Verify average output rate matches target_fps / input_fps
    double ratio = static_cast<double>(all_outputs.size()) / 995.0;
    double expected_ratio = 1.0 / expected_delta_alpha;
    if (std::abs(ratio - expected_ratio) > 0.02) {
        std::cerr << "RATIO MISMATCH for " << target_fps << " Hz: got " << ratio << " expected " << expected_ratio << "\n";
        return false;
    }
    return true;
}

} // namespace

int main() {
    if (!verify_constant_stream(120.0, 60.0, 0.5, 3.0)) return 1;
    if (!verify_constant_stream(144.0, 60.0, 5.0 / 12.0, 3.0)) return 1;
    if (!verify_constant_stream(165.0, 60.0, 4.0 / 11.0, 3.0)) return 1;
    if (!verify_constant_stream(240.0, 60.0, 0.25, 3.0)) return 1;

    // Verify VRR -3 Hz reflex ceiling clamp
    ofg::TargetRateConfig vrr_144{};
    vrr_144.auto_display_hz = true;
    vrr_144.vrr_ceiling_clamp = true;
    vrr_144.display_max_hz = 144.0;
    if (std::abs(ofg::FramePacer::effective_target_fps(vrr_144, 60.0) - 141.0) > 1e-6) {
        std::cerr << "VRR 144 Hz clamp failed\n";
        return 1;
    }

    ofg::TargetRateConfig vrr_165{};
    vrr_165.target_fps = 165.0;
    vrr_165.vrr_ceiling_clamp = true;
    vrr_165.display_max_hz = 165.0;
    if (std::abs(ofg::FramePacer::effective_target_fps(vrr_165, 60.0) - 162.0) > 1e-6) {
        std::cerr << "VRR 165 Hz clamp failed\n";
        return 1;
    }

    // Verify stall guard resets cleanly after a 500 ms loading hitch
    ofg::TargetRateConfig cfg144{};
    cfg144.target_fps = 144.0;
    ofg::FramePacer pacer(cfg144);
    for (int i = 0; i < 10; ++i) pacer.on_input_frame(static_cast<uint64_t>(i) * 16667ULL);
    auto stall_jobs = pacer.on_input_frame(10ULL * 16667ULL + 500000ULL);
    if (stall_jobs.size() != 1 || !stall_jobs[0].is_passthrough_only) {
        std::cerr << "Stall guard failed to drop synthetic frames on loading hitch\n";
        return 1;
    }

    // Verify exact_2x hysteresis holds steady under +/-0.02 Hz jitter around 60 -> 120 Hz
    {
        ofg::TargetRateConfig cfg120{};
        cfg120.target_fps = 120.0;
        ofg::FramePacer p120(cfg120);
        uint64_t t_us = 0;
        for (int i = 0; i < 30; ++i) {
            p120.on_input_frame(t_us);
            t_us += 16667ULL;
        }
        if (!p120.exact_2x_active()) {
            std::cerr << "Expected exact_2x_active at steady 60 -> 120 Hz\n";
            return 1;
        }
        // Inject +/-0.025 Hz jitter (~+/-7 us per frame)
        for (int i = 0; i < 60; ++i) {
            const int64_t jitter = (i % 2 == 0) ? 7 : -7;
            auto jobs = p120.on_input_frame(t_us);
            if (!p120.exact_2x_active()) {
                std::cerr << "exact_2x hysteresis oscillated under +/-0.025 Hz jitter at iter " << i << "\n";
                return 1;
            }
            if (jobs.size() != 2) {
                std::cerr << "Expected 2 jobs per frame in exact_2x mode, got " << jobs.size() << "\n";
                return 1;
            }
            t_us += static_cast<uint64_t>(16667LL + jitter);
        }
    }

    // Verify GPU overload cooldown drops synthetic frames and recovers
    {
        ofg::TargetRateConfig cfg_ov{};
        cfg_ov.target_fps = 144.0;
        ofg::FramePacer pov(cfg_ov);
        uint64_t t_us = 0;
        for (int i = 0; i < 10; ++i) {
            pov.on_input_frame(t_us);
            t_us += 16667ULL;
        }
        pov.report_gpu_overload(true);
        for (int i = 0; i < 4; ++i) {
            auto jobs = pov.on_input_frame(t_us);
            if (jobs.size() != 1 || !jobs[0].is_passthrough_only) {
                std::cerr << "GPU overload cooldown failed to enforce passthrough at step " << i << "\n";
                return 1;
            }
            t_us += 16667ULL;
        }
        auto recovered = pov.on_input_frame(t_us);
        if (recovered.size() < 2) {
            std::cerr << "GPU overload cooldown failed to recover synthesis\n";
            return 1;
        }
    }

    std::cout << "test_pacer_math passed (120/144/165/240 Hz causal pacing, VRR clamp, stall/overload guard, 2x hysteresis)\n";
    return 0;
}
