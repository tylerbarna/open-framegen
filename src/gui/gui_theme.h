#pragma once

#include <algorithm>
#include <string>

#include <dwmapi.h>
#include <objidl.h>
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

namespace ofg_gui {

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

inline ThemePalette make_palette(bool dark) {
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

inline bool query_system_prefers_dark() {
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

inline void set_uxtheme_app_mode(bool dark) {
    HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (!ux) {
        ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    if (!ux) return;
    using FnSetPreferredAppMode = int(WINAPI*)(int);
    auto fn = reinterpret_cast<FnSetPreferredAppMode>(GetProcAddress(ux, MAKEINTRESOURCEA(135)));
    if (fn) {
        fn(dark ? 1 : 3);
    }
}

inline void allow_dark_mode_for_window(HWND w, bool dark) {
    if (!w) return;
    HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (!ux) return;
    using FnAllowDarkModeForWindow = BOOL(WINAPI*)(HWND, BOOL);
    auto fn = reinterpret_cast<FnAllowDarkModeForWindow>(GetProcAddress(ux, MAKEINTRESOURCEA(133)));
    if (fn) {
        fn(w, dark ? TRUE : FALSE);
    }
}

inline Gdiplus::Color gp_color(COLORREF c, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

inline void add_rounded_rect(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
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

inline void fill_rounded_rect(
    Gdiplus::Graphics& g, float x, float y, float w, float h, float r,
    COLORREF fill, COLORREF border, float border_w = 1.0f) {
    Gdiplus::GraphicsPath path;
    add_rounded_rect(path, x, y, w, h, r);
    Gdiplus::SolidBrush brush(gp_color(fill));
    g.FillPath(&brush, &path);
    if (border_w > 0.0f) {
        Gdiplus::Pen pen(gp_color(border), border_w);
        g.DrawPath(&pen, &path);
    }
}

inline std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

inline std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

inline std::wstring get_control_text(HWND ctrl) {
    int len = GetWindowTextLengthW(ctrl);
    if (len <= 0) return {};
    std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
    int got = GetWindowTextW(ctrl, buf.data(), len + 1);
    if (got <= 0) return {};
    buf.resize(static_cast<size_t>(got));
    return buf;
}

inline int scaled_for_dpi(UINT dpi, int px) {
    return MulDiv(px, static_cast<int>(dpi > 0 ? dpi : 96), 96);
}

} // namespace ofg_gui
