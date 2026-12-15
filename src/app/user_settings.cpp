#include "app/user_settings.h"

#include <windows.h>

#include <fstream>
#include <sstream>

namespace ofg {

namespace {

std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char c : in) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

std::string extract_json_string(const std::string& json, const std::string& key, const std::string& fallback) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return fallback;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return fallback;
    size_t q1 = json.find('"', pos + 1);
    if (q1 == std::string::npos) return fallback;

    std::string val;
    for (size_t i = q1 + 1; i < json.size(); ++i) {
        char c = json[i];
        if (c == '\\' && i + 1 < json.size()) {
            char next = json[++i];
            if (next == 'n') val += '\n';
            else if (next == 'r') val += '\r';
            else if (next == 't') val += '\t';
            else val += next;
        } else if (c == '"') {
            return val;
        } else {
            val += c;
        }
    }
    return fallback;
}

bool extract_json_bool(const std::string& json, const std::string& key, bool fallback) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return fallback;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return fallback;
    while (pos + 1 < json.size() && (json[pos + 1] == ' ' || json[pos + 1] == '\t')) {
        ++pos;
    }
    if (json.compare(pos + 1, 4, "true") == 0) return true;
    if (json.compare(pos + 1, 5, "false") == 0) return false;
    return fallback;
}

} // namespace

std::filesystem::path default_settings_path() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        return std::filesystem::path(std::wstring(buf, n)) / L"OpenFrameGen" / L"settings.json";
    }
    return std::filesystem::path("settings.json");
}

UserSettings load_user_settings(const std::filesystem::path& path) {
    UserSettings s{};
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        return s;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    const std::string raw = oss.str();

    s.window_filter = extract_json_string(raw, "window_filter", s.window_filter);
    s.target_fps_mode = extract_json_string(raw, "target_fps_mode", s.target_fps_mode);
    s.backend = extract_json_string(raw, "backend", s.backend);
    s.hud_strength = extract_json_string(raw, "hud_strength", s.hud_strength);
    s.vrr_clamp = extract_json_bool(raw, "vrr_clamp", s.vrr_clamp);
    s.allow_tearing = extract_json_bool(raw, "allow_tearing", s.allow_tearing);
    s.auto_attach = extract_json_bool(raw, "auto_attach", s.auto_attach);
    return s;
}

bool save_user_settings(const std::filesystem::path& path, const UserSettings& s) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream ofs(path, std::ios::trunc);
    if (!ofs.is_open()) {
        return false;
    }
    ofs << "{\n"
        << "  \"window_filter\": \"" << json_escape(s.window_filter) << "\",\n"
        << "  \"target_fps_mode\": \"" << json_escape(s.target_fps_mode) << "\",\n"
        << "  \"backend\": \"" << json_escape(s.backend) << "\",\n"
        << "  \"hud_strength\": \"" << json_escape(s.hud_strength) << "\",\n"
        << "  \"vrr_clamp\": " << (s.vrr_clamp ? "true" : "false") << ",\n"
        << "  \"allow_tearing\": " << (s.allow_tearing ? "true" : "false") << ",\n"
        << "  \"auto_attach\": " << (s.auto_attach ? "true" : "false") << "\n"
        << "}\n";
    return ofs.good();
}

} // namespace ofg
