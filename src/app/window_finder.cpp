#include "app/window_finder.h"

#include <dwmapi.h>

#include <algorithm>
#include <cwctype>

namespace ofg {

namespace {

std::wstring to_lower_w(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

BOOL CALLBACK enum_windows_cb(HWND hwnd, LPARAM lp) {
    auto* list = reinterpret_cast<std::vector<WindowEntry>*>(lp);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) {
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

    list->push_back(WindowEntry{hwnd, pid, std::move(title), bounds});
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

std::vector<WindowEntry> enumerate_capturable_windows() {
    std::vector<WindowEntry> entries;
    EnumWindows(enum_windows_cb, reinterpret_cast<LPARAM>(&entries));
    return entries;
}

HWND find_window_by_title_substr(const std::wstring& substr) {
    if (substr.empty()) return nullptr;
    const std::wstring needle = to_lower_w(substr);
    for (const auto& entry : enumerate_capturable_windows()) {
        if (to_lower_w(entry.title).find(needle) != std::wstring::npos) {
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

} // namespace ofg
