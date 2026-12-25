#include "gui/settings_window.h"

#include "app/window_finder.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_map>
#include <vector>

namespace ofg_gui {

namespace {

constexpr int kIdAutoDetectChk = 4001;
constexpr int kIdCheckUpdatesChk = 4002;
constexpr int kIdStartMinChk = 4003;
constexpr int kIdAntiCheatDescLbl = 4004;
constexpr int kIdAntiCheatCombo = 4005;
constexpr int kIdAntiCheatAddBtn = 4006;
constexpr int kIdAntiCheatList = 4007;
constexpr int kIdAntiCheatRemoveBtn = 4008;
constexpr int kIdAntiCheatWarnLbl = 4009;
constexpr int kIdSettingsSaveBtn = 4010;
constexpr int kIdSettingsCancelBtn = 4011;
constexpr int kIdAutoInstallChk = 4012;

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

#ifndef CB_SETCUEBANNER
#define CB_SETCUEBANNER 0x1703
#endif

struct SettingsLayoutItem {
    HWND hwnd = nullptr;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int font_kind = 0; // 0 = regular, 1 = semibold, 2 = title, 3 = small
};

struct AntiCheatCandidate {
    std::string exe;
    std::string display;
    std::string ac_name;
};

std::string to_lower_ascii_sw(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string trim_ascii_sw(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

} // namespace

struct SettingsWindow::Impl {
    HWND owner = nullptr;
    HWND hwnd = nullptr;
    HINSTANCE hinst = nullptr;
    HICON app_icon = nullptr;
    bool self_test_mode = false;
    std::string suggested_exe;
    SaveCallback on_save;
    ofg::UserSettings draft_settings{};

    ThemePalette theme{};
    HBRUSH brush_canvas = nullptr;
    HBRUSH brush_card = nullptr;
    HBRUSH brush_input = nullptr;
    UINT current_dpi = 96;
    HFONT ui_font = nullptr;
    HFONT bold_font = nullptr;
    HFONT title_font = nullptr;
    HFONT small_font = nullptr;

    std::vector<SettingsLayoutItem> items;
    std::vector<AntiCheatCandidate> ac_candidates;
    std::unordered_map<int, bool> toggle_states;
    int hovered_ctrl_id = 0;

    HWND chk_auto_detect = nullptr;
    HWND chk_check_updates = nullptr;
    HWND chk_auto_install = nullptr;
    HWND chk_start_min = nullptr;
    HWND lbl_ac_desc = nullptr;
    HWND cmb_ac_game = nullptr;
    HWND btn_ac_add = nullptr;
    HWND lst_ac_games = nullptr;
    HWND btn_ac_remove = nullptr;
    HWND lbl_anticheat_warn = nullptr;
    HWND btn_save = nullptr;
    HWND btn_cancel = nullptr;

    int S(int px) const { return scaled_for_dpi(current_dpi, px); }

    bool get_toggle(int id) const {
        auto it = toggle_states.find(id);
        return it != toggle_states.end() && it->second;
    }

    void set_toggle(int id, HWND ctrl, bool value) {
        toggle_states[id] = value;
        if (ctrl) {
            InvalidateRect(ctrl, nullptr, FALSE);
        }
    }

    void refresh_brushes() {
        if (brush_canvas) DeleteObject(brush_canvas);
        if (brush_card) DeleteObject(brush_card);
        if (brush_input) DeleteObject(brush_input);
        brush_canvas = CreateSolidBrush(theme.bg_canvas);
        brush_card = CreateSolidBrush(theme.bg_card);
        brush_input = CreateSolidBrush(theme.bg_input);
    }

    void apply_theme() {
        theme = make_palette(query_system_prefers_dark());
        refresh_brushes();
        if (hwnd) {
            allow_dark_mode_for_window(hwnd, theme.dark);
            BOOL dark_val = theme.dark ? TRUE : FALSE;
            DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_val, sizeof(dark_val));
            DWORD corner_pref = 2; // DWMWCP_ROUND
            DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner_pref, sizeof(corner_pref));
            COLORREF dwm_border = theme.border_card;
            DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &dwm_border, sizeof(dwm_border));

            const wchar_t* cfd_theme = theme.dark ? L"DarkMode_CFD" : L"Explorer";
            const wchar_t* exp_theme = theme.dark ? L"DarkMode_Explorer" : L"Explorer";
            if (cmb_ac_game) {
                allow_dark_mode_for_window(cmb_ac_game, theme.dark);
                SetWindowTheme(cmb_ac_game, cfd_theme, nullptr);
                SendMessageW(cmb_ac_game, WM_THEMECHANGED, 0, 0);
                COMBOBOXINFO cbi{sizeof(cbi)};
                if (GetComboBoxInfo(cmb_ac_game, &cbi)) {
                    if (cbi.hwndItem && cbi.hwndItem != cmb_ac_game) {
                        allow_dark_mode_for_window(cbi.hwndItem, theme.dark);
                        SetWindowTheme(cbi.hwndItem, exp_theme, nullptr);
                    }
                    if (cbi.hwndList) {
                        allow_dark_mode_for_window(cbi.hwndList, theme.dark);
                        SetWindowTheme(cbi.hwndList, exp_theme, nullptr);
                    }
                }
            }
            if (lst_ac_games) {
                allow_dark_mode_for_window(lst_ac_games, theme.dark);
                SetWindowTheme(lst_ac_games, exp_theme, nullptr);
                SendMessageW(lst_ac_games, WM_THEMECHANGED, 0, 0);
            }
            InvalidateRect(hwnd, nullptr, TRUE);
        }
    }

    void rebuild_fonts_and_relayout(UINT dpi) {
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

        for (const auto& item : items) {
            if (!item.hwnd) continue;
            HFONT f = new_ui;
            if (item.font_kind == 1) f = new_bold;
            else if (item.font_kind == 2) f = new_title;
            else if (item.font_kind == 3) f = new_small;
            SendMessageW(item.hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            MoveWindow(item.hwnd, S(item.x), S(item.y), S(item.w), S(item.h), TRUE);
        }

        if (ui_font) DeleteObject(ui_font);
        if (bold_font) DeleteObject(bold_font);
        if (title_font) DeleteObject(title_font);
        if (small_font) DeleteObject(small_font);
        ui_font = new_ui;
        bold_font = new_bold;
        title_font = new_title;
        small_font = new_small;
        if (cmb_ac_game) {
            SendMessageW(cmb_ac_game, CB_SETDROPPEDWIDTH, static_cast<WPARAM>(S(460)), 0);
        }
        if (hwnd) {
            InvalidateRect(hwnd, nullptr, TRUE);
        }
    }

    void populate_candidate_combo() {
        if (!cmb_ac_game) return;
        SendMessageW(cmb_ac_game, CB_RESETCONTENT, 0, 0);
        ac_candidates.clear();

        auto has_exe = [&](const std::string& norm_exe) {
            for (const auto& c : ac_candidates) {
                if (c.exe == norm_exe) return true;
            }
            return false;
        };

        if (!self_test_mode) {
            const auto windows = ofg::enumerate_capturable_windows();
            const auto running_exes = ofg::snapshot_running_exe_names();
            const auto game_paths = ofg::query_registered_game_paths();
            for (const auto& w : windows) {
                if (ofg::is_excluded_non_game_window(w.hwnd, w.exe_name)) {
                    continue;
                }
                const auto ac = ofg::detect_anticheat_game(w, running_exes, game_paths);
                if (!ac.detected) continue;
                const std::string norm = ofg::normalize_anticheat_exe(wide_to_utf8(w.exe_name));
                if (norm.empty() || has_exe(norm)) continue;
                const std::string disp = w.title.empty() ? wide_to_utf8(w.exe_name) : wide_to_utf8(w.title);
                ac_candidates.push_back(AntiCheatCandidate{norm, disp, ac.anticheat_name});
            }
        }

        for (const auto& item : ofg::known_anticheat_games_catalog()) {
            const std::string norm = ofg::normalize_anticheat_exe(item.exe_name);
            if (norm.empty() || has_exe(norm)) continue;
            ac_candidates.push_back(AntiCheatCandidate{norm, item.display_name, item.anticheat_name});
        }

        for (const auto& c : ac_candidates) {
            std::string label = c.display + "  (" + c.exe + " \u00B7 " + c.ac_name + ")";
            SendMessageW(cmb_ac_game, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(utf8_to_wide(label).c_str()));
        }
        SendMessageW(cmb_ac_game, CB_SETDROPPEDWIDTH, static_cast<WPARAM>(S(460)), 0);

        SendMessageW(
            cmb_ac_game,
            CB_SETCUEBANNER,
            0,
            reinterpret_cast<LPARAM>(L"Select a game or enter .exe (e.g. GenshinImpact.exe)"));

        if (!suggested_exe.empty()) {
            SetWindowTextW(cmb_ac_game, utf8_to_wide(suggested_exe).c_str());
        }
    }

    void update_remove_button_state() const {
        if (!btn_ac_remove || !lst_ac_games) return;
        const LRESULT sel = SendMessageW(lst_ac_games, LB_GETCURSEL, 0, 0);
        const BOOL has_sel = (sel != LB_ERR &&
                              static_cast<size_t>(sel) < draft_settings.allowed_anticheat_games.size())
            ? TRUE
            : FALSE;
        EnableWindow(btn_ac_remove, has_sel);
        InvalidateRect(btn_ac_remove, nullptr, FALSE);
    }

    void refresh_allowed_list(const std::string& select_exe = {}) const {
        if (!lst_ac_games) return;
        SendMessageW(lst_ac_games, LB_RESETCONTENT, 0, 0);
        const std::string target_norm = ofg::normalize_anticheat_exe(select_exe);
        int sel_idx = -1;
        int max_text_px = 0;
        HDC lb_dc = GetDC(lst_ac_games);
        HGDIOBJ old_lb_font = (lb_dc && ui_font) ? SelectObject(lb_dc, ui_font) : nullptr;

        for (size_t i = 0; i < draft_settings.allowed_anticheat_games.size(); ++i) {
            const std::string& exe = draft_settings.allowed_anticheat_games[i];
            std::string label = exe;
            std::string disp;
            std::string ac_name;
            for (const auto& c : ac_candidates) {
                if (c.exe == exe) {
                    disp = c.display;
                    ac_name = c.ac_name;
                    break;
                }
            }
            if (ac_name.empty()) {
                ofg::WindowEntry probe_entry{};
                probe_entry.exe_name = utf8_to_wide(exe);
                const auto det = ofg::detect_anticheat_game(probe_entry, {}, {});
                if (det.detected) {
                    ac_name = det.anticheat_name;
                }
            }
            if (!disp.empty() && !ac_name.empty()) {
                label = exe + "  [" + disp + " \u00B7 " + ac_name + "]";
            } else if (!ac_name.empty()) {
                label = exe + "  [" + ac_name + "]";
            }
            const std::wstring wlabel = utf8_to_wide(label);
            SendMessageW(lst_ac_games, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wlabel.c_str()));
            if (lb_dc) {
                SIZE sz{};
                if (GetTextExtentPoint32W(lb_dc, wlabel.c_str(), static_cast<int>(wlabel.size()), &sz)) {
                    max_text_px = std::max<int>(max_text_px, static_cast<int>(sz.cx));
                }
            }
            if (!target_norm.empty() && ofg::normalize_anticheat_exe(exe) == target_norm) {
                sel_idx = static_cast<int>(i);
            }
        }
        if (lb_dc) {
            if (old_lb_font) {
                SelectObject(lb_dc, old_lb_font);
            }
            ReleaseDC(lst_ac_games, lb_dc);
        }
        SendMessageW(
            lst_ac_games,
            LB_SETHORIZONTALEXTENT,
            static_cast<WPARAM>(max_text_px > 0 ? (max_text_px + S(12)) : 0),
            0);
        if (sel_idx >= 0) {
            SendMessageW(lst_ac_games, LB_SETCURSEL, static_cast<WPARAM>(sel_idx), 0);
        }
        update_remove_button_state();
    }

    bool resolve_requested_anticheat_game(
        std::string& out_exe,
        std::string& out_display,
        std::string& out_ac_name) const {
        out_exe.clear();
        out_display.clear();
        out_ac_name.clear();
        if (!cmb_ac_game) return false;

        const std::string typed = trim_ascii_sw(wide_to_utf8(get_control_text(cmb_ac_game)));
        const LRESULT sel = SendMessageW(cmb_ac_game, CB_GETCURSEL, 0, 0);
        if (sel != CB_ERR && static_cast<size_t>(sel) < ac_candidates.size()) {
            LRESULT lb_len = SendMessageW(cmb_ac_game, CB_GETLBTEXTLEN, static_cast<WPARAM>(sel), 0);
            std::wstring lb_text;
            if (lb_len > 0) {
                lb_text.resize(static_cast<size_t>(lb_len) + 1, L'\0');
                LRESULT got = SendMessageW(
                    cmb_ac_game, CB_GETLBTEXT, static_cast<WPARAM>(sel), reinterpret_cast<LPARAM>(lb_text.data()));
                if (got > 0) lb_text.resize(static_cast<size_t>(got));
                else lb_text.clear();
            }
            if (trim_ascii_sw(wide_to_utf8(lb_text)) == typed) {
                const auto& c = ac_candidates[static_cast<size_t>(sel)];
                out_exe = c.exe;
                out_display = c.display;
                out_ac_name = c.ac_name;
                return true;
            }
        }

        const std::string norm = ofg::normalize_anticheat_exe(typed);
        if (!norm.empty()) {
            out_exe = norm;
            for (const auto& c : ac_candidates) {
                if (c.exe == norm) {
                    out_display = c.display;
                    out_ac_name = c.ac_name;
                    break;
                }
            }
            if (out_ac_name.empty()) {
                ofg::WindowEntry probe_entry{};
                probe_entry.exe_name = utf8_to_wide(norm);
                const auto det = ofg::detect_anticheat_game(probe_entry, {}, {});
                if (det.detected) {
                    out_ac_name = det.anticheat_name;
                }
            }
            return true;
        }

        const std::string typed_l = to_lower_ascii_sw(typed);
        if (!typed_l.empty()) {
            for (const auto& c : ac_candidates) {
                if (to_lower_ascii_sw(c.display) == typed_l) {
                    out_exe = c.exe;
                    out_display = c.display;
                    out_ac_name = c.ac_name;
                    return true;
                }
            }
        }
        return false;
    }

    void draw_owner_button(const DRAWITEMSTRUCT* dis) const {
        const int id = static_cast<int>(dis->CtlID);
        const RECT rc = dis->rcItem;
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        if (w <= 0 || h <= 0) return;

        HDC mem = CreateCompatibleDC(dis->hDC);
        HBITMAP bmp = CreateCompatibleBitmap(dis->hDC, w, h);
        HGDIOBJ old_bmp = SelectObject(mem, bmp);

        const COLORREF parent_bg = (id == kIdSettingsSaveBtn || id == kIdSettingsCancelBtn)
            ? theme.bg_canvas
            : theme.bg_card;
        HBRUSH pbr = CreateSolidBrush(parent_bg);
        RECT local_rc{0, 0, w, h};
        FillRect(mem, &local_rc, pbr);
        DeleteObject(pbr);

        const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
        const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
        const bool hovered = (!disabled && hovered_ctrl_id == id);
        const bool focused = (dis->itemState & ODS_FOCUS) != 0;
        const bool is_primary = (id == kIdSettingsSaveBtn);

        COLORREF fill = theme.btn_sec_bg;
        COLORREF border = theme.btn_sec_border;
        COLORREF text_col = theme.text_primary;
        if (is_primary) {
            fill = pressed ? theme.btn_pri_press : (hovered ? theme.btn_pri_hover : theme.btn_pri_bg);
            border = fill;
            text_col = RGB(255, 255, 255);
        } else if (disabled) {
            fill = theme.dark ? RGB(36, 39, 46) : RGB(246, 247, 249);
            border = theme.border_card;
            text_col = theme.text_muted;
        } else {
            fill = pressed ? theme.btn_sec_press : (hovered ? theme.btn_sec_hover : theme.btn_sec_bg);
        }

        Gdiplus::Graphics g(mem);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        const float radius = static_cast<float>(S(6));
        fill_rounded_rect(g, 0.5f, 0.5f, static_cast<float>(w) - 1.5f, static_cast<float>(h) - 1.5f, radius, fill, border, 1.0f);
        if (focused) {
            COLORREF focus_col = is_primary ? RGB(220, 238, 255) : theme.btn_pri_bg;
            Gdiplus::GraphicsPath fpath;
            add_rounded_rect(fpath, 2.5f, 2.5f, static_cast<float>(w) - 5.5f, static_cast<float>(h) - 5.5f, std::max(2.0f, radius - 1.5f));
            Gdiplus::Pen fpen(gp_color(focus_col, 180), 1.0f);
            g.DrawPath(&fpen, &fpath);
        }

        std::wstring label = get_control_text(dis->hwndItem);
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, text_col);
        HGDIOBJ old_font = SelectObject(mem, is_primary ? bold_font : ui_font);
        DrawTextW(mem, label.c_str(), static_cast<int>(label.size()), &local_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(mem, old_font);

        BitBlt(dis->hDC, rc.left, rc.top, w, h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old_bmp);
        DeleteObject(bmp);
        DeleteDC(mem);
    }

    void draw_owner_toggle(const DRAWITEMSTRUCT* dis) const {
        const int id = static_cast<int>(dis->CtlID);
        const RECT rc = dis->rcItem;
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        if (w <= 0 || h <= 0) return;

        HDC mem = CreateCompatibleDC(dis->hDC);
        HBITMAP bmp = CreateCompatibleBitmap(dis->hDC, w, h);
        HGDIOBJ old_bmp = SelectObject(mem, bmp);

        RECT local_rc{0, 0, w, h};
        HBRUSH cbr = CreateSolidBrush(theme.bg_card);
        FillRect(mem, &local_rc, cbr);
        DeleteObject(cbr);

        const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
        const bool checked = get_toggle(id);
        const bool hovered = (!disabled && hovered_ctrl_id == id);

        Gdiplus::Graphics g(mem);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

        const float track_w = static_cast<float>(S(34));
        const float track_h = static_cast<float>(S(18));
        const float track_x = 1.0f;
        const float track_y = (static_cast<float>(h) - track_h) * 0.5f;
        const float track_r = track_h * 0.5f;

        COLORREF on_col = theme.btn_pri_bg;
        COLORREF track_fill = checked ? on_col : theme.toggle_off_bg;
        COLORREF track_border = checked ? on_col : theme.toggle_off_border;
        if (hovered && !checked) {
            track_border = theme.text_muted;
        } else if (hovered && checked) {
            track_fill = theme.btn_pri_hover;
            track_border = track_fill;
        }

        fill_rounded_rect(g, track_x, track_y, track_w, track_h, track_r, track_fill, track_border, 1.2f);

        const float pad = static_cast<float>(S(3));
        const float thumb_d = track_h - pad * 2.0f;
        const float thumb_x = checked ? (track_x + track_w - pad - thumb_d) : (track_x + pad);
        const float thumb_y = track_y + pad;
        COLORREF thumb_col = (checked || theme.dark) ? RGB(255, 255, 255) : RGB(95, 104, 120);
        Gdiplus::SolidBrush thumb_br(gp_color(thumb_col));
        g.FillEllipse(&thumb_br, thumb_x, thumb_y, thumb_d, thumb_d);

        std::wstring label = get_control_text(dis->hwndItem);
        RECT txt_rc = local_rc;
        txt_rc.left = static_cast<LONG>(track_w) + S(9);
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, disabled ? theme.text_muted : theme.text_primary);
        HGDIOBJ old_font = SelectObject(mem, ui_font);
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

    void paint_surface(HDC hdc, const RECT& client) const {
        const int cw = client.right - client.left;
        const int ch = client.bottom - client.top;
        if (cw <= 0 || ch <= 0) return;

        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, cw, ch);
        HGDIOBJ old_bmp = SelectObject(mem, bmp);

        FillRect(mem, &client, brush_canvas);

        Gdiplus::Graphics g(mem);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        auto Sf = [&](int px) { return static_cast<float>(S(px)); };

        SetBkMode(mem, TRANSPARENT);
        HGDIOBJ old_f = SelectObject(mem, title_font);
        SetTextColor(mem, theme.text_primary);
        RECT hdr_rc{S(18), S(10), S(240), S(38)};
        DrawTextW(mem, L"Settings", -1, &hdr_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        SelectObject(mem, small_font);
        SetTextColor(mem, theme.text_muted);
        RECT sub_rc{S(18), S(34), S(500), S(50)};
        DrawTextW(mem, L"Startup behavior, auto-detection, and per-game kernel anti-cheat allowlist", -1, &sub_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        // Card 1: General & Startup
        fill_rounded_rect(g, Sf(16), Sf(56), Sf(488), Sf(136), Sf(8), theme.bg_card, theme.border_card, 1.0f);
        SelectObject(mem, bold_font);
        SetTextColor(mem, theme.text_primary);
        RECT c1_hdr{S(30), S(64), S(320), S(84)};
        DrawTextW(mem, L"General & Startup", -1, &c1_hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        // Card 2: Kernel Anti-Cheat Allowlist (Per-Game)
        fill_rounded_rect(g, Sf(16), Sf(204), Sf(488), Sf(304), Sf(8), theme.bg_card, theme.border_card, 1.0f);
        RECT c2_hdr{S(30), S(212), S(420), S(232)};
        DrawTextW(mem, L"Kernel Anti-Cheat Allowlist (Per-Game)", -1, &c2_hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        // Warning callout box inside Card 2
        fill_rounded_rect(g, Sf(30), Sf(380), Sf(460), Sf(116), Sf(6), theme.bg_input, theme.status_armed, 1.0f);

        SelectObject(mem, old_f);
        BitBlt(hdc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old_bmp);
        DeleteObject(bmp);
        DeleteDC(mem);
    }

    bool confirm_anticheat_enable_for_game(
        const std::string& exe_name,
        const std::string& display_name,
        const std::string& ac_name) const {
        if (self_test_mode) {
            return true;
        }
        constexpr int kBtnConfirm = 101;
        constexpr int kBtnCancel = 102;
        TASKDIALOG_BUTTON buttons[2]{
            {kBtnConfirm, L"I Understand the Risks - Allow This Game"},
            {kBtnCancel, L"Keep Blocked (Recommended)"},
        };

        std::wstring game_label = utf8_to_wide(exe_name);
        if (!display_name.empty()) {
            game_label = utf8_to_wide(display_name) + L" (" + game_label + L")";
        }
        std::wstring main_inst = L"Allow attaching to " + game_label + L"?";

        std::wstring ac_clause = ac_name.empty()
            ? L"kernel-level anti-cheat drivers"
            : (utf8_to_wide(ac_name) + L" and similar kernel-level anti-cheat drivers");
        std::wstring content =
            L"OpenFrameGen operates out-of-process and never injects DLLs or calls OpenProcess, "
            L"but " + ac_clause +
            L" can still flag, block, or penalize unsigned topmost transparent overlays and continuous screen capture.\n\n"
            L"Generated frames also add display latency in competitive multiplayer titles.\n\n"
            L"Review this game's Terms of Service. Allowing \"" + utf8_to_wide(exe_name) +
            L"\" applies only to this executable, and you assume all risk.";

        TASKDIALOGCONFIG tdc{};
        tdc.cbSize = sizeof(tdc);
        tdc.hwndParent = hwnd;
        tdc.hInstance = hinst;
        tdc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_COMMAND_LINKS;
        tdc.pszMainIcon = TD_WARNING_ICON;
        tdc.pszWindowTitle = L"OpenFrameGen \u2014 Anti-Cheat Warning";
        tdc.pszMainInstruction = main_inst.c_str();
        tdc.pszContent = content.c_str();
        tdc.pButtons = buttons;
        tdc.cButtons = 2;
        tdc.nDefaultButton = kBtnCancel;

        int clicked = kBtnCancel;
        if (SUCCEEDED(TaskDialogIndirect(&tdc, &clicked, nullptr, nullptr))) {
            return clicked == kBtnConfirm;
        }
        return false;
    }

    void handle_add_game_click() {
        if (cmb_ac_game && SendMessageW(cmb_ac_game, CB_GETDROPPEDSTATE, 0, 0) != 0) {
            SendMessageW(cmb_ac_game, CB_SHOWDROPDOWN, FALSE, 0);
            return;
        }
        std::string exe;
        std::string disp;
        std::string ac_name;
        if (!resolve_requested_anticheat_game(exe, disp, ac_name)) {
            if (!self_test_mode) {
                MessageBoxW(
                    hwnd,
                    L"Enter a specific game executable filename (for example: GenshinImpact.exe) "
                    L"or select a game from the dropdown.\n\nWildcards and paths are not allowed.",
                    L"OpenFrameGen \u2014 Per-Game Allowlist",
                    MB_OK | MB_ICONINFORMATION);
            }
            return;
        }
        if (ofg::is_anticheat_game_allowed(draft_settings, exe)) {
            refresh_allowed_list(exe);
            return;
        }
        if (!confirm_anticheat_enable_for_game(exe, disp, ac_name)) {
            return;
        }
        if (ofg::add_allowed_anticheat_game(draft_settings, exe)) {
            refresh_allowed_list(exe);
            if (cmb_ac_game) {
                SendMessageW(cmb_ac_game, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
                SetWindowTextW(cmb_ac_game, L"");
            }
        }
    }

    void handle_remove_game_click() {
        if (!lst_ac_games) return;
        const LRESULT sel = SendMessageW(lst_ac_games, LB_GETCURSEL, 0, 0);
        if (sel != LB_ERR && static_cast<size_t>(sel) < draft_settings.allowed_anticheat_games.size()) {
            const std::string target = draft_settings.allowed_anticheat_games[static_cast<size_t>(sel)];
            if (ofg::remove_allowed_anticheat_game(draft_settings, target)) {
                refresh_allowed_list();
            }
        }
    }

    void commit_and_close() {
        draft_settings.auto_detect_games = get_toggle(kIdAutoDetectChk);
        draft_settings.check_updates_on_startup = get_toggle(kIdCheckUpdatesChk);
        draft_settings.auto_install_updates = get_toggle(kIdAutoInstallChk);
        draft_settings.start_minimized = get_toggle(kIdStartMinChk);
        if (on_save) {
            on_save(draft_settings);
        }
        if (hwnd && IsWindow(hwnd)) {
            DestroyWindow(hwnd);
        }
    }
};

namespace {

LRESULT CALLBACK settings_btn_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref_data) {
    auto* impl = reinterpret_cast<SettingsWindow::Impl*>(ref_data);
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
        RemoveWindowSubclass(hwnd, settings_btn_subclass_proc, uid);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK settings_combo_border_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref_data) {
    auto* impl = reinterpret_cast<SettingsWindow::Impl*>(ref_data);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, settings_combo_border_subclass_proc, uid);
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
                if (!enabled) {
                    border_col = impl->theme.border_card;
                }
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
                        HBRUSH btn_br = CreateSolidBrush(enabled ? impl->theme.btn_sec_bg : impl->theme.bg_card);
                        FillRect(hdc, &btn_rc, btn_br);
                        DeleteObject(btn_br);

                        Gdiplus::Graphics g(hdc);
                        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                        const float cx = 0.5f * static_cast<float>(btn_rc.left + btn_rc.right);
                        const float cy = 0.5f * static_cast<float>(btn_rc.top + btn_rc.bottom);
                        const float d = static_cast<float>(impl->S(3));
                        Gdiplus::Pen chev_pen(
                            gp_color(enabled ? impl->theme.text_primary : impl->theme.text_muted),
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
                HPEN outer_pen = CreatePen(PS_SOLID, 1, impl->theme.bg_card);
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

LRESULT CALLBACK settings_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* impl = reinterpret_cast<SettingsWindow::Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        impl = static_cast<SettingsWindow::Impl*>(cs->lpCreateParams);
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

        auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id, int font_kind = 0) {
            HWND c = CreateWindowExW(
                0, cls, txt, WS_CHILD | WS_VISIBLE | style,
                impl->S(x), impl->S(y), impl->S(w), impl->S(h),
                hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), impl->hinst, nullptr);
            HFONT f = impl->ui_font;
            if (font_kind == 1) f = impl->bold_font;
            else if (font_kind == 2) f = impl->title_font;
            else if (font_kind == 3) f = impl->small_font;
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            impl->items.push_back(SettingsLayoutItem{c, x, y, w, h, font_kind});
            return c;
        };

        auto mk_owner_btn = [&](const wchar_t* txt, int x, int y, int w, int h, int id, bool is_default = false) {
            DWORD style = BS_OWNERDRAW | WS_TABSTOP | (is_default ? BS_DEFPUSHBUTTON : 0u);
            HWND b = mk(L"BUTTON", txt, style, x, y, w, h, id, is_default ? 1 : 0);
            SetWindowSubclass(b, settings_btn_subclass_proc, 1, reinterpret_cast<DWORD_PTR>(impl));
            return b;
        };

        impl->chk_auto_detect = mk_owner_btn(
            L"Auto-detect games when Title Match is blank", 30, 88, 460, 22, kIdAutoDetectChk);
        impl->chk_check_updates = mk_owner_btn(
            L"Check for updates automatically (at startup and daily)", 30, 114, 460, 22, kIdCheckUpdatesChk);
        impl->chk_auto_install = mk_owner_btn(
            L"Install updates automatically when no session is running", 30, 140, 460, 22, kIdAutoInstallChk);
        impl->chk_start_min = mk_owner_btn(
            L"Start minimized to system tray", 30, 166, 460, 22, kIdStartMinChk);

        impl->lbl_ac_desc = mk(
            L"STATIC",
            L"Blocked by default. Add a specific game executable below to allow at your own risk:",
            SS_LEFT | SS_NOPREFIX,
            30, 235, 460, 18, kIdAntiCheatDescLbl, 3);

        impl->cmb_ac_game = mk(
            L"COMBOBOX", L"",
            CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL | WS_TABSTOP,
            30, 258, 344, 200, kIdAntiCheatCombo, 0);
        SetWindowSubclass(impl->cmb_ac_game, settings_combo_border_subclass_proc, 2, reinterpret_cast<DWORD_PTR>(impl));

        impl->btn_ac_add = mk_owner_btn(L"Allow Game...", 382, 258, 108, 25, kIdAntiCheatAddBtn);

        impl->lst_ac_games = mk(
            L"LISTBOX", L"",
            WS_BORDER | WS_VSCROLL | WS_HSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_WANTKEYBOARDINPUT | WS_TABSTOP,
            30, 292, 344, 78, kIdAntiCheatList, 0);

        impl->btn_ac_remove = mk_owner_btn(L"Remove", 382, 292, 108, 25, kIdAntiCheatRemoveBtn);

        impl->lbl_anticheat_warn = mk(
            L"STATIC",
            L"Although OpenFrameGen uses out-of-process capture with no DLL injection or OpenProcess, "
            L"kernel anti-cheat drivers (Vanguard, FACEIT/ESEA, RICOCHET, EA Javelin, BattlEye, "
            L"Easy Anti-Cheat, Zakynthos, GameGuard, ACE, HoYoProtect) can still flag, block, or "
            L"penalize topmost overlays and screen capture. Generated frames also add latency.",
            SS_LEFT | SS_NOPREFIX,
            42, 388, 436, 100, kIdAntiCheatWarnLbl, 3);

        impl->btn_save = mk_owner_btn(L"Save", 318, 520, 90, 36, kIdSettingsSaveBtn, true);
        impl->btn_cancel = mk_owner_btn(L"Cancel", 416, 520, 88, 36, kIdSettingsCancelBtn, false);

        impl->set_toggle(kIdAutoDetectChk, impl->chk_auto_detect, impl->draft_settings.auto_detect_games);
        impl->set_toggle(kIdCheckUpdatesChk, impl->chk_check_updates, impl->draft_settings.check_updates_on_startup);
        impl->set_toggle(kIdAutoInstallChk, impl->chk_auto_install, impl->draft_settings.auto_install_updates);
        impl->set_toggle(kIdStartMinChk, impl->chk_start_min, impl->draft_settings.start_minimized);

        impl->populate_candidate_combo();
        impl->refresh_allowed_list();
        impl->apply_theme();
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
            impl->paint_surface(hdc, client);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_DRAWITEM: {
        if (!impl) break;
        const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        if (dis && dis->CtlType == ODT_BUTTON) {
            const int id = static_cast<int>(dis->CtlID);
            if (id == kIdAutoDetectChk || id == kIdCheckUpdatesChk || id == kIdAutoInstallChk || id == kIdStartMinChk) {
                impl->draw_owner_toggle(dis);
            } else {
                impl->draw_owner_button(dis);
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
        if (id == kIdAntiCheatWarnLbl) {
            SetTextColor(hdc, impl->theme.text_primary);
            SetBkColor(hdc, impl->theme.bg_input);
            return reinterpret_cast<INT_PTR>(impl->brush_input);
        }
        SetTextColor(hdc, impl->theme.text_muted);
        SetBkColor(hdc, impl->theme.bg_card);
        return reinterpret_cast<INT_PTR>(impl->brush_card);
    }

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        if (!impl) break;
        HDC hdc = reinterpret_cast<HDC>(wp);
        SetTextColor(hdc, impl->theme.text_primary);
        SetBkColor(hdc, impl->theme.bg_input);
        return reinterpret_cast<INT_PTR>(impl->brush_input);
    }

    case WM_COMMAND: {
        if (!impl) break;
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == kIdAntiCheatList && code == LBN_SELCHANGE) {
            impl->update_remove_button_state();
            return 0;
        }
        if (code == BN_CLICKED) {
            if (id == kIdAutoDetectChk || id == kIdCheckUpdatesChk || id == kIdAutoInstallChk || id == kIdStartMinChk) {
                const bool on = !impl->get_toggle(id);
                impl->set_toggle(id, GetDlgItem(hwnd, id), on);
                // Installing needs checking.
                if (id == kIdAutoInstallChk && on) {
                    impl->set_toggle(kIdCheckUpdatesChk, impl->chk_check_updates, true);
                } else if (id == kIdCheckUpdatesChk && !on) {
                    impl->set_toggle(kIdAutoInstallChk, impl->chk_auto_install, false);
                }
            } else if (id == kIdAntiCheatAddBtn) {
                impl->handle_add_game_click();
            } else if (id == kIdAntiCheatRemoveBtn) {
                impl->handle_remove_game_click();
            } else if (id == kIdSettingsSaveBtn) {
                impl->commit_and_close();
            } else if (id == kIdSettingsCancelBtn || id == IDCANCEL) {
                DestroyWindow(hwnd);
            }
            return 0;
        }
        break;
    }

    case WM_VKEYTOITEM: {
        if (impl && reinterpret_cast<HWND>(lp) == impl->lst_ac_games && LOWORD(wp) == VK_DELETE) {
            impl->handle_remove_game_click();
            return -2;
        }
        return -1;
    }

    case DM_GETDEFID: {
        if (!impl) break;
        const HWND focused = GetFocus();
        HWND combo_edit = nullptr;
        if (impl->cmb_ac_game) {
            COMBOBOXINFO cbi{sizeof(cbi)};
            if (GetComboBoxInfo(impl->cmb_ac_game, &cbi)) {
                combo_edit = cbi.hwndItem;
            }
        }
        int def_id = kIdSettingsSaveBtn;
        if (focused && (focused == impl->cmb_ac_game || focused == combo_edit || focused == impl->btn_ac_add)) {
            def_id = kIdAntiCheatAddBtn;
        } else if (focused && focused == impl->btn_ac_remove) {
            def_id = kIdAntiCheatRemoveBtn;
        } else if (focused && focused == impl->btn_cancel) {
            def_id = kIdSettingsCancelBtn;
        }
        return MAKELRESULT(def_id, DC_HASDEFID);
    }

    case WM_DPICHANGED:
        if (impl && lp) {
            const UINT new_dpi = HIWORD(wp);
            const auto* suggested = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(
                hwnd, nullptr,
                suggested->left, suggested->top,
                suggested->right - suggested->left,
                suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            impl->rebuild_fonts_and_relayout(new_dpi);
        }
        return 0;

    case WM_SETTINGCHANGE:
        if (impl) {
            impl->apply_theme();
        }
        break;

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (impl) {
            if (!impl->self_test_mode && impl->owner && IsWindow(impl->owner)) {
                EnableWindow(impl->owner, TRUE);
                SetForegroundWindow(impl->owner);
            }
            if (impl->ui_font) { DeleteObject(impl->ui_font); impl->ui_font = nullptr; }
            if (impl->bold_font) { DeleteObject(impl->bold_font); impl->bold_font = nullptr; }
            if (impl->title_font) { DeleteObject(impl->title_font); impl->title_font = nullptr; }
            if (impl->small_font) { DeleteObject(impl->small_font); impl->small_font = nullptr; }
            if (impl->brush_canvas) { DeleteObject(impl->brush_canvas); impl->brush_canvas = nullptr; }
            if (impl->brush_card) { DeleteObject(impl->brush_card); impl->brush_card = nullptr; }
            if (impl->brush_input) { DeleteObject(impl->brush_input); impl->brush_input = nullptr; }
            impl->items.clear();
            impl->ac_candidates.clear();
            impl->toggle_states.clear();
            impl->chk_auto_detect = nullptr;
            impl->chk_check_updates = nullptr;
            impl->chk_auto_install = nullptr;
            impl->chk_start_min = nullptr;
            impl->lbl_ac_desc = nullptr;
            impl->cmb_ac_game = nullptr;
            impl->btn_ac_add = nullptr;
            impl->lst_ac_games = nullptr;
            impl->btn_ac_remove = nullptr;
            impl->lbl_anticheat_warn = nullptr;
            impl->btn_save = nullptr;
            impl->btn_cancel = nullptr;
            impl->hwnd = nullptr;
        }
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

SettingsWindow::SettingsWindow() : impl_(std::make_unique<Impl>()) {}
SettingsWindow::~SettingsWindow() { close(); }

bool SettingsWindow::open(
    HWND owner,
    HINSTANCE hinst,
    HICON app_icon,
    const ofg::UserSettings& current_settings,
    SaveCallback on_save,
    bool self_test_mode,
    const std::string& suggested_anticheat_exe) {
    if (impl_->hwnd && IsWindow(impl_->hwnd)) {
        if (!suggested_anticheat_exe.empty() && impl_->cmb_ac_game) {
            SetWindowTextW(impl_->cmb_ac_game, utf8_to_wide(suggested_anticheat_exe).c_str());
        }
        ShowWindow(impl_->hwnd, SW_SHOW);
        ShowWindow(impl_->hwnd, SW_RESTORE);
        SetForegroundWindow(impl_->hwnd);
        return true;
    }

    impl_->owner = owner;
    impl_->hinst = hinst;
    impl_->app_icon = app_icon;
    impl_->draft_settings = current_settings;
    impl_->on_save = std::move(on_save);
    impl_->self_test_mode = self_test_mode;
    impl_->suggested_exe = suggested_anticheat_exe;
    impl_->items.clear();
    impl_->ac_candidates.clear();
    impl_->toggle_states.clear();
    impl_->hovered_ctrl_id = 0;

    static constexpr const wchar_t* kClassName = L"OpenFrameGenSettingsClass";
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = settings_wnd_proc;
        wc.hInstance = hinst;
        wc.hIcon = app_icon;
        wc.hIconSm = app_icon;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kClassName;
        if (RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            registered = true;
        }
    }

    const UINT dpi = (owner && IsWindow(owner)) ? GetDpiForWindow(owner) : GetDpiForSystem();
    const UINT use_dpi = dpi > 0 ? dpi : 96;
    const int cw = scaled_for_dpi(use_dpi, 520);
    const int ch = scaled_for_dpi(use_dpi, 572);
    RECT adj{0, 0, cw, ch};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectExForDpi(&adj, style, FALSE, 0, use_dpi);

    const int win_w = adj.right - adj.left;
    const int win_h = adj.bottom - adj.top;
    int x = CW_USEDEFAULT;
    int y = CW_USEDEFAULT;
    if (owner && IsWindow(owner)) {
        RECT orc{};
        if (GetWindowRect(owner, &orc)) {
            x = orc.left + ((orc.right - orc.left) - win_w) / 2;
            y = orc.top + ((orc.bottom - orc.top) - win_h) / 2;
        }
    }

    HWND w = CreateWindowExW(
        0,
        kClassName,
        L"OpenFrameGen \u2014 Settings",
        style,
        x, y, win_w, win_h,
        owner, nullptr, hinst, impl_.get());
    if (!w) {
        return false;
    }

    if (!self_test_mode && owner && IsWindow(owner)) {
        EnableWindow(owner, FALSE);
    }
    ShowWindow(w, self_test_mode ? SW_SHOWNOACTIVATE : SW_SHOWNORMAL);
    UpdateWindow(w);
    return true;
}

void SettingsWindow::close() {
    if (impl_->hwnd && IsWindow(impl_->hwnd)) {
        DestroyWindow(impl_->hwnd);
    }
}

bool SettingsWindow::is_open() const {
    return impl_->hwnd && IsWindow(impl_->hwnd);
}

HWND SettingsWindow::hwnd() const {
    return impl_->hwnd;
}

void SettingsWindow::refresh_theme() {
    impl_->apply_theme();
}

bool SettingsWindow::verify_self_test_state() const {
    return impl_->hwnd &&
           IsWindow(impl_->hwnd) &&
           impl_->chk_auto_detect &&
           impl_->chk_check_updates &&
           impl_->chk_auto_install &&
           impl_->chk_start_min &&
           impl_->lbl_ac_desc &&
           impl_->cmb_ac_game &&
           impl_->btn_ac_add &&
           impl_->lst_ac_games &&
           impl_->btn_ac_remove &&
           impl_->lbl_anticheat_warn &&
           impl_->btn_save &&
           impl_->btn_cancel;
}

bool SettingsWindow::add_allowed_anticheat_for_test(const std::string& exe_name) {
    if (!impl_->hwnd || !IsWindow(impl_->hwnd) || !impl_->cmb_ac_game) {
        return false;
    }
    const size_t before = impl_->draft_settings.allowed_anticheat_games.size();
    SetWindowTextW(impl_->cmb_ac_game, utf8_to_wide(exe_name).c_str());
    impl_->handle_add_game_click();
    return impl_->draft_settings.allowed_anticheat_games.size() > before ||
           ofg::is_anticheat_game_allowed(impl_->draft_settings, exe_name);
}

bool SettingsWindow::remove_allowed_anticheat_for_test(const std::string& exe_name) {
    if (!impl_->hwnd || !IsWindow(impl_->hwnd) || !impl_->lst_ac_games) {
        return false;
    }
    const std::string norm = ofg::normalize_anticheat_exe(exe_name);
    if (norm.empty()) {
        return false;
    }
    int found_idx = -1;
    for (size_t i = 0; i < impl_->draft_settings.allowed_anticheat_games.size(); ++i) {
        if (ofg::normalize_anticheat_exe(impl_->draft_settings.allowed_anticheat_games[i]) == norm) {
            found_idx = static_cast<int>(i);
            break;
        }
    }
    if (found_idx < 0) {
        return false;
    }
    SendMessageW(impl_->lst_ac_games, LB_SETCURSEL, static_cast<WPARAM>(found_idx), 0);
    impl_->update_remove_button_state();
    if (!IsWindowEnabled(impl_->btn_ac_remove)) {
        return false;
    }
    impl_->handle_remove_game_click();
    return !ofg::is_anticheat_game_allowed(impl_->draft_settings, exe_name);
}

size_t SettingsWindow::allowed_anticheat_count() const {
    return impl_->draft_settings.allowed_anticheat_games.size();
}

bool SettingsWindow::is_anticheat_allowed_for_test(const std::string& exe_name) const {
    return ofg::is_anticheat_game_allowed(impl_->draft_settings, exe_name);
}

std::string SettingsWindow::current_anticheat_input_for_test() const {
    if (!impl_->cmb_ac_game || !IsWindow(impl_->cmb_ac_game)) {
        return {};
    }
    return wide_to_utf8(get_control_text(impl_->cmb_ac_game));
}

bool SettingsWindow::is_remove_enabled_for_test() const {
    return impl_->btn_ac_remove && IsWindowEnabled(impl_->btn_ac_remove) != FALSE;
}

void SettingsWindow::save_and_close_for_test() {
    if (impl_->hwnd && IsWindow(impl_->hwnd)) {
        impl_->commit_and_close();
    }
}

} // namespace ofg_gui
