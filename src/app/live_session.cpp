#include "app/live_session.h"

#include "app/window_finder.h"
#include "capture/dxgi_dup_capture.h"
#include "capture/wgc_capture.h"
#include "core/qpc_clock.h"
#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"
#include "overlay/overlay_window.h"
#include "pacing/frame_pacer.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace ofg {

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

namespace {

std::atomic<DWORD> g_ctrl_main_tid{0};
std::atomic<HANDLE> g_ctrl_stop_event{nullptr};
std::atomic<bool> g_ctrl_triggered{false};

BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT || ctrl_type == CTRL_CLOSE_EVENT) {
        g_ctrl_triggered.store(true);
        HANDLE ev = g_ctrl_stop_event.load();
        if (ev) {
            SetEvent(ev);
        }
        DWORD tid = g_ctrl_main_tid.load();
        if (tid != 0) {
            PostThreadMessageW(tid, WM_QUIT, 0, 0);
        }
        return TRUE;
    }
    return FALSE;
}

double percentile(std::vector<double> vals, double frac) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    size_t idx = static_cast<size_t>(frac * static_cast<double>(vals.size() - 1));
    idx = std::min(idx, vals.size() - 1);
    return vals[idx];
}

bool rects_equal(const RECT& a, const RECT& b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

const char* backend_label(BackendKind b, bool neural = false) {
    switch (b) {
    case BackendKind::NvOf: return neural ? "NVOFA+NN" : "NVOFA";
    case BackendKind::Hlsl: return "HLSL";
    default: return "Auto";
    }
}

const char* quality_label(QualityPreset q) {
    switch (q) {
    case QualityPreset::Quality: return "Quality";
    case QualityPreset::Balanced: return "Balanced";
    case QualityPreset::Performance: return "Performance";
    default: return "Auto";
    }
}

struct WinEventSyncContext {
    HWND target_hwnd = nullptr;
    bool no_foreground_gate = false;
    std::atomic<bool>* stop_requested = nullptr;
    std::atomic<bool>* capture_active = nullptr;
    std::atomic<bool>* resize_pending = nullptr;
    RECT* cur_bounds = nullptr;
    OverlayWindow* overlay = nullptr;
    LiveSessionController* controller = nullptr;
    HANDLE stop_event = nullptr;
    std::function<void(const std::string&)> set_exit_reason;
    std::function<void()> sync_fn;
};

thread_local WinEventSyncContext* g_winevent_ctx = nullptr;

void CALLBACK live_win_event_proc(
    HWINEVENTHOOK,
    DWORD event,
    HWND hwnd,
    LONG id_object,
    LONG id_child,
    DWORD,
    DWORD) {
    auto* ctx = g_winevent_ctx;
    if (!ctx || !ctx->stop_requested || ctx->stop_requested->load()) {
        return;
    }

    if (event == EVENT_OBJECT_DESTROY) {
        if (hwnd == ctx->target_hwnd && id_object == OBJID_WINDOW && id_child == CHILDID_SELF) {
            if (ctx->set_exit_reason) ctx->set_exit_reason("target_window_closed");
            ctx->stop_requested->store(true);
            if (ctx->stop_event) SetEvent(ctx->stop_event);
            if (ctx->overlay && ctx->overlay->hwnd()) {
                ShowWindow(ctx->overlay->hwnd(), SW_HIDE);
            }
            PostQuitMessage(0);
        }
        return;
    }

    if (event >= EVENT_OBJECT_CREATE && event <= EVENT_OBJECT_LOCATIONCHANGE) {
        if (hwnd != ctx->target_hwnd || id_object != OBJID_WINDOW || id_child != CHILDID_SELF) {
            return;
        }
    }

    if (ctx->sync_fn) {
        ctx->sync_fn();
    }
}

double average_fps(const LiveSessionStats& s) {
    return s.presenting_ms > 0.0 ? 1000.0 * static_cast<double>(s.timed_presents) / s.presenting_ms : 0.0;
}

constexpr const char* kExitDeviceLost = "dxgi_device_lost";

LiveSessionStats run_session_once(const LiveSessionOptions& opts, LiveSessionController* controller) {
    if (!opts.target_hwnd || !IsWindow(opts.target_hwnd)) {
        throw std::runtime_error("Target HWND is invalid or closed");
    }

    if (!opts.allow_anticheat) {
        WindowEntry target_entry{};
        if (resolve_window_process_entry(opts.target_hwnd, target_entry)) {
            const AntiCheatDetection ac = detect_anticheat_game(target_entry);
            if (ac.detected) {
                throw std::runtime_error(
                    "Blocked attaching to kernel anti-cheat game (" + ac.anticheat_name +
                    "). Allow this game in Settings or pass --allow-anticheat at your own risk.");
            }
        }
    }

    RECT cur_bounds{};
    if (!get_window_capture_bounds(opts.target_hwnd, cur_bounds)) {
        throw std::runtime_error("Target window is minimized or has invalid bounds");
    }

    AppConfig cfg = opts.app_cfg;
    const bool follow_display_hz = cfg.rate.display_max_hz <= 0.0;
    if (follow_display_hz) {
        cfg.rate.display_max_hz = query_window_display_hz(opts.target_hwnd);
    }
    std::atomic<double> current_display_hz{cfg.rate.display_max_hz};

    QpcClock clock;
    D3D11Context d3d(cfg.force_warp, cfg.adapter_index, cfg.adapter_filter);

    OverlayWindow overlay;
    overlay.create(d3d.device(), d3d.factory(), cur_bounds, opts.allow_tearing);

    const bool initial_no_fg = controller
        ? (opts.no_foreground_gate || controller->no_foreground_gate.load())
        : opts.no_foreground_gate;
    if (controller) {
        controller->no_foreground_gate.store(initial_no_fg);
    }
    const bool initial_active =
        initial_no_fg || (GetForegroundWindow() == opts.target_hwnd && !IsIconic(opts.target_hwnd));
    overlay.set_visible(initial_active);

    FrameInterpolator interp(d3d.device(), d3d.context(), cfg.shader, {}, cfg.backend, cfg.quality);
    interp.initialize(overlay.width(), overlay.height(), DXGI_FORMAT_B8G8R8A8_UNORM);
    interp.set_profiling_enabled(opts.profile_gpu, /*sync_readback=*/false);
    auto out_tex = interp.create_output_texture(overlay.width(), overlay.height());

    FramePacer pacer(cfg.rate);
    std::unique_ptr<ICaptureBackend> capture;
    std::string capture_name = "WGC";
    if (opts.capture_mode == CaptureMode::DxgiDup) {
        capture = std::make_unique<DxgiDupCapture>(d3d.device());
        capture->start(opts.target_hwnd, nullptr);
        capture_name = "DXGI_Dup";
    } else {
        auto wgc = std::make_unique<WgcCapture>(d3d.device());
        try {
            wgc->start(opts.target_hwnd, nullptr);
            capture = std::move(wgc);
            capture_name = "WGC";
        } catch (...) {
            if (opts.capture_mode == CaptureMode::Wgc) {
                throw;
            }
            auto dup = std::make_unique<DxgiDupCapture>(d3d.device());
            dup->start(opts.target_hwnd, nullptr);
            capture = std::move(dup);
            capture_name = "DXGI_Dup";
        }
    }

    HANDLE stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE render_done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    std::atomic<bool> stop_requested{controller && controller->stop_requested()};
    std::atomic<bool> capture_active{initial_active};
    std::atomic<uint64_t> pause_epoch{0};
    std::atomic<bool> resize_pending{false};
    std::atomic<uint64_t> heartbeat_us{clock.now_us()};
    const uint64_t start_us = clock.now_us();
    const DWORD main_tid = GetCurrentThreadId();

    if (controller) {
        controller->attach_session(main_tid, stop_event);
        controller->set_backend_name(backend_label(interp.active_backend(), interp.neural_active()));
        controller->set_quality_name(quality_label(interp.active_quality()));
        controller->effective_target_hz.store(FramePacer::effective_target_fps(cfg.rate, 60.0));
        controller->overlay_paused.store(!initial_active);
    }

    std::mutex exit_mu;
    std::string exit_reason = "completed";
    auto set_exit_reason = [&](const std::string& reason) {
        std::lock_guard<std::mutex> lk(exit_mu);
        if (exit_reason == "completed") {
            exit_reason = reason;
        }
    };

    if (opts.install_console_handler) {
        g_ctrl_triggered.store(false);
        g_ctrl_main_tid.store(main_tid);
        g_ctrl_stop_event.store(stop_event);
        SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    }
    const BOOL hotkey_ok = opts.register_panic_hotkey
        ? RegisterHotKey(nullptr, 1, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F12)
        : FALSE;

    LiveSessionStats stats{};
    stats.border_suppressed = capture->is_borderless_suppressed();
    stats.active_backend = backend_label(interp.active_backend(), interp.neural_active());
    stats.active_quality = quality_label(interp.active_quality());
    stats.active_capture = capture_name;
    constexpr size_t kMaxMetricSamples = 4096;
    std::vector<double> present_dts_ms;
    std::vector<double> analysis_times_ms;
    std::vector<double> warp_times_ms;
    present_dts_ms.reserve(kMaxMetricSamples);
    analysis_times_ms.reserve(kMaxMetricSamples);
    warp_times_ms.reserve(kMaxMetricSamples);
    size_t present_dt_cursor = 0;
    size_t analysis_cursor = 0;
    size_t warp_cursor = 0;
    auto push_metric = [&](std::vector<double>& buf, size_t& cursor, double val) {
        if (buf.size() < kMaxMetricSamples) {
            buf.push_back(val);
        } else {
            buf[cursor] = val;
            cursor = (cursor + 1) % kMaxMetricSamples;
        }
    };

    // Dead-man watchdog: ensures stuck GPU/render threads can never leave a topmost overlay stranded.
    std::thread watchdog_thread([&]() {
        constexpr uint64_t kStallTimeoutUs = 3000000ULL; // 3.0 seconds
        while (!stop_requested.load()) {
            DWORD rc = WaitForSingleObject(stop_event, 250);
            if (rc == WAIT_OBJECT_0 || stop_requested.load()) {
                break;
            }
            if (controller && controller->stop_requested()) {
                set_exit_reason("stopped_by_user");
                stop_requested.store(true);
                SetEvent(stop_event);
                if (overlay.hwnd()) ShowWindowAsync(overlay.hwnd(), SW_HIDE);
                PostThreadMessageW(main_tid, WM_QUIT, 0, 0);
                break;
            }
            uint64_t now = clock.now_us();
            bool stalled = (now > heartbeat_us.load()) && ((now - heartbeat_us.load()) > kStallTimeoutUs);
            bool timed_out = (opts.max_seconds > 0.0) &&
                             (static_cast<double>(now - start_us) >= opts.max_seconds * 1000000.0);
            bool target_gone = !IsWindow(opts.target_hwnd);

            if (stalled || timed_out || target_gone) {
                if (stalled) set_exit_reason("watchdog_stall_timeout");
                else if (timed_out) set_exit_reason("max_seconds_elapsed");
                else set_exit_reason("target_window_closed");

                stop_requested.store(true);
                SetEvent(stop_event);
                if (overlay.hwnd()) {
                    ShowWindowAsync(overlay.hwnd(), SW_HIDE);
                }
                PostThreadMessageW(main_tid, WM_QUIT, 0, 0);

                if (stalled && render_done_event) {
                    if (WaitForSingleObject(render_done_event, 1500) != WAIT_OBJECT_0) {
                        TerminateProcess(GetCurrentProcess(), 2);
                    }
                }
                break;
            }
        }
    });

    std::thread render_thread([&]() {
        try {
        bool has_prev_present = false;
        uint64_t prev_present_us = 0;
        double last_present_dt_ms = 0.0;
        bool was_paused = !capture_active.load();
        uint64_t seen_pause_epoch = pause_epoch.load();
        bool frame_ready_pending = false;
        BackendKind last_reported_backend = interp.active_backend();
        QualityPreset last_reported_quality = interp.active_quality();
        HANDLE wait_handles[2] = {stop_event, capture->frame_event()};

        while (!stop_requested.load()) {
            heartbeat_us.store(clock.now_us());
            if (controller && controller->stop_requested()) {
                set_exit_reason("stopped_by_user");
                stop_requested.store(true);
                SetEvent(stop_event);
                break;
            }

            if (!capture_active.load()) {
                pacer.reset();
                interp.reset_temporal_state();
                has_prev_present = false;
                frame_ready_pending = false;
                capture->consume_latest_frame([](const CapturedFrame&) {});
                seen_pause_epoch = pause_epoch.load();
                was_paused = true;
                WaitForSingleObject(stop_event, 25);
                continue;
            }

            if (was_paused || pause_epoch.load() != seen_pause_epoch) {
                pacer.reset();
                interp.reset_temporal_state();
                has_prev_present = false;
                frame_ready_pending = false;
                capture->consume_latest_frame([](const CapturedFrame&) {});
                seen_pause_epoch = pause_epoch.load();
                was_paused = false;
            }

            if (!frame_ready_pending) {
                DWORD wait_rc = WaitForMultipleObjects(2, wait_handles, FALSE, 20);
                if (wait_rc == WAIT_OBJECT_0 || stop_requested.load()) {
                    break;
                }
            }
            frame_ready_pending = false;

            bool got_frame = false;
            uint64_t frame_arrival_qpc_us = 0;
            uint64_t frame_system_rel_us = 0;

            capture->consume_latest_frame([&](const CapturedFrame& cf) {
                if (stop_requested.load() || !capture_active.load()) {
                    return;
                }
                if (cf.width != interp.width() || cf.height != interp.height()) {
                    interp.initialize(cf.width, cf.height, DXGI_FORMAT_B8G8R8A8_UNORM);
                    out_tex = interp.create_output_texture(cf.width, cf.height);
                    pacer.reset();
                    has_prev_present = false;
                    resize_pending.store(true);
                    if (controller) {
                        last_reported_backend = interp.active_backend();
                        last_reported_quality = interp.active_quality();
                        controller->set_backend_name(backend_label(last_reported_backend, interp.neural_active()));
                        controller->set_quality_name(quality_label(last_reported_quality));
                    }
                }

                if (controller) {
                    ShaderParamsConfig next_shader{};
                    if (controller->consume_shader_params(next_shader)) {
                        interp.set_shader_params(next_shader);
                    }
                }

                interp.push_frame(cf.texture);
                frame_arrival_qpc_us = cf.arrival_qpc_us;
                frame_system_rel_us = cf.system_relative_us;
                got_frame = true;
            });

            if (got_frame && !stop_requested.load() && capture_active.load()) {
                ++stats.captured_frames;
                if (controller) {
                    controller->captured_frames.store(stats.captured_frames);
                    const auto& score = interp.frame_score_stats();
                    controller->frame_score.store(score.last_score);
                    controller->scored_frames.store(score.scored);
                    controller->repeated_frames.store(score.repeated);
                    if (interp.active_backend() != last_reported_backend) {
                        last_reported_backend = interp.active_backend();
                        controller->set_backend_name(backend_label(last_reported_backend, interp.neural_active()));
                    }
                    if (interp.active_quality() != last_reported_quality) {
                        last_reported_quality = interp.active_quality();
                        controller->set_quality_name(quality_label(last_reported_quality));
                    }
                }
                if (opts.profile_gpu && interp.frame_count() >= 2) {
                    const double a_ms = interp.last_timings().analysis_total_ms();
                    if (a_ms > 0.0) {
                        push_metric(analysis_times_ms, analysis_cursor, a_ms);
                    }
                }

                const uint64_t arrival_us = (frame_arrival_qpc_us != 0) ? frame_arrival_qpc_us : clock.now_us();
                const double display_hz = current_display_hz.load();
                if (display_hz != cfg.rate.display_max_hz) {
                    cfg.rate.display_max_hz = display_hz;
                    pacer.set_display_max_hz(display_hz);
                }
                auto jobs = pacer.on_input_frame(arrival_us, frame_system_rel_us);
                if (controller) {
                    controller->estimated_input_fps.store(pacer.estimated_input_fps());
                    controller->effective_target_hz.store(
                        FramePacer::effective_target_fps(cfg.rate, pacer.estimated_input_fps()));
                }

                const double t_out_us = pacer.current_output_period_us();
                const uint64_t late_thresh_us = std::max<uint64_t>(2000ULL, static_cast<uint64_t>(0.75 * t_out_us));
                // Frames routinely arrive a refresh or so early (40 FPS on 144 Hz alternates 3 and 4
                // refreshes), so finish the current window unless a real backlog has built up.
                const uint64_t early_break_thresh_us = std::max<uint64_t>(
                    2000ULL, static_cast<uint64_t>(std::max(t_out_us, 0.6 * pacer.estimated_input_period_us())));
                bool cycle_overloaded = false;
                if (opts.profile_gpu && interp.frame_count() >= 2 &&
                    interp.last_timings().analysis_total_ms() * 1000.0 > 0.75 * pacer.estimated_input_period_us()) {
                    cycle_overloaded = true;
                }

                for (size_t idx = 0; idx < jobs.size(); ++idx) {
                    if (stop_requested.load() || !capture_active.load()) {
                        break;
                    }
                    heartbeat_us.store(clock.now_us());
                    const bool bypass_active = (controller && controller->bypass_interpolation.load());
                    ScheduledOutputFrame job = jobs[idx];
                    if (bypass_active) {
                        if (idx + 1 < jobs.size()) {
                            continue;
                        }
                        job.alpha = 1.0f;
                        job.is_passthrough_only = true;
                        job.present_deadline_us = clock.now_us();
                    }

                    const uint64_t pre_render_now = clock.now_us();
                    if (!job.is_passthrough_only && pre_render_now > job.present_deadline_us + late_thresh_us) {
                        const bool has_later_job = (idx + 1 < jobs.size());
                        const HANDLE fev = capture->frame_event();
                        const bool newer_waiting = (fev && WaitForSingleObject(fev, 0) == WAIT_OBJECT_0);
                        if (newer_waiting) {
                            frame_ready_pending = true;
                        }
                        if (has_later_job || newer_waiting || pre_render_now > job.present_deadline_us + 2ULL * late_thresh_us) {
                            ++stats.dropped_frames;
                            if (controller) controller->dropped_frames.store(stats.dropped_frames);
                            cycle_overloaded = true;
                            if (newer_waiting) {
                                if (has_later_job) {
                                    pacer.abandon_from(jobs[idx + 1].present_deadline_us);
                                }
                                break;
                            }
                            continue;
                        }
                    }

                    interp.render_phase(job.alpha, out_tex.Get());
                    if (opts.profile_gpu && controller && bypass_active) {
                        controller->recent_gpu_ms.store(0.0);
                    }
                    if (opts.profile_gpu && !job.is_passthrough_only && interp.frame_count() >= 2) {
                        const auto& timings = interp.last_timings();
                        if (timings.pass4_warp_ms > 0.0) {
                            push_metric(warp_times_ms, warp_cursor, timings.pass4_warp_ms);
                        }
                        if (controller) {
                            controller->recent_gpu_ms.store(timings.analysis_total_ms() + timings.pass4_warp_ms);
                        }
                        if (timings.pass4_warp_ms * 1000.0 > 0.75 * t_out_us) {
                            cycle_overloaded = true;
                        }
                    }
                    if (opts.show_fps_overlay) {
                        const double in_hz = pacer.estimated_input_fps();
                        const double out_hz = bypass_active
                            ? in_hz
                            : FramePacer::effective_target_fps(cfg.rate, in_hz);
                        const double dt_ms = has_prev_present
                            ? last_present_dt_ms
                            : (1000.0 / std::max(out_hz, 1.0));
                        char hud_buf[64]{};
                        std::snprintf(
                            hud_buf,
                            sizeof(hud_buf),
                            "OFG %d->%d FPS | %s | %.1fms%s",
                            static_cast<int>(std::llround(in_hz)),
                            static_cast<int>(std::llround(out_hz)),
                            bypass_active ? "BYPASS" : backend_label(interp.active_backend(), interp.neural_active()),
                            dt_ms,
                            overlay.tearing_enabled() ? " VRR" : "");
                        std::string hud_text = hud_buf;
                        const auto& score = interp.frame_score_stats();
                        if (interp.shader_params().min_frame_score > 0.0f && score.last_score >= 0.0 && !bypass_active) {
                            hud_text += " | " + std::to_string(std::llround(score.last_score)) + (score.repeating ? " REP" : "");
                        }
                        interp.render_fps_overlay(out_tex.Get(), hud_text);
                    }

                    if (!overlay.wait_for_frame_latency(100)) {
                        ++stats.latency_timeouts;
                    }
                    if (stop_requested.load() || !capture_active.load()) {
                        break;
                    }

                    const void* wake_handles[2] = {stop_event, capture->frame_event()};
                    const SleepResult wake_res = clock.sleep_until_us_interruptible(job.present_deadline_us, wake_handles, 2);
                    if (stop_requested.load() || !capture_active.load()) {
                        break;
                    }
                    if (wake_res.reason == SleepWakeReason::WakeHandleSignaled) {
                        if (wake_res.wake_index == 0) {
                            break;
                        }
                        if (wake_res.wake_index == 1) {
                            frame_ready_pending = true;
                            const uint64_t wake_now = clock.now_us();
                            if (job.present_deadline_us > wake_now + early_break_thresh_us) {
                                if (!job.is_passthrough_only) {
                                    ++stats.dropped_frames;
                                    if (controller) controller->dropped_frames.store(stats.dropped_frames);
                                }
                                pacer.abandon_from(job.present_deadline_us);
                                break;
                            }
                            const void* stop_only[1] = {stop_event};
                            clock.sleep_until_us_interruptible(job.present_deadline_us, stop_only, 1);
                            if (stop_requested.load() || !capture_active.load()) {
                                break;
                            }
                        }
                    }

                    HRESULT hr = overlay.present(out_tex.Get(), d3d.context(), false);
                    if (opts.simulate_device_loss_after_s > 0.0 &&
                        static_cast<double>(clock.now_us() - start_us) > opts.simulate_device_loss_after_s * 1000000.0) {
                        hr = DXGI_ERROR_DEVICE_REMOVED;
                    }
                    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
                        set_exit_reason(kExitDeviceLost);
                        stop_requested.store(true);
                        SetEvent(stop_event);
                        PostThreadMessageW(main_tid, WM_QUIT, 0, 0);
                        break;
                    }
                    if (FAILED(hr)) {
                        char err_buf[64]{};
                        std::snprintf(err_buf, sizeof(err_buf), "dxgi_present_error_0x%08X", static_cast<unsigned int>(hr));
                        set_exit_reason(err_buf);
                        stop_requested.store(true);
                        SetEvent(stop_event);
                        PostThreadMessageW(main_tid, WM_QUIT, 0, 0);
                        break;
                    }

                    uint64_t present_now = clock.now_us();
                    if (has_prev_present && present_now >= prev_present_us) {
                        double dt_ms = static_cast<double>(present_now - prev_present_us) / 1000.0;
                        last_present_dt_ms = dt_ms;
                        push_metric(present_dts_ms, present_dt_cursor, dt_ms);
                        stats.presenting_ms += dt_ms;
                        ++stats.timed_presents;
                        stats.max_present_gap_ms = std::max(stats.max_present_gap_ms, dt_ms);
                        if (dt_ms * 1000.0 > 2.5 * t_out_us) {
                            ++stats.hitches;
                        }
                        if (controller) controller->recent_present_dt_ms.store(dt_ms);
                    }
                    prev_present_us = present_now;
                    has_prev_present = true;
                    ++stats.presented_frames;
                    if (!job.is_passthrough_only) {
                        ++stats.synthesized_frames;
                    }
                    if (controller) {
                        controller->presented_frames.store(stats.presented_frames);
                        controller->synthesized_frames.store(stats.synthesized_frames);
                    }
                    if (frame_ready_pending && (idx + 1 < jobs.size())) {
                        if (jobs[idx + 1].present_deadline_us > present_now + early_break_thresh_us) {
                            pacer.abandon_from(jobs[idx + 1].present_deadline_us);
                            break;
                        }
                    }
                }

                pacer.report_gpu_overload(cycle_overloaded);
            }
        }
        } catch (const std::exception& ex) {
            set_exit_reason(std::string("render_error: ") + ex.what());
            stop_requested.store(true);
            if (stop_event) SetEvent(stop_event);
            if (overlay.hwnd()) ShowWindowAsync(overlay.hwnd(), SW_HIDE);
            PostThreadMessageW(main_tid, WM_QUIT, 0, 0);
        } catch (...) {
            set_exit_reason("render_error_unknown");
            stop_requested.store(true);
            if (stop_event) SetEvent(stop_event);
            if (overlay.hwnd()) ShowWindowAsync(overlay.hwnd(), SW_HIDE);
            PostThreadMessageW(main_tid, WM_QUIT, 0, 0);
        }

        if (render_done_event) {
            SetEvent(render_done_event);
        }
    });

    auto sync_target_state = [&]() {
        if (stop_requested.load()) return;
        if (!IsWindow(opts.target_hwnd)) {
            set_exit_reason("target_window_closed");
            stop_requested.store(true);
            SetEvent(stop_event);
            if (overlay.hwnd()) ShowWindow(overlay.hwnd(), SW_HIDE);
            PostQuitMessage(0);
            return;
        }
        RECT next_bounds{};
        const bool bounds_ok = get_window_capture_bounds(opts.target_hwnd, next_bounds);
        const bool no_fg = controller ? controller->no_foreground_gate.load() : opts.no_foreground_gate;
        const bool fg_ok = no_fg || (GetForegroundWindow() == opts.target_hwnd);
        const bool should_active = bounds_ok && fg_ok && !stop_requested.load();

        if (should_active != capture_active.load()) {
            pause_epoch.fetch_add(1);
            if (!should_active && !stop_requested.load()) ++stats.pauses;  // ending is not a pause
            capture_active.store(should_active);
            overlay.set_visible(should_active);
            if (controller) controller->overlay_paused.store(!should_active);
        }
        if (should_active && (!rects_equal(cur_bounds, next_bounds) || resize_pending.exchange(false))) {
            cur_bounds = next_bounds;
            overlay.update_bounds(cur_bounds);
        }
    };

    WinEventSyncContext we_ctx{};
    we_ctx.target_hwnd = opts.target_hwnd;
    we_ctx.no_foreground_gate = opts.no_foreground_gate;
    we_ctx.stop_requested = &stop_requested;
    we_ctx.capture_active = &capture_active;
    we_ctx.resize_pending = &resize_pending;
    we_ctx.cur_bounds = &cur_bounds;
    we_ctx.overlay = &overlay;
    we_ctx.controller = controller;
    we_ctx.stop_event = stop_event;
    we_ctx.set_exit_reason = set_exit_reason;
    we_ctx.sync_fn = sync_target_state;
    g_winevent_ctx = &we_ctx;

    DWORD target_pid = 0;
    GetWindowThreadProcessId(opts.target_hwnd, &target_pid);
    const DWORD same_proc_flag = (target_pid == GetCurrentProcessId()) ? 0u : WINEVENT_SKIPOWNPROCESS;
    HWINEVENTHOOK hook_fg = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, live_win_event_proc,
        0, 0, WINEVENT_OUTOFCONTEXT | same_proc_flag);
    HWINEVENTHOOK hook_min = SetWinEventHook(
        EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, live_win_event_proc,
        target_pid, 0, WINEVENT_OUTOFCONTEXT | same_proc_flag);
    HWINEVENTHOOK hook_obj = SetWinEventHook(
        EVENT_OBJECT_DESTROY, EVENT_OBJECT_LOCATIONCHANGE, nullptr, live_win_event_proc,
        target_pid, 0, WINEVENT_OUTOFCONTEXT | same_proc_flag);

    const UINT_PTR timer_id = SetTimer(nullptr, 1, 100, nullptr);
    uint32_t timer_ticks = 0;
    MSG msg{};
    while (!stop_requested.load()) {
        BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
        if (gm <= 0) {
            break;
        }
        if (msg.message == WM_HOTKEY && msg.wParam == 1) {
            set_exit_reason("panic_hotkey");
            stop_requested.store(true);
            SetEvent(stop_event);
            break;
        }
        if (msg.message == WM_TIMER && msg.wParam == timer_id) {
            if (follow_display_hz && capture_active.load() && ++timer_ticks % 10 == 0) {
                current_display_hz.store(query_window_display_hz(opts.target_hwnd));
            }
            if (controller && controller->stop_requested()) {
                set_exit_reason("stopped_by_user");
                stop_requested.store(true);
                SetEvent(stop_event);
                break;
            }
            if (opts.install_console_handler && g_ctrl_triggered.load()) {
                set_exit_reason("ctrl_c");
                stop_requested.store(true);
                SetEvent(stop_event);
                break;
            }
            sync_target_state();
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hook_obj) UnhookWinEvent(hook_obj);
    if (hook_min) UnhookWinEvent(hook_min);
    if (hook_fg) UnhookWinEvent(hook_fg);
    g_winevent_ctx = nullptr;

    stop_requested.store(true);
    if (stop_event) {
        SetEvent(stop_event);
    }
    if (overlay.hwnd()) {
        ShowWindow(overlay.hwnd(), SW_HIDE);
    }

    if (render_thread.joinable()) {
        render_thread.join();
    }
    if (watchdog_thread.joinable()) {
        watchdog_thread.join();
    }

    capture->stop();
    overlay.destroy();

    if (controller) {
        controller->detach_session();
    }
    if (timer_id != 0) {
        KillTimer(nullptr, timer_id);
    }
    if (hotkey_ok) {
        UnregisterHotKey(nullptr, 1);
    }
    if (opts.install_console_handler) {
        SetConsoleCtrlHandler(console_ctrl_handler, FALSE);
        g_ctrl_main_tid.store(0);
        g_ctrl_stop_event.store(nullptr);
    }

    if (render_done_event) CloseHandle(render_done_event);
    if (stop_event) CloseHandle(stop_event);

    stats.active_backend = backend_label(interp.active_backend(), interp.neural_active());
    stats.active_quality = quality_label(interp.active_quality());
    stats.display_hz = current_display_hz.load();
    stats.effective_target_hz = FramePacer::effective_target_fps(cfg.rate, pacer.estimated_input_fps());
    stats.achieved_output_fps = average_fps(stats);
    stats.p50_present_dt_ms = percentile(present_dts_ms, 0.50);
    stats.p95_present_dt_ms = percentile(present_dts_ms, 0.95);
    stats.median_analysis_ms = percentile(analysis_times_ms, 0.50);
    stats.median_warp_ms = percentile(warp_times_ms, 0.50);
    {
        std::lock_guard<std::mutex> lk(exit_mu);
        stats.exit_reason = exit_reason;
        // A reset often surfaces as a failed resource call before Present reports it.
        if (exit_reason.rfind("render_error", 0) == 0 && FAILED(d3d.device()->GetDeviceRemovedReason())) {
            stats.exit_reason = kExitDeviceLost;
        }
    }
    return stats;
}

// Adds an earlier attempt's counters to the latest one. Percentiles and names stay those of the latest.
void add_earlier_attempt(LiveSessionStats& total, const LiveSessionStats& earlier) {
    total.captured_frames += earlier.captured_frames;
    total.presented_frames += earlier.presented_frames;
    total.synthesized_frames += earlier.synthesized_frames;
    total.dropped_frames += earlier.dropped_frames;
    total.latency_timeouts += earlier.latency_timeouts;
    total.hitches += earlier.hitches;
    total.pauses += earlier.pauses;
    total.max_present_gap_ms = std::max(total.max_present_gap_ms, earlier.max_present_gap_ms);
    total.timed_presents += earlier.timed_presents;
    total.presenting_ms += earlier.presenting_ms;
    total.achieved_output_fps = average_fps(total);
}

} // namespace

LiveSessionStats run_live_session(const LiveSessionOptions& opts, LiveSessionController* controller) {
    // A driver that keeps resetting is not something to fight: give up after a few tries in one session.
    constexpr uint64_t kMaxRecoveries = 3;
    const auto started = std::chrono::steady_clock::now();
    LiveSessionOptions attempt = opts;
    LiveSessionStats earlier{};
    uint64_t recoveries = 0;

    while (true) {
        LiveSessionStats stats{};
        try {
            stats = run_session_once(attempt, controller);
        } catch (...) {
            // The driver may still be coming back when a rebuild starts. The first attempt's errors are real.
            if (recoveries == 0) {
                throw;
            }
            stats.exit_reason = kExitDeviceLost;
        }
        // A session can post WM_QUIT more than once while ending. A leftover would end the next attempt, or the next
        // session on this thread, at once.
        MSG leftover{};
        while (PeekMessageW(&leftover, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE)) {
        }
        add_earlier_attempt(stats, earlier);
        stats.device_recoveries = recoveries;

        const bool stop = controller && controller->stop_requested();
        if (stats.exit_reason != kExitDeviceLost || stop || recoveries >= kMaxRecoveries) {
            return stats;
        }
        ++recoveries;
        earlier = stats;
        attempt.simulate_device_loss_after_s = 0.0;
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!IsWindow(opts.target_hwnd)) {
            stats.exit_reason = "target_window_closed";
            return stats;
        }
        if (opts.max_seconds > 0.0) {
            const double used = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            if (used >= opts.max_seconds) {
                stats.exit_reason = "max_seconds_elapsed";
                return stats;
            }
            attempt.max_seconds = opts.max_seconds - used;
        }
    }
}

} // namespace ofg
