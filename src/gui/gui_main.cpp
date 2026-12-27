#include "app/live_session.h"
#include "app/updater.h"
#include "app/user_settings.h"
#include "app/window_finder.h"
#include "core/config.h"
#include "gpu/d3d11_context.h"
#include "gpu/nvof_probe.h"
#include "gui/gui_theme.h"
#include "gui/settings_window.h"
#include "gui/test_window.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <commctrl.h>
#include <dwmapi.h>
#include <objidl.h>
#include <roapi.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <windows.h>

using namespace ofg_gui;

#ifndef OFG_VERSION_STRING
#define OFG_VERSION_STRING "0.2.0"
#endif

namespace {

constexpr UINT kWmTrayIcon = WM_APP + 1;
constexpr UINT kWmSessionEnded = WM_APP + 2;
constexpr UINT kWmUpdateCheckDone = WM_APP + 3;
constexpr UINT kWmUpdateApplyDone = WM_APP + 4;
constexpr UINT_PTR kTimerPoll = 1;
constexpr UINT_PTR kTimerSelfTest = 2;
constexpr int kPanicHotkeyId = 1;
UINT g_wm_activate_existing = 0;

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
constexpr int kIdQualityCombo = 1019;
constexpr int kIdAdapterCombo = 1020;
constexpr int kIdTestModeBtn = 1021;
constexpr int kIdUpdatesBtn = 1022;
constexpr int kIdSettingsBtn = 1023;

constexpr UINT kTrayCmdShow = 2001;
constexpr UINT kTrayCmdToggle = 2002;
constexpr UINT kTrayCmdCheckUpdates = 2003;
constexpr UINT kTrayCmdExit = 2004;
constexpr UINT kTrayCmdAutoUpdateCheck = 2005;
constexpr UINT kTrayCmdSettings = 2006;
constexpr UINT kTrayCmdAutoInstall = 2007;

constexpr uint64_t kUpdateCheckIntervalMs = 24ull * 60 * 60 * 1000;
constexpr uint64_t kUpdateRetryIntervalMs = 30ull * 60 * 1000;

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif

enum class StatusSeverity {
    Idle = 0,
    Armed = 1,
    Active = 2,
    Error = 3
};

struct LayoutItem {
    HWND hwnd = nullptr;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int font_kind = 0; // 0 = regular, 1 = semibold, 2 = title, 3 = small
};

struct GuiState {
    HINSTANCE hinst = nullptr;
    HWND hwnd = nullptr;
    HFONT ui_font = nullptr;
    HFONT bold_font = nullptr;
    HFONT title_font = nullptr;
    HFONT small_font = nullptr;
    HICON app_icon = nullptr;
    NOTIFYICONDATAW tray_nid{};
    bool tray_added = false;
    bool self_test_mode = false;
    bool self_test_ok = false;

    ThemePalette theme{};
    HBRUSH brush_canvas = nullptr;
    HBRUSH brush_card = nullptr;
    HBRUSH brush_input = nullptr;
    HBRUSH brush_pill = nullptr;
    UINT current_dpi = 96;
    int hdr_badge_x = 194;
    int hdr_badge_w = 48;
    int hdr_pill_x = 252;
    int hdr_pill_w = 312;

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
    HWND cmb_quality = nullptr;
    HWND cmb_hud = nullptr;
    HWND cmb_adapter = nullptr;
    HWND chk_vrr_clamp = nullptr;
    HWND chk_tearing = nullptr;
    HWND chk_fps_overlay = nullptr;
    HWND chk_start_minimized = nullptr;
    HWND btn_start_stop = nullptr;
    HWND btn_test_mode = nullptr;
    HWND btn_settings = nullptr;
    HWND btn_updates = nullptr;
    HWND btn_tray = nullptr;
    HWND lbl_status = nullptr;
    std::vector<LayoutItem> layout_items;
    std::unique_ptr<TestWindow> test_window;
    std::unique_ptr<SettingsWindow> settings_window;

    std::unordered_map<int, bool> toggle_states;
    int hovered_ctrl_id = 0;

    std::vector<ofg::WindowEntry> listed_windows;
    std::vector<ofg::AdapterCandidate> listed_adapters;
    std::vector<ofg::WindowProfile> community_profiles;
    std::vector<ofg::WindowProfile> displayed_profiles;
    std::vector<std::wstring> registered_game_exes;
    ofg::UserSettings settings;
    std::filesystem::path settings_path;

    std::atomic<bool> session_running{false};
    std::atomic<bool> auto_attach_suppressed{false};
    std::atomic<bool> update_check_running{false};
    bool update_check_interactive = false;
    bool update_apply_unattended = false;
    // A background check found something; act on it once nothing is running.
    bool update_result_pending = false;
    uint64_t next_update_check_ms = 0;
    std::string notified_update_version;
    std::atomic<bool> closing{false};
    ofg::UpdateCheckResult last_update_result{};
    ofg::UpdateApplyResult last_update_apply{};
    std::thread update_thread;
    uint32_t session_gen = 0;
    bool suppress_ui_events = false;
    ofg::LiveSessionController controller;
    std::thread session_thread;
    ofg::LiveSessionStats last_stats{};
    std::wstring hardware_summary = L"Detecting D3D11 GPU...";
    std::wstring last_error;
    std::wstring info_notice;
    std::wstring active_session_profile;
    std::wstring last_status_text;
    uint64_t poll_ticks = 0;
    StatusSeverity status_severity = StatusSeverity::Idle;
};

int scaled(HWND hwnd, int px) {
    return scaled_for_dpi(GetDpiForWindow(hwnd), px);
}

void set_font(HWND child, HFONT font) {
    SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
}

bool get_toggle(const GuiState* st, int id) {
    auto it = st->toggle_states.find(id);
    return (it != st->toggle_states.end()) && it->second;
}

void set_toggle(GuiState* st, int id, HWND ctrl, bool value) {
    st->toggle_states[id] = value;
    if (ctrl) {
        InvalidateRect(ctrl, nullptr, FALSE);
    }
}

LRESULT CALLBACK owner_btn_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref_data) {
    auto* st = reinterpret_cast<GuiState*>(ref_data);
    if (msg == WM_MOUSEMOVE) {
        const int id = GetDlgCtrlID(hwnd);
        if (st && st->hovered_ctrl_id != id) {
            st->hovered_ctrl_id = id;
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    } else if (msg == WM_MOUSELEAVE) {
        if (st && st->hovered_ctrl_id == GetDlgCtrlID(hwnd)) {
            st->hovered_ctrl_id = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, owner_btn_subclass_proc, uid);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK combo_border_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref_data) {
    auto* st = reinterpret_cast<GuiState*>(ref_data);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, combo_border_subclass_proc, uid);
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    LRESULT lr = DefSubclassProc(hwnd, msg, wp, lp);
    if (msg == WM_PAINT && st) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        if (rc.right > 4 && rc.bottom > 4) {
            HDC hdc = GetDC(hwnd);
            if (hdc) {
                const bool enabled = IsWindowEnabled(hwnd) != FALSE;
                const bool focused = (GetFocus() == hwnd);
                COLORREF border_col = focused ? st->theme.btn_pri_bg : st->theme.border_input;
                if (!enabled) {
                    border_col = st->theme.border_card;
                }

                if (st->theme.dark) {
                    COMBOBOXINFO cbi{sizeof(cbi)};
                    if (GetComboBoxInfo(hwnd, &cbi) &&
                        cbi.rcButton.right > cbi.rcButton.left &&
                        cbi.rcButton.bottom > cbi.rcButton.top) {
                        RECT btn_rc = cbi.rcButton;
                        btn_rc.left = std::max<LONG>(2, btn_rc.left);
                        btn_rc.top = 2;
                        btn_rc.right = std::min<LONG>(rc.right - 2, btn_rc.right);
                        btn_rc.bottom = rc.bottom - 2;
                        HBRUSH btn_br = CreateSolidBrush(enabled ? st->theme.btn_sec_bg : st->theme.bg_card);
                        FillRect(hdc, &btn_rc, btn_br);
                        DeleteObject(btn_br);

                        Gdiplus::Graphics g(hdc);
                        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                        const float cx = 0.5f * static_cast<float>(btn_rc.left + btn_rc.right);
                        const float cy = 0.5f * static_cast<float>(btn_rc.top + btn_rc.bottom);
                        const float d = static_cast<float>(scaled_for_dpi(st->current_dpi, 3));
                        Gdiplus::Pen chev_pen(
                            gp_color(enabled ? st->theme.text_primary : st->theme.text_muted),
                            1.4f);
                        chev_pen.SetStartCap(Gdiplus::LineCapRound);
                        chev_pen.SetEndCap(Gdiplus::LineCapRound);
                        chev_pen.SetLineJoin(Gdiplus::LineJoinRound);
                        Gdiplus::PointF pts[3] = {
                            {cx - d, cy - d * 0.45f},
                            {cx, cy + d * 0.55f},
                            {cx + d, cy - d * 0.45f}
                        };
                        g.DrawLines(&chev_pen, pts, 3);
                    }
                }

                HPEN outer_pen = CreatePen(PS_SOLID, 1, st->theme.bg_card);
                HPEN inner_pen = CreatePen(PS_SOLID, 1, border_col);
                HGDIOBJ old_brush = SelectObject(hdc, GetStockObject(HOLLOW_BRUSH));
                HGDIOBJ old_pen = SelectObject(hdc, outer_pen);
                Rectangle(hdc, 0, 0, rc.right, rc.bottom);
                SelectObject(hdc, inner_pen);
                Rectangle(hdc, 1, 1, rc.right - 1, rc.bottom - 1);
                SelectObject(hdc, old_pen);
                SelectObject(hdc, old_brush);
                DeleteObject(outer_pen);
                DeleteObject(inner_pen);
                ReleaseDC(hwnd, hdc);
            }
        }
    }
    return lr;
}

void refresh_brushes(GuiState* st) {
    if (st->brush_canvas) DeleteObject(st->brush_canvas);
    if (st->brush_card) DeleteObject(st->brush_card);
    if (st->brush_input) DeleteObject(st->brush_input);
    if (st->brush_pill) DeleteObject(st->brush_pill);
    st->brush_canvas = CreateSolidBrush(st->theme.bg_canvas);
    st->brush_card = CreateSolidBrush(st->theme.bg_card);
    st->brush_input = CreateSolidBrush(st->theme.bg_input);
    st->brush_pill = CreateSolidBrush(st->theme.pill_bg);
}

void compute_header_metrics(GuiState* st) {
    if (!st->hwnd || !st->title_font || !st->small_font) return;
    HDC hdc = GetDC(st->hwnd);
    if (!hdc) return;

    auto unscale = [&](int px) -> int {
        const int d = static_cast<int>(st->current_dpi > 0 ? st->current_dpi : 96);
        return MulDiv(px, 96, d);
    };

    HGDIOBJ old_f = SelectObject(hdc, st->title_font);
    RECT trc{0, 0, 0, 0};
    DrawTextW(hdc, L"OpenFrameGen", -1, &trc, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    const int title_w_96 = unscale(trc.right - trc.left);

    SelectObject(hdc, st->small_font);
    std::wstring ver_w = L"v" + utf8_to_wide(OFG_VERSION_STRING);
    RECT vrc{0, 0, 0, 0};
    DrawTextW(hdc, ver_w.c_str(), -1, &vrc, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    const int ver_w_96 = std::max(44, unscale(vrc.right - vrc.left) + 14);

    SelectObject(hdc, old_f);
    ReleaseDC(st->hwnd, hdc);

    st->hdr_badge_x = 50 + title_w_96 + 10;
    st->hdr_badge_w = ver_w_96;
    st->hdr_pill_x = st->hdr_badge_x + st->hdr_badge_w + 10;
    st->hdr_pill_w = std::max(140, 564 - st->hdr_pill_x);

    for (auto& item : st->layout_items) {
        if (item.hwnd == st->lbl_header) {
            item.x = st->hdr_pill_x + 10;
            item.y = 16;
            item.w = std::max(120, st->hdr_pill_w - 20);
            item.h = 22;
            MoveWindow(
                item.hwnd,
                scaled_for_dpi(st->current_dpi, item.x),
                scaled_for_dpi(st->current_dpi, item.y),
                scaled_for_dpi(st->current_dpi, item.w),
                scaled_for_dpi(st->current_dpi, item.h),
                TRUE);
            break;
        }
    }
}

void apply_theme_to_window_and_children(GuiState* st) {
    st->theme = make_palette(query_system_prefers_dark());
    refresh_brushes(st);
    set_uxtheme_app_mode(st->theme.dark);
    allow_dark_mode_for_window(st->hwnd, st->theme.dark);

    BOOL dark_val = st->theme.dark ? TRUE : FALSE;
    DwmSetWindowAttribute(st->hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_val, sizeof(dark_val));
    DWORD corner_pref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(st->hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner_pref, sizeof(corner_pref));
    COLORREF dwm_border = st->theme.border_card;
    DwmSetWindowAttribute(st->hwnd, DWMWA_BORDER_COLOR, &dwm_border, sizeof(dwm_border));

    const wchar_t* cfd_theme = st->theme.dark ? L"DarkMode_CFD" : L"Explorer";
    const wchar_t* exp_theme = st->theme.dark ? L"DarkMode_Explorer" : L"Explorer";
    for (HWND cmb : {st->cmb_windows, st->cmb_profiles, st->cmb_fps, st->cmb_backend, st->cmb_quality, st->cmb_hud, st->cmb_adapter}) {
        if (!cmb) continue;
        allow_dark_mode_for_window(cmb, st->theme.dark);
        SetWindowTheme(cmb, cfd_theme, nullptr);
        SendMessageW(cmb, WM_THEMECHANGED, 0, 0);
        COMBOBOXINFO cbi{sizeof(cbi)};
        if (GetComboBoxInfo(cmb, &cbi)) {
            if (cbi.hwndItem && cbi.hwndItem != cmb) {
                allow_dark_mode_for_window(cbi.hwndItem, st->theme.dark);
                SetWindowTheme(cbi.hwndItem, exp_theme, nullptr);
            }
            if (cbi.hwndList) {
                allow_dark_mode_for_window(cbi.hwndList, st->theme.dark);
                SetWindowTheme(cbi.hwndList, exp_theme, nullptr);
            }
        }
    }
    if (st->edt_filter) {
        allow_dark_mode_for_window(st->edt_filter, st->theme.dark);
        SetWindowTheme(st->edt_filter, exp_theme, nullptr);
        SendMessageW(st->edt_filter, WM_THEMECHANGED, 0, 0);
    }
    InvalidateRect(st->hwnd, nullptr, TRUE);
}

void rebuild_fonts_and_relayout(GuiState* st, UINT dpi) {
    st->current_dpi = dpi > 0 ? dpi : 96;
    HFONT new_ui = CreateFontW(-scaled_for_dpi(st->current_dpi, 13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT new_bold = CreateFontW(-scaled_for_dpi(st->current_dpi, 13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT new_title = CreateFontW(-scaled_for_dpi(st->current_dpi, 18), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT new_small = CreateFontW(-scaled_for_dpi(st->current_dpi, 12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    for (const auto& item : st->layout_items) {
        if (!item.hwnd) continue;
        HFONT f = new_ui;
        if (item.font_kind == 1) f = new_bold;
        else if (item.font_kind == 2) f = new_title;
        else if (item.font_kind == 3) f = new_small;
        set_font(item.hwnd, f);
        MoveWindow(
            item.hwnd,
            scaled_for_dpi(st->current_dpi, item.x),
            scaled_for_dpi(st->current_dpi, item.y),
            scaled_for_dpi(st->current_dpi, item.w),
            scaled_for_dpi(st->current_dpi, item.h),
            TRUE);
    }

    if (st->ui_font) DeleteObject(st->ui_font);
    if (st->bold_font) DeleteObject(st->bold_font);
    if (st->title_font) DeleteObject(st->title_font);
    if (st->small_font) DeleteObject(st->small_font);
    st->ui_font = new_ui;
    st->bold_font = new_bold;
    st->title_font = new_title;
    st->small_font = new_small;
    compute_header_metrics(st);
    InvalidateRect(st->hwnd, nullptr, TRUE);
}

std::string trim_ascii_gui(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

void populate_window_list(GuiState* st) {
    SendMessageW(st->cmb_windows, CB_RESETCONTENT, 0, 0);
    const auto raw_windows = ofg::enumerate_capturable_windows();
    const auto running_exes = st->self_test_mode ? std::vector<std::wstring>{} : ofg::snapshot_running_exe_names();
    const auto game_paths = st->self_test_mode ? std::vector<std::filesystem::path>{} : ofg::query_registered_game_paths();
    const auto ranked = ofg::filter_and_rank_window_candidates(
        raw_windows,
        st->registered_game_exes,
        [st](const ofg::WindowEntry& w) {
            return ofg::find_matching_profile_in_list(
                       st->displayed_profiles,
                       wide_to_utf8(w.title),
                       wide_to_utf8(w.exe_name)) != nullptr;
        },
        utf8_to_wide(st->settings.window_filter),
        [st](const ofg::WindowEntry& w) {
            return ofg::is_anticheat_game_allowed(st->settings, w.exe_name);
        },
        running_exes,
        game_paths);

    st->listed_windows = std::move(ranked.candidates);
    SendMessageW(
        st->cmb_windows,
        CB_ADDSTRING,
        0,
        reinterpret_cast<LPARAM>(L"(Select a game window, or enter Title Match)"));

    for (size_t i = 0; i < st->listed_windows.size(); ++i) {
        const auto& w = st->listed_windows[i];
        LONG width = w.bounds.right - w.bounds.left;
        LONG height = w.bounds.bottom - w.bounds.top;
        std::wostringstream oss;
        oss << w.title << L"  [";
        if (!w.exe_name.empty()) {
            oss << w.exe_name << L" \u00B7 ";
        }
        oss << width << L"x" << height;
        if (i < ranked.candidate_anticheat.size() && ranked.candidate_anticheat[i].detected) {
            const bool ac_allowed = ofg::is_anticheat_game_allowed(st->settings, w.exe_name);
            oss << L" \u00B7 " << utf8_to_wide(ranked.candidate_anticheat[i].anticheat_name)
                << (ac_allowed ? L" (Allowed)" : L" (Blocked)");
        }
        oss << L"]";
        SendMessageW(st->cmb_windows, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(oss.str().c_str()));
    }

    const int sel_idx = (ranked.recommended_index >= 0) ? (ranked.recommended_index + 1) : 0;
    SendMessageW(st->cmb_windows, CB_SETCURSEL, static_cast<WPARAM>(sel_idx), 0);
}

void populate_adapter_list(GuiState* st, const std::string& selected_adapter) {
    SendMessageW(st->cmb_adapter, CB_RESETCONTENT, 0, 0);
    SendMessageW(st->cmb_adapter, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Auto (High-Performance GPU)"));
    st->listed_adapters = ofg::enumerate_hardware_adapters();
    int sel_idx = 0;
    for (size_t i = 0; i < st->listed_adapters.size(); ++i) {
        const auto& a = st->listed_adapters[i];
        std::wostringstream oss;
        oss << L"[" << a.index << L"] " << a.description
            << L" (" << utf8_to_wide(ofg::vendor_name_from_id(a.vendor_id))
            << L", " << (a.is_uma ? L"iGPU/UMA" : L"Discrete")
            << L", " << a.dedicated_vram_mb << L" MB)";
        SendMessageW(st->cmb_adapter, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(oss.str().c_str()));

        const std::string desc_u8 = wide_to_utf8(a.description);
        if (!selected_adapter.empty() && selected_adapter != "auto" &&
            (selected_adapter == std::to_string(a.index) ||
             _stricmp(selected_adapter.c_str(), desc_u8.c_str()) == 0)) {
            sel_idx = static_cast<int>(i + 1);
        }
    }
    SendMessageW(st->cmb_adapter, CB_SETCURSEL, static_cast<WPARAM>(sel_idx), 0);
}

void populate_profile_list(GuiState* st, const std::string& select_name = {}) {
    SendMessageW(st->cmb_profiles, CB_RESETCONTENT, 0, 0);
    SendMessageW(st->cmb_profiles, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"(Global / Custom)"));
    st->displayed_profiles = ofg::merged_profiles(st->settings, st->community_profiles);
    int sel_idx = 0;
    for (size_t i = 0; i < st->displayed_profiles.size(); ++i) {
        const auto& p = st->displayed_profiles[i];
        std::string label_u8 = p.name;
        if (p.is_community) {
            label_u8 += "  [Community]";
        }
        label_u8 += "  [" + p.target_fps_mode + "]";
        std::wstring label = utf8_to_wide(label_u8);
        SendMessageW(st->cmb_profiles, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (!select_name.empty() && _stricmp(p.name.c_str(), select_name.c_str()) == 0) {
            sel_idx = static_cast<int>(i + 1);
        }
    }
    SendMessageW(st->cmb_profiles, CB_SETCURSEL, static_cast<WPARAM>(sel_idx), 0);
}

bool read_validated_target_fps(
    const GuiState* st,
    std::string& out_normalized,
    std::wstring& out_raw_text,
    bool from_selchange = false) {
    std::wstring fps_txt;
    if (from_selchange) {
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
    }
    if (fps_txt.empty()) {
        fps_txt = get_control_text(st->cmb_fps);
    }
    out_raw_text = utf8_to_wide(trim_ascii_gui(wide_to_utf8(fps_txt)));
    std::string fps_u8 = trim_ascii_gui(wide_to_utf8(fps_txt));
    std::string fps_lower = fps_u8;
    for (char& ch : fps_lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (fps_lower == "auto" || fps_lower.find("auto (") == 0) {
        out_normalized = "auto";
        return true;
    }
    const size_t paren = fps_u8.find(" (");
    if (paren != std::string::npos) {
        fps_u8 = trim_ascii_gui(fps_u8.substr(0, paren));
    }
    ofg::TargetRateConfig rate_chk{};
    if (!ofg::parse_target_fps_mode(fps_u8, rate_chk)) {
        return false;
    }
    out_normalized = fps_u8;
    return true;
}

ofg::UserSettings read_settings_from_ui(GuiState* st, bool fps_from_selchange = false) {
    ofg::UserSettings s = st->settings;
    s.window_filter = wide_to_utf8(get_control_text(st->edt_filter));
    s.auto_attach = get_toggle(st, kIdAutoAttachChk);
    s.vrr_clamp = get_toggle(st, kIdVrrClampChk);
    s.allow_tearing = get_toggle(st, kIdTearingChk);
    s.show_fps_overlay = get_toggle(st, kIdFpsOverlayChk);
    s.start_minimized = get_toggle(st, kIdStartMinChk);

    std::string validated_fps;
    std::wstring raw_fps;
    if (read_validated_target_fps(st, validated_fps, raw_fps, fps_from_selchange)) {
        s.target_fps_mode = validated_fps;
    }

    LRESULT b_idx = SendMessageW(st->cmb_backend, CB_GETCURSEL, 0, 0);
    if (b_idx == 1) s.backend = "nvof";
    else if (b_idx == 2) s.backend = "hlsl";
    else s.backend = "auto";

    LRESULT q_idx = SendMessageW(st->cmb_quality, CB_GETCURSEL, 0, 0);
    if (q_idx == 1) s.quality = "quality";
    else if (q_idx == 2) s.quality = "balanced";
    else if (q_idx == 3) s.quality = "performance";
    else s.quality = "auto";

    LRESULT h_idx = SendMessageW(st->cmb_hud, CB_GETCURSEL, 0, 0);
    if (h_idx == 1) s.hud_strength = "strong";
    else if (h_idx == 2) s.hud_strength = "off";
    else if (h_idx == 3) s.hud_strength = "custom";
    else s.hud_strength = "standard";
    s.shader_params = ofg::resolve_shader_params(s.hud_strength, s.shader_params);

    LRESULT a_idx = SendMessageW(st->cmb_adapter, CB_GETCURSEL, 0, 0);
    if (a_idx > 0 && static_cast<size_t>(a_idx - 1) < st->listed_adapters.size()) {
        s.adapter = wide_to_utf8(st->listed_adapters[static_cast<size_t>(a_idx - 1)].description);
    } else {
        s.adapter = "auto";
    }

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
    set_toggle(st, kIdAutoAttachChk, st->chk_auto_attach, s.auto_attach);
    set_toggle(st, kIdVrrClampChk, st->chk_vrr_clamp, s.vrr_clamp);
    set_toggle(st, kIdTearingChk, st->chk_tearing, s.allow_tearing);
    set_toggle(st, kIdFpsOverlayChk, st->chk_fps_overlay, s.show_fps_overlay);
    set_toggle(st, kIdStartMinChk, st->chk_start_minimized, s.start_minimized);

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

    if (s.quality == "quality") SendMessageW(st->cmb_quality, CB_SETCURSEL, 1, 0);
    else if (s.quality == "balanced") SendMessageW(st->cmb_quality, CB_SETCURSEL, 2, 0);
    else if (s.quality == "performance") SendMessageW(st->cmb_quality, CB_SETCURSEL, 3, 0);
    else SendMessageW(st->cmb_quality, CB_SETCURSEL, 0, 0);

    if (s.hud_strength == "strong") SendMessageW(st->cmb_hud, CB_SETCURSEL, 1, 0);
    else if (s.hud_strength == "off") SendMessageW(st->cmb_hud, CB_SETCURSEL, 2, 0);
    else if (s.hud_strength == "custom") SendMessageW(st->cmb_hud, CB_SETCURSEL, 3, 0);
    else SendMessageW(st->cmb_hud, CB_SETCURSEL, 0, 0);

    int ad_sel = 0;
    if (!s.adapter.empty() && s.adapter != "auto") {
        for (size_t i = 0; i < st->listed_adapters.size(); ++i) {
            const std::string desc_u8 = wide_to_utf8(st->listed_adapters[i].description);
            if (s.adapter == std::to_string(st->listed_adapters[i].index) ||
                _stricmp(s.adapter.c_str(), desc_u8.c_str()) == 0) {
                ad_sel = static_cast<int>(i + 1);
                break;
            }
        }
    }
    SendMessageW(st->cmb_adapter, CB_SETCURSEL, static_cast<WPARAM>(ad_sel), 0);
}

ofg::LiveSessionOptions build_session_options(const ofg::UserSettings& s, HWND target_hwnd) {
    ofg::LiveSessionOptions opts{};
    opts.target_hwnd = target_hwnd;
    opts.allow_tearing = s.allow_tearing;
    opts.show_fps_overlay = s.show_fps_overlay;
    ofg::WindowEntry target_entry{};
    opts.allow_anticheat = target_hwnd &&
        ofg::resolve_window_process_entry(target_hwnd, target_entry) &&
        ofg::is_anticheat_game_allowed(s, target_entry.exe_name);
    opts.install_console_handler = false;
    opts.register_panic_hotkey = false; // GUI owns Ctrl+Shift+F12 globally

    opts.app_cfg.rate.vrr_ceiling_clamp = s.vrr_clamp;
    if (!ofg::parse_target_fps_mode(s.target_fps_mode, opts.app_cfg.rate)) {
        opts.app_cfg.rate.target_fps = 144.0;
    }

    if (s.backend == "nvof") opts.app_cfg.backend = ofg::BackendKind::NvOf;
    else if (s.backend == "hlsl") opts.app_cfg.backend = ofg::BackendKind::Hlsl;
    else opts.app_cfg.backend = ofg::BackendKind::Auto;

    if (!ofg::parse_quality_preset(s.quality, opts.app_cfg.quality)) {
        opts.app_cfg.quality = ofg::QualityPreset::Auto;
    }

    if (!s.adapter.empty() && s.adapter != "auto") {
        opts.app_cfg.adapter_filter = s.adapter;
    }

    opts.app_cfg.shader = ofg::resolve_shader_params(s.hud_strength, s.shader_params);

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
    EnableWindow(st->cmb_quality, editable);
    EnableWindow(st->cmb_hud, editable);
    EnableWindow(st->cmb_adapter, editable);
    EnableWindow(st->chk_vrr_clamp, editable);
    EnableWindow(st->chk_tearing, editable);
    EnableWindow(st->chk_fps_overlay, editable);
    if (st->btn_test_mode) {
        EnableWindow(st->btn_test_mode, editable);
        InvalidateRect(st->btn_test_mode, nullptr, FALSE);
    }
    if (st->btn_settings) {
        EnableWindow(st->btn_settings, editable);
        InvalidateRect(st->btn_settings, nullptr, FALSE);
    }
    SetWindowTextW(
        st->btn_start_stop,
        st->session_running.load() ? L"Stop (Ctrl+Shift+F12)" : L"Start Frame Generation");
    InvalidateRect(st->btn_start_stop, nullptr, FALSE);
}

std::wstring describe_exit_reason(const std::string& reason) {
    if (reason == "stopped_by_user" || reason == "completed" || reason == "max_seconds_elapsed") return L"Stopped";
    if (reason == "panic_hotkey") return L"Stopped with Ctrl+Shift+F12";
    if (reason == "target_window_closed") return L"Stopped: the game window closed";
    if (reason == "watchdog_stall_timeout") return L"Stopped: rendering stalled for 3 seconds";
    if (reason == "dxgi_device_lost") return L"Stopped: the graphics driver reset. Start again to continue";
    return L"Stopped (" + utf8_to_wide(reason) + L")";
}

void update_status_text(GuiState* st) {
    std::wstring next_text;
    StatusSeverity next_sev = StatusSeverity::Idle;

    if (st->session_running.load()) {
        std::wostringstream oss;
        std::wstring backend = utf8_to_wide(st->controller.active_backend());
        std::wstring quality = utf8_to_wide(st->controller.active_quality());
        if (backend.empty()) backend = L"...";
        oss << L"Active \u00B7 " << backend;
        if (!quality.empty()) oss << L" (" << quality << L")";
        if (!st->active_session_profile.empty()) oss << L" \u00B7 " << st->active_session_profile;
        oss << L" \u00B7 " << std::fixed << std::setprecision(1) << st->controller.effective_target_hz.load() << L" Hz";
        if (st->controller.overlay_paused.load()) {
            oss << L" \u00B7 Paused (Alt+Tab / Minimized)";
            next_sev = StatusSeverity::Armed;
        } else {
            oss << L" \u00B7 Cap " << st->controller.captured_frames.load()
                << L" \u00B7 Pres " << st->controller.presented_frames.load()
                << L" \u00B7 " << std::setprecision(2) << st->controller.recent_present_dt_ms.load() << L" ms";
            next_sev = StatusSeverity::Active;
        }
        next_text = oss.str();
    } else if (!st->last_error.empty()) {
        next_text = st->last_error;
        next_sev = StatusSeverity::Error;
    } else if (!st->info_notice.empty()) {
        next_text = st->info_notice;
        next_sev = StatusSeverity::Idle;
    } else {
        const auto s = read_settings_from_ui(st);
        if (s.auto_attach && !st->auto_attach_suppressed.load()) {
            if (!s.window_filter.empty()) {
                next_text = L"Armed \u00B7 Waiting for window matching \"" + utf8_to_wide(s.window_filter) + L"\"";
            } else {
                next_text = L"Armed \u00B7 Auto-detecting active games & profiles";
            }
            next_sev = StatusSeverity::Armed;
        } else if (!st->last_stats.exit_reason.empty()) {
            std::wostringstream oss;
            oss << describe_exit_reason(st->last_stats.exit_reason);
            if (st->last_stats.achieved_output_fps > 0.0) {
                oss << L" \u00B7 Averaged " << std::fixed << std::setprecision(0)
                    << st->last_stats.achieved_output_fps << L" of " << st->last_stats.effective_target_hz << L" FPS";
            }
            next_text = oss.str();
            next_sev = StatusSeverity::Idle;
        } else {
            next_text = L"Idle \u00B7 Select a running window, load a profile, or arm Auto-attach.";
            next_sev = StatusSeverity::Idle;
        }
    }

    const bool sev_changed = (next_sev != st->status_severity);
    st->status_severity = next_sev;
    if (next_text != st->last_status_text) {
        st->last_status_text = std::move(next_text);
        SetWindowTextW(st->lbl_status, st->last_status_text.c_str());
    }
    if (sev_changed && st->hwnd) {
        RECT dot_rc{
            scaled_for_dpi(st->current_dpi, 22),
            scaled_for_dpi(st->current_dpi, 508),
            scaled_for_dpi(st->current_dpi, 48),
            scaled_for_dpi(st->current_dpi, 550)
        };
        InvalidateRect(st->hwnd, &dot_rc, FALSE);
    }
}

void init_hardware_header(GuiState* st) {
    try {
        int sel_idx = -1;
        std::string sel_filter;
        LRESULT a_idx = st->cmb_adapter ? SendMessageW(st->cmb_adapter, CB_GETCURSEL, 0, 0) : 0;
        if (a_idx > 0 && static_cast<size_t>(a_idx - 1) < st->listed_adapters.size()) {
            sel_idx = st->listed_adapters[static_cast<size_t>(a_idx - 1)].index;
        }
        ofg::D3D11Context ctx(false, sel_idx, sel_filter);
        const auto& info = ctx.adapter_info();
        auto nvof = ofg::probe_nvof_support(ctx.device());
        std::wostringstream oss;
        oss << info.description
            << (info.is_uma ? L" (iGPU)" : L"")
            << (nvof.hardware_available ? L" \u00B7 NVOFA" : L" \u00B7 HLSL")
            << (info.allow_tearing_supported ? L" \u00B7 VRR" : L"");
        st->hardware_summary = oss.str();
    } catch (...) {
        st->hardware_summary = L"Direct3D 11 Frame Generation Ready";
    }
    SetWindowTextW(st->lbl_header, st->hardware_summary.c_str());
    if (st->hwnd) {
        RECT hdr_rc{
            scaled_for_dpi(st->current_dpi, st->hdr_pill_x),
            scaled_for_dpi(st->current_dpi, 12),
            scaled_for_dpi(st->current_dpi, st->hdr_pill_x + st->hdr_pill_w),
            scaled_for_dpi(st->current_dpi, 44)
        };
        InvalidateRect(st->hwnd, &hdr_rc, FALSE);
    }
}

void start_session_for_hwnd(
    GuiState* st,
    HWND target_hwnd,
    const ofg::UserSettings* override_settings = nullptr,
    const std::string& active_profile_name = {}) {
    if (st->session_running.load() || !target_hwnd || !IsWindow(target_hwnd)) {
        return;
    }
    if (st->test_window && st->test_window->is_test_running()) {
        st->test_window->stop_test_session();
    }
    if (st->session_thread.joinable()) {
        st->session_thread.join();
    }

    const uint32_t gen = ++st->session_gen;
    st->settings = read_settings_from_ui(st);
    ofg::save_user_settings(st->settings_path, st->settings);
    const ofg::UserSettings& effective_settings = override_settings ? *override_settings : st->settings;
    st->active_session_profile = utf8_to_wide(active_profile_name);
    st->last_error.clear();
    st->info_notice.clear();
    st->controller.reset();
    st->session_running.store(true);
    update_controls_enabled(st);
    update_status_text(st);

    const ofg::LiveSessionOptions opts = build_session_options(effective_settings, target_hwnd);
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
    st->active_session_profile.clear();
    update_controls_enabled(st);
    update_status_text(st);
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

void open_settings_dialog(GuiState* st, const std::string& suggested_anticheat_exe = {}) {
    if (!st || st->session_running.load() || !st->settings_window) {
        return;
    }
    st->settings = read_settings_from_ui(st);
    st->settings_window->open(
        st->hwnd,
        st->hinst,
        st->app_icon,
        st->settings,
        [st](const ofg::UserSettings& updated) {
            if (updated.auto_install_updates && !st->settings.auto_install_updates) {
                st->next_update_check_ms = 0;
            }
            st->settings = updated;
            apply_settings_to_ui(st, st->settings);
            if (!st->self_test_mode) {
                ofg::save_user_settings(st->settings_path, st->settings);
                populate_window_list(st);
            }
            st->auto_attach_suppressed.store(false);
            st->last_error.clear();
            const size_t ac_count = st->settings.allowed_anticheat_games.size();
            st->info_notice = ac_count == 0
                ? L"Settings saved (all kernel anti-cheat games blocked)."
                : (L"Settings saved (" + std::to_wstring(ac_count) + L" anti-cheat game(s) allowed).");
            update_status_text(st);
        },
        st->self_test_mode,
        suggested_anticheat_exe);
}

bool confirm_or_block_anticheat_target(GuiState* st, HWND target_hwnd) {
    if (!st) {
        return false;
    }
    ofg::WindowEntry entry{};
    if (!ofg::resolve_window_process_entry(target_hwnd, entry)) {
        return false;
    }
    const ofg::AntiCheatDetection ac = ofg::detect_anticheat_game(entry);
    if (!ac.detected || ofg::is_anticheat_game_allowed(st->settings, entry.exe_name)) {
        return true;
    }

    const std::wstring target_label = !entry.title.empty() ? entry.title : entry.exe_name;
    const std::wstring exe_label = !entry.exe_name.empty() ? entry.exe_name : target_label;
    const std::wstring ac_name = utf8_to_wide(ac.anticheat_name);
    st->last_error.clear();
    st->info_notice = L"Blocked " + target_label + L" (" + ac_name + L") \u00B7 Allow per-game in Settings.";
    update_status_text(st);

    if (!st->self_test_mode) {
        constexpr int kBtnOpenSettings = 101;
        constexpr int kBtnCancel = 102;
        TASKDIALOG_BUTTON buttons[2]{
            {kBtnOpenSettings, L"Open Settings..."},
            {kBtnCancel, L"Cancel"},
        };
        std::wstring main_inst = L"Cannot attach to " + target_label + L" (" + ac_name + L")";
        std::wstring content =
            L"Attaching to games protected by kernel anti-cheat (" + ac_name +
            L") is blocked by default.\n\n"
            L"Although OpenFrameGen uses out-of-process capture with no DLL injection or OpenProcess, "
            L"kernel drivers can still flag, block, or penalize topmost overlays and screen capture, "
            L"and generated frames add latency.\n\n"
            L"To allow attaching to " + exe_label +
            L" at your own risk, open Settings and add this game to the per-game allowlist.";
        TASKDIALOGCONFIG tdc{};
        tdc.cbSize = sizeof(tdc);
        tdc.hwndParent = st->hwnd;
        tdc.hInstance = st->hinst;
        tdc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_COMMAND_LINKS;
        tdc.pszMainIcon = TD_WARNING_ICON;
        tdc.pszWindowTitle = L"OpenFrameGen \u2014 Anti-Cheat Protection";
        tdc.pszMainInstruction = main_inst.c_str();
        tdc.pszContent = content.c_str();
        tdc.pButtons = buttons;
        tdc.cButtons = 2;
        tdc.nDefaultButton = kBtnCancel;

        int clicked = kBtnCancel;
        if (SUCCEEDED(TaskDialogIndirect(&tdc, &clicked, nullptr, nullptr)) && clicked == kBtnOpenSettings) {
            open_settings_dialog(st, wide_to_utf8(entry.exe_name));
        }
    }
    return false;
}

void show_tray_menu(GuiState* st) {
    POINT pt{};
    GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kTrayCmdShow, L"Show OpenFrameGen");
    AppendMenuW(
        menu, MF_STRING, kTrayCmdToggle,
        st->session_running.load() ? L"Stop Frame Generation" : L"Start Frame Generation");
    AppendMenuW(
        menu,
        MF_STRING | (st->session_running.load() ? MF_GRAYED : MF_ENABLED),
        kTrayCmdSettings,
        L"Settings...");
    AppendMenuW(menu, MF_STRING, kTrayCmdCheckUpdates, L"Check for Updates...");
    AppendMenuW(
        menu,
        MF_STRING | (st->settings.check_updates_on_startup ? MF_CHECKED : MF_UNCHECKED),
        kTrayCmdAutoUpdateCheck,
        L"Check for Updates Automatically");
    AppendMenuW(
        menu,
        MF_STRING | (st->settings.auto_install_updates ? MF_CHECKED : MF_UNCHECKED),
        kTrayCmdAutoInstall,
        L"Install Updates Automatically");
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

    std::string valid_fps;
    std::wstring raw_fps;
    if (!read_validated_target_fps(st, valid_fps, raw_fps)) {
        st->last_error = L"Invalid Target Rate. Use Auto, 24-500 Hz, or 1.1x-8.0x.";
        update_status_text(st);
        return;
    }

    st->auto_attach_suppressed.store(false);
    st->info_notice.clear();
    st->settings = read_settings_from_ui(st);
    ofg::save_user_settings(st->settings_path, st->settings);

    HWND target = ofg::find_window_by_title_substr(utf8_to_wide(st->settings.window_filter));
    if (!target) {
        LRESULT psel = SendMessageW(st->cmb_profiles, CB_GETCURSEL, 0, 0);
        if (psel > 0 && static_cast<size_t>(psel - 1) < st->displayed_profiles.size()) {
            const auto& prof = st->displayed_profiles[static_cast<size_t>(psel - 1)];
            if (!prof.exe_name.empty()) {
                target = ofg::find_window_by_exe_name(utf8_to_wide(prof.exe_name));
            }
        }
    }
    LRESULT wsel = SendMessageW(st->cmb_windows, CB_GETCURSEL, 0, 0);
    if (!target) {
        if (wsel > 0 && static_cast<size_t>(wsel - 1) < st->listed_windows.size()) {
            target = st->listed_windows[static_cast<size_t>(wsel - 1)].hwnd;
        }
    }
    if (!target || !IsWindow(target)) {
        if (st->settings.window_filter.empty() && wsel <= 0) {
            st->last_error = st->settings.auto_attach
                ? L"No game window selected. Pick a window, enter Title Match, or launch a game for Auto-attach."
                : L"Select a game window, enter Title Match, or enable Auto-attach first.";
        } else {
            st->last_error = L"No matching visible window found. Open the app or click Refresh.";
        }
        update_status_text(st);
        return;
    }
    if (!confirm_or_block_anticheat_target(st, target)) {
        return;
    }
    start_session_for_hwnd(st, target);
}

void draw_owner_button(const GuiState* st, const DRAWITEMSTRUCT* dis) {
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
    const bool hovered = (!disabled && st->hovered_ctrl_id == id);
    const bool focused = (dis->itemState & ODS_FOCUS) != 0;

    // Parent card or canvas background behind rounded corners
    COLORREF parent_bg = (id == kIdStartStopBtn || id == kIdTestModeBtn || id == kIdSettingsBtn ||
                          id == kIdUpdatesBtn || id == kIdTrayBtn)
        ? st->theme.bg_canvas
        : st->theme.bg_card;
    HBRUSH pbr = CreateSolidBrush(parent_bg);
    RECT local_rc{0, 0, w, h};
    FillRect(mem, &local_rc, pbr);
    DeleteObject(pbr);

    Gdiplus::Graphics g(mem);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

    const float radius = static_cast<float>(scaled_for_dpi(st->current_dpi, 6));
    const bool is_primary = (id == kIdStartStopBtn);
    const bool running = st->session_running.load();

    COLORREF fill = st->theme.btn_sec_bg;
    COLORREF border = st->theme.btn_sec_border;
    COLORREF text_col = st->theme.text_primary;

    if (is_primary) {
        if (running) {
            fill = pressed ? st->theme.btn_stop_press : (hovered ? st->theme.btn_stop_hover : st->theme.btn_stop_bg);
            border = fill;
        } else {
            fill = pressed ? st->theme.btn_pri_press : (hovered ? st->theme.btn_pri_hover : st->theme.btn_pri_bg);
            border = fill;
        }
        text_col = RGB(255, 255, 255);
    } else {
        if (disabled) {
            fill = st->theme.dark ? RGB(36, 39, 46) : RGB(246, 247, 249);
            border = st->theme.border_card;
            text_col = st->theme.text_muted;
        } else {
            fill = pressed ? st->theme.btn_sec_press : (hovered ? st->theme.btn_sec_hover : st->theme.btn_sec_bg);
            border = st->theme.btn_sec_border;
        }
    }

    fill_rounded_rect(g, 0.5f, 0.5f, static_cast<float>(w) - 1.5f, static_cast<float>(h) - 1.5f, radius, fill, border, 1.0f);
    if (focused) {
        COLORREF focus_col = is_primary ? RGB(220, 238, 255) : st->theme.btn_pri_bg;
        Gdiplus::GraphicsPath fpath;
        add_rounded_rect(fpath, 2.5f, 2.5f, static_cast<float>(w) - 5.5f, static_cast<float>(h) - 5.5f, std::max(2.0f, radius - 1.5f));
        Gdiplus::Pen fpen(gp_color(focus_col, 180), 1.0f);
        g.DrawPath(&fpen, &fpath);
    }

    std::wstring label = get_control_text(dis->hwndItem);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, text_col);
    HFONT use_font = is_primary ? st->bold_font : st->ui_font;
    HGDIOBJ old_font = SelectObject(mem, use_font);
    DrawTextW(mem, label.c_str(), static_cast<int>(label.size()), &local_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(mem, old_font);

    BitBlt(dis->hDC, rc.left, rc.top, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void draw_owner_toggle(const GuiState* st, const DRAWITEMSTRUCT* dis) {
    const int id = static_cast<int>(dis->CtlID);
    const RECT rc = dis->rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    HDC mem = CreateCompatibleDC(dis->hDC);
    HBITMAP bmp = CreateCompatibleBitmap(dis->hDC, w, h);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    RECT local_rc{0, 0, w, h};
    HBRUSH cbr = CreateSolidBrush(st->theme.bg_card);
    FillRect(mem, &local_rc, cbr);
    DeleteObject(cbr);

    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool checked = get_toggle(st, id);
    const bool hovered = (!disabled && st->hovered_ctrl_id == id);

    Gdiplus::Graphics g(mem);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    const float track_w = static_cast<float>(scaled_for_dpi(st->current_dpi, 34));
    const float track_h = static_cast<float>(scaled_for_dpi(st->current_dpi, 18));
    const float track_x = 1.0f;
    const float track_y = (static_cast<float>(h) - track_h) * 0.5f;
    const float track_r = track_h * 0.5f;

    COLORREF track_fill = checked ? st->theme.btn_pri_bg : st->theme.toggle_off_bg;
    COLORREF track_border = checked ? st->theme.btn_pri_bg : st->theme.toggle_off_border;
    if (hovered && !checked) {
        track_border = st->theme.text_muted;
    } else if (hovered && checked) {
        track_fill = st->theme.btn_pri_hover;
        track_border = track_fill;
    }
    if (disabled) {
        track_fill = st->theme.toggle_off_bg;
        track_border = st->theme.border_card;
    }

    fill_rounded_rect(g, track_x, track_y, track_w, track_h, track_r, track_fill, track_border, 1.2f);

    const float pad = static_cast<float>(scaled_for_dpi(st->current_dpi, 3));
    const float thumb_d = track_h - pad * 2.0f;
    const float thumb_x = checked ? (track_x + track_w - pad - thumb_d) : (track_x + pad);
    const float thumb_y = track_y + pad;
    COLORREF thumb_col = (checked || st->theme.dark) ? RGB(255, 255, 255) : RGB(95, 104, 120);
    if (disabled) thumb_col = st->theme.text_muted;
    Gdiplus::SolidBrush thumb_br(gp_color(thumb_col));
    g.FillEllipse(&thumb_br, thumb_x, thumb_y, thumb_d, thumb_d);

    std::wstring label = get_control_text(dis->hwndItem);
    RECT txt_rc = local_rc;
    txt_rc.left = static_cast<LONG>(track_w) + scaled_for_dpi(st->current_dpi, 9);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, disabled ? st->theme.text_muted : st->theme.text_primary);
    HGDIOBJ old_font = SelectObject(mem, st->ui_font);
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

void paint_main_surface(GuiState* st, HDC hdc, const RECT& client) {
    const int cw = client.right - client.left;
    const int ch = client.bottom - client.top;
    if (cw <= 0 || ch <= 0) return;

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    FillRect(mem, &client, st->brush_canvas);

    Gdiplus::Graphics g(mem);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    auto S = [&](int px) { return static_cast<float>(scaled_for_dpi(st->current_dpi, px)); };
    auto Si = [&](int px) { return scaled_for_dpi(st->current_dpi, px); };

    // Top Header Icon + Brand Title + Version Tag
    if (st->app_icon) {
        DrawIconEx(mem, Si(18), Si(15), st->app_icon, Si(24), Si(24), 0, nullptr, DI_NORMAL);
    }
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, st->theme.text_primary);
    HGDIOBJ old_f = SelectObject(mem, st->title_font);
    RECT title_rc{Si(50), Si(12), Si(st->hdr_badge_x - 6), Si(40)};
    DrawTextW(mem, L"OpenFrameGen", -1, &title_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Subtle version badge
    fill_rounded_rect(
        g,
        S(st->hdr_badge_x), S(18), S(st->hdr_badge_w), S(18), S(9),
        st->theme.pill_bg, st->theme.pill_border, 1.0f);
    SelectObject(mem, st->small_font);
    SetTextColor(mem, st->theme.text_muted);
    RECT ver_rc{Si(st->hdr_badge_x), Si(18), Si(st->hdr_badge_x + st->hdr_badge_w), Si(36)};
    std::wstring ver_w = L"v" + utf8_to_wide(OFG_VERSION_STRING);
    DrawTextW(mem, ver_w.c_str(), -1, &ver_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Hardware capability pill background on top right
    fill_rounded_rect(
        g,
        S(st->hdr_pill_x), S(14), S(st->hdr_pill_w), S(26), S(13),
        st->theme.pill_bg, st->theme.pill_border, 1.0f);

    // Card 1: Target Application
    fill_rounded_rect(g, S(16), S(54), S(548), S(168), S(8), st->theme.bg_card, st->theme.border_card, 1.0f);
    SelectObject(mem, st->bold_font);
    SetTextColor(mem, st->theme.text_primary);
    RECT c1_hdr{Si(30), Si(64), Si(300), Si(84)};
    DrawTextW(mem, L"Target Application", -1, &c1_hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Rounded border around borderless Title Match edit
    fill_rounded_rect(g, S(118), S(124), S(430), S(26), S(5), st->theme.bg_input, st->theme.border_input, 1.0f);

    // Card 2: Frame Generation & GPU
    fill_rounded_rect(g, S(16), S(234), S(548), S(212), S(8), st->theme.bg_card, st->theme.border_card, 1.0f);
    RECT c2_hdr{Si(30), Si(244), Si(320), Si(264)};
    DrawTextW(mem, L"Frame Generation & GPU", -1, &c2_hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Subtle divider inside Card 2 before toggles
    {
        Gdiplus::Pen div_pen(gp_color(st->theme.border_card), 1.0f);
        g.DrawLine(&div_pen, S(30), S(364), S(548), S(364));
    }

    // Status Bar Card
    fill_rounded_rect(g, S(16), S(508), S(548), S(42), S(8), st->theme.bg_card, st->theme.border_card, 1.0f);

    // Status Indicator Dot
    COLORREF dot_col = st->theme.status_idle;
    if (st->status_severity == StatusSeverity::Active) dot_col = st->theme.status_active;
    else if (st->status_severity == StatusSeverity::Armed) dot_col = st->theme.status_armed;
    else if (st->status_severity == StatusSeverity::Error) dot_col = st->theme.status_error;
    {
        Gdiplus::SolidBrush dot_br(gp_color(dot_col));
        g.FillEllipse(&dot_br, S(28), S(524), S(10), S(10));
    }

    SelectObject(mem, old_f);
    BitBlt(hdc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

std::wstring to_lower_w_gui(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

bool is_registered_game_exe(const GuiState* st, const std::wstring& exe_name) {
    if (!st || exe_name.empty()) return false;
    const std::wstring needle = to_lower_w_gui(exe_name);
    return std::binary_search(st->registered_game_exes.begin(), st->registered_game_exes.end(), needle);
}

// The updater stops these to replace them, so an automatic update waits for them.
bool cli_tools_running() {
    for (const auto& exe : ofg::snapshot_running_exe_names()) {
        const std::wstring name = to_lower_w_gui(exe);
        if (name == L"open-framegen.exe" || name == L"ofg-bench.exe") return true;
    }
    return false;
}

void start_update_check(GuiState* st, bool interactive) {
    if (!st || st->self_test_mode) {
        return;
    }
    if (st->update_check_running.load()) {
        // A click during a background check turns it into one that answers.
        st->update_check_interactive = st->update_check_interactive || interactive;
        return;
    }
    if (st->update_thread.joinable()) {
        st->update_thread.join();
    }
    st->update_check_interactive = interactive;
    st->update_check_running.store(true);
    if (interactive && st->btn_updates) {
        EnableWindow(st->btn_updates, FALSE);
        InvalidateRect(st->btn_updates, nullptr, FALSE);
    }
    if (interactive) {
        st->last_error.clear();
        st->info_notice = L"Checking GitHub Releases for updates...";
        update_status_text(st);
    }

    HWND gui_hwnd = st->hwnd;
    st->update_thread = std::thread([st, gui_hwnd]() {
        st->last_update_result = ofg::check_for_updates(OFG_VERSION_STRING);
        st->update_check_running.store(false);
        if (gui_hwnd && IsWindow(gui_hwnd)) {
            PostMessageW(gui_hwnd, kWmUpdateCheckDone, 0, 0);
        }
    });
}

void start_update_install(GuiState* st, bool unattended) {
    if (!st || st->update_check_running.load()) {
        return;
    }
    if (st->update_thread.joinable()) {
        st->update_thread.join();
    }
    st->update_check_running.store(true);
    st->update_apply_unattended = unattended;
    if (st->btn_updates) {
        EnableWindow(st->btn_updates, FALSE);
        InvalidateRect(st->btn_updates, nullptr, FALSE);
    }
    st->info_notice =
        L"Downloading and verifying update v" + utf8_to_wide(st->last_update_result.latest_version) + L"...";
    update_status_text(st);

    ofg::UnattendedUpdate opts{};
    if (unattended) {
        opts.enabled = true;
        opts.relaunch_minimized = !IsWindowVisible(st->hwnd) || IsIconic(st->hwnd);
        opts.ready = [st]() {
            return !st->closing.load() && !st->session_running.load() && !cli_tools_running();
        };
    }
    const ofg::UpdateCheckResult res_copy = st->last_update_result;
    HWND gui_hwnd = st->hwnd;
    st->update_thread = std::thread([st, res_copy, gui_hwnd, opts]() {
        st->last_update_apply = ofg::download_and_apply_update(res_copy, true, opts);
        st->update_check_running.store(false);
        if (gui_hwnd && IsWindow(gui_hwnd)) {
            PostMessageW(gui_hwnd, kWmUpdateApplyDone, 0, 0);
        }
    });
}

void show_update_notification(GuiState* st) {
    if (!st->tray_added) return;
    NOTIFYICONDATAW nid = st->tray_nid;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    const std::wstring text =
        L"Version " + utf8_to_wide(st->last_update_result.latest_version) + L" is available. Click to see what's new.";
    lstrcpynW(nid.szInfoTitle, L"OpenFrameGen update", ARRAYSIZE(nid.szInfoTitle));
    lstrcpynW(nid.szInfo, text.c_str(), ARRAYSIZE(nid.szInfo));
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// Runs from the poll timer while no session, Settings or Test & Tune window is open.
void run_background_updates(GuiState* st) {
    if (!st->settings.check_updates_on_startup || st->update_check_running.load()) {
        return;
    }
    // A dialog (which disables this window) may still be showing the last result.
    if (!IsWindowEnabled(st->hwnd)) {
        return;
    }
    if (st->update_result_pending) {
        const auto action = ofg::decide_auto_update(
            st->last_update_result,
            st->settings.auto_install_updates,
            st->settings.last_auto_update_version,
            st->notified_update_version);
        if (action == ofg::AutoUpdateAction::Install) {
            if (!cli_tools_running()) {
                st->update_result_pending = false;
                start_update_install(st, true);
            }
            return;
        }
        st->update_result_pending = false;
        if (action == ofg::AutoUpdateAction::Notify) {
            st->notified_update_version = st->last_update_result.latest_version;
            show_update_notification(st);
        }
        return;
    }
    if (GetTickCount64() >= st->next_update_check_ms) {
        start_update_check(st, false);
    }
}

void handle_update_check_done(GuiState* st) {
    if (!st) return;
    if (st->update_thread.joinable()) {
        st->update_thread.join();
    }
    if (st->btn_updates) {
        EnableWindow(st->btn_updates, TRUE);
        InvalidateRect(st->btn_updates, nullptr, FALSE);
    }

    const auto& res = st->last_update_result;
    st->next_update_check_ms = GetTickCount64() + (res.success ? kUpdateCheckIntervalMs : kUpdateRetryIntervalMs);
    if (!res.success) {
        if (st->update_check_interactive) {
            std::wstring msg = L"Could not check for updates.\n\n" + utf8_to_wide(res.error);
            st->info_notice = L"Update check failed: " + utf8_to_wide(res.error);
            update_status_text(st);
            MessageBoxW(st->hwnd, msg.c_str(), L"OpenFrameGen Updates", MB_OK | MB_ICONWARNING);
        }
        return;
    }

    if (!res.update_available) {
        if (st->update_check_interactive) {
            std::wstring msg = L"OpenFrameGen v" + utf8_to_wide(res.current_version) + L" is up to date.";
            st->info_notice = msg;
            update_status_text(st);
            MessageBoxW(st->hwnd, msg.c_str(), L"OpenFrameGen Updates", MB_OK | MB_ICONINFORMATION);
        }
        return;
    }

    st->info_notice = L"Update available: v" + utf8_to_wide(res.latest_version);
    update_status_text(st);
    if (!st->update_check_interactive) {
        st->update_result_pending = true;
        return;
    }
    st->update_result_pending = false;
    st->notified_update_version = res.latest_version;

    const bool can_self_update = ofg::can_self_update(res);

    std::wstring content =
        L"A newer release is available: v" + utf8_to_wide(res.latest_version) +
        L" (installed: v" + utf8_to_wide(res.current_version) + L").";
    if (!res.release_notes.empty()) {
        std::string snippet = res.release_notes;
        if (snippet.size() > 420) {
            snippet = snippet.substr(0, 420) + "...";
        }
        content += L"\n\n" + utf8_to_wide(snippet);
    }

    TASKDIALOG_BUTTON buttons[3]{};
    UINT btn_count = 0;
    constexpr int kBtnInstall = 101;
    constexpr int kBtnOpenWeb = 102;
    constexpr int kBtnClose = 103;
    if (can_self_update) {
        buttons[btn_count++] = {kBtnInstall, L"Download and Install (SHA-256 Verified)"};
    }
    buttons[btn_count++] = {kBtnOpenWeb, L"Open Release Page"};
    buttons[btn_count++] = {kBtnClose, L"Later"};

    TASKDIALOGCONFIG tdc{};
    tdc.cbSize = sizeof(tdc);
    tdc.hwndParent = st->hwnd;
    tdc.hInstance = st->hinst;
    tdc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_COMMAND_LINKS;
    tdc.pszWindowTitle = L"OpenFrameGen Updates";
    tdc.pszMainInstruction = L"Update Available";
    tdc.pszContent = content.c_str();
    tdc.pButtons = buttons;
    tdc.cButtons = btn_count;
    tdc.nDefaultButton = can_self_update ? kBtnInstall : kBtnOpenWeb;

    int clicked = 0;
    if (SUCCEEDED(TaskDialogIndirect(&tdc, &clicked, nullptr, nullptr))) {
        if (clicked == kBtnInstall) {
            start_update_install(st, false);
        } else if (clicked == kBtnOpenWeb) {
            const std::string safe_url = ofg::sanitize_release_page_url(res.release_url);
            ShellExecuteW(nullptr, L"open", utf8_to_wide(safe_url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
}

void handle_update_apply_done(GuiState* st) {
    if (!st) return;
    if (st->update_thread.joinable()) {
        st->update_thread.join();
    }
    if (st->btn_updates) {
        EnableWindow(st->btn_updates, TRUE);
        InvalidateRect(st->btn_updates, nullptr, FALSE);
    }
    if (st->last_update_apply.launched) {
        if (st->update_apply_unattended) {
            st->settings.last_auto_update_version = st->last_update_result.latest_version;
        }
        PostMessageW(st->hwnd, WM_CLOSE, 0, 0);
    } else if (st->last_update_apply.deferred) {
        st->info_notice.clear();
        st->update_result_pending = true;
        update_status_text(st);
    } else if (st->update_apply_unattended) {
        // Tried again with the next daily check.
        st->info_notice = L"Automatic update failed: " + utf8_to_wide(st->last_update_apply.error);
        update_status_text(st);
    } else {
        std::wstring err_w = L"Failed to apply update:\n\n" + utf8_to_wide(st->last_update_apply.error);
        st->last_error = L"Update failed: " + utf8_to_wide(st->last_update_apply.error);
        update_status_text(st);
        MessageBoxW(st->hwnd, err_w.c_str(), L"OpenFrameGen Updates", MB_OK | MB_ICONERROR);
    }
}

void try_auto_attach(GuiState* st) {
    if (!st || st->session_running.load() || st->auto_attach_suppressed.load()) {
        return;
    }
    if (st->settings_window && st->settings_window->is_open()) {
        return;
    }
    const auto s = read_settings_from_ui(st);
    if (!s.auto_attach) {
        return;
    }

    const auto running_exes = ofg::snapshot_running_exe_names();
    const auto game_paths = ofg::query_registered_game_paths();

    auto is_blocked_anticheat = [&](const ofg::WindowEntry& entry, ofg::AntiCheatDetection& out_ac) -> bool {
        out_ac = ofg::detect_anticheat_game(entry, running_exes, game_paths);
        if (!out_ac.detected) {
            return false;
        }
        return !ofg::is_anticheat_game_allowed(s, entry.exe_name);
    };

    auto attach_with_optional_profile = [&](const ofg::WindowEntry& entry) {
        const std::string title_u8 = wide_to_utf8(entry.title);
        const std::string exe_u8 = wide_to_utf8(entry.exe_name);
        if (const auto* prof = ofg::find_matching_profile_in_list(st->displayed_profiles, title_u8, exe_u8)) {
            ofg::UserSettings session_cfg = s;
            ofg::apply_profile_to_settings(session_cfg, *prof);
            start_session_for_hwnd(st, entry.hwnd, &session_cfg, prof->name);
            return;
        }
        start_session_for_hwnd(st, entry.hwnd);
    };

    if (!s.window_filter.empty()) {
        HWND match = ofg::find_window_by_title_substr(utf8_to_wide(s.window_filter));
        if (match) {
            ofg::WindowEntry entry{};
            if (ofg::get_capturable_window_entry(match, entry)) {
                ofg::AntiCheatDetection ac{};
                if (is_blocked_anticheat(entry, ac)) {
                    const std::wstring label = !entry.title.empty() ? entry.title : entry.exe_name;
                    st->info_notice = L"Auto-attach skipped " + label + L" (" + utf8_to_wide(ac.anticheat_name) + L") \u00B7 Allow per-game in Settings";
                    update_status_text(st);
                    return;
                }
                attach_with_optional_profile(entry);
            } else {
                start_session_for_hwnd(st, match);
            }
        }
        return;
    }

    // Zero-config auto-detect: inspect foreground window first, then saved/community profiles.
    HWND fg = GetForegroundWindow();
    ofg::WindowEntry fg_entry{};
    if (fg && ofg::get_capturable_window_entry(fg, fg_entry) &&
        !ofg::is_excluded_non_game_window(fg_entry.hwnd, fg_entry.exe_name)) {
        const std::string title_u8 = wide_to_utf8(fg_entry.title);
        const std::string exe_u8 = wide_to_utf8(fg_entry.exe_name);
        const bool has_prof = ofg::find_matching_profile_in_list(st->displayed_profiles, title_u8, exe_u8) != nullptr;
        const LONG fg_w = fg_entry.bounds.right - fg_entry.bounds.left;
        const LONG fg_h = fg_entry.bounds.bottom - fg_entry.bounds.top;
        const bool is_detected_game = s.auto_detect_games && (fg_w >= 320 && fg_h >= 240) &&
            (is_registered_game_exe(st, fg_entry.exe_name) || fg_entry.is_borderless_fullscreen || ofg::is_d3d_fullscreen_active());

        if (has_prof || is_detected_game) {
            ofg::AntiCheatDetection ac{};
            if (is_blocked_anticheat(fg_entry, ac)) {
                const std::wstring label = !fg_entry.title.empty() ? fg_entry.title : fg_entry.exe_name;
                st->info_notice = L"Auto-attach skipped " + label + L" (" + utf8_to_wide(ac.anticheat_name) + L") \u00B7 Allow per-game in Settings";
                update_status_text(st);
                return;
            }
            attach_with_optional_profile(fg_entry);
            return;
        }
    }

    if (!st->displayed_profiles.empty()) {
        for (const auto& w : ofg::enumerate_capturable_windows()) {
            if (ofg::is_excluded_non_game_window(w.hwnd, w.exe_name)) {
                continue;
            }
            const std::string title_u8 = wide_to_utf8(w.title);
            const std::string exe_u8 = wide_to_utf8(w.exe_name);
            if (ofg::find_matching_profile_in_list(st->displayed_profiles, title_u8, exe_u8) != nullptr) {
                ofg::AntiCheatDetection ac{};
                if (is_blocked_anticheat(w, ac)) {
                    continue;
                }
                attach_with_optional_profile(w);
                return;
            }
        }
    }
}

LRESULT CALLBACK gui_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<GuiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    if (g_wm_activate_existing != 0 && msg == g_wm_activate_existing) {
        ShowWindow(hwnd, SW_SHOW);
        ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
        if (st && st->test_window && st->test_window->is_open()) {
            HWND tw = st->test_window->hwnd();
            if (tw) {
                ShowWindow(tw, SW_SHOW);
                ShowWindow(tw, SW_RESTORE);
            }
        }
        if (st && st->settings_window && st->settings_window->is_open()) {
            HWND sw = st->settings_window->hwnd();
            if (sw) {
                ShowWindow(sw, SW_SHOW);
                ShowWindow(sw, SW_RESTORE);
            }
        }
        return 0;
    }

    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        st = static_cast<GuiState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        st->hwnd = hwnd;
        st->current_dpi = GetDpiForWindow(hwnd);
        if (st->current_dpi == 0) st->current_dpi = 96;

        auto S = [&](int px) { return scaled_for_dpi(st->current_dpi, px); };
        st->ui_font = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        st->bold_font = CreateFontW(-S(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        st->title_font = CreateFontW(-S(18), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        st->small_font = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

        auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, DWORD ex, int x, int y, int w, int h, int id, int font_kind = 0) {
            HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style,
                S(x), S(y), S(w), S(h), hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), st->hinst, nullptr);
            HFONT f = st->ui_font;
            if (font_kind == 1) f = st->bold_font;
            else if (font_kind == 2) f = st->title_font;
            else if (font_kind == 3) f = st->small_font;
            set_font(c, f);
            st->layout_items.push_back(LayoutItem{c, x, y, w, h, font_kind});
            return c;
        };

        auto mk_owner_btn = [&](const wchar_t* txt, int x, int y, int w, int h, int id, bool is_default = false) {
            DWORD style = BS_OWNERDRAW | WS_TABSTOP | (is_default ? BS_DEFPUSHBUTTON : 0u);
            HWND b = mk(L"BUTTON", txt, style, 0, x, y, w, h, id, is_default ? 1 : 0);
            SetWindowSubclass(b, owner_btn_subclass_proc, 1, reinterpret_cast<DWORD_PTR>(st));
            return b;
        };

        auto mk_combo = [&](DWORD style, int x, int y, int w, int h, int id) {
            HWND c = mk(L"COMBOBOX", L"", style | WS_TABSTOP, 0, x, y, w, h, id);
            SetWindowSubclass(c, combo_border_subclass_proc, 2, reinterpret_cast<DWORD_PTR>(st));
            return c;
        };

        // Top hardware summary pill label
        st->lbl_header = mk(L"STATIC", L"Detecting D3D11 GPU...", SS_CENTER | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX, 0, 260, 16, 294, 22, kIdHeaderLbl, 3);

        // Card 1: Target Application
        mk(L"STATIC", L"Window:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, 30, 92, 84, 24, 0);
        st->cmb_windows = mk_combo(CBS_DROPDOWNLIST | WS_VSCROLL, 118, 92, 344, 220, kIdWindowCombo);
        st->btn_refresh = mk_owner_btn(L"Refresh", 468, 92, 80, 25, kIdRefreshBtn);

        mk(L"STATIC", L"Title Match:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, 30, 125, 84, 24, 0);
        st->edt_filter = mk(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 0, 125, 129, 416, 18, kIdFilterEdit);
        SendMessageW(st->edt_filter, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Optional title or .exe match (leave blank to auto-detect games)"));

        mk(L"STATIC", L"Profile:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, 30, 158, 84, 24, 0);
        st->cmb_profiles = mk_combo(CBS_DROPDOWNLIST | WS_VSCROLL, 118, 158, 260, 200, kIdProfileCombo);
        st->btn_save_profile = mk_owner_btn(L"Save", 384, 158, 80, 25, kIdSaveProfileBtn);
        st->btn_del_profile = mk_owner_btn(L"Delete", 468, 158, 80, 25, kIdDelProfileBtn);

        st->chk_auto_attach = mk_owner_btn(L"Auto-attach (matches profile, title, or active borderless game)", 30, 192, 514, 22, kIdAutoAttachChk);

        // Card 2: Frame Generation & GPU
        mk(L"STATIC", L"Target Rate:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, 30, 272, 84, 24, 0);
        st->cmb_fps = mk_combo(CBS_DROPDOWN | WS_VSCROLL, 118, 272, 148, 200, kIdTargetFpsCombo);
        for (const wchar_t* opt : {L"120", L"144", L"165", L"240", L"Auto (Display Hz)", L"2x (Input)", L"3x (Input)", L"4x (Input)"}) {
            SendMessageW(st->cmb_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(opt));
        }

        mk(L"STATIC", L"Engine:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, 278, 272, 72, 24, 0);
        st->cmb_backend = mk_combo(CBS_DROPDOWNLIST | WS_VSCROLL, 354, 272, 194, 120, kIdBackendCombo);
        for (const wchar_t* opt : {L"Auto (NVOFA -> HLSL)", L"NVIDIA NVOFA", L"HLSL Compute"}) {
            SendMessageW(st->cmb_backend, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(opt));
        }

        mk(L"STATIC", L"Quality:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, 30, 304, 84, 24, 0);
        st->cmb_quality = mk_combo(CBS_DROPDOWNLIST | WS_VSCROLL, 118, 304, 148, 140, kIdQualityCombo);
        for (const wchar_t* opt : {L"Auto (GPU-Matched)", L"Quality (Full)", L"Balanced (iGPU/AMD)", L"Performance (Handheld)"}) {
            SendMessageW(st->cmb_quality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(opt));
        }

        mk(L"STATIC", L"HUD Guard:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, 278, 304, 72, 24, 0);
        st->cmb_hud = mk_combo(CBS_DROPDOWNLIST | WS_VSCROLL, 354, 304, 194, 140, kIdHudCombo);
        for (const wchar_t* opt : {L"Standard", L"Strong", L"Off", L"Custom (Tuned)"}) {
            SendMessageW(st->cmb_hud, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(opt));
        }

        mk(L"STATIC", L"GPU Adapter:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, 30, 336, 84, 24, 0);
        st->cmb_adapter = mk_combo(CBS_DROPDOWNLIST | WS_VSCROLL, 118, 336, 430, 140, kIdAdapterCombo);

        st->chk_vrr_clamp = mk_owner_btn(L"VRR Reflex Ceiling (-3 Hz)", 30, 373, 248, 22, kIdVrrClampChk);
        st->chk_tearing = mk_owner_btn(L"Allow Tearing (FreeSync / G-Sync)", 292, 373, 256, 22, kIdTearingChk);
        st->chk_fps_overlay = mk_owner_btn(L"Show FPS / Frame-Time HUD", 30, 399, 248, 22, kIdFpsOverlayChk);
        st->chk_start_minimized = mk_owner_btn(L"Start Minimized to Tray", 292, 399, 256, 22, kIdStartMinChk);
        mk(L"STATIC", L"Tip: Cap games at 60 FPS (or 40 FPS + 3x on 120 Hz handhelds) in Borderless Windowed.", SS_LEFT | SS_NOPREFIX, 0, 30, 424, 518, 16, 0, 3);

        // Action Row
        st->btn_start_stop = mk_owner_btn(L"Start Frame Generation", 16, 458, 192, 38, kIdStartStopBtn, true);
        st->btn_test_mode = mk_owner_btn(L"Test & Tune...", 214, 458, 96, 38, kIdTestModeBtn);
        st->btn_settings = mk_owner_btn(L"Settings...", 316, 458, 80, 38, kIdSettingsBtn);
        st->btn_updates = mk_owner_btn(L"Updates", 402, 458, 68, 38, kIdUpdatesBtn);
        st->btn_tray = mk_owner_btn(L"Hide to Tray", 476, 458, 88, 38, kIdTrayBtn);
        st->test_window = std::make_unique<TestWindow>();
        st->settings_window = std::make_unique<SettingsWindow>();

        // Status Bar Label (next to painted indicator dot)
        st->lbl_status = mk(L"STATIC", L"Idle", SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX, 0, 44, 515, 508, 28, kIdStatusLbl);

        compute_header_metrics(st);
        apply_theme_to_window_and_children(st);
        if (!st->self_test_mode) {
            st->registered_game_exes = ofg::query_registered_game_exes();
        }
        populate_adapter_list(st, st->settings.adapter);
        apply_settings_to_ui(st, st->settings);
        const auto merged_init = ofg::merged_profiles(st->settings, st->community_profiles);
        const auto* init_prof = ofg::find_matching_profile_in_list(merged_init, st->settings.window_filter);
        populate_profile_list(st, init_prof ? init_prof->name : std::string{});
        populate_window_list(st);
        init_hardware_header(st);
        update_controls_enabled(st);
        update_status_text(st);

        if (!st->self_test_mode) {
            RegisterHotKey(hwnd, kPanicHotkeyId, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F12);
            add_tray_icon(st);
            SetTimer(hwnd, kTimerPoll, 500, nullptr);
            if (!st->settings.last_auto_update_version.empty() &&
                st->settings.last_auto_update_version == OFG_VERSION_STRING) {
                st->settings.last_auto_update_version.clear();
                ofg::save_user_settings(st->settings_path, st->settings);
                st->info_notice = L"Updated to v" + utf8_to_wide(OFG_VERSION_STRING) + L".";
                update_status_text(st);
            }
        } else {
            SetTimer(hwnd, kTimerSelfTest, 600, nullptr);
        }
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (st) {
            RECT client{};
            GetClientRect(hwnd, &client);
            paint_main_surface(st, hdc, client);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_DRAWITEM: {
        if (!st) break;
        const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        if (dis && dis->CtlType == ODT_BUTTON) {
            const int id = static_cast<int>(dis->CtlID);
            if (id == kIdAutoAttachChk || id == kIdVrrClampChk || id == kIdTearingChk ||
                id == kIdFpsOverlayChk || id == kIdStartMinChk) {
                draw_owner_toggle(st, dis);
            } else {
                draw_owner_button(st, dis);
            }
            return TRUE;
        }
        break;
    }

    case WM_CTLCOLORSTATIC: {
        if (!st) break;
        HDC hdc = reinterpret_cast<HDC>(wp);
        HWND ctrl = reinterpret_cast<HWND>(lp);
        const int id = GetDlgCtrlID(ctrl);
        SetBkMode(hdc, TRANSPARENT);
        if (ctrl == st->edt_filter) {
            SetTextColor(hdc, st->theme.text_muted);
            SetBkColor(hdc, st->theme.bg_input);
            return reinterpret_cast<INT_PTR>(st->brush_input);
        }
        if (id == kIdHeaderLbl) {
            SetTextColor(hdc, st->theme.text_primary);
            SetBkColor(hdc, st->theme.pill_bg);
            return reinterpret_cast<INT_PTR>(st->brush_pill);
        }
        if (id == kIdStatusLbl) {
            SetTextColor(hdc, (st->status_severity == StatusSeverity::Error) ? st->theme.status_error : st->theme.text_primary);
        } else {
            SetTextColor(hdc, st->theme.text_muted);
        }
        SetBkColor(hdc, st->theme.bg_card);
        return reinterpret_cast<INT_PTR>(st->brush_card);
    }

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        if (!st) break;
        HDC hdc = reinterpret_cast<HDC>(wp);
        SetTextColor(hdc, st->theme.text_primary);
        SetBkColor(hdc, st->theme.bg_input);
        return reinterpret_cast<INT_PTR>(st->brush_input);
    }

    case WM_SETTINGCHANGE: {
        if (st) {
            apply_theme_to_window_and_children(st);
            if (st->test_window && st->test_window->is_open()) {
                st->test_window->refresh_theme();
            }
            if (st->settings_window && st->settings_window->is_open()) {
                st->settings_window->refresh_theme();
            }
        }
        break;
    }

    case WM_COMMAND: {
        if (!st) break;
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == kIdRefreshBtn && code == BN_CLICKED) {
            if (!st->self_test_mode) {
                st->registered_game_exes = ofg::query_registered_game_exes();
            }
            populate_window_list(st);
        } else if (id == kIdWindowCombo && code == CBN_SELCHANGE) {
            LRESULT sel = SendMessageW(st->cmb_windows, CB_GETCURSEL, 0, 0);
            if (sel == 0) {
                st->info_notice.clear();
                st->last_error.clear();
                update_status_text(st);
            } else if (sel > 0 && static_cast<size_t>(sel - 1) < st->listed_windows.size()) {
                const auto& win = st->listed_windows[static_cast<size_t>(sel - 1)];
                const std::string title_u8 = wide_to_utf8(win.title);
                const std::string exe_u8 = wide_to_utf8(win.exe_name);
                if (const auto* prof = ofg::find_matching_profile_in_list(st->displayed_profiles, title_u8, exe_u8)) {
                    ofg::UserSettings next = read_settings_from_ui(st);
                    ofg::apply_profile_to_settings(next, *prof);
                    st->settings = next;
                    apply_settings_to_ui(st, st->settings);
                    populate_profile_list(st, prof->name);
                    st->info_notice = L"Loaded profile: " + utf8_to_wide(prof->name);
                } else {
                    const bool prev_sup = st->suppress_ui_events;
                    st->suppress_ui_events = true;
                    SetWindowTextW(st->edt_filter, win.title.c_str());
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
            if (sel > 0 && static_cast<size_t>(sel - 1) < st->displayed_profiles.size()) {
                const auto prof = st->displayed_profiles[static_cast<size_t>(sel - 1)];
                ofg::UserSettings next = read_settings_from_ui(st);
                ofg::apply_profile_to_settings(next, prof);
                st->settings = next;
                apply_settings_to_ui(st, st->settings);
                st->last_error.clear();
                st->info_notice = L"Loaded profile \"" + utf8_to_wide(prof.name) + L"\"";
                update_status_text(st);
            }
        } else if (id == kIdSaveProfileBtn && code == BN_CLICKED) {
            std::string valid_fps;
            std::wstring raw_fps;
            if (!read_validated_target_fps(st, valid_fps, raw_fps)) {
                st->last_error = L"Invalid Target Rate. Use Auto, 24-500 Hz, or 1.1x-8.0x before saving.";
                update_status_text(st);
                return 0;
            }
            st->settings = read_settings_from_ui(st);
            if (st->settings.window_filter.empty()) {
                st->last_error = L"Enter a Title Match string before saving a profile.";
                update_status_text(st);
                return 0;
            }
            std::string matched_exe;
            const std::wstring filt_l = to_lower_w_gui(utf8_to_wide(st->settings.window_filter));
            auto matches_window = [&](const ofg::WindowEntry& w) {
                if (filt_l.empty()) return false;
                return to_lower_w_gui(w.exe_name) == filt_l ||
                       to_lower_w_gui(w.title).find(filt_l) != std::wstring::npos;
            };
            LRESULT wsel = SendMessageW(st->cmb_windows, CB_GETCURSEL, 0, 0);
            if (wsel > 0 && static_cast<size_t>(wsel - 1) < st->listed_windows.size()) {
                const auto& w = st->listed_windows[static_cast<size_t>(wsel - 1)];
                if (matches_window(w)) {
                    matched_exe = wide_to_utf8(w.exe_name);
                }
            }
            if (matched_exe.empty()) {
                for (const auto& w : st->listed_windows) {
                    if (matches_window(w) && !w.exe_name.empty()) {
                        matched_exe = wide_to_utf8(w.exe_name);
                        break;
                    }
                }
            }
            ofg::WindowProfile p = ofg::profile_from_settings(st->settings, {}, matched_exe);
            ofg::upsert_profile(st->settings, p);
            ofg::save_user_settings(st->settings_path, st->settings);
            populate_profile_list(st, p.name);
            st->last_error.clear();
            st->info_notice = L"Saved profile \"" + utf8_to_wide(p.name) + L"\"";
            update_status_text(st);
        } else if (id == kIdDelProfileBtn && code == BN_CLICKED) {
            LRESULT sel = SendMessageW(st->cmb_profiles, CB_GETCURSEL, 0, 0);
            std::string target_name;
            bool sel_is_community = false;
            if (sel > 0 && static_cast<size_t>(sel - 1) < st->displayed_profiles.size()) {
                target_name = st->displayed_profiles[static_cast<size_t>(sel - 1)].name;
                sel_is_community = st->displayed_profiles[static_cast<size_t>(sel - 1)].is_community;
            } else {
                target_name = wide_to_utf8(get_control_text(st->edt_filter));
            }
            if (sel_is_community) {
                st->info_notice = L"Community profiles are read-only; click Save to create a custom override.";
            } else if (!target_name.empty() && ofg::remove_profile(st->settings, target_name)) {
                ofg::save_user_settings(st->settings_path, st->settings);
                populate_profile_list(st);
                st->last_error.clear();
                st->info_notice = L"Deleted profile \"" + utf8_to_wide(target_name) + L"\"";
            } else {
                st->info_notice = L"Select a saved user profile to delete.";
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
        } else if ((id == kIdAutoAttachChk && code == BN_CLICKED) ||
                   (id == kIdFpsOverlayChk && code == BN_CLICKED) ||
                   (id == kIdStartMinChk && code == BN_CLICKED) ||
                   (id == kIdVrrClampChk && code == BN_CLICKED) ||
                   (id == kIdTearingChk && code == BN_CLICKED) ||
                   (id == kIdTargetFpsCombo && (code == CBN_SELCHANGE || code == CBN_EDITCHANGE)) ||
                   (id == kIdBackendCombo && code == CBN_SELCHANGE) ||
                   (id == kIdQualityCombo && code == CBN_SELCHANGE) ||
                   (id == kIdHudCombo && code == CBN_SELCHANGE) ||
                   (id == kIdAdapterCombo && code == CBN_SELCHANGE)) {
            if (id == kIdAutoAttachChk || id == kIdVrrClampChk || id == kIdTearingChk ||
                id == kIdFpsOverlayChk || id == kIdStartMinChk) {
                HWND ctrl = GetDlgItem(hwnd, id);
                set_toggle(st, id, ctrl, !get_toggle(st, id));
            }
            if (id == kIdAutoAttachChk) {
                st->auto_attach_suppressed.store(false);
                st->last_error.clear();
            }
            st->info_notice.clear();
            const bool fps_from_selchange = (id == kIdTargetFpsCombo && code == CBN_SELCHANGE);
            if (id == kIdTargetFpsCombo) {
                std::string valid_fps;
                std::wstring raw_fps;
                if (!read_validated_target_fps(st, valid_fps, raw_fps, fps_from_selchange)) {
                    st->last_error = L"Invalid Target Rate \"" + raw_fps + L"\" (use Auto, 24-500, or 1.1x-8.0x).";
                    update_status_text(st);
                    return 0;
                }
                st->last_error.clear();
            }
            st->settings = read_settings_from_ui(st, fps_from_selchange);
            if (id == kIdAdapterCombo && !st->self_test_mode) {
                init_hardware_header(st);
            }
            if (!st->self_test_mode) {
                ofg::save_user_settings(st->settings_path, st->settings);
            }
            update_status_text(st);
        } else if (id == kIdStartStopBtn && code == BN_CLICKED) {
            handle_start_click(st);
        } else if (id == kIdTestModeBtn && code == BN_CLICKED) {
            if (!st->session_running.load() && st->test_window) {
                std::string valid_fps;
                std::wstring raw_fps;
                if (!read_validated_target_fps(st, valid_fps, raw_fps)) {
                    st->last_error = L"Invalid Target Rate. Use Auto, 24-500 Hz, or 1.1x-8.0x.";
                    update_status_text(st);
                    return 0;
                }
                st->last_error.clear();
                st->settings = read_settings_from_ui(st);
                st->test_window->open(
                    hwnd,
                    st->hinst,
                    st->app_icon,
                    st->settings,
                    [st](const ofg::UserSettings& updated) {
                        st->settings = updated;
                        apply_settings_to_ui(st, st->settings);
                        if (!st->self_test_mode) {
                            ofg::save_user_settings(st->settings_path, st->settings);
                        }
                        st->last_error.clear();
                        st->info_notice = L"Applied tuned settings from Test & Tune.";
                        update_status_text(st);
                    },
                    st->self_test_mode);
            }
        } else if (id == kIdSettingsBtn && code == BN_CLICKED) {
            open_settings_dialog(st);
        } else if (id == kIdUpdatesBtn && code == BN_CLICKED) {
            start_update_check(st, true);
        } else if (id == kIdTrayBtn && code == BN_CLICKED) {
            add_tray_icon(st);
            ShowWindow(hwnd, SW_HIDE);
        } else if (id == kTrayCmdShow) {
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
        } else if (id == kTrayCmdToggle) {
            handle_start_click(st);
        } else if (id == kTrayCmdSettings) {
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
            open_settings_dialog(st);
        } else if (id == kTrayCmdCheckUpdates) {
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
            start_update_check(st, true);
        } else if (id == kTrayCmdAutoUpdateCheck) {
            st->settings.check_updates_on_startup = !st->settings.check_updates_on_startup;
            if (!st->settings.check_updates_on_startup) {
                st->settings.auto_install_updates = false;
            }
            if (!st->self_test_mode) {
                ofg::save_user_settings(st->settings_path, st->settings);
            }
            st->last_error.clear();
            st->info_notice = st->settings.check_updates_on_startup
                ? L"Checking for updates at startup and daily."
                : L"Automatic update checks are off.";
            update_status_text(st);
        } else if (id == kTrayCmdAutoInstall) {
            st->settings.auto_install_updates = !st->settings.auto_install_updates;
            if (st->settings.auto_install_updates) {
                st->settings.check_updates_on_startup = true;
                // Also covers a version that was only announced so far.
                st->next_update_check_ms = 0;
            }
            if (!st->self_test_mode) {
                ofg::save_user_settings(st->settings_path, st->settings);
            }
            st->last_error.clear();
            st->info_notice = st->settings.auto_install_updates
                ? L"Updates install automatically when no session is running."
                : L"Updates are no longer installed automatically.";
            update_status_text(st);
        } else if (id == kTrayCmdExit) {
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
        }
        return 0;
    }

    case WM_HOTKEY:
        if (st && wp == kPanicHotkeyId) {
            stop_active_session(st, true);
            if (st->test_window) {
                st->test_window->stop_test_session();
            }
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
            if (lp == NIN_BALLOONUSERCLICK) {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
                start_update_check(st, true);
            } else if (lp == WM_LBUTTONDBLCLK) {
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
            st->active_session_profile.clear();
            if (!st->last_error.empty()) {
                st->auto_attach_suppressed.store(true);
            }
            update_controls_enabled(st);
            update_status_text(st);
        }
        return 0;

    case kWmUpdateCheckDone:
        if (st) {
            handle_update_check_done(st);
        }
        return 0;

    case kWmUpdateApplyDone:
        if (st) {
            handle_update_apply_done(st);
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
            bool test_wnd_ok = false;
            bool test_apply_roundtrip_ok = false;
            if (st->test_window) {
                auto on_self_test_apply = [st](const ofg::UserSettings& updated) {
                    st->settings = updated;
                    apply_settings_to_ui(st, st->settings);
                };
                if (st->test_window->open(hwnd, st->hinst, st->app_icon, st->settings, on_self_test_apply, true)) {
                    st->test_window->set_advanced_mode(true);
                    const bool adv_ok = st->test_window->is_advanced_mode();
                    st->test_window->set_advanced_mode(false);

                    ofg::UserSettings custom_s = st->settings;
                    custom_s.target_fps_mode = "2.5x";
                    st->test_window->sync_settings(custom_s);
                    const bool custom_mult_ok = (st->test_window->selected_target_fps_mode() == "2.5x");
                    st->test_window->apply_to_main();
                    test_apply_roundtrip_ok = (st->settings.target_fps_mode == "2.5x") &&
                                              (read_settings_from_ui(st).target_fps_mode == "2.5x");

                    custom_s.target_fps_mode = "180";
                    st->test_window->sync_settings(custom_s);
                    const bool custom_hz_ok = (st->test_window->selected_target_fps_mode() == "180");
                    custom_s.target_fps_mode = "Auto (Display Hz)";
                    st->test_window->sync_settings(custom_s);
                    const bool auto_label_ok = (st->test_window->selected_target_fps_mode() == "auto");
                    st->settings.target_fps_mode = "2x";
                    apply_settings_to_ui(st, st->settings);
                    st->test_window->sync_settings(st->settings);

                    // The network's switch has to reach the main settings, survive the main window, and go off again.
                    const bool neural_before = st->settings.shader_params.neural;
                    bool neural_ok = st->test_window->toggle_neural() == !neural_before;
                    st->test_window->apply_to_main();
                    neural_ok = neural_ok && st->settings.shader_params.neural == !neural_before &&
                                read_settings_from_ui(st).shader_params.neural == !neural_before;
                    neural_ok = neural_ok && st->test_window->toggle_neural() == neural_before;
                    st->test_window->apply_to_main();
                    neural_ok = neural_ok && st->settings.shader_params.neural == neural_before;

                    test_wnd_ok = neural_ok && adv_ok && custom_mult_ok && custom_hz_ok && auto_label_ok && st->test_window->verify_self_test_state();
                    st->test_window->close();
                }
            }
            // Verify invalid custom Target Rate text is rejected and valid custom edit text overrides prior selection.
            const std::string saved_fps = st->settings.target_fps_mode;
            SetWindowTextW(st->cmb_fps, L"invalid-rate");
            std::string tmp_valid_fps;
            std::wstring tmp_raw_fps;
            const bool invalid_direct_rejected = !read_validated_target_fps(st, tmp_valid_fps, tmp_raw_fps);
            const auto checked_invalid = read_settings_from_ui(st);
            const bool invalid_fps_rejected = invalid_direct_rejected && (checked_invalid.target_fps_mode == saved_fps);
            SetWindowTextW(st->cmb_fps, L"180");
            const bool valid_custom_edit_ok =
                read_validated_target_fps(st, tmp_valid_fps, tmp_raw_fps) &&
                tmp_valid_fps == "180" &&
                (read_settings_from_ui(st).target_fps_mode == "180");
            apply_settings_to_ui(st, st->settings);

            bool settings_wnd_ok = false;
            if (st->settings_window) {
                const auto initial_ac = st->settings.allowed_anticheat_games;
                auto on_settings_self_test_save = [st](const ofg::UserSettings& updated) {
                    st->settings = updated;
                    apply_settings_to_ui(st, st->settings);
                };
                if (st->settings_window->open(
                        hwnd, st->hinst, st->app_icon, st->settings, on_settings_self_test_save, true, "GenshinImpact.exe")) {
                    const bool state_ok = st->settings_window->verify_self_test_state();
                    const bool prefill_ok = (st->settings_window->current_anticheat_input_for_test() == "GenshinImpact.exe");
                    const bool default_empty_ok = (st->settings_window->allowed_anticheat_count() == 0) &&
                                                  !st->settings_window->is_remove_enabled_for_test();
                    const bool invalid_rejected_ok =
                        !st->settings_window->add_allowed_anticheat_for_test("*") &&
                        !st->settings_window->add_allowed_anticheat_for_test("") &&
                        !st->settings_window->add_allowed_anticheat_for_test("C:\\bad.exe") &&
                        (st->settings_window->allowed_anticheat_count() == 0);
                    const bool added_genshin_ok =
                        st->settings_window->add_allowed_anticheat_for_test("GenshinImpact.exe") &&
                        st->settings_window->add_allowed_anticheat_for_test("VALORANT-Win64-Shipping.exe") &&
                        (st->settings_window->allowed_anticheat_count() == 2) &&
                        st->settings_window->is_anticheat_allowed_for_test("GenshinImpact.exe") &&
                        st->settings_window->is_anticheat_allowed_for_test("VALORANT-Win64-Shipping.exe");
                    const bool removed_val_ok =
                        st->settings_window->remove_allowed_anticheat_for_test("VALORANT-Win64-Shipping.exe") &&
                        (st->settings_window->allowed_anticheat_count() == 1) &&
                        !st->settings_window->is_anticheat_allowed_for_test("VALORANT-Win64-Shipping.exe") &&
                        !st->settings_window->is_remove_enabled_for_test();
                    st->settings_window->save_and_close_for_test();
                    const bool saved_per_game_ok =
                        ofg::is_anticheat_game_allowed(st->settings, "GenshinImpact.exe") &&
                        !ofg::is_anticheat_game_allowed(st->settings, "VALORANT-Win64-Shipping.exe") &&
                        (st->settings.allowed_anticheat_games.size() == 1);
                    st->settings.allowed_anticheat_games = initial_ac;
                    apply_settings_to_ui(st, st->settings);
                    settings_wnd_ok = state_ok && prefill_ok && default_empty_ok &&
                                      invalid_rejected_ok && added_genshin_ok &&
                                      removed_val_ok && saved_per_game_ok;
                }
            }
            st->self_test_ok = test_wnd_ok &&
                               settings_wnd_ok &&
                               test_apply_roundtrip_ok &&
                               invalid_fps_rejected &&
                               valid_custom_edit_ok &&
                               (SendMessageW(st->cmb_windows, CB_GETCOUNT, 0, 0) >= 1) &&
                               (SendMessageW(st->cmb_profiles, CB_GETCOUNT, 0, 0) >= 2) &&
                               (SendMessageW(st->cmb_fps, CB_GETCOUNT, 0, 0) >= 8) &&
                               (SendMessageW(st->cmb_quality, CB_GETCOUNT, 0, 0) >= 4) &&
                               (SendMessageW(st->cmb_hud, CB_GETCOUNT, 0, 0) >= 4) &&
                               (SendMessageW(st->cmb_adapter, CB_GETCOUNT, 0, 0) >= 1) &&
                               (GetWindowTextLengthW(st->lbl_header) > 5);
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        if (wp == kTimerPoll) {
            ++st->poll_ticks;
            if (!st->session_running.load() && !IsWindowEnabled(st->btn_refresh)) {
                update_controls_enabled(st);
            }
            update_status_text(st);
            const bool test_open = (st->test_window && st->test_window->is_open());
            const bool settings_open = (st->settings_window && st->settings_window->is_open());
            if (!st->session_running.load() && !test_open && !settings_open) {
                if ((st->poll_ticks % 20) == 0 && st->settings.auto_attach && st->settings.auto_detect_games) {
                    st->registered_game_exes = ofg::query_registered_game_exes();
                }
                try_auto_attach(st);
                if (!st->session_running.load()) {
                    run_background_updates(st);
                }
            }
            return 0;
        }
        break;

    case WM_CLOSE:
        if (st) {
            st->closing.store(true);
            if (!st->self_test_mode) {
                ofg::save_user_settings(st->settings_path, read_settings_from_ui(st));
            }
            if (st->update_thread.joinable()) {
                st->update_thread.join();
            }
            if (st->test_window) {
                st->test_window->close();
            }
            if (st->settings_window) {
                st->settings_window->close();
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
            if (st->title_font) DeleteObject(st->title_font);
            if (st->small_font) DeleteObject(st->small_font);
            if (st->brush_canvas) DeleteObject(st->brush_canvas);
            if (st->brush_card) DeleteObject(st->brush_card);
            if (st->brush_input) DeleteObject(st->brush_input);
            if (st->brush_pill) DeleteObject(st->brush_pill);
        }
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmd_line, int nCmdShow) {
    SetDllDirectoryW(L"");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RoInitialize(RO_INIT_MULTITHREADED);
    set_uxtheme_app_mode(query_system_prefers_dark());

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);

    Gdiplus::GdiplusStartupInput gp_in;
    ULONG_PTR gp_token = 0;
    Gdiplus::GdiplusStartup(&gp_token, &gp_in, nullptr);

    const std::wstring cmd_w = cmd_line ? std::wstring(cmd_line) : std::wstring();
    const bool self_test = cmd_w.find(L"--self-test-gui") != std::wstring::npos;
    const bool force_minimized = cmd_w.find(L"--minimized") != std::wstring::npos;
    g_wm_activate_existing = RegisterWindowMessageW(L"OpenFrameGenActivateExisting");

    HANDLE single_mutex = nullptr;
    if (!self_test) {
        single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\OpenFrameGenGuiMutex");
        const DWORD mutex_err = GetLastError();
        HWND existing = FindWindowW(L"OpenFrameGenGuiClass", nullptr);
        if (!single_mutex || mutex_err == ERROR_ALREADY_EXISTS || mutex_err == ERROR_ACCESS_DENIED || existing != nullptr) {
            if (!existing) {
                for (int attempt = 0; attempt < 10 && !existing; ++attempt) {
                    Sleep(50);
                    existing = FindWindowW(L"OpenFrameGenGuiClass", nullptr);
                }
            }
            if (existing) {
                DWORD existing_pid = 0;
                GetWindowThreadProcessId(existing, &existing_pid);
                if (existing_pid != 0) {
                    AllowSetForegroundWindow(existing_pid);
                }
                if (g_wm_activate_existing != 0) {
                    PostMessageW(existing, g_wm_activate_existing, 0, 0);
                }
                ShowWindowAsync(existing, SW_SHOW);
                ShowWindowAsync(existing, SW_RESTORE);
                SetForegroundWindow(existing);
            }
            if (single_mutex) {
                CloseHandle(single_mutex);
            }
            if (gp_token) Gdiplus::GdiplusShutdown(gp_token);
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
        const DWORD tmp_len = GetTempPathW(MAX_PATH, tmp);
        if (tmp_len == 0 || tmp_len >= MAX_PATH) {
            if (gp_token) Gdiplus::GdiplusShutdown(gp_token);
            RoUninitialize();
            return 2;
        }
        state.settings_path = std::filesystem::path(std::wstring(tmp, tmp_len)) / L"ofg_gui_self_test_settings.json";
        ofg::UserSettings test_s{};
        test_s.window_filter = "Sample Game";
        test_s.target_fps_mode = "2x";
        test_s.backend = "nvof";
        test_s.quality = "balanced";
        test_s.vrr_clamp = true;
        test_s.show_fps_overlay = true;
        test_s.start_minimized = true;

        ofg::WindowProfile p{};
        p.name = "Sample Game";
        p.window_filter = "Sample Game";
        p.exe_name = "sample_game.exe";
        p.target_fps_mode = "165";
        p.backend = "nvof";
        p.quality = "balanced";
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
        ofg::QualityPreset q_check = ofg::QualityPreset::Auto;
        bool q_ok = ofg::parse_quality_preset("performance", q_check) &&
                    q_check == ofg::QualityPreset::Performance;
        const auto* matched = ofg::find_matching_profile(state.settings, "Sample Game - DX11", "sample_game.exe");

        if (state.settings.target_fps_mode != "2x" ||
            state.settings.backend != "nvof" ||
            state.settings.quality != "balanced" ||
            !state.settings.vrr_clamp ||
            !state.settings.show_fps_overlay ||
            !state.settings.start_minimized ||
            !state.settings.allowed_anticheat_games.empty() ||
            !matched || matched->target_fps_mode != "165" ||
            !mult_ok || !q_ok) {
            if (gp_token) Gdiplus::GdiplusShutdown(gp_token);
            RoUninitialize();
            return 2;
        }
    } else {
        state.settings_path = ofg::default_settings_path();
        state.settings = ofg::load_user_settings(state.settings_path);
        state.community_profiles = ofg::load_community_profiles(ofg::default_community_profiles_dir());
    }

    const wchar_t* wnd_class_name = self_test ? L"OpenFrameGenGuiSelfTestClass" : L"OpenFrameGenGuiClass";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = gui_wnd_proc;
    wc.hInstance = hInst;
    wc.hIcon = state.app_icon;
    wc.hIconSm = state.app_icon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = wnd_class_name;
    RegisterClassExW(&wc);

    const UINT sys_dpi = GetDpiForSystem();
    const int cw = MulDiv(580, static_cast<int>(sys_dpi), 96);
    const int ch = MulDiv(564, static_cast<int>(sys_dpi), 96);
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
        if (gp_token) Gdiplus::GdiplusShutdown(gp_token);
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
        HWND sw = state.settings_window ? state.settings_window->hwnd() : nullptr;
        if (sw && IsDialogMessageW(sw, &msg)) {
            continue;
        }
        HWND tw = state.test_window ? state.test_window->hwnd() : nullptr;
        if (tw && IsDialogMessageW(tw, &msg)) {
            continue;
        }
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (single_mutex) {
        CloseHandle(single_mutex);
    }
    if (gp_token) {
        Gdiplus::GdiplusShutdown(gp_token);
    }
    RoUninitialize();
    if (self_test && !state.self_test_ok) {
        return 3;
    }
    return 0;
}
