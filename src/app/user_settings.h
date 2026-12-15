#pragma once

#include <filesystem>
#include <string>

namespace ofg {

struct UserSettings {
    std::string window_filter = "Genshin Impact";
    std::string target_fps_mode = "144";
    std::string backend = "auto";
    std::string hud_strength = "standard";
    bool vrr_clamp = false;
    bool allow_tearing = false;
    bool auto_attach = false;
};

std::filesystem::path default_settings_path();
UserSettings load_user_settings(const std::filesystem::path& path);
bool save_user_settings(const std::filesystem::path& path, const UserSettings& s);

} // namespace ofg
