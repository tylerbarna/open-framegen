#include "platform/macos/macos_platform.h"

#include "core/qpc_clock.h"
#include "pacing/frame_pacer.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <csignal>
#include <sys/sysctl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace ofg {

namespace {

std::atomic<bool> g_sig_stop{false};
std::atomic<WakeSignal*> g_sig_wake{nullptr};

void macos_signal_handler(int) {
    g_sig_stop.store(true);
    WakeSignal* w = g_sig_wake.load(std::memory_order_acquire);
    if (w) {
        w->signal();
    }
}

CGFloat primary_screen_height() {
    NSArray<NSScreen*>* screens = [NSScreen screens];
    if (screens && screens.count > 0) {
        return screens[0].frame.size.height;
    }
    NSScreen* main_scr = [NSScreen mainScreen];
    return main_scr ? main_scr.frame.size.height : 1080.0;
}

bool query_window_bounds_and_exists(uint32_t window_id, int32_t& out_x, int32_t& out_y, uint32_t& out_w, uint32_t& out_h) {
    @autoreleasepool {
        CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, window_id);
        if (!list) return false;
        bool found = false;
        if (CFArrayGetCount(list) > 0) {
            NSDictionary* d = (__bridge NSDictionary*)CFArrayGetValueAtIndex(list, 0);
            NSDictionary* bounds_dict = [d isKindOfClass:[NSDictionary class]] ? d[(__bridge NSString*)kCGWindowBounds] : nil;
            CGRect r{};
            if (bounds_dict && CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)bounds_dict, &r) &&
                r.size.width >= 16.0 && r.size.height >= 16.0) {
                out_x = static_cast<int32_t>(std::llround(r.origin.x));
                out_y = static_cast<int32_t>(std::llround(r.origin.y));
                out_w = static_cast<uint32_t>(std::llround(r.size.width));
                out_h = static_cast<uint32_t>(std::llround(r.size.height));
                found = true;
            }
        }
        CFRelease(list);
        return found;
    }
}

std::string to_lower_str(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

const char* quality_str(QualityPreset q) {
    switch (q) {
    case QualityPreset::Quality: return "Quality";
    case QualityPreset::Balanced: return "Balanced";
    case QualityPreset::Performance: return "Performance";
    default: return "Auto";
    }
}

std::string query_cpu_brand_macos() {
    char buf[256]{};
    size_t sz = sizeof(buf);
    if (sysctlbyname("machdep.cpu.brand_string", buf, &sz, nullptr, 0) == 0 && buf[0] != '\0') {
        return std::string(buf);
    }
    sz = sizeof(buf);
    if (sysctlbyname("hw.model", buf, &sz, nullptr, 0) == 0 && buf[0] != '\0') {
        return std::string(buf);
    }
    return "Apple Silicon / macOS CPU";
}

uint32_t query_logical_cores_macos() {
    int ncpu = 0;
    size_t sz = sizeof(ncpu);
    if (sysctlbyname("hw.logicalcpu", &ncpu, &sz, nullptr, 0) == 0 && ncpu > 0) {
        return static_cast<uint32_t>(ncpu);
    }
    return static_cast<uint32_t>(std::max(1L, sysconf(_SC_NPROCESSORS_ONLN)));
}

double percentile_vec(std::vector<double> vals, double frac) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    size_t idx = static_cast<size_t>(frac * static_cast<double>(vals.size() - 1));
    idx = std::min(idx, vals.size() - 1);
    return vals[idx];
}

double median_vec(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    return vals[vals.size() / 2];
}

std::vector<uint8_t> make_probe_frame(uint32_t w, uint32_t h, int frame_idx) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4u, 28u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            px[idx + 0] = 24;
            px[idx + 1] = 32;
            px[idx + 2] = 48;
            px[idx + 3] = 255;
        }
    }
    const uint32_t bar_x0 = static_cast<uint32_t>((frame_idx * 10) % std::max(64u, w - 48u));
    const uint32_t bar_x1 = std::min(w, bar_x0 + 40u);
    for (uint32_t y = h / 4; y < (h * 3) / 4; ++y) {
        for (uint32_t x = bar_x0; x < bar_x1; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            px[idx + 0] = 240;
            px[idx + 1] = 120;
            px[idx + 2] = 40;
            px[idx + 3] = 255;
        }
    }
    for (uint32_t y = 16; y < 34 && y < h; ++y) {
        for (uint32_t x = 16; x < 96 && x < w; ++x) {
            if (y < 18 || y >= 32 || x < 18 || x >= 94) {
                const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
                px[idx + 0] = 245;
                px[idx + 1] = 245;
                px[idx + 2] = 245;
                px[idx + 3] = 255;
            }
        }
    }
    return px;
}

bool is_excluded_macos_app(const std::string& app_name) {
    const std::string low = to_lower_str(app_name);
    static constexpr const char* kExcluded[] = {
        "openframegen", "open-framegen", "ofg-bench",
        "window server", "dock", "finder", "control center",
        "notification center", "systemuiserver", "spotlight",
        "loginwindow", "screencaptureui",
    };
    for (const char* ex : kExcluded) {
        if (low == ex) return true;
    }
    return false;
}

MacCheckVerdict worst_verdict(MacCheckVerdict a, MacCheckVerdict b) {
    return static_cast<int>(a) >= static_cast<int>(b) ? a : b;
}

} // namespace

const char* macos_verdict_label(MacCheckVerdict v) {
    switch (v) {
    case MacCheckVerdict::Pass: return "PASS";
    case MacCheckVerdict::Warn: return "WARN";
    default: return "FAIL";
    }
}

bool has_macos_screen_capture_permission() {
    if (@available(macOS 10.15, *)) {
        return CGPreflightScreenCaptureAccess();
    }
    return true;
}

double query_macos_display_hz() {
    double hz = 0.0;
    @autoreleasepool {
        if ([NSThread isMainThread]) {
            NSScreen* main_screen = [NSScreen mainScreen];
            if (main_screen && [main_screen respondsToSelector:@selector(maximumFramesPerSecond)]) {
                const NSInteger mfps = [main_screen maximumFramesPerSecond];
                if (mfps > 1) hz = static_cast<double>(mfps);
            }
        }
        if (hz <= 1.0) {
            CGDirectDisplayID disp = CGMainDisplayID();
            CGDisplayModeRef mode = CGDisplayCopyDisplayMode(disp);
            if (mode) {
                const double mode_hz = CGDisplayModeGetRefreshRate(mode);
                CGDisplayModeRelease(mode);
                if (mode_hz > 1.0) hz = mode_hz;
            }
        }
    }
    return hz > 1.0 ? hz : 60.0;
}

std::vector<MacWindowEntry> enumerate_macos_windows() {
    std::vector<MacWindowEntry> out;
    @autoreleasepool {
        const pid_t self_pid = getpid();
        CFArrayRef list = CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
            kCGNullWindowID);
        if (!list) return out;

        const CGDirectDisplayID main_disp = CGMainDisplayID();
        const CGRect disp_bounds = CGDisplayBounds(main_disp);

        const CFIndex n = CFArrayGetCount(list);
        for (CFIndex i = 0; i < n; ++i) {
            NSDictionary* d = (__bridge NSDictionary*)CFArrayGetValueAtIndex(list, i);
            if (![d isKindOfClass:[NSDictionary class]]) continue;

            NSNumber* layer_num = d[(__bridge NSString*)kCGWindowLayer];
            if (layer_num && [layer_num intValue] != 0) continue;

            NSNumber* pid_num = d[(__bridge NSString*)kCGWindowOwnerPID];
            const int32_t pid = pid_num ? [pid_num intValue] : 0;
            if (pid <= 0 || pid == self_pid) continue;

            NSNumber* wid_num = d[(__bridge NSString*)kCGWindowNumber];
            const uint32_t wid = wid_num ? [wid_num unsignedIntValue] : 0;
            if (wid == 0) continue;

            NSDictionary* bounds_dict = d[(__bridge NSString*)kCGWindowBounds];
            CGRect r{};
            if (!bounds_dict || !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)bounds_dict, &r)) {
                continue;
            }
            if (r.size.width < 32.0 || r.size.height < 32.0) continue;

            NSString* owner_ns = d[(__bridge NSString*)kCGWindowOwnerName];
            NSString* title_ns = d[(__bridge NSString*)kCGWindowName];
            std::string app_name = owner_ns ? std::string([owner_ns UTF8String]) : "";
            std::string title = title_ns ? std::string([title_ns UTF8String]) : "";
            if (is_excluded_macos_app(app_name)) continue;

            std::string exe_name = app_name;
            NSRunningApplication* app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
            if (app && app.executableURL && app.executableURL.lastPathComponent) {
                exe_name = std::string([app.executableURL.lastPathComponent UTF8String]);
            }

            if (title.empty()) {
                title = app_name;
            }
            if (title.empty()) continue;

            MacWindowEntry e{};
            e.window_id = wid;
            e.pid = pid;
            e.app_name = std::move(app_name);
            e.exe_name = std::move(exe_name);
            e.title = std::move(title);
            e.x = static_cast<int32_t>(std::llround(r.origin.x));
            e.y = static_cast<int32_t>(std::llround(r.origin.y));
            e.width = static_cast<uint32_t>(std::llround(r.size.width));
            e.height = static_cast<uint32_t>(std::llround(r.size.height));
            e.is_borderless_fullscreen =
                (disp_bounds.size.width >= 640.0 && disp_bounds.size.height >= 360.0 &&
                 r.size.width >= disp_bounds.size.width * 0.98 &&
                 r.size.height >= disp_bounds.size.height * 0.98);
            out.push_back(std::move(e));
        }
        CFRelease(list);
    }
    return out;
}

bool find_macos_window_by_query(const std::string& query, MacWindowEntry& out_entry) {
    if (query.empty()) return false;
    const std::string needle = to_lower_str(query);
    const auto windows = enumerate_macos_windows();
    for (const auto& w : windows) {
        if (to_lower_str(w.exe_name) == needle || to_lower_str(w.app_name) == needle) {
            out_entry = w;
            return true;
        }
    }
    for (const auto& w : windows) {
        if (to_lower_str(w.title).find(needle) != std::string::npos ||
            to_lower_str(w.app_name).find(needle) != std::string::npos) {
            out_entry = w;
            return true;
        }
    }
    return false;
}

bool find_macos_window_by_id(uint32_t window_id, MacWindowEntry& out_entry) {
    if (window_id == 0) return false;
    for (const auto& w : enumerate_macos_windows()) {
        if (w.window_id == window_id) {
            out_entry = w;
            return true;
        }
    }
    return false;
}

MacSystemCheckReport run_macos_system_check(const MacSystemCheckOptions& opts) {
    MacSystemCheckReport r{};

    r.cpu_name = query_cpu_brand_macos();
    r.logical_cores = query_logical_cores_macos();

    QpcClock clock;
    double max_err_ms = 0.0;
    for (int i = 0; i < 5; ++i) {
        const uint64_t t0 = clock.now_us();
        const uint64_t target = t0 + 2000ULL;
        clock.sleep_until_us(target);
        const uint64_t t1 = clock.now_us();
        const double err_ms = (t1 >= target) ? static_cast<double>(t1 - target) / 1000.0 : 0.0;
        max_err_ms = std::max(max_err_ms, err_ms);
    }
    r.timer_jitter_ms = max_err_ms;
    if (r.timer_jitter_ms > 2.5) {
        r.cpu_verdict = MacCheckVerdict::Warn;
        r.cpu_note = "Timer jitter above 2.5 ms; background load may affect pacing";
    } else if (r.logical_cores < 4) {
        r.cpu_verdict = MacCheckVerdict::Warn;
        r.cpu_note = "Fewer than 4 logical cores detected";
    } else {
        r.cpu_verdict = MacCheckVerdict::Pass;
        r.cpu_note = "Timer pacing nominal";
    }

    const CGDirectDisplayID disp = CGMainDisplayID();
    r.display_width = static_cast<uint32_t>(CGDisplayPixelsWide(disp));
    r.display_height = static_cast<uint32_t>(CGDisplayPixelsHigh(disp));
    r.display_hz = query_macos_display_hz();
    r.display_name = "Built-in / Main Display";
    if (r.display_hz >= 90.0) {
        r.display_verdict = MacCheckVerdict::Pass;
        r.display_note = "High-refresh / ProMotion display ready";
    } else {
        r.display_verdict = MacCheckVerdict::Warn;
        r.display_note = "Sub-90 Hz display; 30->60 FPS mode supported";
    }

    r.screen_capture_permitted = has_macos_screen_capture_permission();

    try {
        MetalContext ctx(opts.app_cfg.adapter_index, opts.app_cfg.adapter_filter);
        const auto& info = ctx.adapter_info();
        r.gpu_name = info.name;
        r.gpu_vendor = info.vendor;
        r.gpu_vram_mb = info.recommended_vram_mb;
        r.gpu_is_uma = info.is_uma;

        if (!r.screen_capture_permitted) {
            r.gpu_verdict = MacCheckVerdict::Warn;
            r.gpu_note = "Metal compute ready; Screen Recording permission required for live window capture";
        } else {
            r.gpu_verdict = MacCheckVerdict::Pass;
            r.gpu_note = "Metal compute + ScreenCaptureKit ready";
        }

        const uint32_t probe_w = 1280u;
        const uint32_t probe_h = 720u;
        r.probe_width = probe_w;
        r.probe_height = probe_h;

        MetalFrameInterpolator interp(ctx, opts.app_cfg.shader, {}, opts.app_cfg.backend, opts.app_cfg.quality);
        interp.initialize(probe_w, probe_h, false);
        r.active_backend = "Metal";
        r.active_quality = quality_str(interp.active_quality());

        if (opts.run_pipeline_probe) {
            interp.set_profiling_enabled(true);
            auto in_tex = interp.create_input_texture(probe_w, probe_h, false);
            auto out_tex = interp.create_output_texture(probe_w, probe_h, false);

            std::vector<double> an_ms, wp_ms, cyc_ms;
            for (int f = 0; f < 6; ++f) {
                auto pixels = make_probe_frame(probe_w, probe_h, f);
                interp.upload_rgba8(in_tex.get(), pixels, probe_w, probe_h);
                interp.push_frame(in_tex.get());
                interp.render_phase(0.5f, out_tex.get());
                if (f >= 2) {
                    const auto& tm = interp.last_timings();
                    an_ms.push_back(tm.analysis_total_ms());
                    wp_ms.push_back(tm.pass4_warp_ms);
                    cyc_ms.push_back(tm.analysis_total_ms() + tm.pass4_warp_ms);
                }
            }

            r.pipeline_tested = true;
            r.analysis_ms = median_vec(an_ms);
            r.warp_ms = median_vec(wp_ms);
            r.cycle_ms = median_vec(cyc_ms);
            TargetRateConfig rate_cfg = opts.app_cfg.rate;
            if (rate_cfg.display_max_hz <= 0.0 && r.display_hz > 0.0) {
                rate_cfg.display_max_hz = r.display_hz;
            }
            double target_hz = FramePacer::effective_target_fps(rate_cfg, 60.0);
            if (target_hz <= 0.0) target_hz = r.display_hz;
            r.frame_budget_ms = 1000.0 / std::max(target_hz, 30.0);

            const auto out_pixels = interp.download_rgba8(out_tex.get(), probe_w, probe_h);
            bool any_nonzero = false;
            for (size_t i = 0; i < out_pixels.size(); i += 128) {
                if (out_pixels[i] != 0) {
                    any_nonzero = true;
                    break;
                }
            }
            if (!any_nonzero) {
                r.pipeline_verdict = MacCheckVerdict::Fail;
                r.pipeline_note = "Interpolator produced blank output";
            } else if (r.cycle_ms > r.frame_budget_ms) {
                r.pipeline_verdict = MacCheckVerdict::Warn;
                r.pipeline_note = "GPU time exceeds target frame budget; try Balanced or Performance";
            } else {
                r.pipeline_verdict = MacCheckVerdict::Pass;
                r.pipeline_note = "Metal compute pipeline within frame budget";
            }
        }
    } catch (const std::exception& ex) {
        r.gpu_verdict = MacCheckVerdict::Fail;
        r.gpu_note = ex.what();
        r.pipeline_verdict = MacCheckVerdict::Fail;
        r.pipeline_note = "Metal initialization failed";
    }

    r.overall = worst_verdict(
        worst_verdict(r.cpu_verdict, r.display_verdict),
        worst_verdict(r.gpu_verdict, r.pipeline_verdict));
    return r;
}

} // namespace ofg

@interface OFGScreenCaptureDelegate : NSObject <SCStreamOutput, SCStreamDelegate>
@property (nonatomic, assign) id<MTLDevice> mtlDevice;
@property (nonatomic, assign) ofg::WakeSignal* wakeSignal;
@property (nonatomic, assign) ofg::QpcClock* clock;
@property (nonatomic, assign) std::atomic<bool>* stopFlag;
- (BOOL)popLatestTexture:(id<MTLTexture> __strong*)outTex
                   width:(uint32_t*)outW
                  height:(uint32_t*)outH
               arrivalUs:(uint64_t*)outArr;
@end

@implementation OFGScreenCaptureDelegate {
    std::mutex _mu;
    id<MTLTexture> _latestTex;
    uint32_t _latestW;
    uint32_t _latestH;
    uint64_t _latestArrivalUs;
}

- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
    ofType:(SCStreamOutputType)type {
    (void)stream;
    if (type != SCStreamOutputTypeScreen || !sampleBuffer || !CMSampleBufferIsValid(sampleBuffer)) {
        return;
    }
    CVImageBufferRef imgBuf = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!imgBuf) return;
    IOSurfaceRef ioSurface = CVPixelBufferGetIOSurface(imgBuf);
    if (!ioSurface) return;

    const uint32_t w = static_cast<uint32_t>(IOSurfaceGetWidth(ioSurface));
    const uint32_t h = static_cast<uint32_t>(IOSurfaceGetHeight(ioSurface));
    if (w < 16 || h < 16) return;

    MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                  width:w
                                                                                 height:h
                                                                              mipmapped:NO];
    desc.usage = MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModeShared;
    id<MTLTexture> tex = [_mtlDevice newTextureWithDescriptor:desc iosurface:ioSurface plane:0];
    if (!tex) return;

    const uint64_t arr = _clock ? _clock->now_us() : 0ULL;
    {
        std::lock_guard<std::mutex> lk(_mu);
        _latestTex = tex;
        _latestW = w;
        _latestH = h;
        _latestArrivalUs = arr;
    }
    if (_wakeSignal) {
        _wakeSignal->signal();
    }
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
    (void)stream;
    (void)error;
    if (_stopFlag) _stopFlag->store(true);
    if (_wakeSignal) _wakeSignal->signal();
}

- (BOOL)popLatestTexture:(id<MTLTexture> __strong*)outTex
                   width:(uint32_t*)outW
                  height:(uint32_t*)outH
               arrivalUs:(uint64_t*)outArr {
    std::lock_guard<std::mutex> lk(_mu);
    if (!_latestTex) return NO;
    if (outTex) *outTex = _latestTex;
    if (outW) *outW = _latestW;
    if (outH) *outH = _latestH;
    if (outArr) *outArr = _latestArrivalUs;
    _latestTex = nil;
    return YES;
}

@end

namespace ofg {

MacLiveSessionStats run_macos_live_session(
    const MacLiveSessionOptions& opts,
    MacLiveSessionController* controller) {
    MacLiveSessionStats stats{};
    stats.active_backend = "Metal";
    stats.active_capture = "ScreenCaptureKit";
    if (!has_macos_screen_capture_permission()) {
        throw std::runtime_error(
            "Screen Recording permission is not granted. Enable it in System Settings -> Privacy & Security -> Screen & System Audio Recording.");
    }

    MacWindowEntry target{};
    if (!find_macos_window_by_id(opts.target_window_id, target)) {
        throw std::runtime_error("Target macOS window ID not found or not visible.");
    }

    AppConfig cfg = opts.app_cfg;
    if (cfg.rate.display_max_hz <= 0.0) {
        cfg.rate.display_max_hz = query_macos_display_hz();
    }

    QpcClock clock;
    WakeSignal stop_sig;
    WakeSignal frame_sig;
    std::atomic<bool> stop_requested{controller && controller->stop_requested.load()};
    const void* ctrl_wake = controller ? controller->stop_signal.native_handle() : nullptr;

    struct ScopedMacSignalGuard {
        void (*prev_int)(int) = SIG_DFL;
        void (*prev_term)(int) = SIG_DFL;
        explicit ScopedMacSignalGuard(WakeSignal* wake) {
            g_sig_stop.store(false);
            g_sig_wake.store(wake, std::memory_order_release);
            prev_int = std::signal(SIGINT, macos_signal_handler);
            prev_term = std::signal(SIGTERM, macos_signal_handler);
        }
        ~ScopedMacSignalGuard() {
            std::signal(SIGINT, prev_int);
            std::signal(SIGTERM, prev_term);
            g_sig_wake.store(nullptr, std::memory_order_release);
        }
    } sig_guard(&stop_sig);

    auto is_stop_signaled = [&]() -> bool {
        return stop_requested.load() || g_sig_stop.load() || (controller && controller->stop_requested.load());
    };
    auto stop_exit_reason = [&]() -> std::string {
        return g_sig_stop.load() ? "ctrl_c" : "stopped_by_user";
    };

    if (is_stop_signaled()) {
        stats.exit_reason = stop_exit_reason();
        return stats;
    }

    MetalContext ctx(cfg.adapter_index, cfg.adapter_filter);
    id<MTLDevice> mtl_dev = (__bridge id<MTLDevice>)ctx.native_device();
    id<MTLCommandQueue> mtl_queue = (__bridge id<MTLCommandQueue>)ctx.native_command_queue();

    MetalFrameInterpolator interp(ctx, cfg.shader, {}, cfg.backend, cfg.quality);
    interp.initialize(target.width, target.height, true);
    interp.set_profiling_enabled(opts.profile_gpu);
    stats.active_quality = quality_str(interp.active_quality());

    if (is_stop_signaled()) {
        stats.exit_reason = stop_exit_reason();
        return stats;
    }

    struct ShareContentState {
        std::mutex mu;
        SCWindow* target = nil;
        NSError* err = nil;
        bool done = false;
        WakeSignal sig;
    };
    auto share_state = std::make_shared<ShareContentState>();
    const uint32_t target_wid = opts.target_window_id;
    [SCShareableContent getShareableContentWithCompletionHandler:^(SCShareableContent* content, NSError* error) {
        {
            std::lock_guard<std::mutex> lk(share_state->mu);
            share_state->err = error;
            if (content) {
                for (SCWindow* w in content.windows) {
                    if (w.windowID == target_wid) {
                        share_state->target = w;
                        break;
                    }
                }
            }
            share_state->done = true;
        }
        share_state->sig.signal();
    }];
    {
        const uint64_t share_deadline_us = clock.now_us() + 5000000ULL;
        const void* share_wakes[3] = {stop_sig.native_handle(), share_state->sig.native_handle(), ctrl_wake};
        const uint32_t share_wake_n = ctrl_wake ? 3u : 2u;
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(share_state->mu);
                if (share_state->done) break;
            }
            if (is_stop_signaled()) {
                stats.exit_reason = stop_exit_reason();
                return stats;
            }
            if (clock.now_us() >= share_deadline_us) break;
            clock.sleep_until_us_interruptible(share_deadline_us, share_wakes, share_wake_n);
        }
    }
    if (is_stop_signaled()) {
        stats.exit_reason = stop_exit_reason();
        return stats;
    }
    SCWindow* sc_target = nil;
    NSError* share_err = nil;
    {
        std::lock_guard<std::mutex> lk(share_state->mu);
        sc_target = share_state->target;
        share_err = share_state->err;
    }
    if (!sc_target) {
        std::string msg = share_err ? std::string([[share_err localizedDescription] UTF8String]) : "Window not found in ScreenCaptureKit";
        throw std::runtime_error("ScreenCaptureKit failed to locate window: " + msg);
    }

    SCContentFilter* filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:sc_target];
    SCStreamConfiguration* sc_cfg = [[SCStreamConfiguration alloc] init];
    sc_cfg.width = target.width;
    sc_cfg.height = target.height;
    sc_cfg.pixelFormat = kCVPixelFormatType_32BGRA;
    sc_cfg.showsCursor = YES;
    sc_cfg.queueDepth = 3;
    sc_cfg.minimumFrameInterval = CMTimeMake(1, 240);

    OFGScreenCaptureDelegate* delegate = [[OFGScreenCaptureDelegate alloc] init];
    delegate.mtlDevice = mtl_dev;
    delegate.wakeSignal = &frame_sig;
    delegate.clock = &clock;
    delegate.stopFlag = &stop_requested;

    SCStream* stream = [[SCStream alloc] initWithFilter:filter configuration:sc_cfg delegate:delegate];
    NSError* add_err = nil;
    dispatch_queue_t cap_q = dispatch_queue_create("com.openframegen.capture", DISPATCH_QUEUE_SERIAL);
    if (![stream addStreamOutput:delegate type:SCStreamOutputTypeScreen sampleHandlerQueue:cap_q error:&add_err]) {
        std::string msg = add_err ? std::string([[add_err localizedDescription] UTF8String]) : "addStreamOutput failed";
        throw std::runtime_error(msg);
    }

    // Create click-through transparent NSWindow + CAMetalLayer asynchronously on the main
    // queue and wait interruptibly so windowWillClose: (_worker.join()) can never deadlock.
    struct OverlayAsyncState {
        std::mutex mu;
        NSWindow* overlay_win = nil;
        CAMetalLayer* metal_layer = nil;
        bool ready = false;
        bool cancelled = false;
        WakeSignal ready_sig;
    };
    auto ov_state = std::make_shared<OverlayAsyncState>();
    NSWindow* overlay_win = nil;
    CAMetalLayer* metal_layer = nil;
    BOOL overlay_visible = YES;

    struct ScopedOverlayWindowGuard {
        NSWindow* __strong* win = nullptr;
        ~ScopedOverlayWindowGuard() {
            if (win && *win && [NSApp isRunning]) {
                NSWindow* win_to_close = *win;
                *win = nil;
                dispatch_async(dispatch_get_main_queue(), ^{ [win_to_close close]; });
            }
        }
    } overlay_guard{&overlay_win};

    if ([NSApp isRunning]) {
        if (is_stop_signaled()) {
            stats.exit_reason = stop_exit_reason();
            return stats;
        }
        const MacWindowEntry target_copy = target;
        const bool allow_tearing = opts.allow_tearing;
        dispatch_async(dispatch_get_main_queue(), ^{
            {
                std::lock_guard<std::mutex> lk(ov_state->mu);
                if (ov_state->cancelled) {
                    ov_state->ready = true;
                    ov_state->ready_sig.signal();
                    return;
                }
            }
            const CGFloat screen_h = primary_screen_height();
            const NSRect frame = NSMakeRect(
                static_cast<CGFloat>(target_copy.x),
                screen_h - static_cast<CGFloat>(target_copy.y) - static_cast<CGFloat>(target_copy.height),
                static_cast<CGFloat>(target_copy.width),
                static_cast<CGFloat>(target_copy.height));
            NSWindow* win = [[NSWindow alloc] initWithContentRect:frame
                                                        styleMask:NSWindowStyleMaskBorderless
                                                          backing:NSBackingStoreBuffered
                                                            defer:NO];
            win.releasedWhenClosed = NO;
            win.opaque = NO;
            win.backgroundColor = [NSColor clearColor];
            win.hasShadow = NO;
            win.ignoresMouseEvents = YES;
            win.level = NSFloatingWindowLevel;
            win.sharingType = NSWindowSharingNone;
            win.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;

            NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
            view.wantsLayer = YES;
            CAMetalLayer* layer = [CAMetalLayer layer];
            layer.device = mtl_dev;
            layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
            layer.framebufferOnly = NO;
            layer.opaque = NO;
            view.layer = layer;
            win.contentView = view;
            layer.contentsScale = 1.0;
            layer.drawableSize = CGSizeMake(target_copy.width, target_copy.height);
            if ([layer respondsToSelector:@selector(setDisplaySyncEnabled:)]) {
                layer.displaySyncEnabled = !allow_tearing;
            }

            bool close_now = false;
            {
                std::lock_guard<std::mutex> lk(ov_state->mu);
                if (ov_state->cancelled) {
                    close_now = true;
                } else {
                    ov_state->overlay_win = win;
                    ov_state->metal_layer = layer;
                }
                ov_state->ready = true;
            }
            if (close_now) {
                [win close];
            } else {
                [win orderFrontRegardless];
            }
            ov_state->ready_sig.signal();
        });

        const uint64_t ov_deadline_us = clock.now_us() + 3000000ULL;
        const void* ov_wakes[3] = {stop_sig.native_handle(), ov_state->ready_sig.native_handle(), ctrl_wake};
        const uint32_t ov_wake_n = ctrl_wake ? 3u : 2u;
        bool stopped_during_ov = false;
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(ov_state->mu);
                if (ov_state->ready) {
                    overlay_win = ov_state->overlay_win;
                    metal_layer = ov_state->metal_layer;
                    break;
                }
            }
            if (is_stop_signaled()) {
                stopped_during_ov = true;
                break;
            }
            if (clock.now_us() >= ov_deadline_us) {
                break;
            }
            clock.sleep_until_us_interruptible(ov_deadline_us, ov_wakes, ov_wake_n);
        }
        if (stopped_during_ov || !overlay_win) {
            NSWindow* win_to_close = nil;
            {
                std::lock_guard<std::mutex> lk(ov_state->mu);
                ov_state->cancelled = true;
                win_to_close = ov_state->overlay_win;
                ov_state->overlay_win = nil;
                ov_state->metal_layer = nil;
            }
            if (win_to_close) {
                dispatch_async(dispatch_get_main_queue(), ^{ [win_to_close close]; });
            }
            if (stopped_during_ov) {
                stats.exit_reason = stop_exit_reason();
                return stats;
            }
        }
    }

    struct StartCapState {
        std::mutex mu;
        NSError* err = nil;
        bool done = false;
        WakeSignal sig;
    };
    auto start_state = std::make_shared<StartCapState>();
    [stream startCaptureWithCompletionHandler:^(NSError* error) {
        {
            std::lock_guard<std::mutex> lk(start_state->mu);
            start_state->err = error;
            start_state->done = true;
        }
        start_state->sig.signal();
    }];
    {
        const uint64_t start_deadline_us = clock.now_us() + 5000000ULL;
        const void* start_wakes[3] = {stop_sig.native_handle(), start_state->sig.native_handle(), ctrl_wake};
        const uint32_t start_wake_n = ctrl_wake ? 3u : 2u;
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(start_state->mu);
                if (start_state->done) break;
            }
            if (is_stop_signaled()) {
                if (overlay_win && [NSApp isRunning]) {
                    NSWindow* win_to_close = overlay_win;
                    overlay_win = nil;
                    dispatch_async(dispatch_get_main_queue(), ^{ [win_to_close close]; });
                }
                dispatch_semaphore_t cancel_sem = dispatch_semaphore_create(0);
                [stream stopCaptureWithCompletionHandler:^(NSError*) {
                    dispatch_semaphore_signal(cancel_sem);
                }];
                dispatch_semaphore_wait(cancel_sem, dispatch_time(DISPATCH_TIME_NOW, 1 * NSEC_PER_SEC));
                stats.exit_reason = stop_exit_reason();
                return stats;
            }
            if (clock.now_us() >= start_deadline_us) break;
            clock.sleep_until_us_interruptible(start_deadline_us, start_wakes, start_wake_n);
        }
    }
    NSError* start_err = nil;
    {
        std::lock_guard<std::mutex> lk(start_state->mu);
        start_err = start_state->err;
    }
    if (start_err) {
        if (overlay_win && [NSApp isRunning]) {
            NSWindow* win_to_close = overlay_win;
            overlay_win = nil;
            dispatch_async(dispatch_get_main_queue(), ^{ [win_to_close close]; });
        }
        throw std::runtime_error(std::string("ScreenCaptureKit start failed: ") + [[start_err localizedDescription] UTF8String]);
    }

    FramePacer pacer(cfg.rate);
    auto offscreen_out = interp.create_output_texture(target.width, target.height, true);
    std::vector<double> present_dts_ms, analysis_ms, warp_ms;
    std::string exit_reason = "completed";

    const uint64_t start_us = clock.now_us();
    uint64_t last_win_poll_us = start_us;
    int32_t cur_x = target.x;
    int32_t cur_y = target.y;
    uint32_t cur_w = target.width;
    uint32_t cur_h = target.height;
    bool paused_by_fg = false;
    bool has_prev_present = false;
    uint64_t prev_present_us = 0;
    double last_present_dt_ms = 0.0;

    const pid_t self_pid = getpid();
    const void* wakes[3] = {stop_sig.native_handle(), frame_sig.native_handle(), ctrl_wake};
    const uint32_t wake_n = ctrl_wake ? 3u : 2u;

    while (!stop_requested.load()) {
        if (g_sig_stop.load() || (controller && controller->stop_requested.load())) {
            exit_reason = g_sig_stop.load() ? "ctrl_c" : "stopped_by_user";
            break;
        }
        const uint64_t now_us = clock.now_us();
        if (opts.max_seconds > 0.0 &&
            static_cast<double>(now_us - start_us) >= opts.max_seconds * 1000000.0) {
            exit_reason = "max_seconds_elapsed";
            break;
        }

        if (now_us - last_win_poll_us >= 150000ULL) {
            last_win_poll_us = now_us;
            int32_t nx = cur_x, ny = cur_y;
            uint32_t nw = cur_w, nh = cur_h;
            if (!query_window_bounds_and_exists(opts.target_window_id, nx, ny, nw, nh)) {
                exit_reason = "target_window_closed";
                break;
            }
            if (nx != cur_x || ny != cur_y || nw != cur_w || nh != cur_h) {
                cur_x = nx; cur_y = ny; cur_w = nw; cur_h = nh;
                if (overlay_win && [NSApp isRunning]) {
                    NSWindow* win_ref = overlay_win;
                    CAMetalLayer* layer_ref = metal_layer;
                    dispatch_async(dispatch_get_main_queue(), ^{
                        const CGFloat screen_h = primary_screen_height();
                        const NSRect nf = NSMakeRect(
                            static_cast<CGFloat>(nx),
                            screen_h - static_cast<CGFloat>(ny) - static_cast<CGFloat>(nh),
                            static_cast<CGFloat>(nw),
                            static_cast<CGFloat>(nh));
                        [win_ref setFrame:nf display:NO];
                        if (layer_ref) {
                            layer_ref.contentsScale = 1.0;
                            layer_ref.drawableSize = CGSizeMake(nw, nh);
                        }
                    });
                }
            }
            if (!opts.no_foreground_gate && overlay_win && [NSApp isRunning]) {
                __block BOOL should_show = YES;
                NSRunningApplication* front = [[NSWorkspace sharedWorkspace] frontmostApplication];
                if (front) {
                    const pid_t fpid = front.processIdentifier;
                    if (fpid != target.pid && fpid != self_pid) {
                        should_show = NO;
                    }
                }
                if (should_show != overlay_visible) {
                    overlay_visible = should_show;
                    paused_by_fg = !should_show;
                    if (controller) controller->overlay_paused.store(paused_by_fg);
                    NSWindow* win_ref = overlay_win;
                    dispatch_async(dispatch_get_main_queue(), ^{
                        if (should_show) [win_ref orderFrontRegardless];
                        else [win_ref orderOut:nil];
                    });
                }
            }
        }

        clock.sleep_until_us_interruptible(now_us + 20000ULL, wakes, wake_n);
        frame_sig.reset();
        if (g_sig_stop.load() || (controller && controller->stop_requested.load())) {
            continue;
        }

        id<MTLTexture> tex = nil;
        uint32_t w = 0, h = 0;
        uint64_t arrival_us = 0;
        if (![delegate popLatestTexture:&tex width:&w height:&h arrivalUs:&arrival_us] || !tex) {
            continue;
        }
        if (paused_by_fg) {
            pacer.reset();
            interp.reset_temporal_state();
            has_prev_present = false;
            continue;
        }
        {
            if (w != interp.width() || h != interp.height()) {
                interp.initialize(w, h, true);
                offscreen_out = interp.create_output_texture(w, h, true);
                pacer.reset();
                has_prev_present = false;
                if (metal_layer && [NSApp isRunning]) {
                    CAMetalLayer* layer_ref = metal_layer;
                    dispatch_async(dispatch_get_main_queue(), ^{
                        layer_ref.contentsScale = 1.0;
                        layer_ref.drawableSize = CGSizeMake(w, h);
                    });
                }
            }
            interp.push_frame((__bridge void*)tex);
            ++stats.captured_frames;
            if (controller) controller->captured_frames.store(stats.captured_frames);
            if (opts.profile_gpu && interp.frame_count() >= 2) {
                analysis_ms.push_back(interp.last_timings().analysis_total_ms());
            }

            auto jobs = pacer.on_input_frame(arrival_us ? arrival_us : clock.now_us());
            if (controller) {
                controller->estimated_input_fps.store(pacer.estimated_input_fps());
                controller->effective_target_hz.store(
                    FramePacer::effective_target_fps(cfg.rate, pacer.estimated_input_fps()));
            }

            const double t_out_us = pacer.current_output_period_us();
            const uint64_t late_thresh_us = std::max<uint64_t>(2000ULL, static_cast<uint64_t>(0.75 * t_out_us));

            for (size_t idx = 0; idx < jobs.size(); ++idx) {
                if (stop_requested.load() || g_sig_stop.load() || (controller && controller->stop_requested.load())) {
                    break;
                }
                const auto& job = jobs[idx];
                const uint64_t pre_render_now = clock.now_us();
                if (!job.is_passthrough_only && pre_render_now > job.present_deadline_us + late_thresh_us &&
                    (idx + 1 < jobs.size() || pre_render_now > job.present_deadline_us + 2ULL * late_thresh_us)) {
                    ++stats.dropped_frames;
                    if (controller) controller->dropped_frames.store(stats.dropped_frames);
                    continue;
                }

                id<CAMetalDrawable> drawable = (metal_layer && overlay_visible) ? [metal_layer nextDrawable] : nil;
                const bool drawable_matches = drawable &&
                    drawable.texture.width == interp.width() &&
                    drawable.texture.height == interp.height();
                id<MTLTexture> target_tex = drawable_matches
                    ? drawable.texture
                    : (__bridge id<MTLTexture>)offscreen_out.get();
                interp.render_phase(job.alpha, (__bridge void*)target_tex);
                if (opts.profile_gpu && !job.is_passthrough_only && interp.frame_count() >= 2) {
                    warp_ms.push_back(interp.last_timings().pass4_warp_ms);
                }
                if (opts.show_fps_overlay) {
                    const double in_hz = pacer.estimated_input_fps();
                    const double out_hz = FramePacer::effective_target_fps(cfg.rate, in_hz);
                    const double dt_ms = has_prev_present ? last_present_dt_ms : (1000.0 / std::max(out_hz, 1.0));
                    char hud[64]{};
                    std::snprintf(hud, sizeof(hud), "OFG %d->%d FPS | Metal | %.1fms",
                        static_cast<int>(std::llround(in_hz)),
                        static_cast<int>(std::llround(out_hz)),
                        dt_ms);
                    interp.render_fps_overlay((__bridge void*)target_tex, hud);
                }

                clock.sleep_until_us_interruptible(job.present_deadline_us, wakes, wake_n);
                if (stop_requested.load() || g_sig_stop.load() || (controller && controller->stop_requested.load())) {
                    break;
                }

                if (drawable_matches) {
                    id<MTLCommandBuffer> pcmd = [mtl_queue commandBuffer];
                    [pcmd presentDrawable:drawable];
                    [pcmd commit];
                }

                const uint64_t pnow = clock.now_us();
                if (has_prev_present && pnow >= prev_present_us) {
                    double dt = static_cast<double>(pnow - prev_present_us) / 1000.0;
                    last_present_dt_ms = dt;
                    present_dts_ms.push_back(dt);
                    if (controller) controller->recent_present_dt_ms.store(dt);
                }
                prev_present_us = pnow;
                has_prev_present = true;
                ++stats.presented_frames;
                if (!job.is_passthrough_only) ++stats.synthesized_frames;
                if (controller) {
                    controller->presented_frames.store(stats.presented_frames);
                    controller->synthesized_frames.store(stats.synthesized_frames);
                }
            }
        }
    }

    dispatch_semaphore_t stop_sem = dispatch_semaphore_create(0);
    [stream stopCaptureWithCompletionHandler:^(NSError*) {
        dispatch_semaphore_signal(stop_sem);
    }];
    dispatch_semaphore_wait(stop_sem, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC));

    if (overlay_win && [NSApp isRunning]) {
        NSWindow* win_to_close = overlay_win;
        overlay_win = nil;
        dispatch_async(dispatch_get_main_queue(), ^{ [win_to_close close]; });
    }

    stats.effective_target_hz = FramePacer::effective_target_fps(cfg.rate, pacer.estimated_input_fps());
    stats.p50_present_dt_ms = percentile_vec(present_dts_ms, 0.50);
    stats.p95_present_dt_ms = percentile_vec(present_dts_ms, 0.95);
    stats.median_analysis_ms = median_vec(analysis_ms);
    stats.median_warp_ms = median_vec(warp_ms);
    stats.exit_reason = exit_reason;
    return stats;
}

} // namespace ofg
