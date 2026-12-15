#include "app/window_finder.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <unordered_map>

namespace ofg {

namespace {

std::wstring to_lower_w(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

// Snapshots the OS process table via Toolhelp32 so executable names are resolved without OpenProcess.
std::unordered_map<DWORD, std::wstring> snapshot_process_exe_names() {
    std::unordered_map<DWORD, std::wstring> map;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return map;
    }
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID != 0 && pe.szExeFile[0] != L'\0') {
                map.emplace(pe.th32ProcessID, std::wstring(pe.szExeFile));
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return map;
}

bool check_borderless_fullscreen(HWND hwnd, const RECT& bounds) {
    if (!hwnd || !IsWindow(hwnd)) {
        return false;
    }
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!mon) {
        return false;
    }
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) {
        return false;
    }
    const LONG mon_w = mi.rcMonitor.right - mi.rcMonitor.left;
    const LONG mon_h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    const LONG win_w = bounds.right - bounds.left;
    const LONG win_h = bounds.bottom - bounds.top;
    if (mon_w < 640 || mon_h < 360 || win_w < 640 || win_h < 360) {
        return false;
    }

    const LONG style = GetWindowLongW(hwnd, GWL_STYLE);
    const bool borderless_style = ((style & WS_CAPTION) != WS_CAPTION) || ((style & WS_POPUP) != 0);
    const bool covers_monitor =
        (win_w >= (mon_w * 98) / 100) &&
        (win_h >= (mon_h * 98) / 100) &&
        (std::abs(bounds.left - mi.rcMonitor.left) <= 8) &&
        (std::abs(bounds.top - mi.rcMonitor.top) <= 8);
    return borderless_style && covers_monitor;
}

struct EnumWindowsContext {
    std::vector<WindowEntry>* list = nullptr;
    const std::unordered_map<DWORD, std::wstring>* exe_map = nullptr;
};

BOOL CALLBACK enum_windows_cb(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<EnumWindowsContext*>(lp);
    if (!ctx || !ctx->list || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return TRUE;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return TRUE;
    }

    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return TRUE;
    }

    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    if (std::wstring(cls) == L"OpenFrameGenOverlayClass") {
        return TRUE;
    }

    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return TRUE;
    }
    std::wstring title(static_cast<size_t>(len) + 1, L'\0');
    int got = GetWindowTextW(hwnd, title.data(), len + 1);
    if (got <= 0) {
        return TRUE;
    }
    title.resize(static_cast<size_t>(got));

    RECT bounds{};
    if (!get_window_capture_bounds(hwnd, bounds)) {
        return TRUE;
    }

    std::wstring exe_name;
    if (ctx->exe_map) {
        auto it = ctx->exe_map->find(pid);
        if (it != ctx->exe_map->end()) {
            exe_name = it->second;
        }
    }

    const bool borderless_fs = check_borderless_fullscreen(hwnd, bounds);
    ctx->list->push_back(WindowEntry{hwnd, pid, std::move(exe_name), std::move(title), bounds, borderless_fs});
    return TRUE;
}

} // namespace

bool get_window_capture_bounds(HWND hwnd, RECT& out_bounds) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return false;
    }

    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return false;
    }

    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &out_bounds, sizeof(out_bounds)))) {
        if (!GetWindowRect(hwnd, &out_bounds)) {
            return false;
        }
    }

    const LONG w = out_bounds.right - out_bounds.left;
    const LONG h = out_bounds.bottom - out_bounds.top;
    return w >= 16 && h >= 16;
}

bool get_capturable_window_entry(HWND hwnd, WindowEntry& out_entry) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return false;
    }
    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    if (std::wstring(cls) == L"OpenFrameGenOverlayClass") {
        return false;
    }
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return false;
    }
    std::wstring title(static_cast<size_t>(len) + 1, L'\0');
    int got = GetWindowTextW(hwnd, title.data(), len + 1);
    if (got <= 0) {
        return false;
    }
    title.resize(static_cast<size_t>(got));

    RECT bounds{};
    if (!get_window_capture_bounds(hwnd, bounds)) {
        return false;
    }

    const auto exe_map = snapshot_process_exe_names();
    auto it = exe_map.find(pid);
    out_entry.hwnd = hwnd;
    out_entry.pid = pid;
    out_entry.exe_name = (it != exe_map.end()) ? it->second : std::wstring{};
    out_entry.title = std::move(title);
    out_entry.bounds = bounds;
    out_entry.is_borderless_fullscreen = check_borderless_fullscreen(hwnd, bounds);
    return true;
}

std::vector<WindowEntry> enumerate_capturable_windows() {
    std::vector<WindowEntry> entries;
    const auto exe_map = snapshot_process_exe_names();
    EnumWindowsContext ctx{&entries, &exe_map};
    EnumWindows(enum_windows_cb, reinterpret_cast<LPARAM>(&ctx));
    return entries;
}

HWND find_window_by_title_substr(const std::wstring& substr) {
    if (substr.empty()) return nullptr;
    const std::wstring needle = to_lower_w(substr);
    const auto windows = enumerate_capturable_windows();
    // Prefer exact executable-name matches before title substring fallback.
    for (const auto& entry : windows) {
        if (!entry.exe_name.empty() && to_lower_w(entry.exe_name) == needle) {
            return entry.hwnd;
        }
    }
    for (const auto& entry : windows) {
        if (to_lower_w(entry.title).find(needle) != std::wstring::npos) {
            return entry.hwnd;
        }
    }
    return nullptr;
}

HWND find_window_by_exe_name(const std::wstring& exe_name) {
    if (exe_name.empty()) return nullptr;
    const std::wstring needle = to_lower_w(exe_name);
    for (const auto& entry : enumerate_capturable_windows()) {
        if (!entry.exe_name.empty() && to_lower_w(entry.exe_name) == needle) {
            return entry.hwnd;
        }
    }
    return nullptr;
}

double query_window_display_hz(HWND hwnd) {
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) {
            return static_cast<double>(dm.dmDisplayFrequency);
        }
    }
    return 60.0;
}

std::vector<std::wstring> query_registered_game_exes() {
    std::vector<std::wstring> exes;
    HKEY root = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"System\\GameConfigStore\\Children",
            0,
            KEY_READ,
            &root) != ERROR_SUCCESS) {
        return exes;
    }

    wchar_t subkey[256]{};
    for (DWORD idx = 0;; ++idx) {
        DWORD subkey_len = static_cast<DWORD>(std::size(subkey));
        LSTATUS st = RegEnumKeyExW(root, idx, subkey, &subkey_len, nullptr, nullptr, nullptr, nullptr);
        if (st == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (st != ERROR_SUCCESS) {
            continue;
        }
        HKEY child = nullptr;
        if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &child) == ERROR_SUCCESS) {
            wchar_t path_buf[MAX_PATH * 2]{};
            DWORD bytes = sizeof(path_buf);
            DWORD type = 0;
            if (RegQueryValueExW(
                    child,
                    L"MatchedExeFullPath",
                    nullptr,
                    &type,
                    reinterpret_cast<LPBYTE>(path_buf),
                    &bytes) == ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ) &&
                path_buf[0] != L'\0') {
                std::wstring fname = std::filesystem::path(path_buf).filename().wstring();
                if (!fname.empty()) {
                    exes.push_back(to_lower_w(std::move(fname)));
                }
            }
            RegCloseKey(child);
        }
    }
    RegCloseKey(root);

    std::sort(exes.begin(), exes.end());
    exes.erase(std::unique(exes.begin(), exes.end()), exes.end());
    return exes;
}

bool is_excluded_non_game_window(HWND hwnd, const std::wstring& exe_name) {
    if (hwnd && IsWindow(hwnd)) {
        wchar_t cls[128]{};
        GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
        const std::wstring cls_l = to_lower_w(cls);
        if (cls_l == L"progman" ||
            cls_l == L"workerw" ||
            cls_l == L"shell_traywnd" ||
            cls_l == L"shell_secondarytraywnd" ||
            cls_l == L"windows.ui.core.corewindow" ||
            cls_l == L"openframegenoverlayclass" ||
            cls_l == L"openframegenguiclass" ||
            cls_l == L"openframegentestclass" ||
            cls_l == L"openframegentestviewportclass") {
            return true;
        }
        wchar_t title[128]{};
        if (GetWindowTextW(hwnd, title, static_cast<int>(std::size(title))) > 0) {
            const std::wstring title_l = to_lower_w(title);
            if (title_l == L"program manager" || title_l == L"nvidia geforce overlay") {
                return true;
            }
        }
    }

    const std::wstring exe_l = to_lower_w(exe_name);
    if (exe_l.empty()) {
        return false;
    }

    static constexpr const wchar_t* kExcludedExes[] = {
        L"openframegen.exe",
        L"open-framegen.exe",
        L"ofg-bench.exe",
        L"explorer.exe",
        L"applicationframehost.exe",
        L"searchhost.exe",
        L"shellexperiencehost.exe",
        L"startmenuexperiencehost.exe",
        L"lockapp.exe",
        L"taskmgr.exe",
        L"mmc.exe",
        L"dwm.exe",
        L"chrome.exe",
        L"msedge.exe",
        L"firefox.exe",
        L"brave.exe",
        L"opera.exe",
        L"vivaldi.exe",
        L"code.exe",
        L"devenv.exe",
        L"windowsterminal.exe",
        L"cmd.exe",
        L"powershell.exe",
        L"pwsh.exe",
        L"conhost.exe",
        L"discord.exe",
        L"slack.exe",
        L"teams.exe",
        L"ms-teams.exe",
        L"spotify.exe",
        L"obs64.exe",
        L"obs32.exe",
        L"steam.exe",
        L"steamwebhelper.exe",
        L"epicgameslauncher.exe",
        L"galaxyclient.exe",
        L"upc.exe",
        L"eadesktop.exe",
        L"battle.net.exe",
        L"playnite.desktopapp.exe",
        L"playnite.fullscreenapp.exe",
        L"goggalaxy.exe",
        L"riotclientservices.exe",
        L"ubisoftconnect.exe",
        L"systemsettings.exe",
        L"textinputhost.exe",
        L"widgets.exe",
        L"widgetservice.exe",
        L"snippingtool.exe",
        L"screenclippinghost.exe",
        L"mstsc.exe",
        L"zoom.exe",
        L"vlc.exe",
        L"mpv.exe",
        L"potplayer.exe",
        L"potplayermini64.exe",
        L"mpc-hc64.exe",
        L"mpc-be64.exe",
        L"kodi.exe",
        L"plex.exe",
        L"plex htpc.exe",
        L"rtss.exe",
        L"msiafterburner.exe",
        L"nvidia overlay.exe",
        L"nvidia share.exe",
        L"nvidia app.exe",
        L"nvcontainer.exe",
        L"radeonsoftware.exe",
        L"amdow.exe",
        L"losslessscaling.exe",
        L"antigravity.exe",
        L"cursor.exe",
        L"windsurf.exe",
        L"steelseriesggclient.exe",
        L"steelseriesgg.exe",
        L"lghub.exe",
        L"lghub_agent.exe",
        L"icue.exe",
        L"xboxpcapp.exe",
        L"gamebar.exe",
        L"msedgewebview2.exe",
        L"photos.exe",
        L"microsoft.photos.exe",
        L"powerpnt.exe",
        L"winword.exe",
        L"excel.exe",
        L"wallpaper32.exe",
        L"wallpaper64.exe",
        L"wezterm-gui.exe",
        L"alacritty.exe",
        L"tailscale-ipn.exe",
    };

    for (const wchar_t* ex : kExcludedExes) {
        if (exe_l == ex) {
            return true;
        }
    }
    return false;
}

bool is_d3d_fullscreen_active() {
    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&state))) {
        return state == QUNS_RUNNING_D3D_FULL_SCREEN;
    }
    return false;
}

WindowCandidateSelection filter_and_rank_window_candidates(
    const std::vector<WindowEntry>& raw_windows,
    const std::vector<std::wstring>& registered_game_exes,
    const std::function<bool(const WindowEntry&)>& has_profile_match,
    const std::wstring& preferred_filter) {
    WindowCandidateSelection out{};
    const std::wstring pref_l = to_lower_w(preferred_filter);

    std::vector<std::wstring> reg_lower;
    reg_lower.reserve(registered_game_exes.size());
    for (const auto& ex : registered_game_exes) {
        if (!ex.empty()) {
            reg_lower.push_back(to_lower_w(ex));
        }
    }
    std::sort(reg_lower.begin(), reg_lower.end());

    struct RankedEntry {
        WindowEntry entry;
        int tier = 0;
        size_t original_idx = 0;
    };
    std::vector<RankedEntry> ranked;
    ranked.reserve(raw_windows.size());

    for (size_t i = 0; i < raw_windows.size(); ++i) {
        const auto& w = raw_windows[i];
        if (is_excluded_non_game_window(w.hwnd, w.exe_name)) {
            continue;
        }
        const std::wstring exe_l = to_lower_w(w.exe_name);
        const std::wstring title_l = to_lower_w(w.title);
        if (title_l == L"program manager" || title_l == L"nvidia geforce overlay") {
            continue;
        }

        const bool matches_pref = !pref_l.empty() &&
            ((!exe_l.empty() && exe_l == pref_l) || title_l.find(pref_l) != std::wstring::npos);
        const bool matches_prof = has_profile_match && has_profile_match(w);
        const bool is_reg_game = !exe_l.empty() && std::binary_search(reg_lower.begin(), reg_lower.end(), exe_l);
        const LONG ww = w.bounds.right - w.bounds.left;
        const LONG wh = w.bounds.bottom - w.bounds.top;
        const bool sizable = (ww >= 320 && wh >= 240);

        int tier = 0;
        if (matches_pref) {
            tier = 4;
        } else if (matches_prof) {
            tier = 3;
        } else if (is_reg_game || w.is_borderless_fullscreen) {
            tier = 2;
        } else if (sizable) {
            tier = 1;
        }
        ranked.push_back(RankedEntry{w, tier, i});
    }

    std::stable_sort(ranked.begin(), ranked.end(), [](const RankedEntry& a, const RankedEntry& b) {
        if (a.tier != b.tier) {
            return a.tier > b.tier;
        }
        return a.original_idx < b.original_idx;
    });

    out.candidates.reserve(ranked.size());
    for (auto& r : ranked) {
        out.candidates.push_back(std::move(r.entry));
    }
    if (!ranked.empty() && ranked[0].tier >= 2) {
        out.recommended_index = 0;
    }
    return out;
}

} // namespace ofg
