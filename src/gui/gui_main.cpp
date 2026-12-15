#include "app/live_session.h"
#include "app/user_settings.h"
#include "app/window_finder.h"
#include "core/config.h"
#include "gpu/d3d11_context.h"
#include "gpu/nvof_probe.h"

#include <commctrl.h>
#include <roapi.h>
#include <shellapi.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr UINT kWmTrayIcon = WM_APP + 1;
constexpr UINT kWmSessionEnded = WM_APP + 2;
constexpr UINT_PTR kTimerPoll = 1;
constexpr UINT_PTR kTimerSelfTest = 2;
constexpr int kPanicHotkeyId = 1;

constexpr int kIdWindowCombo = 1001;
constexpr int kIdRefreshBtn = 1002;
constexpr int kIdFilterEdit = 1003;
constexpr int kIdAutoAttachChk = 1004;
constexpr int kIdTargetFpsCombo = 1005;
constexpr int kIdBackendCombo = 1006;
constexpr int kIdHudCombo = 1007;
constexpr int kIdVrrClampChk = 1008;
constexpr int kIdTearingChk = 1009;
constexpr int kIdStartStopBtn = 1010;
constexpr int kIdTrayBtn = 1011;
constexpr int kIdHeaderLbl = 1012;
constexpr int kIdStatusLbl = 1013;
constexpr int kIdProfileCombo = 1014;
constexpr int kIdSaveProfileBtn = 1015;
constexpr int kIdDelProfileBtn = 1016;
constexpr int kIdFpsOverlayChk = 1017;
constexpr int kIdStartMinChk = 1018;

constexpr UINT kTrayCmdShow = 2001;
constexpr UINT kTrayCmdToggle = 2002;
constexpr UINT kTrayCmdExit = 2003;

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::wstring get_control_text(HWND ctrl) {
    int len = GetWindowTextLengthW(ctrl);
    if (len <= 0) return {};
    std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
    int got = GetWindowTextW(ctrl, buf.data(), len + 1);
    if (got <= 0) return {};
    buf.resize(static_cast<size_t>(got));
    return buf;
}

struct LayoutItem {
    HWND hwnd = nullptr;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool bold = false;
};

struct GuiState {
    HINSTANCE hinst = nullptr;
    HWND hwnd = nullptr;
    HFONT ui_font = nullptr;
    HFONT bold_font = nullptr;
    HICON app_icon = nullptr;
    NOTIFYICONDATAW tray_nid{};
    bool tray_added = false;
    bool self_test_mode = false;
    bool self_test_ok = false;

    HWND lbl_header = nullptr;
    HWND cmb_windows = nullptr;
    HWND btn_refresh = nullptr;
    HWND edt_filter = nullptr;
    HWND cmb_profiles = nullptr;
    HWND btn_save_profile = nullptr;
    HWND btn_del_profile = nullptr;
    HWND chk_auto_attach = nullptr;
    HWND cmb_fps = nullptr;
    HWND cmb_backend = nullptr;
    HWND cmb_hud = nullptr;
    HWND chk_vrr_clamp = nullptr;
    HWND chk_tearing = nullptr;
    HWND chk_fps_overlay = nullptr;
    HWND chk_start_minimized = nullptr;
    HWND btn_start_stop = nullptr;
    HWND btn_tray = nullptr;
    HWND lbl_status = nullptr;
    std::vector<LayoutItem> layout_items;

    std::vector<ofg::WindowEntry> listed_windows;
    ofg::UserSettings settings;
    std::filesystem::path settings_path;

    std::atomic<bool> session_running{false};
    std::atomic<bool> auto_attach_suppressed{false};
    uint32_t session_gen = 0;
    bool suppress_ui_events = false;
    ofg::LiveSessionController controller;
    std::thread session_thread;
    ofg::LiveSessionStats last_stats{};
    std::wstring last_error;
    std::wstring info_notice;
    std::wstring last_status_text;
};

int scaled_for_dpi(UINT dpi, int px) {
    return MulDiv(px, static_cast<int>(dpi > 0 ? dpi : 96), 96);
}

int scaled(HWND hwnd, int px) {
    return scaled_for_dpi(GetDpiForWindow(hwnd), px);
}

void set_font(HWND child, HFONT font) {
    SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
}

void rebuild_fonts_and_relayout(GuiState* st, UINT dpi) {
    HFONT new_ui = CreateFontW(-scaled_for_dpi(dpi, 14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT new_bold = CreateFontW(-scaled_for_dpi(dpi, 14), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    for (const auto& item : st->layout_items) {
        if (!item.hwnd) continue;
        set_font(item.hwnd, item.bold ? new_bold : new_ui);
        MoveWindow(
            item.hwnd,
            scaled_for_dpi(dpi, item.x),
            scaled_for_dpi(dpi, item.y),
            scaled_for_dpi(dpi, item.w),
            scaled_for_dpi(dpi, item.h),
            TRUE);
    }

    if (st->ui_font) DeleteObject(st->ui_font);
    if (st->bold_font) DeleteObject(st->bold_font);
    st->ui_font = new_ui;
    st->bold_font = new_bold;
}

void populate_window_list(GuiState* st) {
    SendMessageW(st->cmb_windows, CB_RESETCONTENT, 0, 0);
    st->listed_windows = ofg::enumerate_capturable_windows();
    for (const auto& w : st->listed_windows) {
        LONG width = w.bounds.right - w.bounds.left;
        LONG height = w.bounds.bottom - w.bounds.top;
        std::wostringstream oss;
        oss << w.title << L"  [" << width << L"x" << height << L"]";
        SendMessageW(st->cmb_windows, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(oss.str().c_str()));
    }
    if (!st->listed_windows.empty()) {
        SendMessageW(st->cmb_windows, CB_SETCURSEL, 0, 0);
    }
}

void populate_profile_list(GuiState* st, const std::string& select_name = {}) {
    SendMessageW(st->cmb_profiles, CB_RESETCONTENT, 0, 0);
    SendMessageW(st->cmb_profiles, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"(Global / Custom)"));
    int sel_idx = 0;
    for (size_t i = 0; i < st->settings.profiles.size(); ++i) {
        const auto& p = st->settings.profiles[i];
        std::wstring label = utf8_to_wide(p.name + "  [" + p.target_fps_mode + "]");
        SendMessageW(st->cmb_profiles, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (!select_name.empty() && _stricmp(p.name.c_str(), select_name.c_str()) == 0) {
            sel_idx = static_cast<int>(i + 1);
        }
    }
    SendMessageW(st->cmb_profiles, CB_SETCURSEL, static_cast<WPARAM>(sel_idx), 0);
}

ofg::UserSettings read_settings_from_ui(GuiState* st) {
    ofg::UserSettings s = st->settings;
    s.window_filter = wide_to_utf8(get_control_text(st->edt_filter));
    s.auto_attach = (SendMessageW(st->chk_auto_attach, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.vrr_clamp = (SendMessageW(st->chk_vrr_clamp, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.allow_tearing = (SendMessageW(st->chk_tearing, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.show_fps_overlay = (SendMessageW(st->chk_fps_overlay, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.start_minimized = (SendMessageW(st->chk_start_minimized, BM_GETCHECK, 0, 0) == BST_CHECKED);

    std::wstring fps_txt;
    LRESULT fps_sel = SendMessageW(st->cmb_fps, CB_GETCURSEL, 0, 0);
    if (fps_sel != CB_ERR) {
        LRESULT len = SendMessageW(st->cmb_fps, CB_GETLBTEXTLEN, static_cast<WPARAM>(fps_sel), 0);
        if (len > 0) {
            fps_txt.resize(static_cast<size_t>(len) + 1, L'\0');
            LRESULT got = SendMessageW(st->cmb_fps, CB_GETLBTEXT, static_cast<WPARAM>(fps_sel), reinterpret_cast<LPARAM>(fps_txt.data()));
            if (got > 0) fps_txt.resize(static_cast<size_t>(got));
            else fps_txt.clear();
        }
    }
    if (fps_txt.empty()) {
        fps_txt = get_control_text(st->cmb_fps);
    }
    std::string fps_u8 = wide_to_utf8(fps_txt);
    std::string fps_lower = fps_u8;
    for (char& ch : fps_lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (fps_lower == "auto" || fps_lower.find("auto (") == 0) {
        s.target_fps_mode = "auto";
    } else if (!fps_u8.empty()) {
        const size_t paren = fps_u8.find(" (");
        if (paren != std::string::npos) {
            fps_u8 = fps_u8.substr(0, paren);
        }
        s.target_fps_mode = fps_u8;
    }

    LRESULT b_idx = SendMessageW(st->cmb_backend, CB_GETCURSEL, 0, 0);
    if (b_idx == 1) s.backend = "nvof";
    else if (b_idx == 2) s.backend = "hlsl";
    else s.backend = "auto";

    LRESULT h_idx = SendMessageW(st->cmb_hud, CB_GETCURSEL, 0, 0);
    if (h_idx == 1) s.hud_strength = "strong";
    else if (h_idx == 2) s.hud_strength = "off";
    else s.hud_strength = "standard";

    return s;
}

void apply_settings_to_ui(GuiState* st, const ofg::UserSettings& s) {
    struct SuppressGuard {
        bool& flag;
        bool prev;
        explicit SuppressGuard(bool& f) : flag(f), prev(f) { flag = true; }
        ~SuppressGuard() { flag = prev; }
    } guard(st->suppress_ui_events);

    SetWindowTextW(st->edt_filter, utf8_to_wide(s.window_filter).c_str());
    SendMessageW(st->chk_auto_attach, BM_SETCHECK, s.auto_attach ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(st->chk_vrr_clamp, BM_SETCHECK, s.vrr_clamp ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(st->chk_tearing, BM_SETCHECK, s.allow_tearing ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(st->chk_fps_overlay, BM_SETCHECK, s.show_fps_overlay ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(st->chk_start_minimized, BM_SETCHECK, s.start_minimized ? BST_CHECKED : BST_UNCHECKED, 0);

    if (_stricmp(s.target_fps_mode.c_str(), "auto") == 0) {
        SendMessageW(st->cmb_fps, CB_SETCURSEL, 4, 0);
    } else if (_stricmp(s.target_fps_mode.c_str(), "2x") == 0) {
        SendMessageW(st->cmb_fps, CB_SETCURSEL, 5, 0);
    } else if (_stricmp(s.target_fps_mode.c_str(), "3x") == 0) {
        SendMessageW(st->cmb_fps, CB_SETCURSEL, 6, 0);
    } else if (_stricmp(s.target_fps_mode.c_str(), "4x") == 0) {
        SendMessageW(st->cmb_fps, CB_SETCURSEL, 7, 0);
    } else {
        std::wstring mode_w = utf8_to_wide(s.target_fps_mode);
        LRESULT idx = SendMessageW(st->cmb_fps, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(mode_w.c_str()));
        if (idx != CB_ERR) {
            SendMessageW(st->cmb_fps, CB_SETCURSEL, idx, 0);
        } else {
            SendMessageW(st->cmb_fps, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
            SetWindowTextW(st->cmb_fps, mode_w.c_str());
        }
    }

    if (s.backend == "nvof") SendMessageW(st->cmb_backend, CB_SETCURSEL, 1, 0);
    else if (s.backend == "hlsl") SendMessageW(st->cmb_backend, CB_SETCURSEL, 2, 0);
    else SendMessageW(st->cmb_backend, CB_SETCURSEL, 0, 0);

    if (s.hud_strength == "strong") SendMessageW(st->cmb_hud, CB_SETCURSEL, 1, 0);
    else if (s.hud_strength == "off") SendMessageW(st->cmb_hud, CB_SETCURSEL, 2, 0);
    else SendMessageW(st->cmb_hud, CB_SETCURSEL, 0, 0);
}

ofg::LiveSessionOptions build_session_options(const ofg::UserSettings& s, HWND target_hwnd) {
    ofg::LiveSessionOptions opts{};
    opts.target_hwnd = target_hwnd;
    opts.allow_tearing = s.allow_tearing;
    opts.show_fps_overlay = s.show_fps_overlay;
    opts.install_console_handler = false;
    opts.register_panic_hotkey = false; // GUI owns Ctrl+Shift+F12 globally

    opts.app_cfg.rate.vrr_ceiling_clamp = s.vrr_clamp;
    if (!ofg::parse_target_fps_mode(s.target_fps_mode, opts.app_cfg.rate)) {
        opts.app_cfg.rate.target_fps = 144.0;
    }

    if (s.backend == "nvof") opts.app_cfg.backend = ofg::BackendKind::NvOf;
    else if (s.backend == "hlsl") opts.app_cfg.backend = ofg::BackendKind::Hlsl;
    else opts.app_cfg.backend = ofg::BackendKind::Auto;

    if (s.hud_strength == "strong") {
        opts.app_cfg.shader.hud_diff_thresh = 0.025f;
        opts.app_cfg.shader.hud_edge_thresh = 0.08f;
    } else if (s.hud_strength == "off") {
        opts.app_cfg.shader.hud_diff_thresh = 0.0f;
        opts.app_cfg.shader.hud_edge_thresh = 999.0f;
    }

    return opts;
}

void update_controls_enabled(GuiState* st) {
    const BOOL editable = st->session_running.load() ? FALSE : TRUE;
    EnableWindow(st->cmb_windows, editable);
    EnableWindow(st->btn_refresh, editable);
    EnableWindow(st->edt_filter, editable);
    EnableWindow(st->cmb_profiles, editable);
    EnableWindow(st->btn_save_profile, editable);
    EnableWindow(st->btn_del_profile, editable);
    EnableWindow(st->cmb_fps, editable);
    EnableWindow(st->cmb_backend, editable);
    EnableWindow(st->cmb_hud, editable);
    EnableWindow(st->chk_vrr_clamp, editable);
    EnableWindow(st->chk_tearing, editable);
    EnableWindow(st->chk_fps_overlay, editable);
    SetWindowTextW(
        st->btn_start_stop,
        st->session_running.load() ? L"Stop (Ctrl+Shift+F12)" : L"Start Frame Generation");
}

void update_status_text(GuiState* st) {
    std::wstring next_text;
    if (st->session_running.load()) {
        std::wostringstream oss;
        std::wstring backend = utf8_to_wide(st->controller.active_backend());
        if (backend.empty()) backend = L"...";
        oss << L"Active [" << backend << L" | "
            << std::fixed << std::setprecision(1) << st->controller.effective_target_hz.load() << L" Hz]";
        if (st->controller.overlay_paused.load()) {
            oss << L" (Paused: Alt+Tab / Minimized)";
        } else {
            oss << L" | Cap: " << st->controller.captured_frames.load()
                << L" | Pres: " << st->controller.presented_frames.load()
                << L" | Dt: " << std::setprecision(2) << st->controller.recent_present_dt_ms.load() << L" ms";
        }
        next_text = oss.str();
    } else if (!st->last_error.empty()) {
        next_text = st->last_error;
    } else if (!st->info_notice.empty()) {
        next_text = st->info_notice;
    } else {
        const auto s = read_settings_from_ui(st);
        if (s.auto_attach && !st->auto_attach_suppressed.load() && !s.window_filter.empty()) {
            next_text = L"Armed: Waiting for window matching \"" + utf8_to_wide(s.window_filter) + L"\"...";
        } else if (!st->last_stats.exit_reason.empty()) {
            std::wostringstream oss;
            oss << L"Stopped (" << utf8_to_wide(st->last_stats.exit_reason)
                << L") | Pres: " << st->last_stats.presented_frames
                << L", P50 dt: " << std::fixed << std::setprecision(2) << st->last_stats.p50_present_dt_ms << L" ms";
            next_text = oss.str();
        } else {
            next_text = L"Idle - select a running window, load a profile, or enable Auto-attach.";
        }
    }

    if (next_text != st->last_status_text) {
        st->last_status_text = std::move(next_text);
        SetWindowTextW(st->lbl_status, st->last_status_text.c_str());
    }
}

void start_session_for_hwnd(GuiState* st, HWND target_hwnd) {
    if (st->session_running.load() || !target_hwnd || !IsWindow(target_hwnd)) {
        return;
    }
    if (st->session_thread.joinable()) {
        st->session_thread.join();
    }

    const uint32_t gen = ++st->session_gen;
    st->settings = read_settings_from_ui(st);
    ofg::save_user_settings(st->settings_path, st->settings);
    st->last_error.clear();
    st->info_notice.clear();
    st->controller.reset();
    st->session_running.store(true);
    update_controls_enabled(st);
    update_status_text(st);

    const ofg::LiveSessionOptions opts = build_session_options(st->settings, target_hwnd);
    HWND gui_hwnd = st->hwnd;
    st->session_thread = std::thread([st, opts, gui_hwnd, gen]() {
        try {
            st->last_stats = ofg::run_live_session(opts, &st->controller);
        } catch (const std::exception& ex) {
            st->last_error = L"Error: " + utf8_to_wide(ex.what());
            st->auto_attach_suppressed.store(true);
        } catch (...) {
            st->last_error = L"Error: unknown session failure";
            st->auto_attach_suppressed.store(true);
        }
        st->session_running.store(false);
        PostMessageW(gui_hwnd, kWmSessionEnded, static_cast<WPARAM>(gen), 0);
    });
}

void stop_active_session(GuiState* st, bool suppress_auto_attach) {
    if (suppress_auto_attach) {
        st->auto_attach_suppressed.store(true);
    }
    st->controller.request_stop();
    if (st->session_thread.joinable()) {
        st->session_thread.join();
    }
    ++st->session_gen;
    st->session_running.store(false);
    update_controls_enabled(st);
    update_status_text(st);
}

void init_hardware_header(GuiState* st) {
    try {
        ofg::D3D11Context ctx(false);
        const auto& info = ctx.adapter_info();
        auto nvof = ofg::probe_nvof_support(ctx.device());
        std::wostringstream oss;
        oss << info.description
            << (nvof.hardware_available ? L"  |  NVOFA Ready" : L"  |  HLSL Compute")
            << (info.allow_tearing_supported ? L"  |  VRR Tearing Supported" : L"");
        SetWindowTextW(st->lbl_header, oss.str().c_str());
    } catch (...) {
        SetWindowTextW(st->lbl_header, L"Direct3D 11 Frame Generation Ready");
    }
}

void add_tray_icon(GuiState* st) {
    if (st->tray_added) return;
    st->tray_nid.cbSize = sizeof(NOTIFYICONDATAW);
    st->tray_nid.hWnd = st->hwnd;
    st->tray_nid.uID = 1;
    st->tray_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    st->tray_nid.uCallbackMessage = kWmTrayIcon;
    st->tray_nid.hIcon = st->app_icon;
    lstrcpynW(st->tray_nid.szTip, L"OpenFrameGen (Ctrl+Shift+F12 to stop)", 128);
    st->tray_added = (Shell_NotifyIconW(NIM_ADD, &st->tray_nid) == TRUE);
}

void remove_tray_icon(GuiState* st) {
    if (st->tray_added) {
        Shell_NotifyIconW(NIM_DELETE, &st->tray_nid);
        st->tray_added = false;
    }
}

void show_tray_menu(GuiState* st) {
    POINT pt{};
    GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kTrayCmdShow, L"Show OpenFrameGen");
    AppendMenuW(
        menu, MF_STRING, kTrayCmdToggle,
        st->session_running.load() ? L"Stop Frame Generation" : L"Start Frame Generation");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayCmdExit, L"Exit");
    SetForegroundWindow(st->hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, st->hwnd, nullptr);
    DestroyMenu(menu);
}

void handle_start_click(GuiState* st) {
    if (st->session_running.load()) {
        stop_active_session(st, true);
        return;
    }

    st->auto_attach_suppressed.store(false);
    st->info_notice.clear();
    st->settings = read_settings_from_ui(st);
    ofg::save_user_settings(st->settings_path, st->settings);

    HWND target = ofg::find_window_by_title_substr(utf8_to_wide(st->settings.window_filter));
    if (!target) {
        LRESULT sel = SendMessageW(st->cmb_windows, CB_GETCURSEL, 0, 0);
        if (sel != CB_ERR && static_cast<size_t>(sel) < st->listed_windows.size()) {
            target = st->listed_windows[static_cast<size_t>(sel)].hwnd;
        }
    }
    if (!target || !IsWindow(target)) {
        st->last_error = L"No matching visible window found. Open the game or click Refresh.";
        update_status_text(st);
        return;
    }
    start_session_for_hwnd(st, target);
}

LRESULT CALLBACK gui_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<GuiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        st = static_cast<GuiState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        st->hwnd = hwnd;

        auto S = [&](int px) { return scaled(hwnd, px); };
        st->ui_font = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        st->bold_font = CreateFontW(-S(14), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

        auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, DWORD ex, int x, int y, int w, int h, int id, bool bold = false) {
            HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style,
                S(x), S(y), S(w), S(h), hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), st->hinst, nullptr);
            set_font(c, bold ? st->bold_font : st->ui_font);
            st->layout_items.push_back(LayoutItem{c, x, y, w, h, bold});
            return c;
        };

        st->lbl_header = mk(L"STATIC", L"Detecting D3D11 GPU...", SS_LEFT | SS_NOPREFIX, 0, 16, 12, 508, 20, kIdHeaderLbl, true);

        mk(L"BUTTON", L"Target Game Window", BS_GROUPBOX, 0, 14, 38, 512, 152, 0);
        mk(L"STATIC", L"Running:", SS_LEFT, 0, 26, 66, 68, 20, 0);
        st->cmb_windows = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 98, 62, 330, 220, kIdWindowCombo);
        st->btn_refresh = mk(L"BUTTON", L"Refresh", BS_PUSHBUTTON | WS_TABSTOP, 0, 434, 62, 80, 24, kIdRefreshBtn);

        mk(L"STATIC", L"Title Match:", SS_LEFT, 0, 26, 98, 68, 20, 0);
        st->edt_filter = mk(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 0, 98, 95, 416, 24, kIdFilterEdit);

        mk(L"STATIC", L"Profile:", SS_LEFT, 0, 26, 130, 68, 20, 0);
        st->cmb_profiles = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 98, 127, 250, 200, kIdProfileCombo);
        st->btn_save_profile = mk(L"BUTTON", L"Save", BS_PUSHBUTTON | WS_TABSTOP, 0, 354, 127, 78, 24, kIdSaveProfileBtn);
        st->btn_del_profile = mk(L"BUTTON", L"Delete", BS_PUSHBUTTON | WS_TABSTOP, 0, 436, 127, 78, 24, kIdDelProfileBtn);

        st->chk_auto_attach = mk(L"BUTTON", L"Auto-attach automatically when a matching window opens", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 98, 160, 412, 22, kIdAutoAttachChk);

        mk(L"BUTTON", L"Frame Generation Settings", BS_GROUPBOX, 0, 14, 198, 512, 180, 0);
        mk(L"STATIC", L"Target FPS:", SS_LEFT, 0, 26, 226, 86, 20, 0);
        st->cmb_fps = mk(L"COMBOBOX", L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, 0, 118, 222, 146, 200, kIdTargetFpsCombo);
        for (const wchar_t* opt : {L"120", L"144", L"165", L"240", L"Auto (Display Hz)", L"2x (Input)", L"3x (Input)", L"4x (Input)"}) {
            SendMessageW(st->cmb_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(opt));
        }

        mk(L"STATIC", L"Engine:", SS_LEFT, 0, 278, 226, 52, 20, 0);
        st->cmb_backend = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 334, 222, 180, 120, kIdBackendCombo);
        for (const wchar_t* opt : {L"Auto (NVOFA -> HLSL)", L"NVIDIA NVOFA", L"HLSL Compute"}) {
            SendMessageW(st->cmb_backend, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(opt));
        }

        mk(L"STATIC", L"HUD Guard:", SS_LEFT, 0, 26, 260, 86, 20, 0);
        st->cmb_hud = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 118, 256, 146, 120, kIdHudCombo);
        for (const wchar_t* opt : {L"Standard", L"Strong", L"Off"}) {
            SendMessageW(st->cmb_hud, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(opt));
        }

        st->chk_vrr_clamp = mk(L"BUTTON", L"VRR Reflex Ceiling (-3 Hz)", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 26, 292, 228, 22, kIdVrrClampChk);
        st->chk_tearing = mk(L"BUTTON", L"Allow Tearing (G-Sync / FreeSync)", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 266, 292, 248, 22, kIdTearingChk);
        st->chk_fps_overlay = mk(L"BUTTON", L"Show FPS / Frame-Time HUD", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 26, 320, 228, 22, kIdFpsOverlayChk);
        st->chk_start_minimized = mk(L"BUTTON", L"Start Minimized to Tray", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 266, 320, 248, 22, kIdStartMinChk);
        mk(L"STATIC", L"Tip: Run borderless windowed capped at 60 FPS (or 30-48 FPS with 2x/3x) for cleanest pacing.", SS_LEFT, 0, 26, 348, 488, 20, 0);

        st->btn_start_stop = mk(L"BUTTON", L"Start Frame Generation", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, 14, 390, 348, 34, kIdStartStopBtn, true);
        st->btn_tray = mk(L"BUTTON", L"Minimize to Tray", BS_PUSHBUTTON | WS_TABSTOP, 0, 372, 390, 154, 34, kIdTrayBtn);

        st->lbl_status = mk(L"STATIC", L"Idle", SS_LEFT | SS_NOPREFIX, 0, 16, 436, 508, 36, kIdStatusLbl);

        apply_settings_to_ui(st, st->settings);
        populate_window_list(st);
        const auto* init_prof = ofg::find_matching_profile(st->settings, st->settings.window_filter);
        populate_profile_list(st, init_prof ? init_prof->name : std::string{});
        init_hardware_header(st);
        update_controls_enabled(st);
        update_status_text(st);

        if (!st->self_test_mode) {
            RegisterHotKey(hwnd, kPanicHotkeyId, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F12);
            add_tray_icon(st);
            SetTimer(hwnd, kTimerPoll, 500, nullptr);
        } else {
            SetTimer(hwnd, kTimerSelfTest, 600, nullptr);
        }
        return 0;
    }

    case WM_COMMAND: {
        if (!st) break;
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == kIdRefreshBtn) {
            populate_window_list(st);
        } else if (id == kIdWindowCombo && code == CBN_SELCHANGE) {
            LRESULT sel = SendMessageW(st->cmb_windows, CB_GETCURSEL, 0, 0);
            if (sel != CB_ERR && static_cast<size_t>(sel) < st->listed_windows.size()) {
                const std::wstring& title_w = st->listed_windows[static_cast<size_t>(sel)].title;
                const std::string title_u8 = wide_to_utf8(title_w);
                if (const auto* prof = ofg::find_matching_profile(st->settings, title_u8)) {
                    ofg::UserSettings next = read_settings_from_ui(st);
                    ofg::apply_profile_to_settings(next, *prof);
                    st->settings = next;
                    apply_settings_to_ui(st, st->settings);
                    populate_profile_list(st, prof->name);
                    st->info_notice = L"Loaded saved profile: " + utf8_to_wide(prof->name);
                } else {
                    const bool prev_sup = st->suppress_ui_events;
                    st->suppress_ui_events = true;
                    SetWindowTextW(st->edt_filter, title_w.c_str());
                    st->suppress_ui_events = prev_sup;
                    SendMessageW(st->cmb_profiles, CB_SETCURSEL, 0, 0);
                    st->info_notice.clear();
                }
                st->last_error.clear();
                st->auto_attach_suppressed.store(false);
                update_status_text(st);
            }
        } else if (id == kIdProfileCombo && code == CBN_SELCHANGE) {
            LRESULT sel = SendMessageW(st->cmb_profiles, CB_GETCURSEL, 0, 0);
            if (sel > 0 && static_cast<size_t>(sel - 1) < st->settings.profiles.size()) {
                const auto prof = st->settings.profiles[static_cast<size_t>(sel - 1)];
                ofg::UserSettings next = read_settings_from_ui(st);
                ofg::apply_profile_to_settings(next, prof);
                st->settings = next;
                apply_settings_to_ui(st, st->settings);
                st->last_error.clear();
                st->info_notice = L"Loaded profile \"" + utf8_to_wide(prof.name) + L"\"";
                update_status_text(st);
            }
        } else if (id == kIdSaveProfileBtn) {
            st->settings = read_settings_from_ui(st);
            if (st->settings.window_filter.empty()) {
                st->last_error = L"Enter a Title Match string before saving a profile.";
                update_status_text(st);
                return 0;
            }
            ofg::WindowProfile p = ofg::profile_from_settings(st->settings);
            ofg::upsert_profile(st->settings, p);
            ofg::save_user_settings(st->settings_path, st->settings);
            populate_profile_list(st, p.name);
            st->last_error.clear();
            st->info_notice = L"Saved profile \"" + utf8_to_wide(p.name) + L"\"";
            update_status_text(st);
        } else if (id == kIdDelProfileBtn) {
            LRESULT sel = SendMessageW(st->cmb_profiles, CB_GETCURSEL, 0, 0);
            std::string target_name;
            if (sel > 0 && static_cast<size_t>(sel - 1) < st->settings.profiles.size()) {
                target_name = st->settings.profiles[static_cast<size_t>(sel - 1)].name;
            } else {
                target_name = wide_to_utf8(get_control_text(st->edt_filter));
            }
            if (!target_name.empty() && ofg::remove_profile(st->settings, target_name)) {
                ofg::save_user_settings(st->settings_path, st->settings);
                populate_profile_list(st);
                st->last_error.clear();
                st->info_notice = L"Deleted profile \"" + utf8_to_wide(target_name) + L"\"";
            } else {
                st->info_notice = L"Select a saved profile to delete.";
            }
            update_status_text(st);
        } else if (id == kIdFilterEdit && code == EN_CHANGE) {
            if (!st->suppress_ui_events) {
                st->auto_attach_suppressed.store(false);
                st->last_error.clear();
                st->info_notice.clear();
                st->settings = read_settings_from_ui(st);
                if (!st->self_test_mode) {
                    ofg::save_user_settings(st->settings_path, st->settings);
                }
                update_status_text(st);
            }
        } else if (id == kIdAutoAttachChk || id == kIdFpsOverlayChk || id == kIdStartMinChk ||
                   id == kIdVrrClampChk || id == kIdTearingChk ||
                   (id == kIdTargetFpsCombo && (code == CBN_SELCHANGE || code == CBN_EDITCHANGE)) ||
                   (id == kIdBackendCombo && code == CBN_SELCHANGE) ||
                   (id == kIdHudCombo && code == CBN_SELCHANGE)) {
            if (id == kIdAutoAttachChk) {
                st->auto_attach_suppressed.store(false);
                st->last_error.clear();
            }
            st->info_notice.clear();
            st->settings = read_settings_from_ui(st);
            if (!st->self_test_mode) {
                ofg::save_user_settings(st->settings_path, st->settings);
            }
            update_status_text(st);
        } else if (id == kIdStartStopBtn) {
            handle_start_click(st);
        } else if (id == kIdTrayBtn) {
            add_tray_icon(st);
            ShowWindow(hwnd, SW_HIDE);
        } else if (id == kTrayCmdShow) {
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
        } else if (id == kTrayCmdToggle) {
            handle_start_click(st);
        } else if (id == kTrayCmdExit) {
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
        }
        return 0;
    }

    case WM_HOTKEY:
        if (st && wp == kPanicHotkeyId) {
            stop_active_session(st, true);
            return 0;
        }
        break;

    case WM_SIZE:
        if (st && wp == SIZE_MINIMIZED && !st->self_test_mode) {
            add_tray_icon(st);
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        break;

    case kWmTrayIcon:
        if (st) {
            if (lp == WM_LBUTTONDBLCLK) {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            } else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                show_tray_menu(st);
            }
        }
        return 0;

    case kWmSessionEnded:
        if (st && static_cast<uint32_t>(wp) == st->session_gen) {
            if (st->session_thread.joinable()) {
                st->session_thread.join();
            }
            st->session_running.store(false);
            if (!st->last_error.empty()) {
                st->auto_attach_suppressed.store(true);
            }
            update_controls_enabled(st);
            update_status_text(st);
        }
        return 0;

    case WM_DPICHANGED:
        if (st && lp) {
            const UINT new_dpi = HIWORD(wp);
            const auto* suggested = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(
                hwnd,
                nullptr,
                suggested->left,
                suggested->top,
                suggested->right - suggested->left,
                suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            rebuild_fonts_and_relayout(st, new_dpi);
        }
        return 0;

    case WM_TIMER:
        if (!st) break;
        if (wp == kTimerSelfTest) {
            KillTimer(hwnd, kTimerSelfTest);
            st->self_test_ok = (SendMessageW(st->cmb_windows, CB_GETCOUNT, 0, 0) >= 0) &&
                               (SendMessageW(st->cmb_profiles, CB_GETCOUNT, 0, 0) >= 2) &&
                               (SendMessageW(st->cmb_fps, CB_GETCOUNT, 0, 0) >= 8) &&
                               (GetWindowTextLengthW(st->lbl_header) > 5);
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        if (wp == kTimerPoll) {
            if (!st->session_running.load() && !IsWindowEnabled(st->btn_refresh)) {
                update_controls_enabled(st);
            }
            update_status_text(st);
            if (!st->session_running.load()) {
                const auto s = read_settings_from_ui(st);
                if (s.auto_attach && !st->auto_attach_suppressed.load() && !s.window_filter.empty()) {
                    HWND match = ofg::find_window_by_title_substr(utf8_to_wide(s.window_filter));
                    if (match) {
                        int tlen = GetWindowTextLengthW(match);
                        if (tlen > 0) {
                            std::wstring tw(static_cast<size_t>(tlen) + 1, L'\0');
                            int got = GetWindowTextW(match, tw.data(), tlen + 1);
                            if (got > 0) {
                                tw.resize(static_cast<size_t>(got));
                                if (const auto* prof = ofg::find_matching_profile(st->settings, wide_to_utf8(tw))) {
                                    ofg::UserSettings next = s;
                                    ofg::apply_profile_to_settings(next, *prof);
                                    next.window_filter = s.window_filter;
                                    st->settings = next;
                                    apply_settings_to_ui(st, st->settings);
                                    populate_profile_list(st, prof->name);
                                }
                            }
                        }
                        start_session_for_hwnd(st, match);
                    }
                }
            }
            return 0;
        }
        break;

    case WM_CLOSE:
        if (st) {
            if (!st->self_test_mode) {
                ofg::save_user_settings(st->settings_path, read_settings_from_ui(st));
            }
            stop_active_session(st, true);
            KillTimer(hwnd, kTimerPoll);
            UnregisterHotKey(hwnd, kPanicHotkeyId);
            remove_tray_icon(st);
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (st) {
            if (st->ui_font) DeleteObject(st->ui_font);
            if (st->bold_font) DeleteObject(st->bold_font);
        }
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmd_line, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RoInitialize(RO_INIT_MULTITHREADED);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);

    const std::wstring cmd_w = cmd_line ? std::wstring(cmd_line) : std::wstring();
    const bool self_test = cmd_w.find(L"--self-test-gui") != std::wstring::npos;
    const bool force_minimized = cmd_w.find(L"--minimized") != std::wstring::npos;

    HANDLE single_mutex = nullptr;
    if (!self_test) {
        single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\OpenFrameGenGuiMutex");
        if (single_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND existing = FindWindowW(L"OpenFrameGenGuiClass", nullptr);
            if (existing) {
                ShowWindow(existing, SW_SHOW);
                ShowWindow(existing, SW_RESTORE);
                SetForegroundWindow(existing);
            }
            CloseHandle(single_mutex);
            RoUninitialize();
            return 0;
        }
    }

    GuiState state{};
    state.hinst = hInst;
    state.self_test_mode = self_test;
    state.app_icon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
    if (!state.app_icon) {
        state.app_icon = LoadIconW(nullptr, IDI_APPLICATION);
    }

    if (self_test) {
        wchar_t tmp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tmp);
        state.settings_path = std::filesystem::path(tmp) / L"ofg_gui_self_test_settings.json";
        ofg::UserSettings test_s{};
        test_s.window_filter = "Genshin Impact";
        test_s.target_fps_mode = "2x";
        test_s.backend = "nvof";
        test_s.vrr_clamp = true;
        test_s.show_fps_overlay = true;
        test_s.start_minimized = true;

        ofg::WindowProfile p{};
        p.name = "Genshin Impact";
        p.window_filter = "Genshin Impact";
        p.target_fps_mode = "165";
        p.backend = "nvof";
        p.hud_strength = "strong";
        p.vrr_clamp = true;
        p.show_fps_overlay = true;
        ofg::upsert_profile(test_s, p);

        ofg::save_user_settings(state.settings_path, test_s);
        state.settings = ofg::load_user_settings(state.settings_path);
        std::error_code ec;
        std::filesystem::remove(state.settings_path, ec);

        ofg::TargetRateConfig rate_check{};
        bool mult_ok = ofg::parse_target_fps_mode("2.5x (Input)", rate_check) &&
                       std::abs(rate_check.multiplier - 2.5) < 1e-6;
        const auto* matched = ofg::find_matching_profile(state.settings, "Genshin Impact - 6.0");

        if (state.settings.target_fps_mode != "2x" ||
            state.settings.backend != "nvof" ||
            !state.settings.vrr_clamp ||
            !state.settings.show_fps_overlay ||
            !state.settings.start_minimized ||
            !matched || matched->target_fps_mode != "165" ||
            !mult_ok) {
            RoUninitialize();
            return 2;
        }
    } else {
        state.settings_path = ofg::default_settings_path();
        state.settings = ofg::load_user_settings(state.settings_path);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = gui_wnd_proc;
    wc.hInstance = hInst;
    wc.hIcon = state.app_icon;
    wc.hIconSm = state.app_icon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"OpenFrameGenGuiClass";
    RegisterClassExW(&wc);

    const UINT sys_dpi = GetDpiForSystem();
    const int cw = MulDiv(540, static_cast<int>(sys_dpi), 96);
    const int ch = MulDiv(486, static_cast<int>(sys_dpi), 96);
    RECT adj{0, 0, cw, ch};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectExForDpi(&adj, style, FALSE, 0, sys_dpi);

    HWND hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"OpenFrameGen",
        style,
        CW_USEDEFAULT, CW_USEDEFAULT,
        adj.right - adj.left,
        adj.bottom - adj.top,
        nullptr, nullptr, hInst, &state);
    if (!hwnd) {
        if (single_mutex) CloseHandle(single_mutex);
        RoUninitialize();
        return 1;
    }

    if (self_test) {
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    } else if (force_minimized || state.settings.start_minimized) {
        ShowWindow(hwnd, SW_HIDE);
    } else {
        ShowWindow(hwnd, nCmdShow);
    }
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (single_mutex) {
        CloseHandle(single_mutex);
    }
    RoUninitialize();
    if (self_test && !state.self_test_ok) {
        return 3;
    }
    return 0;
}
