#include "gui/test_window.h"

#include "app/live_session.h"
#include "app/system_check.h"
#include "app/test_viewport.h"
#include "app/window_finder.h"
#include "core/config.h"

#include <commctrl.h>

#include <atomic>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ofg_gui {

namespace {

constexpr UINT kWmCheckDone = WM_APP + 10;
constexpr UINT kWmTestSessionEnded = WM_APP + 11;
constexpr UINT kWmViewportClosed = WM_APP + 12;
constexpr UINT kWmToggleBypass = WM_APP + 13;
constexpr UINT kWmFullscreenSync = WM_APP + 14;
constexpr UINT_PTR kTimerTestPoll = 101;

constexpr int kIdModeBasic = 3001;
constexpr int kIdModeAdv = 3002;
constexpr int kIdRunCheck = 3003;
constexpr int kIdChkDisplay = 3004;
constexpr int kIdChkGpu = 3005;
constexpr int kIdChkCpu = 3006;
constexpr int kIdChkResult = 3007;

constexpr int kIdSrcFpsCombo = 3010;
constexpr int kIdTgtFpsCombo = 3011;
constexpr int kIdSceneCombo = 3012;
constexpr int kIdTestVrrChk = 3013;
constexpr int kIdTestTearingChk = 3014;
constexpr int kIdTestFpsHudChk = 3015;
constexpr int kIdTestFullscreenChk = 3016;
constexpr int kIdTestBypassChk = 3017;
constexpr int kIdTestLiveLbl = 3018;

constexpr int kIdHudCombo = 3020;
constexpr int kIdCutsChk = 3021;
constexpr int kIdTestQualityCombo = 3022;
constexpr int kIdSldOcc = 3023;
constexpr int kIdSldHudDiff = 3024;
constexpr int kIdSldHudEdge = 3025;
constexpr int kIdSldCutMad = 3026;
constexpr int kIdSldCutHist = 3027;
constexpr int kIdValOcc = 3028;
constexpr int kIdValHudDiff = 3029;
constexpr int kIdValHudEdge = 3030;
constexpr int kIdValCutMad = 3031;
constexpr int kIdValCutHist = 3032;
constexpr int kIdTuneReset = 3033;
constexpr int kIdTuneApply = 3034;
constexpr int kIdSldMinScore = 3035;
constexpr int kIdValMinScore = 3036;
constexpr int kIdNeuralChk = 3037;

constexpr int kIdTestStartStop = 3040;
constexpr int kIdTestClose = 3041;

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

struct LayoutItem {
    HWND hwnd = nullptr;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int font_kind = 0; // 0=ui, 1=bold, 2=title, 3=small
    bool adv_only = false;
};

} // namespace

struct TestWindow::Impl {
    HWND owner = nullptr;
    HWND hwnd = nullptr;
    HINSTANCE hinst = nullptr;
    HICON app_icon = nullptr;
    bool self_test_mode = false;
    bool advanced_mode = false;
    ApplyCallback on_apply;

    ThemePalette theme{};
    HBRUSH brush_canvas = nullptr;
    HBRUSH brush_card = nullptr;
    HBRUSH brush_input = nullptr;
    HBRUSH brush_pill = nullptr;
    UINT current_dpi = 96;
    HFONT ui_font = nullptr;
    HFONT bold_font = nullptr;
    HFONT title_font = nullptr;
    HFONT small_font = nullptr;

    std::vector<LayoutItem> items;
    std::vector<HWND> adv_controls;
    std::unordered_map<int, bool> toggle_states;
    int hovered_ctrl_id = 0;

    HWND btn_mode_basic = nullptr;
    HWND btn_mode_adv = nullptr;
    HWND lbl_chk_display = nullptr;
    HWND lbl_chk_gpu = nullptr;
    HWND lbl_chk_cpu = nullptr;
    HWND lbl_chk_result = nullptr;
    HWND btn_run_check = nullptr;

    HWND cmb_src_fps = nullptr;
    HWND cmb_tgt_fps = nullptr;
    HWND cmb_scene = nullptr;
    HWND chk_vrr = nullptr;
    HWND chk_tearing = nullptr;
    HWND chk_fps_hud = nullptr;
    HWND chk_fullscreen = nullptr;
    HWND chk_bypass = nullptr;
    HWND lbl_live = nullptr;

    HWND cmb_hud = nullptr;
    HWND chk_cuts = nullptr;
    HWND chk_neural = nullptr;
    HWND cmb_quality = nullptr;
    HWND sld_occ = nullptr;
    HWND sld_hud_diff = nullptr;
    HWND sld_hud_edge = nullptr;
    HWND sld_cut_mad = nullptr;
    HWND sld_cut_hist = nullptr;
    HWND val_occ = nullptr;
    HWND val_hud_diff = nullptr;
    HWND val_hud_edge = nullptr;
    HWND val_cut_mad = nullptr;
    HWND val_cut_hist = nullptr;
    HWND sld_min_score = nullptr;
    HWND val_min_score = nullptr;
    HWND btn_tune_reset = nullptr;
    HWND btn_tune_apply = nullptr;

    HWND btn_start_stop = nullptr;
    HWND btn_close = nullptr;

    ofg::UserSettings base_settings{};
    ofg::ShaderParamsConfig shader_cfg{};

    std::atomic<bool> check_running{false};
    std::thread check_thread;
    ofg::SystemCheckReport last_check{};
    bool has_check_report = false;
    std::wstring check_status_override;

    ofg::TestViewport viewport;
    ofg::LiveSessionController controller;
    std::thread session_thread;
    std::atomic<bool> test_running{false};
    uint32_t session_gen = 0;
    std::wstring test_error;
    std::wstring notice_msg;
    bool suppress_events = false;

    int S(int px) const { return scaled_for_dpi(current_dpi, px); }

    bool get_toggle(int id) const {
        auto it = toggle_states.find(id);
        return it != toggle_states.end() && it->second;
    }

    void set_toggle(int id, HWND ctrl, bool v) {
        toggle_states[id] = v;
        if (ctrl) InvalidateRect(ctrl, nullptr, FALSE);
    }

    void refresh_brushes() {
        if (brush_canvas) DeleteObject(brush_canvas);
        if (brush_card) DeleteObject(brush_card);
        if (brush_input) DeleteObject(brush_input);
        if (brush_pill) DeleteObject(brush_pill);
        brush_canvas = CreateSolidBrush(theme.bg_canvas);
        brush_card = CreateSolidBrush(theme.bg_card);
        brush_input = CreateSolidBrush(theme.bg_input);
        brush_pill = CreateSolidBrush(theme.pill_bg);
    }

    void apply_theme() {
        theme = make_palette(query_system_prefers_dark());
        refresh_brushes();
        if (!hwnd) return;
        allow_dark_mode_for_window(hwnd, theme.dark);
        BOOL dark_val = theme.dark ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_val, sizeof(dark_val));
        DWORD corner_pref = 2;
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner_pref, sizeof(corner_pref));
        COLORREF dwm_border = theme.border_card;
        DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &dwm_border, sizeof(dwm_border));

        const wchar_t* cfd_theme = theme.dark ? L"DarkMode_CFD" : L"Explorer";
        const wchar_t* exp_theme = theme.dark ? L"DarkMode_Explorer" : L"Explorer";
        for (HWND cmb : {cmb_src_fps, cmb_tgt_fps, cmb_scene, cmb_hud, cmb_quality}) {
            if (!cmb) continue;
            allow_dark_mode_for_window(cmb, theme.dark);
            SetWindowTheme(cmb, cfd_theme, nullptr);
            SendMessageW(cmb, WM_THEMECHANGED, 0, 0);
            COMBOBOXINFO cbi{sizeof(cbi)};
            if (GetComboBoxInfo(cmb, &cbi)) {
                if (cbi.hwndItem && cbi.hwndItem != cmb) {
                    allow_dark_mode_for_window(cbi.hwndItem, theme.dark);
                    SetWindowTheme(cbi.hwndItem, exp_theme, nullptr);
                }
                if (cbi.hwndList) {
                    allow_dark_mode_for_window(cbi.hwndList, theme.dark);
                    SetWindowTheme(cbi.hwndList, exp_theme, nullptr);
                }
            }
        }
        InvalidateRect(hwnd, nullptr, TRUE);
    }

    void update_slider_labels() {
        auto fmt = [](float v, int prec) {
            std::wostringstream oss;
            oss << std::fixed << std::setprecision(prec) << v;
            return oss.str();
        };
        const bool hud_off = (shader_cfg.hud_diff_thresh <= 0.0f && shader_cfg.hud_edge_thresh >= 900.0f);
        if (val_occ) SetWindowTextW(val_occ, fmt(shader_cfg.occ_thresh, 2).c_str());
        if (val_hud_diff) SetWindowTextW(val_hud_diff, fmt(shader_cfg.hud_diff_thresh, 3).c_str());
        if (val_hud_edge) SetWindowTextW(val_hud_edge, hud_off ? L"Off" : fmt(shader_cfg.hud_edge_thresh, 2).c_str());
        if (val_cut_mad) SetWindowTextW(val_cut_mad, fmt(shader_cfg.cut_mad_thresh, 2).c_str());
        if (val_cut_hist) SetWindowTextW(val_cut_hist, fmt(shader_cfg.cut_hist_thresh, 2).c_str());
        if (val_min_score) SetWindowTextW(val_min_score, shader_cfg.min_frame_score <= 0.0f ? L"Off" : fmt(shader_cfg.min_frame_score, 0).c_str());
    }

    // The network corrects NVIDIA's motion, so it does nothing without it. The setting itself is kept.
    void update_neural_toggle() {
        set_toggle(kIdNeuralChk, chk_neural, shader_cfg.neural);
        if (!chk_neural) return;
        const wchar_t* text = L"Neural Motion (experimental)";
        bool usable = true;
        if (base_settings.backend == "hlsl") {
            text = L"Neural Motion (needs the NVOFA engine)";
            usable = false;
        } else if (!check_running.load() && has_check_report && !last_check.nvof_available) {
            text = L"Neural Motion (needs NVIDIA optical flow)";
            usable = false;
        }
        SetWindowTextW(chk_neural, text);
        EnableWindow(chk_neural, usable);
        InvalidateRect(chk_neural, nullptr, FALSE);
    }

    void set_sliders_from_shader_cfg() {
        update_neural_toggle();
        suppress_events = true;
        auto clamp_pos = [](int v, int lo, int hi) { return std::clamp(v, lo, hi); };
        if (sld_occ) SendMessageW(sld_occ, TBM_SETPOS, TRUE, clamp_pos(static_cast<int>(std::lround(shader_cfg.occ_thresh * 10.0f)), 5, 80));
        if (sld_hud_diff) SendMessageW(sld_hud_diff, TBM_SETPOS, TRUE, clamp_pos(static_cast<int>(std::lround(shader_cfg.hud_diff_thresh * 500.0f)), 0, 30));
        if (sld_hud_edge) SendMessageW(sld_hud_edge, TBM_SETPOS, TRUE, clamp_pos(static_cast<int>(std::lround(shader_cfg.hud_edge_thresh * 100.0f)), 2, 30));
        if (sld_cut_mad) SendMessageW(sld_cut_mad, TBM_SETPOS, TRUE, clamp_pos(static_cast<int>(std::lround(shader_cfg.cut_mad_thresh * 100.0f)), 8, 50));
        if (sld_cut_hist) SendMessageW(sld_cut_hist, TBM_SETPOS, TRUE, clamp_pos(static_cast<int>(std::lround(shader_cfg.cut_hist_thresh * 50.0f)), 10, 45));
        if (sld_min_score) SendMessageW(sld_min_score, TBM_SETPOS, TRUE, clamp_pos(static_cast<int>(std::lround(shader_cfg.min_frame_score)), 0, 95));
        suppress_events = false;
        update_slider_labels();
    }

    void read_slider_to_shader_cfg(HWND src) {
        if (src == sld_occ) {
            shader_cfg.occ_thresh = static_cast<float>(SendMessageW(sld_occ, TBM_GETPOS, 0, 0)) / 10.0f;
        } else if (src == sld_hud_diff) {
            shader_cfg.hud_diff_thresh = static_cast<float>(SendMessageW(sld_hud_diff, TBM_GETPOS, 0, 0)) / 500.0f;
        } else if (src == sld_hud_edge) {
            shader_cfg.hud_edge_thresh = static_cast<float>(SendMessageW(sld_hud_edge, TBM_GETPOS, 0, 0)) / 100.0f;
        } else if (src == sld_cut_mad) {
            shader_cfg.cut_mad_thresh = static_cast<float>(SendMessageW(sld_cut_mad, TBM_GETPOS, 0, 0)) / 100.0f;
        } else if (src == sld_cut_hist) {
            shader_cfg.cut_hist_thresh = static_cast<float>(SendMessageW(sld_cut_hist, TBM_GETPOS, 0, 0)) / 50.0f;
        } else if (src == sld_min_score) {
            shader_cfg.min_frame_score = static_cast<float>(SendMessageW(sld_min_score, TBM_GETPOS, 0, 0));
        }
        update_slider_labels();
    }

    void relayout(UINT dpi) {
        current_dpi = dpi > 0 ? dpi : 96;
        HFONT new_ui = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        HFONT new_bold = CreateFontW(-S(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        HFONT new_title = CreateFontW(-S(17), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        HFONT new_small = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

        for (auto& it : items) {
            if (!it.hwnd) continue;
            HFONT f = new_ui;
            if (it.font_kind == 1) f = new_bold;
            else if (it.font_kind == 2) f = new_title;
            else if (it.font_kind == 3) f = new_small;
            SendMessageW(it.hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            int y_pos = it.y;
            if (it.hwnd == btn_start_stop || it.hwnd == btn_close) {
                y_pos = advanced_mode ? 640 : 384;
            }
            MoveWindow(it.hwnd, S(it.x), S(y_pos), S(it.w), S(it.h), TRUE);
        }

        if (ui_font) DeleteObject(ui_font);
        if (bold_font) DeleteObject(bold_font);
        if (title_font) DeleteObject(title_font);
        if (small_font) DeleteObject(small_font);
        ui_font = new_ui;
        bold_font = new_bold;
        title_font = new_title;
        small_font = new_small;
    }

    void apply_mode_layout() {
        for (HWND c : adv_controls) {
            if (c) ShowWindow(c, advanced_mode ? SW_SHOW : SW_HIDE);
        }
        const int action_y = advanced_mode ? 640 : 384;
        if (btn_start_stop) MoveWindow(btn_start_stop, S(16), S(action_y), S(256), S(34), TRUE);
        if (btn_close) MoveWindow(btn_close, S(282), S(action_y), S(122), S(34), TRUE);

        const int cw = S(420);
        const int ch = S(advanced_mode ? 684 : 428);
        RECT adj{0, 0, cw, ch};
        const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
        AdjustWindowRectExForDpi(&adj, style, FALSE, 0, current_dpi);
        const int win_w = adj.right - adj.left;
        const int win_h = adj.bottom - adj.top;

        RECT cur_rc{};
        GetWindowRect(hwnd, &cur_rc);
        int nx = cur_rc.left;
        int ny = cur_rc.top;
        UINT swp_flags = SWP_NOZORDER | SWP_NOACTIVATE;
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(mon, &mi)) {
            if (ny + win_h > mi.rcWork.bottom) {
                ny = std::max<int>(mi.rcWork.top, mi.rcWork.bottom - win_h);
            }
            if (nx + win_w > mi.rcWork.right) {
                nx = std::max<int>(mi.rcWork.left, mi.rcWork.right - win_w);
            }
            swp_flags = SWP_NOZORDER | SWP_NOACTIVATE;
        } else {
            swp_flags |= SWP_NOMOVE;
        }
        SetWindowPos(hwnd, nullptr, nx, ny, win_w, win_h, swp_flags);

        InvalidateRect(btn_mode_basic, nullptr, FALSE);
        InvalidateRect(btn_mode_adv, nullptr, FALSE);
        InvalidateRect(hwnd, nullptr, TRUE);
    }

    ofg::TestViewportConfig build_viewport_config() const {
        ofg::TestViewportConfig vc{};
        LRESULT src_sel = SendMessageW(cmb_src_fps, CB_GETCURSEL, 0, 0);
        switch (src_sel) {
        case 0: vc.source_fps = 30.0; break;
        case 1: vc.source_fps = 40.0; break;
        case 2: vc.source_fps = 48.0; break;
        case 4: vc.source_fps = 72.0; break;
        case 5: vc.source_fps = 45.0; vc.cycle_fps = true; break;
        default: vc.source_fps = 60.0; break;
        }
        LRESULT sc_sel = SendMessageW(cmb_scene, CB_GETCURSEL, 0, 0);
        if (sc_sel >= 0 && sc_sel <= 3) {
            vc.scene = static_cast<ofg::TestSceneKind>(sc_sel);
        }
        LRESULT hud_sel = SendMessageW(cmb_hud, CB_GETCURSEL, 0, 0);
        if (hud_sel >= 0 && hud_sel <= 5) {
            vc.hud = static_cast<ofg::TestHudKind>(hud_sel);
        }
        vc.simulate_cuts = get_toggle(kIdCutsChk);
        vc.borderless_fullscreen = get_toggle(kIdTestFullscreenChk);
        if (!base_settings.adapter.empty() && base_settings.adapter != "auto") {
            vc.adapter_filter = base_settings.adapter;
        }

        // Place viewport adjacent to Test & Tune without overlapping on small or high-DPI screens
        RECT work{};
        HMONITOR mon = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
                            : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(mon, &mi)) {
            work = mi.rcWork;
        } else {
            work = {0, 0, 1920, 1080};
        }
        RECT self_rc{};
        if (hwnd && GetWindowRect(hwnd, &self_rc)) {
            const int gap = S(12);
            const int pref_w = S(960);
            const int pref_h = S(600);
            const int right_avail = work.right - self_rc.right - gap * 2;
            const int left_avail = self_rc.left - work.left - gap * 2;

            int vx = self_rc.right + gap;
            int vw = std::min<int>(pref_w, std::max<int>(S(360), right_avail));
            if (right_avail < S(480) && left_avail >= S(480)) {
                vw = std::min<int>(pref_w, left_avail);
                vx = self_rc.left - gap - vw;
            } else if (right_avail < S(480) && (work.right - work.left) >= (self_rc.right - self_rc.left) + S(480) + gap * 3) {
                const int self_w = self_rc.right - self_rc.left;
                const int self_h = self_rc.bottom - self_rc.top;
                const int new_sx = work.left + gap;
                SetWindowPos(hwnd, nullptr, new_sx, self_rc.top, self_w, self_h, SWP_NOZORDER | SWP_NOACTIVATE);
                vx = new_sx + self_w + gap;
                vw = std::min<int>(pref_w, work.right - vx - gap);
            }
            const int vy = std::max<int>(work.top + gap, std::min<int>(self_rc.top, work.bottom - S(360) - gap));
            const int vh = std::min<int>(pref_h, std::max<int>(S(360), work.bottom - vy - gap));
            vc.windowed_bounds = {vx, vy, vx + vw, vy + vh};
        }

        HWND notify_hwnd = hwnd;
        vc.on_closed = [notify_hwnd]() {
            if (notify_hwnd && IsWindow(notify_hwnd)) {
                PostMessageW(notify_hwnd, kWmViewportClosed, 0, 0);
            }
        };
        vc.on_toggle_bypass = [notify_hwnd]() {
            if (notify_hwnd && IsWindow(notify_hwnd)) {
                PostMessageW(notify_hwnd, kWmToggleBypass, 0, 0);
            }
        };
        vc.on_fullscreen_changed = [notify_hwnd](bool fs) {
            if (notify_hwnd && IsWindow(notify_hwnd)) {
                PostMessageW(notify_hwnd, kWmFullscreenSync, fs ? 1 : 0, 0);
            }
        };
        return vc;
    }

    std::string read_target_fps_str() const {
        if (!cmb_tgt_fps) {
            return base_settings.target_fps_mode.empty() ? std::string("auto") : base_settings.target_fps_mode;
        }
        LRESULT sel = SendMessageW(cmb_tgt_fps, CB_GETCURSEL, 0, 0);
        if (sel == CB_ERR) {
            return base_settings.target_fps_mode.empty() ? std::string("auto") : base_settings.target_fps_mode;
        }
        LRESULT len = SendMessageW(cmb_tgt_fps, CB_GETLBTEXTLEN, static_cast<WPARAM>(sel), 0);
        if (len <= 0) {
            return "auto";
        }
        std::wstring text(static_cast<size_t>(len) + 1, L'\0');
        LRESULT got = SendMessageW(cmb_tgt_fps, CB_GETLBTEXT, static_cast<WPARAM>(sel), reinterpret_cast<LPARAM>(text.data()));
        if (got <= 0) {
            return "auto";
        }
        text.resize(static_cast<size_t>(got));
        std::string val = wide_to_utf8(text);
        const size_t paren = val.find(" (");
        if (paren != std::string::npos) {
            val = val.substr(0, paren);
        }
        while (!val.empty() && val.back() == ' ') {
            val.pop_back();
        }
        if (_stricmp(val.c_str(), "auto") == 0) {
            return "auto";
        }
        return val;
    }

    void apply_current_settings() {
        ofg::UserSettings next = base_settings;
        next.target_fps_mode = read_target_fps_str();
        next.quality = read_quality_str();
        next.vrr_clamp = get_toggle(kIdTestVrrChk);
        next.allow_tearing = get_toggle(kIdTestTearingChk);
        next.show_fps_overlay = get_toggle(kIdTestFpsHudChk);
        ofg::apply_shader_params_to_settings(next, shader_cfg);
        base_settings = next;
        if (on_apply) {
            on_apply(next);
        }
        notice_msg = L"Applied tuned settings to main configuration.";
        update_live_label();
    }

    std::string read_quality_str() const {
        LRESULT sel = SendMessageW(cmb_quality, CB_GETCURSEL, 0, 0);
        switch (sel) {
        case 1: return "quality";
        case 2: return "balanced";
        case 3: return "performance";
        default: return "auto";
        }
    }

    ofg::LiveSessionOptions build_test_session_opts(HWND target_hwnd) const {
        ofg::LiveSessionOptions opts{};
        opts.target_hwnd = target_hwnd;
        opts.capture_mode = ofg::CaptureMode::Wgc;
        opts.allow_tearing = get_toggle(kIdTestTearingChk);
        opts.show_fps_overlay = get_toggle(kIdTestFpsHudChk);
        opts.no_foreground_gate = !get_toggle(kIdTestFullscreenChk);
        opts.profile_gpu = true;
        opts.install_console_handler = false;
        opts.register_panic_hotkey = false;

        opts.app_cfg.rate.vrr_ceiling_clamp = get_toggle(kIdTestVrrChk);
        ofg::parse_target_fps_mode(read_target_fps_str(), opts.app_cfg.rate);
        if (base_settings.backend == "nvof") opts.app_cfg.backend = ofg::BackendKind::NvOf;
        else if (base_settings.backend == "hlsl") opts.app_cfg.backend = ofg::BackendKind::Hlsl;
        else opts.app_cfg.backend = ofg::BackendKind::Auto;
        ofg::parse_quality_preset(read_quality_str(), opts.app_cfg.quality);
        if (!base_settings.adapter.empty() && base_settings.adapter != "auto") {
            opts.app_cfg.adapter_filter = base_settings.adapter;
        }
        opts.app_cfg.shader = shader_cfg;
        return opts;
    }

    void start_live_attachment(HWND vp_hwnd) {
        if (!vp_hwnd || !IsWindow(vp_hwnd)) return;
        if (session_thread.joinable()) {
            controller.request_stop();
            session_thread.join();
        }
        const uint32_t gen = ++session_gen;
        test_error.clear();
        controller.reset();
        controller.bypass_interpolation.store(get_toggle(kIdTestBypassChk));
        controller.no_foreground_gate.store(!get_toggle(kIdTestFullscreenChk));
        controller.set_shader_params(shader_cfg);
        test_running.store(true);

        const ofg::LiveSessionOptions opts = build_test_session_opts(vp_hwnd);
        HWND self_hwnd = hwnd;
        session_thread = std::thread([this, opts, self_hwnd, gen]() {
            try {
                ofg::run_live_session(opts, &controller);
            } catch (const std::exception& ex) {
                test_error = L"Test session error: " + utf8_to_wide(ex.what());
            } catch (...) {
                test_error = L"Test session failed";
            }
            if (self_hwnd && IsWindow(self_hwnd)) {
                PostMessageW(self_hwnd, kWmTestSessionEnded, static_cast<WPARAM>(gen), 0);
            }
        });
    }

    void start_test() {
        notice_msg.clear();
        test_error.clear();
        if (!viewport.is_running()) {
            const auto vc = build_viewport_config();
            if (!viewport.start(vc)) {
                test_error = L"Failed to open D3D11 test viewport.";
                update_live_label();
                return;
            }
        }
        start_live_attachment(viewport.hwnd());
        SetWindowTextW(btn_start_stop, L"Stop Test Viewport");
        InvalidateRect(btn_start_stop, nullptr, FALSE);
        update_live_label();
    }

    void stop_test() {
        ++session_gen;
        controller.request_stop();
        if (session_thread.joinable()) {
            session_thread.join();
        }
        test_running.store(false);
        viewport.stop();
        if (btn_start_stop) {
            SetWindowTextW(btn_start_stop, L"Start Test Viewport");
            InvalidateRect(btn_start_stop, nullptr, FALSE);
        }
        update_live_label();
    }

    void restart_attachment_only() {
        if (!test_running.load() || !viewport.is_running()) return;
        start_live_attachment(viewport.hwnd());
    }

    void start_compatibility_check(bool run_pipeline_probe) {
        if (check_running.load()) return;
        if (check_thread.joinable()) check_thread.join();
        check_running.store(true);
        if (btn_run_check) {
            EnableWindow(btn_run_check, FALSE);
            InvalidateRect(btn_run_check, nullptr, FALSE);
        }
        if (lbl_chk_result) {
            SetWindowTextW(lbl_chk_result, run_pipeline_probe ? L"Testing GPU pipeline..." : L"Checking hardware...");
        }

        ofg::SystemCheckOptions opts{};
        opts.reference_hwnd = hwnd;
        opts.run_pipeline_probe = run_pipeline_probe;
        opts.app_cfg.force_warp = self_test_mode;
        if (base_settings.backend == "nvof") opts.app_cfg.backend = ofg::BackendKind::NvOf;
        else if (base_settings.backend == "hlsl") opts.app_cfg.backend = ofg::BackendKind::Hlsl;
        ofg::parse_quality_preset(read_quality_str(), opts.app_cfg.quality);
        ofg::parse_target_fps_mode(read_target_fps_str(), opts.app_cfg.rate);
        if (!base_settings.adapter.empty() && base_settings.adapter != "auto") {
            opts.app_cfg.adapter_filter = base_settings.adapter;
        }
        opts.app_cfg.shader = shader_cfg;

        HWND self_hwnd = hwnd;
        check_thread = std::thread([this, opts, self_hwnd]() {
            ofg::SystemCheckReport rep = ofg::run_system_compatibility_check(opts);
            last_check = rep;
            has_check_report = true;
            check_running.store(false);
            if (self_hwnd && IsWindow(self_hwnd)) {
                PostMessageW(self_hwnd, kWmCheckDone, 0, 0);
            }
        });
    }

    void apply_check_report_to_ui() {
        if (btn_run_check) {
            EnableWindow(btn_run_check, TRUE);
            InvalidateRect(btn_run_check, nullptr, FALSE);
        }
        if (!has_check_report) return;
        const auto& r = last_check;

        std::wostringstream doss;
        doss << L"Display: " << utf8_to_wide(r.display_name)
             << L" \u00B7 " << r.display_width << L"x" << r.display_height
             << L" @ " << static_cast<int>(std::llround(r.display_hz)) << L" Hz"
             << (r.allow_tearing_supported ? L" \u00B7 VRR Ready" : L" \u00B7 Standard DWM");
        if (lbl_chk_display) SetWindowTextW(lbl_chk_display, doss.str().c_str());

        std::wostringstream goss;
        goss << L"GPU: " << utf8_to_wide(r.gpu_name)
             << L" \u00B7 " << (r.nvof_available ? L"NVOFA + HLSL" : L"HLSL Compute")
             << (r.wgc_supported ? L" \u00B7 WGC" : L" \u00B7 DXGI");
        if (lbl_chk_gpu) SetWindowTextW(lbl_chk_gpu, goss.str().c_str());
        update_neural_toggle();

        std::wostringstream coss;
        coss << L"CPU: " << utf8_to_wide(r.cpu_name)
             << L" (" << r.logical_cores << L"T) \u00B7 Timer "
             << std::fixed << std::setprecision(2) << r.timer_jitter_ms << L" ms";
        if (lbl_chk_cpu) SetWindowTextW(lbl_chk_cpu, coss.str().c_str());

        std::wostringstream ross;
        ross << utf8_to_wide(ofg::verdict_label(r.overall)) << L" \u00B7 ";
        if (r.pipeline_tested) {
            ross << std::fixed << std::setprecision(2) << r.cycle_ms
                 << L" ms/cycle (budget " << r.frame_budget_ms << L" ms) \u00B7 "
                 << utf8_to_wide(r.pipeline_note);
        } else {
            ross << utf8_to_wide(r.display_note);
        }
        if (lbl_chk_result) SetWindowTextW(lbl_chk_result, ross.str().c_str());
    }

    void update_live_label() {
        if (!lbl_live) return;
        if (!test_error.empty()) {
            SetWindowTextW(lbl_live, test_error.c_str());
            return;
        }
        if (!notice_msg.empty()) {
            SetWindowTextW(lbl_live, notice_msg.c_str());
            return;
        }
        if (test_running.load() && viewport.is_running()) {
            double src_fps = viewport.measured_source_fps();
            if (src_fps <= 1.0) src_fps = viewport.active_target_source_fps();
            const double dt_ms = controller.recent_present_dt_ms.load();
            const double out_fps = (dt_ms > 0.1) ? (1000.0 / dt_ms) : controller.effective_target_hz.load();
            const double gpu_ms = controller.recent_gpu_ms.load();
            const uint64_t drops = controller.dropped_frames.load();
            const bool bypass = controller.bypass_interpolation.load();

            std::wostringstream oss;
            oss << std::fixed << std::setprecision(1)
                << L"Src " << src_fps << L" FPS -> Out " << out_fps << L" FPS ("
                << std::setprecision(2) << dt_ms << L" ms)\n"
                << (bypass ? L"BYPASS \u00B7 Passthrough" : (utf8_to_wide(controller.active_backend()) + L" \u00B7 GPU " + [&]() {
                       std::wostringstream g;
                       g << std::fixed << std::setprecision(2) << gpu_ms << L" ms";
                       return g.str();
                   }()))
                << L" \u00B7 Drop " << drops;
            const double score = controller.frame_score.load();
            const uint64_t scored = controller.scored_frames.load();
            if (!bypass && score >= 0.0 && scored > 0) {
                oss << L" \u00B7 Score " << std::setprecision(0) << score;
                if (shader_cfg.min_frame_score > 0.0f) {
                    oss << L" (" << 100.0 * static_cast<double>(controller.repeated_frames.load()) / static_cast<double>(scored) << L"% rep.)";
                }
            }
            SetWindowTextW(lbl_live, oss.str().c_str());
        } else {
            SetWindowTextW(lbl_live, L"Ready \u00B7 Start the test viewport to check motion and pacing.");
        }
    }
};

namespace {

LRESULT CALLBACK test_btn_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref_data) {
    auto* impl = reinterpret_cast<TestWindow::Impl*>(ref_data);
    if (msg == WM_MOUSEMOVE) {
        const int id = GetDlgCtrlID(hwnd);
        if (impl && impl->hovered_ctrl_id != id) {
            impl->hovered_ctrl_id = id;
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    } else if (msg == WM_MOUSELEAVE) {
        if (impl && impl->hovered_ctrl_id == GetDlgCtrlID(hwnd)) {
            impl->hovered_ctrl_id = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, test_btn_subclass_proc, uid);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK test_combo_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref_data) {
    auto* impl = reinterpret_cast<TestWindow::Impl*>(ref_data);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, test_combo_subclass_proc, uid);
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    LRESULT lr = DefSubclassProc(hwnd, msg, wp, lp);
    if (msg == WM_PAINT && impl) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        if (rc.right > 4 && rc.bottom > 4) {
            HDC hdc = GetDC(hwnd);
            if (hdc) {
                const bool enabled = IsWindowEnabled(hwnd) != FALSE;
                const bool focused = (GetFocus() == hwnd);
                COLORREF border_col = focused ? impl->theme.btn_pri_bg : impl->theme.border_input;
                if (!enabled) border_col = impl->theme.border_card;
                if (impl->theme.dark) {
                    COMBOBOXINFO cbi{sizeof(cbi)};
                    if (GetComboBoxInfo(hwnd, &cbi) &&
                        cbi.rcButton.right > cbi.rcButton.left &&
                        cbi.rcButton.bottom > cbi.rcButton.top) {
                        RECT btn_rc = cbi.rcButton;
                        btn_rc.left = std::max<LONG>(2, btn_rc.left);
                        btn_rc.top = 2;
                        btn_rc.right = std::min<LONG>(rc.right - 2, btn_rc.right);
                        btn_rc.bottom = rc.bottom - 2;
                        HBRUSH b = CreateSolidBrush(enabled ? impl->theme.btn_sec_bg : impl->theme.bg_card);
                        FillRect(hdc, &btn_rc, b);
                        DeleteObject(b);

                        Gdiplus::Graphics g(hdc);
                        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                        const float cx = 0.5f * static_cast<float>(btn_rc.left + btn_rc.right);
                        const float cy = 0.5f * static_cast<float>(btn_rc.top + btn_rc.bottom);
                        const float d = static_cast<float>(impl->S(3));
                        Gdiplus::Pen p(gp_color(enabled ? impl->theme.text_primary : impl->theme.text_muted), 1.4f);
                        Gdiplus::PointF pts[3] = {{cx - d, cy - d * 0.45f}, {cx, cy + d * 0.55f}, {cx + d, cy - d * 0.45f}};
                        g.DrawLines(&p, pts, 3);
                    }
                }
                HPEN outer_pen = CreatePen(PS_SOLID, 1, impl->theme.bg_card);
                HPEN inner_pen = CreatePen(PS_SOLID, 1, border_col);
                HGDIOBJ ob = SelectObject(hdc, GetStockObject(HOLLOW_BRUSH));
                HGDIOBJ op = SelectObject(hdc, outer_pen);
                Rectangle(hdc, 0, 0, rc.right, rc.bottom);
                SelectObject(hdc, inner_pen);
                Rectangle(hdc, 1, 1, rc.right - 1, rc.bottom - 1);
                SelectObject(hdc, op);
                SelectObject(hdc, ob);
                DeleteObject(outer_pen);
                DeleteObject(inner_pen);
                ReleaseDC(hwnd, hdc);
            }
        }
    }
    return lr;
}

void draw_test_button(const TestWindow::Impl* impl, const DRAWITEMSTRUCT* dis) {
    const int id = static_cast<int>(dis->CtlID);
    const RECT rc = dis->rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    HDC mem = CreateCompatibleDC(dis->hDC);
    HBITMAP bmp = CreateCompatibleBitmap(dis->hDC, w, h);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    const bool hovered = (!disabled && impl->hovered_ctrl_id == id);

    COLORREF parent_bg = (id == kIdTestStartStop || id == kIdTestClose || id == kIdModeBasic || id == kIdModeAdv)
        ? impl->theme.bg_canvas
        : impl->theme.bg_card;
    HBRUSH pbr = CreateSolidBrush(parent_bg);
    RECT local_rc{0, 0, w, h};
    FillRect(mem, &local_rc, pbr);
    DeleteObject(pbr);

    Gdiplus::Graphics g(mem);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    const float radius = static_cast<float>(impl->S(6));
    bool is_primary = (id == kIdTestStartStop);
    bool is_active_tab = (id == kIdModeBasic && !impl->advanced_mode) || (id == kIdModeAdv && impl->advanced_mode);

    COLORREF fill = impl->theme.btn_sec_bg;
    COLORREF border = impl->theme.btn_sec_border;
    COLORREF text_col = impl->theme.text_primary;

    if (is_primary) {
        if (impl->test_running.load()) {
            fill = pressed ? impl->theme.btn_stop_press : (hovered ? impl->theme.btn_stop_hover : impl->theme.btn_stop_bg);
        } else {
            fill = pressed ? impl->theme.btn_pri_press : (hovered ? impl->theme.btn_pri_hover : impl->theme.btn_pri_bg);
        }
        border = fill;
        text_col = RGB(255, 255, 255);
    } else if (is_active_tab) {
        fill = impl->theme.btn_pri_bg;
        border = fill;
        text_col = RGB(255, 255, 255);
    } else if (disabled) {
        fill = impl->theme.dark ? RGB(36, 39, 46) : RGB(246, 247, 249);
        border = impl->theme.border_card;
        text_col = impl->theme.text_muted;
    } else {
        fill = pressed ? impl->theme.btn_sec_press : (hovered ? impl->theme.btn_sec_hover : impl->theme.btn_sec_bg);
    }

    fill_rounded_rect(g, 0.5f, 0.5f, static_cast<float>(w) - 1.5f, static_cast<float>(h) - 1.5f, radius, fill, border, 1.0f);
    if ((dis->itemState & ODS_FOCUS) != 0) {
        COLORREF focus_col = (is_primary || is_active_tab) ? RGB(220, 238, 255) : impl->theme.btn_pri_bg;
        Gdiplus::GraphicsPath fpath;
        add_rounded_rect(fpath, 2.5f, 2.5f, static_cast<float>(w) - 5.5f, static_cast<float>(h) - 5.5f, std::max(2.0f, radius - 1.5f));
        Gdiplus::Pen fpen(gp_color(focus_col, 180), 1.0f);
        g.DrawPath(&fpen, &fpath);
    }

    std::wstring label = get_control_text(dis->hwndItem);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, text_col);
    HFONT use_font = (is_primary || is_active_tab) ? impl->bold_font : impl->ui_font;
    HGDIOBJ old_font = SelectObject(mem, use_font);
    DrawTextW(mem, label.c_str(), static_cast<int>(label.size()), &local_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(mem, old_font);

    BitBlt(dis->hDC, rc.left, rc.top, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void draw_test_toggle(const TestWindow::Impl* impl, const DRAWITEMSTRUCT* dis) {
    const int id = static_cast<int>(dis->CtlID);
    const RECT rc = dis->rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    HDC mem = CreateCompatibleDC(dis->hDC);
    HBITMAP bmp = CreateCompatibleBitmap(dis->hDC, w, h);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    RECT local_rc{0, 0, w, h};
    HBRUSH cbr = CreateSolidBrush(impl->theme.bg_card);
    FillRect(mem, &local_rc, cbr);
    DeleteObject(cbr);

    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool checked = impl->get_toggle(id) && !disabled;
    const bool hovered = (impl->hovered_ctrl_id == id) && !disabled;

    Gdiplus::Graphics g(mem);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    const float track_w = static_cast<float>(impl->S(32));
    const float track_h = static_cast<float>(impl->S(17));
    const float track_x = 1.0f;
    const float track_y = (static_cast<float>(h) - track_h) * 0.5f;
    COLORREF track_fill = checked ? impl->theme.btn_pri_bg : impl->theme.toggle_off_bg;
    COLORREF track_border = checked ? impl->theme.btn_pri_bg : impl->theme.toggle_off_border;
    if (hovered && !checked) track_border = impl->theme.text_muted;
    fill_rounded_rect(g, track_x, track_y, track_w, track_h, track_h * 0.5f, track_fill, track_border, 1.2f);

    const float pad = static_cast<float>(impl->S(3));
    const float thumb_d = track_h - pad * 2.0f;
    const float thumb_x = checked ? (track_x + track_w - pad - thumb_d) : (track_x + pad);
    const float thumb_y = track_y + pad;
    COLORREF thumb_col = (checked || impl->theme.dark) ? RGB(255, 255, 255) : RGB(95, 104, 120);
    Gdiplus::SolidBrush thumb_br(gp_color(thumb_col));
    g.FillEllipse(&thumb_br, thumb_x, thumb_y, thumb_d, thumb_d);

    std::wstring label = get_control_text(dis->hwndItem);
    RECT txt_rc = local_rc;
    txt_rc.left = static_cast<LONG>(track_w) + impl->S(8);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, disabled ? impl->theme.text_muted : impl->theme.text_primary);
    HGDIOBJ old_font = SelectObject(mem, impl->ui_font);
    DrawTextW(mem, label.c_str(), static_cast<int>(label.size()), &txt_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(mem, old_font);

    if ((dis->itemState & ODS_FOCUS) != 0) {
        DrawFocusRect(mem, &local_rc);
    }

    BitBlt(dis->hDC, rc.left, rc.top, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void paint_test_surface(const TestWindow::Impl* impl, HDC hdc, const RECT& client) {
    const int cw = client.right - client.left;
    const int ch = client.bottom - client.top;
    if (cw <= 0 || ch <= 0) return;

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    FillRect(mem, &client, impl->brush_canvas);

    Gdiplus::Graphics g(mem);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    auto F = [&](int px) { return static_cast<float>(impl->S(px)); };
    auto I = [&](int px) { return impl->S(px); };

    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, impl->theme.text_primary);
    HGDIOBJ old_f = SelectObject(mem, impl->title_font);
    RECT title_rc{I(18), I(10), I(236), I(38)};
    DrawTextW(mem, L"Test & Tune", -1, &title_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Card 1: System Check
    fill_rounded_rect(g, F(16), F(46), F(388), F(134), F(8), impl->theme.bg_card, impl->theme.border_card, 1.0f);
    SelectObject(mem, impl->bold_font);
    RECT c1_hdr{I(28), I(52), I(270), I(74)};
    DrawTextW(mem, L"System Check", -1, &c1_hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Card 2: Interpolation Test
    fill_rounded_rect(g, F(16), F(188), F(388), F(188), F(8), impl->theme.bg_card, impl->theme.border_card, 1.0f);
    RECT c2_hdr{I(28), I(194), I(320), I(216)};
    DrawTextW(mem, L"Interpolation Test", -1, &c2_hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Card 3: Ghosting & HUD Tuning (Advanced)
    if (impl->advanced_mode) {
        fill_rounded_rect(g, F(16), F(384), F(388), F(248), F(8), impl->theme.bg_card, impl->theme.border_card, 1.0f);
        RECT c3_hdr{I(28), I(390), I(340), I(412)};
        DrawTextW(mem, L"Ghosting & HUD Tuning", -1, &c3_hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    SelectObject(mem, old_f);
    BitBlt(hdc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK test_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* impl = reinterpret_cast<TestWindow::Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        impl = static_cast<TestWindow::Impl*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(impl));
        impl->hwnd = hwnd;
        impl->current_dpi = GetDpiForWindow(hwnd);
        if (impl->current_dpi == 0) impl->current_dpi = 96;

        impl->ui_font = CreateFontW(-impl->S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        impl->bold_font = CreateFontW(-impl->S(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        impl->title_font = CreateFontW(-impl->S(17), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        impl->small_font = CreateFontW(-impl->S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

        auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id, int fk = 0, bool adv = false) {
            HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | (adv ? 0u : WS_VISIBLE) | style,
                impl->S(x), impl->S(y), impl->S(w), impl->S(h), hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), impl->hinst, nullptr);
            HFONT f = (fk == 1) ? impl->bold_font : ((fk == 2) ? impl->title_font : ((fk == 3) ? impl->small_font : impl->ui_font));
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            impl->items.push_back(LayoutItem{c, x, y, w, h, fk, adv});
            if (adv) impl->adv_controls.push_back(c);
            return c;
        };

        auto mk_btn = [&](const wchar_t* txt, int x, int y, int w, int h, int id, int fk = 0, bool adv = false) {
            HWND b = mk(L"BUTTON", txt, BS_OWNERDRAW | WS_TABSTOP, x, y, w, h, id, fk, adv);
            SetWindowSubclass(b, test_btn_subclass_proc, 1, reinterpret_cast<DWORD_PTR>(impl));
            return b;
        };

        auto mk_cmb = [&](int x, int y, int w, int h, int id, bool adv = false) {
            HWND c = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x, y, w, h, id, 0, adv);
            SetWindowSubclass(c, test_combo_subclass_proc, 2, reinterpret_cast<DWORD_PTR>(impl));
            return c;
        };

        auto mk_sld = [&](int x, int y, int w, int h, int id, int lo, int hi) {
            HWND s = mk(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, x, y, w, h, id, 0, true);
            SendMessageW(s, TBM_SETRANGE, TRUE, MAKELPARAM(lo, hi));
            return s;
        };

        // Top mode toggle
        impl->btn_mode_basic = mk_btn(L"Basic", 250, 11, 72, 26, kIdModeBasic, 1);
        impl->btn_mode_adv = mk_btn(L"Advanced", 328, 11, 76, 26, kIdModeAdv, 0);

        // Card 1: System Check
        impl->btn_run_check = mk_btn(L"Run Check", 290, 52, 102, 24, kIdRunCheck);
        impl->lbl_chk_display = mk(L"STATIC", L"Display: checking...", SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX, 28, 80, 364, 18, kIdChkDisplay, 3);
        impl->lbl_chk_gpu = mk(L"STATIC", L"GPU: checking...", SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX, 28, 98, 364, 18, kIdChkGpu, 3);
        impl->lbl_chk_cpu = mk(L"STATIC", L"CPU: checking...", SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX, 28, 116, 364, 18, kIdChkCpu, 3);
        impl->lbl_chk_result = mk(L"STATIC", L"Click Run Check to measure GPU cycle time.", SS_LEFT | SS_NOPREFIX, 28, 136, 364, 36, kIdChkResult, 3);

        // Card 2: Interpolation Test
        mk(L"STATIC", L"Source FPS:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 28, 222, 78, 24, 0);
        impl->cmb_src_fps = mk_cmb(110, 222, 114, 180, kIdSrcFpsCombo);
        for (const wchar_t* s : {L"30 FPS", L"40 FPS", L"48 FPS", L"60 FPS", L"72 FPS", L"Cycle (30-60)"}) {
            SendMessageW(impl->cmb_src_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
        }
        SendMessageW(impl->cmb_src_fps, CB_SETCURSEL, 3, 0);

        mk(L"STATIC", L"Target:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 232, 222, 48, 24, 0);
        impl->cmb_tgt_fps = mk_cmb(282, 222, 110, 180, kIdTgtFpsCombo);
        for (const wchar_t* t : {L"Auto", L"120", L"144", L"165", L"240", L"2x", L"3x", L"4x"}) {
            SendMessageW(impl->cmb_tgt_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t));
        }

        mk(L"STATIC", L"Scene:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 28, 252, 78, 24, 0);
        impl->cmb_scene = mk_cmb(110, 252, 282, 160, kIdSceneCombo);
        for (const wchar_t* sc : {L"Motion Grid (2D)", L"Parallax Scroller (2D)", L"Orbital Ring (3D)", L"Corridor Pan (3D)"}) {
            SendMessageW(impl->cmb_scene, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(sc));
        }
        SendMessageW(impl->cmb_scene, CB_SETCURSEL, 2, 0);

        impl->chk_vrr = mk_btn(L"VRR Clamp", 28, 282, 116, 22, kIdTestVrrChk);
        impl->chk_tearing = mk_btn(L"Allow Tearing", 152, 282, 126, 22, kIdTestTearingChk);
        impl->chk_fps_hud = mk_btn(L"FPS HUD", 286, 282, 106, 22, kIdTestFpsHudChk);
        impl->chk_fullscreen = mk_btn(L"Borderless Fullscreen", 28, 308, 178, 22, kIdTestFullscreenChk);
        impl->chk_bypass = mk_btn(L"Bypass Frame Gen (F9)", 214, 308, 178, 22, kIdTestBypassChk);

        impl->lbl_live = mk(L"STATIC", L"Ready \u00B7 Start the test viewport to check motion and pacing.", SS_LEFT | SS_NOPREFIX, 28, 334, 364, 36, kIdTestLiveLbl, 3);

        // Card 3: Ghosting & HUD Tuning (Advanced)
        mk(L"STATIC", L"HUD Overlay:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 28, 414, 86, 24, 0, 0, true);
        impl->cmb_hud = mk_cmb(118, 414, 274, 180, kIdHudCombo, true);
        for (const wchar_t* h : {
                 L"None",
                 L"Shooter \u2014 Static HUD",
                 L"Action RPG \u2014 Mixed HUD",
                 L"Open-World \u2014 Dynamic HUD",
                 L"Platformer \u2014 1px Pixel HUD",
                 L"MOBA \u2014 Dense Ability Bar"}) {
            SendMessageW(impl->cmb_hud, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(h));
        }
        SendMessageW(impl->cmb_hud, CB_SETCURSEL, 1, 0);

        impl->chk_cuts = mk_btn(L"Simulate Scene Cuts", 28, 441, 184, 22, kIdCutsChk, 0, true);
        impl->cmb_quality = mk_cmb(220, 440, 172, 140, kIdTestQualityCombo, true);
        for (const wchar_t* q : {L"Quality: Auto", L"Quality: High", L"Quality: Balanced", L"Quality: Performance"}) {
            SendMessageW(impl->cmb_quality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(q));
        }

        mk(L"STATIC", L"Disocclusion", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 28, 465, 92, 18, 0, 3, true);
        impl->sld_occ = mk_sld(122, 465, 212, 18, kIdSldOcc, 5, 80);
        impl->val_occ = mk(L"STATIC", L"3.00", SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX, 340, 465, 52, 18, kIdValOcc, 3, true);

        mk(L"STATIC", L"HUD Diff", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 28, 483, 92, 18, 0, 3, true);
        impl->sld_hud_diff = mk_sld(122, 483, 212, 18, kIdSldHudDiff, 0, 30);
        impl->val_hud_diff = mk(L"STATIC", L"0.015", SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX, 340, 483, 52, 18, kIdValHudDiff, 3, true);

        mk(L"STATIC", L"HUD Edge", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 28, 501, 92, 18, 0, 3, true);
        impl->sld_hud_edge = mk_sld(122, 501, 212, 18, kIdSldHudEdge, 2, 30);
        impl->val_hud_edge = mk(L"STATIC", L"0.12", SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX, 340, 501, 52, 18, kIdValHudEdge, 3, true);

        mk(L"STATIC", L"Cut MAD", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 28, 519, 92, 18, 0, 3, true);
        impl->sld_cut_mad = mk_sld(122, 519, 212, 18, kIdSldCutMad, 8, 50);
        impl->val_cut_mad = mk(L"STATIC", L"0.22", SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX, 340, 519, 52, 18, kIdValCutMad, 3, true);

        mk(L"STATIC", L"Cut Hist", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 28, 537, 92, 18, 0, 3, true);
        impl->sld_cut_hist = mk_sld(122, 537, 212, 18, kIdSldCutHist, 10, 45);
        impl->val_cut_hist = mk(L"STATIC", L"0.55", SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX, 340, 537, 52, 18, kIdValCutHist, 3, true);

        mk(L"STATIC", L"Min. Score", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 28, 555, 92, 18, 0, 3, true);
        impl->sld_min_score = mk_sld(122, 555, 212, 18, kIdSldMinScore, 0, 95);
        impl->val_min_score = mk(L"STATIC", L"Off", SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX, 340, 555, 52, 18, kIdValMinScore, 3, true);

        impl->chk_neural = mk_btn(L"Neural Motion (experimental)", 28, 576, 364, 20, kIdNeuralChk, 0, true);

        impl->btn_tune_reset = mk_btn(L"Reset Defaults", 28, 600, 124, 24, kIdTuneReset, 0, true);
        impl->btn_tune_apply = mk_btn(L"Apply to Main Settings", 160, 600, 232, 24, kIdTuneApply, 0, true);

        // Action row
        impl->btn_start_stop = mk_btn(L"Start Test Viewport", 16, 384, 256, 34, kIdTestStartStop, 1);
        impl->btn_close = mk_btn(L"Close", 282, 384, 122, 34, kIdTestClose);

        impl->apply_theme();
        impl->set_sliders_from_shader_cfg();
        impl->apply_mode_layout();

        if (!impl->self_test_mode) {
            SetTimer(hwnd, kTimerTestPoll, 250, nullptr);
            impl->start_compatibility_check(false);
        } else {
            impl->start_compatibility_check(false);
        }
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (impl) {
            RECT client{};
            GetClientRect(hwnd, &client);
            paint_test_surface(impl, hdc, client);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_DRAWITEM: {
        if (!impl) break;
        const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        if (dis && dis->CtlType == ODT_BUTTON) {
            const int id = static_cast<int>(dis->CtlID);
            if (id == kIdTestVrrChk || id == kIdTestTearingChk || id == kIdTestFpsHudChk ||
                id == kIdTestFullscreenChk || id == kIdTestBypassChk || id == kIdCutsChk || id == kIdNeuralChk) {
                draw_test_toggle(impl, dis);
            } else {
                draw_test_button(impl, dis);
            }
            return TRUE;
        }
        break;
    }

    case WM_CTLCOLORSTATIC: {
        if (!impl) break;
        HDC hdc = reinterpret_cast<HDC>(wp);
        HWND ctrl = reinterpret_cast<HWND>(lp);
        const int id = GetDlgCtrlID(ctrl);
        SetBkMode(hdc, TRANSPARENT);
        if (id == kIdChkDisplay || id == kIdChkGpu || id == kIdChkCpu ||
            id == kIdValOcc || id == kIdValHudDiff || id == kIdValHudEdge ||
            id == kIdValCutMad || id == kIdValCutHist) {
            SetTextColor(hdc, impl->theme.text_muted);
        } else if (id == kIdChkResult && impl->has_check_report) {
            if (impl->last_check.overall == ofg::CheckVerdict::Fail) {
                SetTextColor(hdc, impl->theme.status_error);
            } else if (impl->last_check.overall == ofg::CheckVerdict::Warn) {
                SetTextColor(hdc, impl->theme.status_armed);
            } else {
                SetTextColor(hdc, impl->theme.status_active);
            }
        } else if (id == kIdTestLiveLbl && !impl->test_error.empty()) {
            SetTextColor(hdc, impl->theme.status_error);
        } else {
            SetTextColor(hdc, impl->theme.text_primary);
        }
        SetBkColor(hdc, impl->theme.bg_card);
        return reinterpret_cast<INT_PTR>(impl->brush_card);
    }

    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLOREDIT: {
        if (!impl) break;
        HDC hdc = reinterpret_cast<HDC>(wp);
        SetTextColor(hdc, impl->theme.text_primary);
        SetBkColor(hdc, impl->theme.bg_input);
        return reinterpret_cast<INT_PTR>(impl->brush_input);
    }

    case WM_HSCROLL: {
        if (!impl || impl->suppress_events) break;
        HWND src = reinterpret_cast<HWND>(lp);
        if (src == impl->sld_occ || src == impl->sld_hud_diff || src == impl->sld_hud_edge ||
            src == impl->sld_cut_mad || src == impl->sld_cut_hist || src == impl->sld_min_score) {
            impl->read_slider_to_shader_cfg(src);
            impl->notice_msg.clear();
            if (impl->test_running.load()) {
                impl->controller.set_shader_params(impl->shader_cfg);
            }
        }
        return 0;
    }

    case WM_COMMAND: {
        if (!impl) break;
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);

        if (id == kIdModeBasic && code == BN_CLICKED) {
            impl->advanced_mode = false;
            impl->apply_mode_layout();
        } else if (id == kIdModeAdv && code == BN_CLICKED) {
            impl->advanced_mode = true;
            impl->apply_mode_layout();
        } else if (id == kIdRunCheck && code == BN_CLICKED) {
            impl->start_compatibility_check(true);
        } else if (id == kIdTestStartStop && code == BN_CLICKED) {
            if (impl->test_running.load()) {
                impl->stop_test();
            } else {
                impl->start_test();
            }
        } else if (id == kIdTestClose && code == BN_CLICKED) {
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
        } else if (id == kIdTuneReset && code == BN_CLICKED) {
            const bool had_neural = impl->shader_cfg.neural;
            impl->shader_cfg = ofg::ShaderParamsConfig{};
            impl->set_sliders_from_shader_cfg();
            if (had_neural) {
                impl->restart_attachment_only();  // the network is only set up when a session starts
            } else if (impl->test_running.load()) {
                impl->controller.set_shader_params(impl->shader_cfg);
            }
            impl->notice_msg = L"Tuning parameters reset to defaults.";
            impl->update_live_label();
        } else if (id == kIdTuneApply && code == BN_CLICKED) {
            impl->apply_current_settings();
        } else if ((id == kIdTestVrrChk || id == kIdTestTearingChk || id == kIdTestFpsHudChk ||
                    id == kIdTestFullscreenChk || id == kIdTestBypassChk || id == kIdCutsChk || id == kIdNeuralChk) &&
                   code == BN_CLICKED) {
            HWND ctrl = GetDlgItem(hwnd, id);
            const bool next_v = !impl->get_toggle(id);
            impl->set_toggle(id, ctrl, next_v);
            impl->notice_msg.clear();
            if (id == kIdTestBypassChk) {
                impl->controller.bypass_interpolation.store(next_v);
            } else if (id == kIdTestFullscreenChk) {
                impl->controller.no_foreground_gate.store(!next_v);
                if (impl->viewport.is_running()) {
                    impl->viewport.update_config(impl->build_viewport_config());
                    if (next_v && impl->viewport.hwnd() && IsWindow(impl->viewport.hwnd())) {
                        SetForegroundWindow(impl->viewport.hwnd());
                    }
                }
            } else if (id == kIdCutsChk) {
                if (impl->viewport.is_running()) {
                    impl->viewport.update_config(impl->build_viewport_config());
                }
            } else {
                if (id == kIdNeuralChk) impl->shader_cfg.neural = next_v;
                impl->restart_attachment_only();
            }
            impl->update_live_label();
        } else if ((id == kIdSrcFpsCombo || id == kIdSceneCombo || id == kIdHudCombo) && code == CBN_SELCHANGE) {
            impl->notice_msg.clear();
            if (impl->viewport.is_running()) {
                impl->viewport.update_config(impl->build_viewport_config());
            }
        } else if ((id == kIdTgtFpsCombo || id == kIdTestQualityCombo) && code == CBN_SELCHANGE) {
            impl->notice_msg.clear();
            impl->restart_attachment_only();
        }
        return 0;
    }

    case WM_TIMER:
        if (impl && wp == kTimerTestPoll) {
            impl->update_live_label();
            return 0;
        }
        break;

    case kWmCheckDone:
        if (impl) {
            if (impl->check_thread.joinable()) impl->check_thread.join();
            impl->apply_check_report_to_ui();
        }
        return 0;

    case kWmTestSessionEnded:
        if (impl && static_cast<uint32_t>(wp) == impl->session_gen) {
            impl->stop_test();
        }
        return 0;

    case kWmViewportClosed:
        if (impl) {
            impl->stop_test();
        }
        return 0;

    case kWmToggleBypass:
        if (impl) {
            const bool next = !impl->get_toggle(kIdTestBypassChk);
            impl->set_toggle(kIdTestBypassChk, impl->chk_bypass, next);
            impl->controller.bypass_interpolation.store(next);
            impl->update_live_label();
        }
        return 0;

    case kWmFullscreenSync:
        if (impl) {
            const bool is_fs = (wp != 0);
            impl->set_toggle(kIdTestFullscreenChk, impl->chk_fullscreen, is_fs);
            impl->controller.no_foreground_gate.store(!is_fs);
        }
        return 0;

    case WM_DPICHANGED:
        if (impl && lp) {
            const UINT new_dpi = HIWORD(wp);
            const auto* suggested = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(
                hwnd, nullptr,
                suggested->left, suggested->top,
                suggested->right - suggested->left, suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            impl->relayout(new_dpi);
            impl->apply_mode_layout();
        }
        return 0;

    case WM_CLOSE:
        if (impl) {
            impl->stop_test();
            if (impl->check_thread.joinable()) impl->check_thread.join();
            KillTimer(hwnd, kTimerTestPoll);
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (impl) {
            impl->hwnd = nullptr;
            if (impl->ui_font) { DeleteObject(impl->ui_font); impl->ui_font = nullptr; }
            if (impl->bold_font) { DeleteObject(impl->bold_font); impl->bold_font = nullptr; }
            if (impl->title_font) { DeleteObject(impl->title_font); impl->title_font = nullptr; }
            if (impl->small_font) { DeleteObject(impl->small_font); impl->small_font = nullptr; }
            if (impl->brush_canvas) { DeleteObject(impl->brush_canvas); impl->brush_canvas = nullptr; }
            if (impl->brush_card) { DeleteObject(impl->brush_card); impl->brush_card = nullptr; }
            if (impl->brush_input) { DeleteObject(impl->brush_input); impl->brush_input = nullptr; }
            if (impl->brush_pill) { DeleteObject(impl->brush_pill); impl->brush_pill = nullptr; }
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

TestWindow::TestWindow() : impl_(std::make_unique<Impl>()) {}

TestWindow::~TestWindow() {
    close();
}

bool TestWindow::open(
    HWND owner_hwnd,
    HINSTANCE hinst,
    HICON app_icon,
    const ofg::UserSettings& initial_settings,
    ApplyCallback on_apply,
    bool self_test_mode) {
    if (impl_->hwnd && IsWindow(impl_->hwnd)) {
        impl_->on_apply = std::move(on_apply);
        if (!impl_->test_running.load()) {
            sync_settings(initial_settings);
        }
        ShowWindow(impl_->hwnd, SW_RESTORE);
        SetForegroundWindow(impl_->hwnd);
        return true;
    }

    impl_->items.clear();
    impl_->adv_controls.clear();
    impl_->toggle_states.clear();
    impl_->hovered_ctrl_id = 0;
    impl_->owner = owner_hwnd;
    impl_->hinst = hinst;
    impl_->app_icon = app_icon;
    impl_->self_test_mode = self_test_mode;
    impl_->on_apply = std::move(on_apply);
    impl_->base_settings = initial_settings;
    impl_->shader_cfg = ofg::resolve_shader_params(initial_settings.hud_strength, initial_settings.shader_params);
    impl_->advanced_mode = false;
    impl_->has_check_report = false;
    impl_->test_error.clear();
    impl_->notice_msg.clear();

    const wchar_t* cls_name = self_test_mode ? L"OpenFrameGenTestSelfTestClass" : L"OpenFrameGenTestClass";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = test_wnd_proc;
    wc.hInstance = hinst;
    wc.hIcon = app_icon;
    wc.hIconSm = app_icon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = cls_name;
    RegisterClassExW(&wc);

    const UINT dpi = owner_hwnd ? GetDpiForWindow(owner_hwnd) : GetDpiForSystem();
    const int cw = scaled_for_dpi(dpi, 420);
    const int ch = scaled_for_dpi(dpi, 428);
    RECT adj{0, 0, cw, ch};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectExForDpi(&adj, style, FALSE, 0, dpi);
    const int win_w = adj.right - adj.left;
    const int win_h = adj.bottom - adj.top;

    int x = CW_USEDEFAULT;
    int y = CW_USEDEFAULT;
    if (owner_hwnd && IsWindow(owner_hwnd)) {
        RECT orc{};
        if (GetWindowRect(owner_hwnd, &orc)) {
            HMONITOR mon = MonitorFromWindow(owner_hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(mon, &mi)) {
                const int gap = scaled_for_dpi(dpi, 12);
                x = std::clamp<int>(orc.left - scaled_for_dpi(dpi, 180), mi.rcWork.left + gap, std::max<int>(mi.rcWork.left + gap, mi.rcWork.right - win_w - gap));
                y = std::clamp<int>(orc.top, mi.rcWork.top + gap, std::max<int>(mi.rcWork.top + gap, mi.rcWork.bottom - win_h - gap));
            }
        }
    }

    HWND w = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"OpenFrameGen \u2014 Test & Tune",
        style,
        x, y,
        adj.right - adj.left,
        adj.bottom - adj.top,
        owner_hwnd, nullptr, hinst, impl_.get());
    if (!w) {
        return false;
    }

    sync_settings(initial_settings);
    ShowWindow(w, self_test_mode ? SW_SHOWNOACTIVATE : SW_SHOW);
    UpdateWindow(w);
    return true;
}

void TestWindow::sync_settings(const ofg::UserSettings& s) {
    impl_->base_settings = s;
    impl_->shader_cfg = ofg::resolve_shader_params(s.hud_strength, s.shader_params);
    if (!impl_->hwnd) return;

    impl_->suppress_events = true;
    impl_->set_toggle(kIdTestVrrChk, impl_->chk_vrr, s.vrr_clamp);
    impl_->set_toggle(kIdTestTearingChk, impl_->chk_tearing, s.allow_tearing);
    impl_->set_toggle(kIdTestFpsHudChk, impl_->chk_fps_hud, s.show_fps_overlay);

    SendMessageW(impl_->cmb_tgt_fps, CB_RESETCONTENT, 0, 0);
    for (const wchar_t* t : {L"Auto", L"120", L"144", L"165", L"240", L"2x", L"3x", L"4x"}) {
        SendMessageW(impl_->cmb_tgt_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t));
    }

    int tgt_idx = 0;
    ofg::TargetRateConfig rate_chk{};
    std::string mode_norm = s.target_fps_mode;
    const size_t mode_paren = mode_norm.find(" (");
    if (mode_paren != std::string::npos) {
        mode_norm = mode_norm.substr(0, mode_paren);
    }
    while (!mode_norm.empty() && mode_norm.back() == ' ') {
        mode_norm.pop_back();
    }
    if (!ofg::parse_target_fps_mode(s.target_fps_mode, rate_chk)) {
        tgt_idx = 0;
    } else if (rate_chk.auto_display_hz) {
        tgt_idx = 0;
    } else if (mode_norm == "120") tgt_idx = 1;
    else if (mode_norm == "144") tgt_idx = 2;
    else if (mode_norm == "165") tgt_idx = 3;
    else if (mode_norm == "240") tgt_idx = 4;
    else if (_stricmp(mode_norm.c_str(), "2x") == 0) tgt_idx = 5;
    else if (_stricmp(mode_norm.c_str(), "3x") == 0) tgt_idx = 6;
    else if (_stricmp(mode_norm.c_str(), "4x") == 0) tgt_idx = 7;
    else {
        const std::wstring custom_w = utf8_to_wide(mode_norm);
        LRESULT added = SendMessageW(impl_->cmb_tgt_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(custom_w.c_str()));
        if (added != CB_ERR) {
            tgt_idx = static_cast<int>(added);
        }
    }
    SendMessageW(impl_->cmb_tgt_fps, CB_SETCURSEL, static_cast<WPARAM>(tgt_idx), 0);

    int q_idx = 0;
    if (s.quality == "quality") q_idx = 1;
    else if (s.quality == "balanced") q_idx = 2;
    else if (s.quality == "performance") q_idx = 3;
    SendMessageW(impl_->cmb_quality, CB_SETCURSEL, static_cast<WPARAM>(q_idx), 0);
    impl_->suppress_events = false;

    impl_->set_sliders_from_shader_cfg();
}

void TestWindow::refresh_theme() {
    impl_->apply_theme();
}

void TestWindow::stop_test_session() {
    impl_->stop_test();
}

void TestWindow::close() {
    impl_->stop_test();
    if (impl_->check_thread.joinable()) {
        impl_->check_thread.join();
    }
    if (impl_->hwnd && IsWindow(impl_->hwnd)) {
        DestroyWindow(impl_->hwnd);
    }
    impl_->hwnd = nullptr;
}

bool TestWindow::is_open() const {
    return impl_->hwnd && IsWindow(impl_->hwnd);
}

bool TestWindow::is_test_running() const {
    return impl_->test_running.load();
}

bool TestWindow::is_advanced_mode() const {
    return impl_->advanced_mode;
}

void TestWindow::set_advanced_mode(bool adv) {
    if (!impl_->hwnd || !IsWindow(impl_->hwnd)) return;
    impl_->advanced_mode = adv;
    impl_->apply_mode_layout();
}

std::string TestWindow::selected_target_fps_mode() const {
    return impl_->read_target_fps_str();
}

void TestWindow::apply_to_main() {
    if (impl_->hwnd && IsWindow(impl_->hwnd)) {
        impl_->apply_current_settings();
    }
}

bool TestWindow::toggle_neural() {
    SendMessageW(impl_->hwnd, WM_COMMAND, MAKEWPARAM(kIdNeuralChk, BN_CLICKED), 0);
    return impl_->get_toggle(kIdNeuralChk);
}

bool TestWindow::verify_self_test_state() const {
    if (!impl_->hwnd || !IsWindow(impl_->hwnd)) return false;
    return (SendMessageW(impl_->cmb_src_fps, CB_GETCOUNT, 0, 0) >= 6) &&
           (SendMessageW(impl_->cmb_tgt_fps, CB_GETCOUNT, 0, 0) >= 8) &&
           (SendMessageW(impl_->cmb_scene, CB_GETCOUNT, 0, 0) >= 4) &&
           (SendMessageW(impl_->cmb_hud, CB_GETCOUNT, 0, 0) >= 6) &&
           (SendMessageW(impl_->cmb_quality, CB_GETCOUNT, 0, 0) >= 4);
}

HWND TestWindow::hwnd() const {
    return impl_->hwnd;
}

} // namespace ofg_gui
