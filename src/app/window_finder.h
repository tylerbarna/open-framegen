#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ofg {

struct WindowEntry {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::wstring title;
    RECT bounds{};
};

std::vector<WindowEntry> enumerate_capturable_windows();
HWND find_window_by_title_substr(const std::wstring& substr);
bool get_window_capture_bounds(HWND hwnd, RECT& out_bounds);
double query_window_display_hz(HWND hwnd);

} // namespace ofg
