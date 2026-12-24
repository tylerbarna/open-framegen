#include "pacing/frame_pacer.h"
#include "pacer_sim.h"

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

    // Verify stall guard resets after a 500 ms loading hitch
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
        // An isolated late cycle must not pause synthesis...
        pov.report_gpu_overload(true);
        pov.report_gpu_overload(false);
        if (pov.overload_active()) {
            std::cerr << "A single late cycle triggered the GPU overload cooldown\n";
            return 1;
        }
        // ...but persistent overload must.
        for (int i = 0; i < 3; ++i) pov.report_gpu_overload(true);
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

    // Verify false -> true transition into exact_2x does not emit a dt=0 duplicate frame
    {
        ofg::TargetRateConfig cfg120{};
        cfg120.target_fps = 120.0;
        ofg::FramePacer p_trans(cfg120);
        uint64_t t_us = 0;
        uint64_t prev_deadline = 0;
        bool has_prev_deadline = false;
        // Start slightly off 60 Hz (16500 us = 60.6 Hz -> exact_2x = false)
        for (int i = 0; i < 12; ++i) {
            auto jobs = p_trans.on_input_frame(t_us);
            for (const auto& j : jobs) {
                if (has_prev_deadline && (j.present_deadline_us - prev_deadline) < 4000ULL) {
                    std::cerr << "Unexpected duplicate/short dt during non-2x warmup: "
                              << (j.present_deadline_us - prev_deadline) << " us\n";
                    return 1;
                }
                prev_deadline = j.present_deadline_us;
                has_prev_deadline = true;
            }
            t_us += 16500ULL;
        }
        // Shift smoothly to 60.0 Hz (16667 us) until exact_2x activates
        bool entered_2x = false;
        for (int i = 0; i < 30; ++i) {
            auto jobs = p_trans.on_input_frame(t_us);
            for (const auto& j : jobs) {
                if (has_prev_deadline && (j.present_deadline_us - prev_deadline) < 4000ULL) {
                    std::cerr << "Duplicate/short dt on exact_2x transition at iter " << i
                              << ": dt=" << (j.present_deadline_us - prev_deadline) << " us\n";
                    return 1;
                }
                prev_deadline = j.present_deadline_us;
                has_prev_deadline = true;
            }
            if (p_trans.exact_2x_active()) {
                entered_2x = true;
            }
            t_us += 16667ULL;
        }
        if (!entered_2x) {
            std::cerr << "Failed to enter exact_2x after stabilizing at 60.0 Hz\n";
            return 1;
        }
    }

    // Verify 59.94 Hz (16683 us) -> 120 Hz locks exact_2x with alternating real/synthetic frames
    {
        ofg::TargetRateConfig cfg120{};
        cfg120.target_fps = 120.0;
        ofg::FramePacer p5994(cfg120);
        uint64_t t_us = 0;
        size_t passthroughs = 0;
        size_t synths = 0;
        for (int i = 0; i < 60; ++i) {
            auto jobs = p5994.on_input_frame(t_us);
            if (i >= 15) {
                for (const auto& j : jobs) {
                    if (j.is_passthrough_only) ++passthroughs;
                    else ++synths;
                }
            }
            t_us += 16683ULL;
        }
        if (!p5994.exact_2x_active() || passthroughs < 40 || synths < 40) {
            std::cerr << "Expected 59.94 -> 120 Hz exact_2x lock with ~50% passthroughs (pt="
                      << passthroughs << ", synth=" << synths << ")\n";
            return 1;
        }
    }

    // Verify variable-FPS (40-55 Hz) 2.0x multiplier keeps alternating ~50% passthrough with strict causality
    {
        ofg::TargetRateConfig cfg2x{};
        cfg2x.multiplier = 2.0;
        cfg2x.display_max_hz = 144.0;
        cfg2x.vrr_ceiling_clamp = true;
        ofg::FramePacer p2x(cfg2x);
        uint64_t t_us = 0;
        size_t pt = 0;
        size_t sy = 0;
        for (int i = 0; i < 400; ++i) {
            auto jobs = p2x.on_input_frame(t_us);
            for (const auto& j : jobs) {
                if (j.present_deadline_us < t_us) {
                    std::cerr << "Variable-FPS 2.0x causality violation at frame " << i << "\n";
                    return 1;
                }
                if (i >= 20) {
                    if (j.is_passthrough_only) ++pt;
                    else ++sy;
                }
            }
            // Oscillate smoothly between ~43 and ~53 Hz with +/-600 us frame-time jitter
            double dt_us = 20833.0 + 1800.0 * std::sin(static_cast<double>(i) * 0.17) +
                           ((i % 3 == 0) ? 550.0 : -275.0);
            t_us += static_cast<uint64_t>(std::llround(dt_us));
        }
        const double pt_frac = static_cast<double>(pt) / static_cast<double>(pt + sy);
        if (!p2x.exact_2x_active() || pt_frac < 0.45 || pt_frac > 0.55) {
            std::cerr << "Variable-FPS 2.0x passthrough fraction out of [0.45, 0.55]: " << pt_frac
                      << " (pt=" << pt << ", sy=" << sy << ")\n";
            return 1;
        }
    }

    // Refresh-rounded arrivals: output must stay at the target rate with even motion.
    {
        struct { double src, hz, target, jitter, max_hitches_per_s, max_judder_ms; } sims[] = {
            {30.0, 144.0, 120.0, 0.0, 0.0, 1.0},
            {40.0, 144.0, 120.0, 0.0, 0.0, 1.0},
            {60.0, 144.0, 120.0, 0.0, 0.0, 1.8},
            {60.0, 144.0, 144.0, 0.0, 0.0, 1.5},
            {60.0, 120.0, 120.0, 0.0, 0.25, 1.0},
            {72.0, 144.0, 144.0, 0.0, 0.0, 0.8},
            {90.0, 144.0, 144.0, 0.0, 0.0, 2.0},
            {120.0, 144.0, 144.0, 0.0, 0.0, 2.0},  // once misread as 144 FPS input: no synthesis at all
            {60.0, 144.0, 120.0, 40.0, 1.0, 2.5},
        };
        for (const auto& c : sims) {
            ofg_test::PacerSimCase sc{};
            sc.source_fps = c.src;
            sc.display_hz = c.hz;
            sc.target_fps = c.target;
            sc.jitter_pct = c.jitter;
            const auto r = ofg_test::simulate_pacer(sc);
            if (r.output_fps < 0.95 * c.target || r.hitches_per_s > c.max_hitches_per_s ||
                r.judder_ms > c.max_judder_ms || r.backwards_steps != 0 || r.synthesized_ratio < 0.3) {
                std::cerr << "Pacing simulation failed for " << c.src << " FPS on " << c.hz << " Hz -> " << c.target
                          << " (jitter " << c.jitter << "%): out=" << r.output_fps << ", hitches/s=" << r.hitches_per_s
                          << ", judder=" << r.judder_ms << " ms, backwards=" << r.backwards_steps
                          << ", synth=" << r.synthesized_ratio << "\n";
                return 1;
            }
        }
    }

    // Five seconds of a real GPU-bound game at about 39 FPS, as gaps in 144 Hz refreshes. Uniform jitter does not
    // reproduce this: frames often arrive one or two refreshes late, which used to leave the pacer with nothing to show.
    {
        static constexpr char kGaps[] =
            "4553334257434424232445253324525254252532453352553254234353534223552223554326335555342425553432352354252555"
            "2353453232455253323452532235253553352553355555325535535355554343235552554335555234353433555";
        std::vector<double> arrivals{1e6};
        for (int pass = 0; pass < 4; ++pass) {
            for (const char* g = kGaps; *g != '\0'; ++g) {
                arrivals.push_back(arrivals.back() + (*g - '0') * 1e6 / 144.0);
            }
        }
        ofg_test::PacerSimCase sc{};
        sc.target_fps = 141.0;
        const auto r = ofg_test::replay_pacer(sc, arrivals, arrivals);
        if (r.hitches_per_s > 1.5 || r.mean_latency_ms > 35.0 || r.judder_ms > 3.0 || r.backwards_steps != 0) {
            std::cerr << "Uneven game replay failed: hitches/s=" << r.hitches_per_s << ", delay=" << r.mean_latency_ms
                      << " ms, judder=" << r.judder_ms << " ms, backwards=" << r.backwards_steps << "\n";
            return 1;
        }
    }

    // Moving to a slower display must change the automatic target within the next input window.
    {
        ofg::TargetRateConfig rate{};
        rate.auto_display_hz = true;
        rate.display_max_hz = 144.0;
        ofg::FramePacer moved(rate);
        uint64_t t = 1000000;
        size_t before = 0;
        size_t after = 0;
        for (int i = 0; i < 120; ++i, t += 33333) {
            if (i == 60) moved.set_display_max_hz(60.0);
            const size_t n = moved.on_input_frame(t).size();
            if (i >= 30 && i < 60) before += n;
            if (i >= 90) after += n;
        }
        if (before < 140 || before > 148 || after < 58 || after > 62) {
            std::cerr << "Display change: outputs per second " << before << " -> " << after << "\n";
            return 1;
        }
    }

    std::cout << "test_pacer_math passed (120/144/165/240 Hz causal pacing, VRR clamp, stall/overload guard, 2x hysteresis, variable-FPS 2x)\n";
    return 0;
}
