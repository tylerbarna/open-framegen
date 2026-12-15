#pragma once

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace ofg {

struct WindowEntry {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::wstring exe_name;
    std::wstring title;
    RECT bounds{};
    bool is_borderless_fullscreen = false;
};

struct AntiCheatDetection {
    bool detected = false;
    std::string anticheat_name;
    std::string reason;
};

struct KnownAntiCheatGame {
    std::string exe_name;
    std::string display_name;
    std::string anticheat_name;
};

struct WindowCandidateSelection {
    std::vector<WindowEntry> candidates;
    std::vector<AntiCheatDetection> candidate_anticheat;
    int recommended_index = -1;
};

std::vector<WindowEntry> enumerate_capturable_windows();
HWND find_window_by_title_substr(const std::wstring& substr);
HWND find_window_by_exe_name(const std::wstring& exe_name);
bool get_window_capture_bounds(HWND hwnd, RECT& out_bounds);
bool get_capturable_window_entry(HWND hwnd, WindowEntry& out_entry);
bool resolve_window_process_entry(HWND hwnd, WindowEntry& out_entry);
double query_window_display_hz(HWND hwnd);

// Queries Windows Game Bar / GameConfigStore for previously recognized game executables.
std::vector<std::wstring> query_registered_game_exes();
std::vector<std::filesystem::path> query_registered_game_paths();
std::vector<std::wstring> snapshot_running_exe_names();
bool is_excluded_non_game_window(HWND hwnd, const std::wstring& exe_name);
bool is_d3d_fullscreen_active();

AntiCheatDetection detect_anticheat_game(
    const WindowEntry& entry,
    const std::vector<std::wstring>& running_exes,
    const std::vector<std::filesystem::path>& registered_game_paths = {});
AntiCheatDetection detect_anticheat_game(const WindowEntry& entry);
std::vector<KnownAntiCheatGame> known_anticheat_games_catalog();

WindowCandidateSelection filter_and_rank_window_candidates(
    const std::vector<WindowEntry>& raw_windows,
    const std::vector<std::wstring>& registered_game_exes,
    const std::function<bool(const WindowEntry&)>& has_profile_match = {},
    const std::wstring& preferred_filter = {},
    const std::function<bool(const WindowEntry&)>& is_anticheat_allowed = {},
    const std::vector<std::wstring>& running_exes = {},
    const std::vector<std::filesystem::path>& registered_game_paths = {});

} // namespace ofg
