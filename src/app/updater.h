#pragma once

#include <filesystem>
#include <functional>
#include <string>

namespace ofg {

struct SemVer {
    int major = 0;
    int minor = 0;
    int patch = 0;
    bool valid = false;
};

struct UpdateCheckResult {
    bool success = false;
    bool update_available = false;
    std::string current_version;
    std::string latest_version;
    std::string release_url;
    std::string release_notes;
    std::string installer_name;
    std::string installer_url;
    std::string zip_name;
    std::string zip_url;
    std::string sha256_url;
    std::string error;
};

struct UpdateApplyResult {
    bool launched = false;
    bool used_installer = false;
    // Downloaded and verified, but UnattendedUpdate::ready said not now.
    bool deferred = false;
    std::string message;
    std::string error;
};

// For updates nobody clicked on: no dialogs, and no installing over a running session.
struct UnattendedUpdate {
    bool enabled = false;
    bool relaunch_minimized = false;
    // Asked on the calling thread right before the installer starts.
    std::function<bool()> ready;
};

enum class AutoUpdateAction { None, Notify, Install };

SemVer parse_semver(const std::string& raw);
// Returns -1 if a < b, 0 if a == b, 1 if a > b.
int compare_semver(const SemVer& a, const SemVer& b);

bool can_self_update(const UpdateCheckResult& info);
// What a background check should do with its result. A version that was already tried
// automatically is only announced, so a failing update cannot restart the app in a loop.
AutoUpdateAction decide_auto_update(
    const UpdateCheckResult& info,
    bool auto_install,
    const std::string& last_attempted_version,
    const std::string& last_notified_version);

bool parse_github_release_json(
    const std::string& json,
    const std::string& current_version,
    UpdateCheckResult& out_result);

std::string parse_sha256_manifest(const std::string& manifest_text, const std::string& filename);
bool compute_file_sha256_hex(const std::filesystem::path& file_path, std::string& out_hex, std::string& out_error);
bool is_trusted_github_asset_url(const std::string& url);
bool is_trusted_release_page_url(const std::string& url);
std::string sanitize_release_page_url(const std::string& url);
std::string resolve_redirect_url(const std::string& base_url, const std::string& location);
bool paths_match_normalized(const std::filesystem::path& a, const std::filesystem::path& b);
#ifdef _WIN32
bool is_inno_install_dir_match(const std::wstring& reg_install_location, const std::filesystem::path& exe_dir);
std::string build_update_helper_script(
    bool using_installer,
    bool relaunch_gui,
    bool unattended = false,
    bool relaunch_minimized = false);
std::wstring build_powershell_file_command_line(
    const std::filesystem::path& ps_exe,
    const std::filesystem::path& script_path);
#endif

UpdateCheckResult check_for_updates(const std::string& current_version);
UpdateApplyResult download_and_apply_update(
    const UpdateCheckResult& info,
    bool relaunch_gui,
    const UnattendedUpdate& unattended = {});

} // namespace ofg
