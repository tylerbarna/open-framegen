#pragma once

#include "core/config.h"

#include <filesystem>
#include <string>
#include <vector>

namespace ofg {

struct WindowProfile {
    std::string name;
    std::string window_filter;
    std::string exe_name;
    std::string target_fps_mode = "144";
    std::string backend = "auto";
    std::string quality = "auto";
    std::string hud_strength = "standard";
    bool vrr_clamp = false;
    bool allow_tearing = false;
    bool show_fps_overlay = false;
    ShaderParamsConfig shader_params{};
    std::string notes;
    bool is_community = false;
};

struct UserSettings {
    std::string window_filter;
    std::string target_fps_mode = "auto";
    std::string backend = "auto";
    std::string quality = "auto";
    std::string adapter = "auto";
    std::string hud_strength = "standard";
    bool vrr_clamp = false;
    bool allow_tearing = false;
    bool auto_attach = false;
    bool auto_detect_games = true;
    std::vector<std::string> allowed_anticheat_games;
    bool show_fps_overlay = false;
    bool start_minimized = false;
    // Check GitHub Releases at startup and once a day while running (opt-in).
    bool check_updates_on_startup = false;
    // Also install what the check finds, once nothing is running (opt-in).
    bool auto_install_updates = false;
    // Version the last automatic install tried, so a failing one is not repeated.
    std::string last_auto_update_version;
    ShaderParamsConfig shader_params{};
    std::vector<WindowProfile> profiles;
};

std::filesystem::path default_settings_path();
std::filesystem::path default_community_profiles_dir();

UserSettings load_user_settings(const std::filesystem::path& path);
bool save_user_settings(const std::filesystem::path& path, const UserSettings& s);

std::vector<WindowProfile> load_community_profiles(const std::filesystem::path& dir);
bool parse_profile_json(const std::string& json_obj, WindowProfile& out_prof);
std::string export_profile_json(
    const WindowProfile& prof,
    const std::string& tested_gpu = {},
    const std::string& tested_resolution = {},
    int tested_source_fps = 0);

std::vector<WindowProfile> merged_profiles(
    const UserSettings& s,
    const std::vector<WindowProfile>& community_profiles);

const WindowProfile* find_profile_by_query(
    const std::vector<WindowProfile>& profiles,
    const std::string& query);

const WindowProfile* find_matching_profile(
    const UserSettings& s,
    const std::string& window_title,
    const std::string& exe_name = {});

const WindowProfile* find_matching_profile_in_list(
    const std::vector<WindowProfile>& profiles,
    const std::string& window_title,
    const std::string& exe_name = {});

void upsert_profile(UserSettings& s, const WindowProfile& prof);
bool remove_profile(UserSettings& s, const std::string& name);
void apply_profile_to_settings(UserSettings& s, const WindowProfile& prof);
WindowProfile profile_from_settings(const UserSettings& s, const std::string& name = {}, const std::string& exe_name = {});

// Parses "auto", "144", "2x", "2.5x (Input)", etc. into TargetRateConfig.
bool parse_target_fps_mode(const std::string& mode, TargetRateConfig& out_rate);

// Parses "auto", "quality", "balanced", "performance" into QualityPreset.
bool parse_quality_preset(const std::string& mode, QualityPreset& out_quality);

// Resolves effective ShaderParamsConfig from hud_strength ("standard", "strong", "off", "custom") and stored thresholds.
ShaderParamsConfig resolve_shader_params(const std::string& hud_strength, const ShaderParamsConfig& stored);

// Updates hud_strength ("standard"/"strong"/"off"/"custom") and stored shader_params.
void apply_shader_params_to_settings(UserSettings& s, const ShaderParamsConfig& params);

// Per-game kernel anti-cheat allowlist helpers (exact executable filenames only; no wildcards/paths).
std::string normalize_anticheat_exe(const std::string& exe_name);
bool is_anticheat_game_allowed(const UserSettings& s, const std::string& exe_name);
bool is_anticheat_game_allowed(const UserSettings& s, const std::wstring& exe_name);
bool add_allowed_anticheat_game(UserSettings& s, const std::string& exe_name);
bool remove_allowed_anticheat_game(UserSettings& s, const std::string& exe_name);

} // namespace ofg
