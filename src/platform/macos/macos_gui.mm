#include "app/updater.h"
#include "app/user_settings.h"
#include "core/config.h"
#include "platform/macos/macos_platform.h"
#include "platform/macos/metal_interpolator.h"

#import <AppKit/AppKit.h>
#include <atomic>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef OFG_VERSION_STRING
#define OFG_VERSION_STRING "0.2.0"
#endif

@interface OFGMacAppController : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property (nonatomic, strong) NSWindow* window;
@property (nonatomic, strong) NSPopUpButton* windowPopup;
@property (nonatomic, strong) NSTextField* filterField;
@property (nonatomic, strong) NSPopUpButton* profilePopup;
@property (nonatomic, strong) NSPopUpButton* ratePopup;
@property (nonatomic, strong) NSPopUpButton* qualityPopup;
@property (nonatomic, strong) NSPopUpButton* adapterPopup;
@property (nonatomic, strong) NSButton* fpsOverlayChk;
@property (nonatomic, strong) NSButton* tearingChk;
@property (nonatomic, strong) NSButton* startBtn;
@property (nonatomic, strong) NSTextField* statusLabel;
@property (nonatomic, assign) BOOL selfTestMode;
@end

@implementation OFGMacAppController {
    ofg::UserSettings _settings;
    std::vector<ofg::WindowProfile> _profiles;
    std::vector<ofg::MacWindowEntry> _windows;
    ofg::MacLiveSessionController _ctrl;
    ofg::ShaderParamsConfig _activeShaderParams;
    bool _activeVrrClamp;
    std::thread _worker;
    std::atomic<bool> _running;
    std::atomic<uint64_t> _sessionGen;
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
    (void)notification;
    _settings = ofg::load_user_settings(ofg::default_settings_path());
    auto comm = ofg::load_community_profiles(ofg::default_community_profiles_dir());
    _profiles = ofg::merged_profiles(_settings, comm);

    const NSRect rect = NSMakeRect(0, 0, 520, 420);
    _window = [[NSWindow alloc] initWithContentRect:rect
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.title = [NSString stringWithFormat:@"OpenFrameGen v%s", OFG_VERSION_STRING];
    _window.delegate = self;
    [_window center];

    NSView* root = _window.contentView;
    auto add_label = ^(NSString* text, CGFloat x, CGFloat y, CGFloat w) {
        NSTextField* lbl = [NSTextField labelWithString:text];
        lbl.frame = NSMakeRect(x, y, w, 20);
        [root addSubview:lbl];
        return lbl;
    };

    add_label(@"Target Window:", 20, 370, 120);
    _windowPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(145, 366, 265, 26) pullsDown:NO];
    [root addSubview:_windowPopup];
    NSButton* refreshBtn = [NSButton buttonWithTitle:@"Refresh" target:self action:@selector(onRefreshWindows:)];
    refreshBtn.frame = NSMakeRect(420, 366, 80, 26);
    [root addSubview:refreshBtn];

    add_label(@"Title Match:", 20, 332, 120);
    _filterField = [[NSTextField alloc] initWithFrame:NSMakeRect(145, 330, 355, 24)];
    _filterField.placeholderString = @"Substring or app name";
    _filterField.stringValue = [NSString stringWithUTF8String:_settings.window_filter.c_str()];
    [root addSubview:_filterField];

    add_label(@"Profile:", 20, 294, 120);
    _profilePopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(145, 290, 355, 26) pullsDown:NO];
    [_profilePopup addItemWithTitle:@"(None)"];
    for (const auto& p : _profiles) {
        NSString* title = [NSString stringWithFormat:@"%s%s", p.is_community ? "[Community] " : "", p.name.c_str()];
        [_profilePopup addItemWithTitle:title];
    }
    _profilePopup.target = self;
    _profilePopup.action = @selector(onSelectProfile:);
    [root addSubview:_profilePopup];

    add_label(@"Target Rate:", 20, 254, 120);
    _ratePopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(145, 250, 160, 26) pullsDown:NO];
    [_ratePopup addItemsWithTitles:@[@"Auto (Display Hz)", @"120", @"144", @"165", @"240", @"2x", @"3x"]];
    [root addSubview:_ratePopup];

    add_label(@"Quality:", 320, 254, 60);
    _qualityPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(380, 250, 120, 26) pullsDown:NO];
    [_qualityPopup addItemsWithTitles:@[@"Auto", @"Quality", @"Balanced", @"Performance"]];
    [root addSubview:_qualityPopup];

    add_label(@"Metal GPU:", 20, 214, 120);
    _adapterPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(145, 210, 355, 26) pullsDown:NO];
    [_adapterPopup addItemWithTitle:@"Auto"];
    for (const auto& ad : ofg::enumerate_metal_adapters()) {
        [_adapterPopup addItemWithTitle:[NSString stringWithFormat:@"[%d] %s", ad.index, ad.name.c_str()]];
    }
    [root addSubview:_adapterPopup];

    _fpsOverlayChk = [NSButton checkboxWithTitle:@"Show FPS HUD" target:nil action:nil];
    _fpsOverlayChk.frame = NSMakeRect(145, 174, 140, 22);
    _fpsOverlayChk.state = _settings.show_fps_overlay ? NSControlStateValueOn : NSControlStateValueOff;
    [root addSubview:_fpsOverlayChk];

    _tearingChk = [NSButton checkboxWithTitle:@"Low-Latency Unsynced" target:nil action:nil];
    _tearingChk.frame = NSMakeRect(300, 174, 190, 22);
    _tearingChk.state = _settings.allow_tearing ? NSControlStateValueOn : NSControlStateValueOff;
    [root addSubview:_tearingChk];

    _startBtn = [NSButton buttonWithTitle:@"Start Frame Generation" target:self action:@selector(onToggleStart:)];
    _startBtn.frame = NSMakeRect(20, 118, 240, 34);
    _startBtn.bezelStyle = NSBezelStyleRounded;
    [root addSubview:_startBtn];

    NSButton* checkBtn = [NSButton buttonWithTitle:@"System Check" target:self action:@selector(onSystemCheck:)];
    checkBtn.frame = NSMakeRect(275, 118, 110, 34);
    [root addSubview:checkBtn];

    NSButton* updBtn = [NSButton buttonWithTitle:@"Updates" target:self action:@selector(onCheckUpdates:)];
    updBtn.frame = NSMakeRect(395, 118, 105, 34);
    [root addSubview:updBtn];

    _statusLabel = [NSTextField wrappingLabelWithString:@"Ready (Metal compute)"];
    _statusLabel.frame = NSMakeRect(20, 24, 480, 80);
    [root addSubview:_statusLabel];

    _activeShaderParams = ofg::resolve_shader_params(_settings.hud_strength, _settings.shader_params);
    _activeVrrClamp = _settings.vrr_clamp;

    if (!_selfTestMode) {
        [self onRefreshWindows:nil];
        [_window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    } else {
        [_window orderOut:nil];
        [NSApp terminate:nil];
    }
}

- (void)onRefreshWindows:(id)sender {
    (void)sender;
    [_windowPopup removeAllItems];
    _windows = ofg::enumerate_macos_windows();
    if (_windows.empty()) {
        [_windowPopup addItemWithTitle:@"(No capturable windows)"];
        return;
    }
    for (const auto& w : _windows) {
        NSString* item = [NSString stringWithFormat:@"%s (%ux%u) [%s]", w.title.c_str(), w.width, w.height, w.exe_name.c_str()];
        [_windowPopup addItemWithTitle:item];
    }
}

- (void)onSelectProfile:(id)sender {
    (void)sender;
    NSInteger idx = [_profilePopup indexOfSelectedItem] - 1;
    if (idx >= 0 && static_cast<size_t>(idx) < _profiles.size()) {
        const auto& p = _profiles[static_cast<size_t>(idx)];
        _filterField.stringValue = [NSString stringWithUTF8String:p.window_filter.c_str()];
        _fpsOverlayChk.state = p.show_fps_overlay ? NSControlStateValueOn : NSControlStateValueOff;
        _tearingChk.state = p.allow_tearing ? NSControlStateValueOn : NSControlStateValueOff;
        _activeShaderParams = ofg::resolve_shader_params(p.hud_strength, p.shader_params);
        _activeVrrClamp = p.vrr_clamp;

        NSString* rateStr = [NSString stringWithUTF8String:p.target_fps_mode.c_str()];
        NSInteger rateIdx = [_ratePopup indexOfItemWithTitle:rateStr];
        if (rateIdx < 0 && (p.target_fps_mode == "auto" || p.target_fps_mode == "Auto")) {
            rateIdx = 0;
        }
        if (rateIdx >= 0) [_ratePopup selectItemAtIndex:rateIdx];

        for (NSInteger i = 0; i < _qualityPopup.numberOfItems; ++i) {
            NSString* item = [_qualityPopup itemTitleAtIndex:i];
            if (item && [item caseInsensitiveCompare:[NSString stringWithUTF8String:p.quality.c_str()]] == NSOrderedSame) {
                [_qualityPopup selectItemAtIndex:i];
                break;
            }
        }
    } else {
        _activeShaderParams = ofg::resolve_shader_params(_settings.hud_strength, _settings.shader_params);
        _activeVrrClamp = _settings.vrr_clamp;
    }
}

- (void)onToggleStart:(id)sender {
    (void)sender;
    if (_running.load()) {
        _ctrl.request_stop();
        _statusLabel.stringValue = @"Stopping...";
        return;
    }
    uint32_t target_id = 0;
    const char* filt_cstr = [_filterField.stringValue UTF8String];
    const std::string filt = filt_cstr ? filt_cstr : "";
    if (!filt.empty()) {
        ofg::MacWindowEntry m{};
        if (ofg::find_macos_window_by_query(filt, m)) target_id = m.window_id;
    } else {
        NSInteger sel = [_windowPopup indexOfSelectedItem];
        if (sel >= 0 && static_cast<size_t>(sel) < _windows.size()) {
            target_id = _windows[static_cast<size_t>(sel)].window_id;
        }
    }
    if (target_id == 0) {
        _statusLabel.stringValue = @"Select a window or enter a title filter first.";
        return;
    }

    ofg::MacLiveSessionOptions opts{};
    opts.target_window_id = target_id;
    opts.show_fps_overlay = (_fpsOverlayChk.state == NSControlStateValueOn);
    opts.allow_tearing = (_tearingChk.state == NSControlStateValueOn);
    opts.app_cfg.rate.vrr_ceiling_clamp = _activeVrrClamp;
    opts.app_cfg.shader = _activeShaderParams;
    const char* rate_cstr = [_ratePopup.titleOfSelectedItem UTF8String];
    if (rate_cstr) {
        ofg::parse_target_fps_mode(rate_cstr, opts.app_cfg.rate);
    }
    const char* q_cstr = [_qualityPopup.titleOfSelectedItem UTF8String];
    if (q_cstr) {
        ofg::parse_quality_preset(q_cstr, opts.app_cfg.quality);
    }
    const NSInteger ad_idx = [_adapterPopup indexOfSelectedItem];
    if (ad_idx > 0) {
        opts.app_cfg.adapter_index = static_cast<int>(ad_idx - 1);
    }

    _ctrl.reset();
    _running.store(true);
    const uint64_t gen = _sessionGen.fetch_add(1) + 1;
    _startBtn.title = @"Stop Frame Generation";
    _statusLabel.stringValue = @"Running Metal frame generation...";

    if (_worker.joinable()) _worker.join();
    _worker = std::thread([self, opts, gen]() {
        std::string msg;
        try {
            const auto st = ofg::run_macos_live_session(opts, &_ctrl);
            std::ostringstream oss;
            oss << "Stopped (" << st.exit_reason << ") | Captured: " << st.captured_frames
                << " | Presented: " << st.presented_frames;
            msg = oss.str();
        } catch (const std::exception& ex) {
            msg = std::string("Error: ") + ex.what();
        }
        _running.store(false);
        dispatch_async(dispatch_get_main_queue(), ^{
            if (gen != _sessionGen.load()) {
                return;
            }
            _startBtn.title = @"Start Frame Generation";
            _statusLabel.stringValue = [NSString stringWithUTF8String:msg.c_str()];
        });
    });
}

- (void)onSystemCheck:(id)sender {
    (void)sender;
    _statusLabel.stringValue = @"Running Metal system check...";
    ofg::MacSystemCheckOptions opts{};
    opts.app_cfg.rate.auto_display_hz = true;
    const NSInteger ad_idx = [_adapterPopup indexOfSelectedItem];
    if (ad_idx > 0) {
        opts.app_cfg.adapter_index = static_cast<int>(ad_idx - 1);
    }
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        const auto rep = ofg::run_macos_system_check(opts);
        std::ostringstream oss;
        oss << ofg::macos_verdict_label(rep.overall) << " | " << rep.gpu_name
            << " (" << rep.display_width << "x" << rep.display_height << " @ " << rep.display_hz << " Hz)\n"
            << rep.pipeline_note << " (" << rep.cycle_ms << " ms @ " << rep.probe_width << "x" << rep.probe_height << ")";
        const std::string msg = oss.str();
        dispatch_async(dispatch_get_main_queue(), ^{
            _statusLabel.stringValue = [NSString stringWithUTF8String:msg.c_str()];
        });
    });
}

- (void)onCheckUpdates:(id)sender {
    (void)sender;
    _statusLabel.stringValue = @"Checking GitHub Releases...";
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        const auto res = ofg::check_for_updates(OFG_VERSION_STRING);
        std::string msg;
        if (!res.success) msg = "Update check failed: " + res.error;
        else if (!res.update_available) msg = "Up to date (v" + res.current_version + ").";
        else msg = "Update available: v" + res.latest_version + " -> " + res.release_url;
        dispatch_async(dispatch_get_main_queue(), ^{
            _statusLabel.stringValue = [NSString stringWithUTF8String:msg.c_str()];
            if (res.success && res.update_available) {
                NSAlert* alert = [[NSAlert alloc] init];
                alert.messageText = [NSString stringWithFormat:@"OpenFrameGen v%s Available", res.latest_version.c_str()];
                alert.informativeText = [NSString stringWithFormat:@"Current version: v%s\nDownload, SHA-256 verify, and install the update now?", res.current_version.c_str()];
                [alert addButtonWithTitle:@"Update Now"];
                [alert addButtonWithTitle:@"Open Releases"];
                [alert addButtonWithTitle:@"Cancel"];
                const NSModalResponse resp = [alert runModal];
                if (resp == NSAlertFirstButtonReturn) {
                    const auto apply = ofg::download_and_apply_update(res, true);
                    if (apply.launched) {
                        _statusLabel.stringValue = [NSString stringWithUTF8String:apply.message.c_str()];
                        _ctrl.request_stop();
                        if (_worker.joinable()) _worker.join();
                        [NSApp terminate:nil];
                    } else {
                        _statusLabel.stringValue = [NSString stringWithUTF8String:apply.error.c_str()];
                    }
                } else if (resp == NSAlertSecondButtonReturn) {
                    NSURL* url = [NSURL URLWithString:[NSString stringWithUTF8String:res.release_url.c_str()]];
                    if (url) [[NSWorkspace sharedWorkspace] openURL:url];
                }
            }
        });
    });
}

- (void)windowWillClose:(NSNotification*)notification {
    (void)notification;
    _ctrl.request_stop();
    if (_worker.joinable()) _worker.join();
    [NSApp terminate:nil];
}

- (void)applicationWillTerminate:(NSNotification*)notification {
    (void)notification;
    _ctrl.request_stop();
    if (_worker.joinable()) _worker.join();
}

@end

int main(int argc, char** argv) {
    BOOL self_test = NO;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--self-test-gui") self_test = YES;
    }

    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:self_test ? NSApplicationActivationPolicyProhibited : NSApplicationActivationPolicyRegular];
        OFGMacAppController* ctrl = [[OFGMacAppController alloc] init];
        ctrl.selfTestMode = self_test;
        [NSApp setDelegate:ctrl];
        [NSApp run];
    }
    return 0;
}
