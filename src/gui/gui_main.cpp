#include "app/live_session.h"
#include "app/user_settings.h"
#include "app/window_finder.h"
#include "core/config.h"
#include "gpu/d3d11_context.h"
#include "gpu/nvof_probe.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <iomanip>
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

namespace Gdiplus {
using std::max;
using std::min;
}
#pragma warning(push)
#pragma warning(disable : 4458)
#include <gdiplus.h>
#pragma warning(pop)

#ifndef OFG_VERSION_STRING
#define OFG_VERSION_STRING "0.2.0"
#endif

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
constexpr int kIdQualityCombo = 1019;
constexpr int kIdAdapterCombo = 1020;

constexpr UINT kTrayCmdShow = 2001;
constexpr UINT kTrayCmdToggle = 2002;
constexpr UINT kTrayCmdExit = 2003;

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

struct ThemePalette {
    bool dark = true;
    COLORREF bg_canvas{};
    COLORREF bg_card{};
    COLORREF border_card{};
    COLORREF bg_input{};
    COLORREF border_input{};
    COLORREF text_primary{};
    COLORREF text_muted{};
    COLORREF pill_bg{};
    COLORREF pill_border{};
    COLORREF btn_sec_bg{};
    COLORREF btn_sec_hover{};
    COLORREF btn_sec_press{};
    COLORREF btn_sec_border{};
    COLORREF btn_pri_bg{};
    COLORREF btn_pri_hover{};
    COLORREF btn_pri_press{};
    COLORREF btn_stop_bg{};
    COLORREF btn_stop_hover{};
    COLORREF btn_stop_press{};
    COLORREF toggle_off_bg{};
    COLORREF toggle_off_border{};
    COLORREF toggle_thumb{};
    COLORREF status_idle{};
    COLORREF status_armed{};
    COLORREF status_active{};
    COLORREF status_error{};
};

ThemePalette make_palette(bool dark) {
    ThemePalette p{};
    p.dark = dark;
    if (dark) {
        p.bg_canvas = RGB(24, 26, 31);
        p.bg_card = RGB(33, 36, 43);
        p.border_card = RGB(50, 55, 67);
        p.bg_input = RGB(25, 28, 34);
        p.border_input = RGB(62, 68, 82);
        p.text_primary = RGB(242, 244, 248);
        p.text_muted = RGB(154, 162, 177);
        p.pill_bg = RGB(38, 43, 52);
        p.pill_border = RGB(58, 65, 79);
        p.btn_sec_bg = RGB(45, 49, 59);
        p.btn_sec_hover = RGB(56, 61, 73);
        p.btn_sec_press = RGB(37, 40, 48);
        p.btn_sec_border = RGB(69, 75, 90);
        p.btn_pri_bg = RGB(15, 108, 189);
        p.btn_pri_hover = RGB(23, 122, 209);
        p.btn_pri_press = RGB(12, 90, 160);
        p.btn_stop_bg = RGB(185, 38, 38);
        p.btn_stop_hover = RGB(207, 48, 48);
        p.btn_stop_press = RGB(154, 30, 30);
        p.toggle_off_bg = RGB(42, 46, 56);
        p.toggle_off_border = RGB(94, 102, 118);
        p.toggle_thumb = RGB(235, 238, 244);
        p.status_idle = RGB(120, 129, 145);
        p.status_armed = RGB(240, 173, 46);
        p.status_active = RGB(46, 204, 113);
        p.status_error = RGB(235, 87, 87);
    } else {
        p.bg_canvas = RGB(243, 245, 248);
        p.bg_card = RGB(255, 255, 255);
        p.border_card = RGB(224, 229, 236);
        p.bg_input = RGB(255, 255, 255);
        p.border_input = RGB(196, 203, 214);
        p.text_primary = RGB(24, 27, 33);
        p.text_muted = RGB(96, 105, 120);
        p.pill_bg = RGB(235, 239, 245);
        p.pill_border = RGB(214, 220, 230);
        p.btn_sec_bg = RGB(243, 245, 248);
        p.btn_sec_hover = RGB(232, 236, 242);
        p.btn_sec_press = RGB(220, 226, 234);
        p.btn_sec_border = RGB(204, 211, 222);
        p.btn_pri_bg = RGB(0, 103, 192);
        p.btn_pri_hover = RGB(0, 117, 214);
        p.btn_pri_press = RGB(0, 88, 166);
        p.btn_stop_bg = RGB(196, 43, 28);
        p.btn_stop_hover = RGB(214, 52, 36);
        p.btn_stop_press = RGB(168, 35, 22);
        p.toggle_off_bg = RGB(224, 228, 235);
        p.toggle_off_border = RGB(140, 148, 162);
        p.toggle_thumb = RGB(255, 255, 255);
        p.status_idle = RGB(130, 138, 152);
        p.status_armed = RGB(217, 130, 15);
        p.status_active = RGB(16, 156, 78);
        p.status_error = RGB(204, 41, 41);
    }
    return p;
}

bool query_system_prefers_dark() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0,
            KEY_READ,
            &hk) == ERROR_SUCCESS) {
        DWORD val = 1;
        DWORD sz = sizeof(val);
        LSTATUS st = RegQueryValueExW(hk, L"AppsUseLightTheme", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz);
        RegCloseKey(hk);
        if (st == ERROR_SUCCESS) {
            return val == 0;
        }
    }
    return true;
}

void set_uxtheme_app_mode(bool dark) {
    HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (!ux) {
        ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    if (!ux) return;
    using FnSetPreferredAppMode = int(WINAPI*)(int);
    auto fn = reinterpret_cast<FnSetPreferredAppMode>(GetProcAddress(ux, MAKEINTRESOURCEA(135)));
    if (fn) {
        // 1 = AllowDark, 3 = ForceLight
        fn(dark ? 1 : 3);
    }
}

void allow_dark_mode_for_window(HWND w, bool dark) {
    if (!w) return;
    HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (!ux) return;
    using FnAllowDarkModeForWindow = BOOL(WINAPI*)(HWND, BOOL);
    auto fn = reinterpret_cast<FnAllowDarkModeForWindow>(GetProcAddress(ux, MAKEINTRESOURCEA(133)));
    if (fn) {
        fn(w, dark ? TRUE : FALSE);
    }
}

Gdiplus::Color gp_color(COLORREF c, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

void add_rounded_rect(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
    float d = std::min(r * 2.0f, std::min(w, h));
    if (d <= 0.5f) {
        path.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void fill_rounded_rect(Gdiplus::Graphics& g, float x, float y, float w, float h, float r, COLORREF fill, COLORREF border, float border_w = 1.0f) {
    Gdiplus::GraphicsPath path;
    add_rounded_rect(path, x, y, w, h, r);
    Gdiplus::SolidBrush brush(gp_color(fill));
    g.FillPath(&brush, &path);
    if (border_w > 0.0f) {
        Gdiplus::Pen pen(gp_color(border), border_w);
        g.DrawPath(&pen, &path);
    }
}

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
    HWND btn_tray = nullptr;
    HWND lbl_status = nullptr;
    std::vector<LayoutItem> layout_items;

    std::unordered_map<int, bool> toggle_states;
    int hovered_ctrl_id = 0;

    std::vector<ofg::WindowEntry> listed_windows;
    std::vector<ofg::AdapterCandidate> listed_adapters;
    ofg::UserSettings settings;
    std::filesystem::path settings_path;

    std::atomic<bool> session_running{false};
    std::atomic<bool> auto_attach_suppressed{false};
    uint32_t session_gen = 0;
    bool suppress_ui_events = false;
    ofg::LiveSessionController controller;
    std::thread session_thread;
    ofg::LiveSessionStats last_stats{};
    std::wstring hardware_summary = L"Detecting D3D11 GPU...";
    std::wstring last_error;
    std::wstring info_notice;
    std::wstring last_status_text;
    StatusSeverity status_severity = StatusSeverity::Idle;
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
    s.auto_attach = get_toggle(st, kIdAutoAttachChk);
    s.vrr_clamp = get_toggle(st, kIdVrrClampChk);
    s.allow_tearing = get_toggle(st, kIdTearingChk);
    s.show_fps_overlay = get_toggle(st, kIdFpsOverlayChk);
    s.start_minimized = get_toggle(st, kIdStartMinChk);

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

    LRESULT q_idx = SendMessageW(st->cmb_quality, CB_GETCURSEL, 0, 0);
    if (q_idx == 1) s.quality = "quality";
    else if (q_idx == 2) s.quality = "balanced";
    else if (q_idx == 3) s.quality = "performance";
    else s.quality = "auto";

    LRESULT h_idx = SendMessageW(st->cmb_hud, CB_GETCURSEL, 0, 0);
    if (h_idx == 1) s.hud_strength = "strong";
    else if (h_idx == 2) s.hud_strength = "off";
    else s.hud_strength = "standard";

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
    EnableWindow(st->cmb_quality, editable);
    EnableWindow(st->cmb_hud, editable);
    EnableWindow(st->cmb_adapter, editable);
    EnableWindow(st->chk_vrr_clamp, editable);
    EnableWindow(st->chk_tearing, editable);
    EnableWindow(st->chk_fps_overlay, editable);
    SetWindowTextW(
        st->btn_start_stop,
        st->session_running.load() ? L"Stop Frame Generation (Ctrl+Shift+F12)" : L"Start Frame Generation");
    InvalidateRect(st->btn_start_stop, nullptr, FALSE);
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
        if (s.auto_attach && !st->auto_attach_suppressed.load() && !s.window_filter.empty()) {
            next_text = L"Armed \u00B7 Waiting for window matching \"" + utf8_to_wide(s.window_filter) + L"\"";
            next_sev = StatusSeverity::Armed;
        } else if (!st->last_stats.exit_reason.empty()) {
            std::wostringstream oss;
            oss << L"Stopped (" << utf8_to_wide(st->last_stats.exit_reason)
                << L") \u00B7 Pres " << st->last_stats.presented_frames
                << L" \u00B7 P50 " << std::fixed << std::setprecision(2) << st->last_stats.p50_present_dt_ms << L" ms";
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
        st->last_error = L"No matching visible window found. Open the app or click Refresh.";
        update_status_text(st);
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
    COLORREF parent_bg = (id == kIdStartStopBtn || id == kIdTrayBtn) ? st->theme.bg_canvas : st->theme.bg_card;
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

LRESULT CALLBACK gui_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<GuiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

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
        SendMessageW(st->edt_filter, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Substring match (e.g. Elden Ring, Cyberpunk)"));

        mk(L"STATIC", L"Profile:", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, 30, 158, 84, 24, 0);
        st->cmb_profiles = mk_combo(CBS_DROPDOWNLIST | WS_VSCROLL, 118, 158, 260, 200, kIdProfileCombo);
        st->btn_save_profile = mk_owner_btn(L"Save", 384, 158, 80, 25, kIdSaveProfileBtn);
        st->btn_del_profile = mk_owner_btn(L"Delete", 468, 158, 80, 25, kIdDelProfileBtn);

        st->chk_auto_attach = mk_owner_btn(L"Auto-attach when a matching window opens", 30, 192, 514, 22, kIdAutoAttachChk);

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
        st->cmb_hud = mk_combo(CBS_DROPDOWNLIST | WS_VSCROLL, 354, 304, 194, 120, kIdHudCombo);
        for (const wchar_t* opt : {L"Standard", L"Strong", L"Off"}) {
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
        st->btn_start_stop = mk_owner_btn(L"Start Frame Generation", 16, 458, 384, 38, kIdStartStopBtn, true);
        st->btn_tray = mk_owner_btn(L"Minimize to Tray", 412, 458, 152, 38, kIdTrayBtn);

        // Status Bar Label (next to painted indicator dot)
        st->lbl_status = mk(L"STATIC", L"Idle", SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX, 0, 44, 515, 508, 28, kIdStatusLbl);

        compute_header_metrics(st);
        apply_theme_to_window_and_children(st);
        populate_window_list(st);
        populate_adapter_list(st, st->settings.adapter);
        apply_settings_to_ui(st, st->settings);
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
        }
        break;
    }

    case WM_COMMAND: {
        if (!st) break;
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == kIdRefreshBtn && code == BN_CLICKED) {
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
        } else if (id == kIdSaveProfileBtn && code == BN_CLICKED) {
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
        } else if (id == kIdDelProfileBtn && code == BN_CLICKED) {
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
            st->settings = read_settings_from_ui(st);
            if (id == kIdAdapterCombo && !st->self_test_mode) {
                init_hardware_header(st);
            }
            if (!st->self_test_mode) {
                ofg::save_user_settings(st->settings_path, st->settings);
            }
            update_status_text(st);
        } else if (id == kIdStartStopBtn && code == BN_CLICKED) {
            handle_start_click(st);
        } else if (id == kIdTrayBtn && code == BN_CLICKED) {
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
                               (SendMessageW(st->cmb_quality, CB_GETCOUNT, 0, 0) >= 4) &&
                               (SendMessageW(st->cmb_adapter, CB_GETCOUNT, 0, 0) >= 1) &&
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
        GetTempPathW(MAX_PATH, tmp);
        state.settings_path = std::filesystem::path(tmp) / L"ofg_gui_self_test_settings.json";
        ofg::UserSettings test_s{};
        test_s.window_filter = "Genshin Impact";
        test_s.target_fps_mode = "2x";
        test_s.backend = "nvof";
        test_s.quality = "balanced";
        test_s.vrr_clamp = true;
        test_s.show_fps_overlay = true;
        test_s.start_minimized = true;

        ofg::WindowProfile p{};
        p.name = "Genshin Impact";
        p.window_filter = "Genshin Impact";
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
        const auto* matched = ofg::find_matching_profile(state.settings, "Genshin Impact - 6.0");

        if (state.settings.target_fps_mode != "2x" ||
            state.settings.backend != "nvof" ||
            state.settings.quality != "balanced" ||
            !state.settings.vrr_clamp ||
            !state.settings.show_fps_overlay ||
            !state.settings.start_minimized ||
            !matched || matched->target_fps_mode != "165" ||
            !mult_ok || !q_ok) {
            if (gp_token) Gdiplus::GdiplusShutdown(gp_token);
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
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"OpenFrameGenGuiClass";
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
