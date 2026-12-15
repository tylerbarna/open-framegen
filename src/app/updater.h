#pragma once

#include <filesystem>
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
    std::string message;
    std::string error;
};

SemVer parse_semver(const std::string& raw);
// Returns -1 if a < b, 0 if a == b, 1 if a > b.
int compare_semver(const SemVer& a, const SemVer& b);

bool parse_github_release_json(
    const std::string& json,
    const std::string& current_version,
    UpdateCheckResult& out_result);

std::string parse_sha256_manifest(const std::string& manifest_text, const std::string& filename);
bool compute_file_sha256_hex(const std::filesystem::path& file_path, std::string& out_hex, std::string& out_error);
bool is_trusted_github_asset_url(const std::string& url);
bool paths_match_normalized(const std::filesystem::path& a, const std::filesystem::path& b);
bool is_inno_install_dir_match(const std::wstring& reg_install_location, const std::filesystem::path& exe_dir);
std::string build_update_helper_script(
    unsigned long caller_pid,
    const std::filesystem::path& asset_path,
    const std::filesystem::path& install_dir,
    const std::filesystem::path& stage_dir,
    bool using_installer,
    bool relaunch_gui);

UpdateCheckResult check_for_updates(const std::string& current_version);
UpdateApplyResult download_and_apply_update(const UpdateCheckResult& info, bool relaunch_gui);

} // namespace ofg
