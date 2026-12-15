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

bool resolve_window_process_entry(HWND hwnd, WindowEntry& out_entry) {
    if (!hwnd || !IsWindow(hwnd)) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return false;
    }

    std::wstring title;
    const int len = GetWindowTextLengthW(hwnd);
    if (len > 0) {
        title.resize(static_cast<size_t>(len) + 1, L'\0');
        const int got = GetWindowTextW(hwnd, title.data(), len + 1);
        if (got > 0) {
            title.resize(static_cast<size_t>(got));
        } else {
            title.clear();
        }
    }

    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds)))) {
        GetWindowRect(hwnd, &bounds);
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

std::vector<std::filesystem::path> query_registered_game_paths() {
    std::vector<std::filesystem::path> paths;
    HKEY root = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"System\\GameConfigStore\\Children",
            0,
            KEY_READ,
            &root) != ERROR_SUCCESS) {
        return paths;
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
                paths.emplace_back(path_buf);
            }
            RegCloseKey(child);
        }
    }
    RegCloseKey(root);
    return paths;
}

std::vector<std::wstring> query_registered_game_exes() {
    std::vector<std::wstring> exes;
    for (const auto& p : query_registered_game_paths()) {
        std::wstring fname = p.filename().wstring();
        if (!fname.empty()) {
            exes.push_back(to_lower_w(std::move(fname)));
        }
    }
    std::sort(exes.begin(), exes.end());
    exes.erase(std::unique(exes.begin(), exes.end()), exes.end());
    return exes;
}

std::vector<std::wstring> snapshot_running_exe_names() {
    std::vector<std::wstring> exes;
    const auto exe_map = snapshot_process_exe_names();
    exes.reserve(exe_map.size());
    for (const auto& kv : exe_map) {
        if (!kv.second.empty()) {
            exes.push_back(to_lower_w(kv.second));
        }
    }
    std::sort(exes.begin(), exes.end());
    exes.erase(std::unique(exes.begin(), exes.end()), exes.end());
    return exes;
}

namespace {

bool ends_with_w(const std::wstring& s, const wchar_t* suffix) {
    const std::wstring suf(suffix);
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

bool is_shared_library_root_dir(const std::filesystem::path& dir) {
    if (dir.empty() || dir == dir.root_path()) {
        return true;
    }
    const std::wstring name = to_lower_w(dir.filename().wstring());
    if (name.empty()) {
        return true;
    }
    static constexpr const wchar_t* kSharedDirs[] = {
        L"common",
        L"steamapps",
        L"games",
        L"program files",
        L"program files (x86)",
        L"epic games",
        L"riot games",
        L"ea games",
        L"origin games",
        L"xboxgames",
        L"users",
        L"temp",
        L"tmp",
        L"appdata",
        L"local",
        L"roaming",
        L"programs",
        L"desktop",
        L"downloads",
        L"windows",
        L"system32",
    };
    for (const wchar_t* s : kSharedDirs) {
        if (name == s) {
            return true;
        }
    }
    return false;
}

AntiCheatDetection detect_anticheat_in_game_dir(const std::filesystem::path& exe_path) {
    std::error_code ec;
    if (exe_path.empty() || !std::filesystem::exists(exe_path, ec)) {
        return {};
    }

    struct Marker {
        const wchar_t* rel_name;
        const char* ac_name;
    };
    static constexpr Marker kMarkers[] = {
        {L"EasyAntiCheat", "Easy Anti-Cheat"},
        {L"EasyAntiCheat_EOS", "Easy Anti-Cheat"},
        {L"EasyAntiCheat_EOS_Setup.exe", "Easy Anti-Cheat"},
        {L"EasyAntiCheat_Setup.exe", "Easy Anti-Cheat"},
        {L"EasyAntiCheat_x64.dll", "Easy Anti-Cheat"},
        {L"EasyAntiCheat_x86.dll", "Easy Anti-Cheat"},
        {L"BattlEye", "BattlEye"},
        {L"BEClient_x64.dll", "BattlEye"},
        {L"BEClient2.dll", "BattlEye"},
        {L"BEService_x64.exe", "BattlEye"},
        {L"BattlEye_Launcher.exe", "BattlEye"},
        {L"EAAntiCheat", "EA Javelin Anti-Cheat"},
        {L"EAAntiCheat.GameServiceLauncher.exe", "EA Javelin Anti-Cheat"},
        {L"EAAntiCheat.Installer.Tool.exe", "EA Javelin Anti-Cheat"},
        {L"GameGuard", "nProtect GameGuard"},
        {L"GameGuard.des", "nProtect GameGuard"},
        {L"npggNT64.des", "nProtect GameGuard"},
        {L"AntiCheatExpert", "Anti-Cheat Expert (ACE)"},
        {L"SGuard64.exe", "Anti-Cheat Expert (ACE)"},
        {L"ACE-Base64.sys", "Anti-Cheat Expert (ACE)"},
        {L"XIGNCODE", "XIGNCODE3"},
        {L"x3.xem", "XIGNCODE3"},
        {L"xxd-0.xem", "XIGNCODE3"},
        {L"atvi-randgrid_sr.sys", "RICOCHET Anti-Cheat"},
        {L"cod_randgrid.sys", "RICOCHET Anti-Cheat"},
        {L"zksvc.exe", "Zakynthos"},
        {L"HoYoKProtect.sys", "HoYoProtect Anti-Cheat"},
        {L"mhyprot2.sys", "HoYoProtect Anti-Cheat"},
        {L"mhyprot3.sys", "HoYoProtect Anti-Cheat"},
        {L"mhypbase.dll", "HoYoProtect Anti-Cheat"},
    };

    std::filesystem::path cur = exe_path.parent_path();
    for (int depth = 0; depth < 3; ++depth) {
        if (is_shared_library_root_dir(cur)) {
            break;
        }
        for (const auto& m : kMarkers) {
            if (std::filesystem::exists(cur / m.rel_name, ec)) {
                return AntiCheatDetection{true, m.ac_name, "Game directory contains anti-cheat files"};
            }
        }
        const std::filesystem::path parent = cur.parent_path();
        if (parent == cur) {
            break;
        }
        cur = parent;
    }
    return {};
}

} // namespace

AntiCheatDetection detect_anticheat_game(
    const WindowEntry& entry,
    const std::vector<std::wstring>& running_exes,
    const std::vector<std::filesystem::path>& registered_game_paths) {
    if (entry.exe_name.empty()) {
        return {};
    }
    const std::wstring exe_l = to_lower_w(entry.exe_name);

    // Never flag OpenFrameGen binaries or the local test target.
    if (exe_l == L"openframegen.exe" ||
        exe_l == L"open-framegen.exe" ||
        exe_l == L"ofg-bench.exe" ||
        exe_l == L"ofg-test-target.exe") {
        return {};
    }
    if (is_excluded_non_game_window(entry.hwnd, entry.exe_name)) {
        return {};
    }

    struct KnownExeRule {
        const wchar_t* exe;
        const char* ac_name;
    };
    static constexpr KnownExeRule kKnownProtectedExes[] = {
        // Riot Vanguard
        {L"valorant.exe", "Riot Vanguard"},
        {L"valorant-win64-shipping.exe", "Riot Vanguard"},
        {L"league of legends.exe", "Riot Vanguard"},
        {L"leagueclient.exe", "Riot Vanguard"},
        {L"leagueclientux.exe", "Riot Vanguard"},
        {L"vgc.exe", "Riot Vanguard"},
        {L"vgtray.exe", "Riot Vanguard"},
        {L"2xko.exe", "Riot Vanguard"},
        {L"2xko-win64-shipping.exe", "Riot Vanguard"},

        // FACEIT / ESEA
        {L"faceit.exe", "FACEIT Anti-Cheat"},
        {L"faceitclient.exe", "FACEIT Anti-Cheat"},
        {L"faceitservice.exe", "FACEIT Anti-Cheat"},
        {L"eseaclient.exe", "ESEA Anti-Cheat"},

        // RICOCHET (Call of Duty)
        {L"cod.exe", "RICOCHET Anti-Cheat"},
        {L"codhq.exe", "RICOCHET Anti-Cheat"},
        {L"modernwarfare.exe", "RICOCHET Anti-Cheat"},
        {L"blackops6.exe", "RICOCHET Anti-Cheat"},
        {L"warzone.exe", "RICOCHET Anti-Cheat"},
        {L"bo6.exe", "RICOCHET Anti-Cheat"},

        // EA Javelin
        {L"eaanticheat.gameservice.exe", "EA Javelin Anti-Cheat"},
        {L"eaanticheat.gameservicelauncher.exe", "EA Javelin Anti-Cheat"},
        {L"r5apex.exe", "EA Javelin Anti-Cheat"},
        {L"r5apex_dx12.exe", "EA Javelin Anti-Cheat"},
        {L"bf2042.exe", "EA Javelin Anti-Cheat"},
        {L"bf1.exe", "EA Javelin Anti-Cheat"},
        {L"bfv.exe", "EA Javelin Anti-Cheat"},
        {L"fc24.exe", "EA Javelin Anti-Cheat"},
        {L"fc25.exe", "EA Javelin Anti-Cheat"},
        {L"fc26.exe", "EA Javelin Anti-Cheat"},
        {L"fifa23.exe", "EA Javelin Anti-Cheat"},
        {L"madden24.exe", "EA Javelin Anti-Cheat"},
        {L"madden25.exe", "EA Javelin Anti-Cheat"},
        {L"f1_24.exe", "EA Javelin Anti-Cheat"},
        {L"f1_25.exe", "EA Javelin Anti-Cheat"},
        {L"pvzgw2.exe", "EA Javelin Anti-Cheat"},
        {L"wrc.exe", "EA Javelin Anti-Cheat"},

        // BattlEye & Zakynthos
        {L"beservice.exe", "BattlEye"},
        {L"beservice_x64.exe", "BattlEye"},
        {L"battleye.exe", "BattlEye"},
        {L"rainbowsix.exe", "BattlEye"},
        {L"rainbowsix_be.exe", "BattlEye"},
        {L"rainbowsix_vulkan.exe", "BattlEye"},
        {L"escapefromtarkov.exe", "BattlEye"},
        {L"escapefromtarkov_be.exe", "BattlEye"},
        {L"destiny2.exe", "BattlEye"},
        {L"dayz_x64.exe", "BattlEye"},
        {L"dayz_be.exe", "BattlEye"},
        {L"arma3_x64.exe", "BattlEye"},
        {L"arma3battleye.exe", "BattlEye"},
        {L"armareforgersteam.exe", "BattlEye"},
        {L"hunt.exe", "BattlEye"},
        {L"arkascended.exe", "BattlEye"},
        {L"pubg.exe", "Zakynthos / BattlEye"},
        {L"tslgame.exe", "Zakynthos / BattlEye"},
        {L"tslgame_be.exe", "Zakynthos / BattlEye"},

        // Easy Anti-Cheat
        {L"easyanticheat.exe", "Easy Anti-Cheat"},
        {L"easyanticheat_eos.exe", "Easy Anti-Cheat"},
        {L"start_protected_game.exe", "Easy Anti-Cheat"},
        {L"fortniteclient-win64-shipping.exe", "Easy Anti-Cheat"},
        {L"fortniteclient-win64-shipping_eac.exe", "Easy Anti-Cheat"},
        {L"fortniteclient-win64-shipping_be.exe", "BattlEye"},
        {L"fortniteclient-win64-shipping_eac_eos.exe", "Easy Anti-Cheat"},
        {L"rustclient.exe", "Easy Anti-Cheat"},
        {L"deadbydaylight-win64-shipping.exe", "Easy Anti-Cheat"},
        {L"haloinfinite.exe", "Easy Anti-Cheat"},
        {L"lostark.exe", "Easy Anti-Cheat"},
        {L"newworld.exe", "Easy Anti-Cheat"},
        {L"discovery.exe", "Easy Anti-Cheat"},
        {L"aces.exe", "Easy Anti-Cheat"},
        {L"smite.exe", "Easy Anti-Cheat"},
        {L"paladins.exe", "Easy Anti-Cheat"},
        {L"vrchat.exe", "Easy Anti-Cheat"},
        {L"squadgame.exe", "Easy Anti-Cheat"},

        // nProtect GameGuard
        {L"helldivers2.exe", "nProtect GameGuard"},
        {L"gamemon.des", "nProtect GameGuard"},
        {L"gamemon64.des", "nProtect GameGuard"},

        // ACE / HoYoProtect / NetEase NeacProtect
        {L"deltaforceclient-win64-shipping.exe", "Anti-Cheat Expert (ACE)"},
        {L"marvel-win64-shipping.exe", "NeacProtect Anti-Cheat"},
        {L"genshinimpact.exe", "HoYoProtect Anti-Cheat"},
        {L"yuanshen.exe", "HoYoProtect Anti-Cheat"},
        {L"starrail.exe", "HoYoProtect Anti-Cheat"},
        {L"zenlesszonezero.exe", "HoYoProtect Anti-Cheat"},
        {L"sguard64.exe", "Anti-Cheat Expert (ACE)"},
        {L"ace-tray.exe", "Anti-Cheat Expert (ACE)"},
    };

    for (const auto& rule : kKnownProtectedExes) {
        if (exe_l == rule.exe) {
            return AntiCheatDetection{true, rule.ac_name, "Known kernel anti-cheat executable"};
        }
    }

    if (ends_with_w(exe_l, L"_be.exe") || exe_l.find(L"battleye") != std::wstring::npos) {
        return AntiCheatDetection{true, "BattlEye", "BattlEye executable naming pattern"};
    }
    if (ends_with_w(exe_l, L"_eac.exe") ||
        ends_with_w(exe_l, L"_eac_eos.exe") ||
        exe_l.find(L"easyanticheat") != std::wstring::npos) {
        return AntiCheatDetection{true, "Easy Anti-Cheat", "Easy Anti-Cheat executable naming pattern"};
    }
    if (exe_l.find(L"eaanticheat") != std::wstring::npos) {
        return AntiCheatDetection{true, "EA Javelin Anti-Cheat", "EA Javelin executable naming pattern"};
    }

    auto has_running = [&](const wchar_t* target_exe) -> bool {
        const std::wstring target_l = to_lower_w(target_exe);
        for (const auto& r : running_exes) {
            if (to_lower_w(r) == target_l) {
                return true;
            }
        }
        return false;
    };

    // Counter-Strike 2 only uses kernel anti-cheat when FACEIT or ESEA client is active.
    if (exe_l == L"cs2.exe") {
        if (has_running(L"faceit.exe") || has_running(L"faceitclient.exe") || has_running(L"faceitservice.exe")) {
            return AntiCheatDetection{true, "FACEIT Anti-Cheat", "FACEIT client active alongside cs2.exe"};
        }
        if (has_running(L"eseaclient.exe")) {
            return AntiCheatDetection{true, "ESEA Anti-Cheat", "ESEA client active alongside cs2.exe"};
        }
    }

    bool is_registered_game = false;
    for (const auto& gp : registered_game_paths) {
        if (to_lower_w(gp.filename().wstring()) == exe_l) {
            is_registered_game = true;
            AntiCheatDetection dir_hit = detect_anticheat_in_game_dir(gp);
            if (dir_hit.detected) {
                return dir_hit;
            }
        }
    }

    // Session-scoped anti-cheat companion processes for borderless or registered games.
    if (entry.is_borderless_fullscreen || is_registered_game) {
        if (has_running(L"easyanticheat_eos.exe") || has_running(L"easyanticheat.exe")) {
            return AntiCheatDetection{true, "Easy Anti-Cheat", "Easy Anti-Cheat runtime is active"};
        }
        if (has_running(L"gamemon64.des") || has_running(L"gamemon.des")) {
            return AntiCheatDetection{true, "nProtect GameGuard", "nProtect GameGuard runtime is active"};
        }
        if (has_running(L"eaanticheat.gameservicelauncher.exe")) {
            return AntiCheatDetection{true, "EA Javelin Anti-Cheat", "EA Javelin runtime is active"};
        }
        if (has_running(L"sguard64.exe")) {
            return AntiCheatDetection{true, "Anti-Cheat Expert (ACE)", "ACE runtime is active"};
        }
    }

    return {};
}

AntiCheatDetection detect_anticheat_game(const WindowEntry& entry) {
    return detect_anticheat_game(entry, snapshot_running_exe_names(), query_registered_game_paths());
}

std::vector<KnownAntiCheatGame> known_anticheat_games_catalog() {
    return {
        {"GenshinImpact.exe", "Genshin Impact", "HoYoProtect Anti-Cheat"},
        {"YuanShen.exe", "Genshin Impact (CN)", "HoYoProtect Anti-Cheat"},
        {"StarRail.exe", "Honkai: Star Rail", "HoYoProtect Anti-Cheat"},
        {"ZenlessZoneZero.exe", "Zenless Zone Zero", "HoYoProtect Anti-Cheat"},
        {"VALORANT-Win64-Shipping.exe", "VALORANT", "Riot Vanguard"},
        {"League of Legends.exe", "League of Legends", "Riot Vanguard"},
        {"FortniteClient-Win64-Shipping.exe", "Fortnite", "Easy Anti-Cheat"},
        {"r5apex.exe", "Apex Legends", "EA Javelin Anti-Cheat"},
        {"cod.exe", "Call of Duty", "RICOCHET Anti-Cheat"},
        {"RainbowSix.exe", "Tom Clancy's Rainbow Six Siege", "BattlEye"},
        {"destiny2.exe", "Destiny 2", "BattlEye"},
        {"EscapeFromTarkov.exe", "Escape from Tarkov", "BattlEye"},
        {"RustClient.exe", "Rust", "Easy Anti-Cheat"},
        {"helldivers2.exe", "HELLDIVERS 2", "nProtect GameGuard"},
        {"DeltaForceClient-Win64-Shipping.exe", "Delta Force", "Anti-Cheat Expert (ACE)"},
        {"Marvel-Win64-Shipping.exe", "Marvel Rivals", "NeacProtect Anti-Cheat"},
        {"TslGame.exe", "PUBG: BATTLEGROUNDS", "Zakynthos / BattlEye"},
    };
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
    const std::wstring& preferred_filter,
    const std::function<bool(const WindowEntry&)>& is_anticheat_allowed,
    const std::vector<std::wstring>& running_exes,
    const std::vector<std::filesystem::path>& registered_game_paths) {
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
        AntiCheatDetection ac;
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

        AntiCheatDetection ac = detect_anticheat_game(w, running_exes, registered_game_paths);
        const bool ac_allowed = !ac.detected || (is_anticheat_allowed && is_anticheat_allowed(w));
        const bool blocked_ac = !ac_allowed;

        const bool matches_pref = !pref_l.empty() &&
            ((!exe_l.empty() && exe_l == pref_l) || title_l.find(pref_l) != std::wstring::npos);
        const bool matches_prof = has_profile_match && has_profile_match(w);
        const bool is_reg_game = !exe_l.empty() && std::binary_search(reg_lower.begin(), reg_lower.end(), exe_l);
        const LONG ww = w.bounds.right - w.bounds.left;
        const LONG wh = w.bounds.bottom - w.bounds.top;
        const bool sizable = (ww >= 320 && wh >= 240);

        int tier = 0;
        if (!blocked_ac) {
            if (matches_pref) {
                tier = 4;
            } else if (matches_prof) {
                tier = 3;
            } else if (is_reg_game || w.is_borderless_fullscreen) {
                tier = 2;
            } else if (sizable) {
                tier = 1;
            }
        }
        ranked.push_back(RankedEntry{w, std::move(ac), tier, i});
    }

    std::stable_sort(ranked.begin(), ranked.end(), [](const RankedEntry& a, const RankedEntry& b) {
        if (a.tier != b.tier) {
            return a.tier > b.tier;
        }
        return a.original_idx < b.original_idx;
    });

    out.candidates.reserve(ranked.size());
    out.candidate_anticheat.reserve(ranked.size());
    for (auto& r : ranked) {
        out.candidates.push_back(std::move(r.entry));
        out.candidate_anticheat.push_back(std::move(r.ac));
    }
    if (!ranked.empty() && ranked[0].tier >= 2) {
        const bool top_allowed = !out.candidate_anticheat[0].detected ||
            (is_anticheat_allowed && is_anticheat_allowed(out.candidates[0]));
        if (top_allowed) {
            out.recommended_index = 0;
        }
    }
    return out;
}

} // namespace ofg
