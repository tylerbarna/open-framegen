#include "app/user_settings.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <cstdlib>
#include <mach-o/dyld.h>
#else
#include <cstdlib>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace ofg {

namespace {

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string trim_ascii(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char uc : in) {
        if (uc == '\\') out += "\\\\";
        else if (uc == '"') out += "\\\"";
        else if (uc == '\n') out += "\\n";
        else if (uc == '\r') out += "\\r";
        else if (uc == '\t') out += "\\t";
        else if (uc == '\b') out += "\\b";
        else if (uc == '\f') out += "\\f";
        else if (uc < 0x20u) {
            char buf[7]{};
            std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(uc));
            out += buf;
        } else {
            out += static_cast<char>(uc);
        }
    }
    return out;
}

// Finds key at the top level of a JSON object snippet (brace depth == 1)
size_t find_key_pos(const std::string& obj, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    bool in_str = false;
    int depth = 0;
    for (size_t i = 0; i < obj.size(); ++i) {
        char c = obj[i];
        if (in_str) {
            if (c == '\\' && i + 1 < obj.size()) {
                ++i;
            } else if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (c == '"') {
            if (depth == 1 && obj.compare(i, needle.size(), needle) == 0) {
                size_t after = i + needle.size();
                while (after < obj.size() && std::isspace(static_cast<unsigned char>(obj[after]))) ++after;
                if (after < obj.size() && obj[after] == ':') {
                    return after + 1;
                }
            }
            in_str = true;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
        }
    }
    return std::string::npos;
}

bool parse_json_string_at(const std::string& json, size_t quote_pos, std::string& out_val, size_t& out_next_pos) {
    if (quote_pos >= json.size() || json[quote_pos] != '"') {
        return false;
    }
    std::string val;
    for (size_t i = quote_pos + 1; i < json.size(); ++i) {
        char c = json[i];
        if (c == '\\' && i + 1 < json.size()) {
            char next = json[++i];
            if (next == 'n') val += '\n';
            else if (next == 'r') val += '\r';
            else if (next == 't') val += '\t';
            else if (next == 'b') val += '\b';
            else if (next == 'f') val += '\f';
            else if (next == 'u' && i + 4 < json.size()) {
                unsigned int cp = 0;
                bool hex_ok = true;
                for (int k = 1; k <= 4; ++k) {
                    char hc = json[i + k];
                    cp <<= 4;
                    if (hc >= '0' && hc <= '9') cp |= static_cast<unsigned int>(hc - '0');
                    else if (hc >= 'a' && hc <= 'f') cp |= static_cast<unsigned int>(hc - 'a' + 10);
                    else if (hc >= 'A' && hc <= 'F') cp |= static_cast<unsigned int>(hc - 'A' + 10);
                    else { hex_ok = false; break; }
                }
                if (hex_ok) {
                    i += 4;
                    if (cp < 0x80u) {
                        val += static_cast<char>(cp);
                    } else if (cp < 0x800u) {
                        val += static_cast<char>(0xC0u | (cp >> 6));
                        val += static_cast<char>(0x80u | (cp & 0x3Fu));
                    } else {
                        val += static_cast<char>(0xE0u | (cp >> 12));
                        val += static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
                        val += static_cast<char>(0x80u | (cp & 0x3Fu));
                    }
                } else {
                    val += next;
                }
            } else {
                val += next;
            }
        } else if (c == '"') {
            out_val = std::move(val);
            out_next_pos = i + 1;
            return true;
        } else {
            val += c;
        }
    }
    return false;
}

std::string extract_json_string(const std::string& json, const std::string& key, const std::string& fallback) {
    size_t pos = find_key_pos(json, key);
    if (pos == std::string::npos) return fallback;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    std::string val;
    size_t next_pos = 0;
    if (parse_json_string_at(json, pos, val, next_pos)) {
        return val;
    }
    return fallback;
}

std::vector<std::string> extract_json_string_array(const std::string& json, const std::string& key) {
    std::vector<std::string> items;
    size_t pos = find_key_pos(json, key);
    if (pos == std::string::npos) return items;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '[') return items;

    int arr_depth = 1;
    int obj_depth = 0;
    size_t i = pos + 1;
    while (i < json.size() && arr_depth > 0) {
        char c = json[i];
        if (c == '"') {
            std::string val;
            size_t next_i = i + 1;
            if (!parse_json_string_at(json, i, val, next_i)) {
                break;
            }
            if (arr_depth == 1 && obj_depth == 0) {
                items.push_back(std::move(val));
            }
            i = next_i;
            continue;
        }
        if (c == '[') {
            ++arr_depth;
        } else if (c == ']') {
            --arr_depth;
        } else if (c == '{') {
            ++obj_depth;
        } else if (c == '}') {
            if (obj_depth > 0) --obj_depth;
        }
        ++i;
    }
    return items;
}

bool extract_json_bool(const std::string& json, const std::string& key, bool fallback) {
    size_t pos = find_key_pos(json, key);
    if (pos == std::string::npos) return fallback;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (json.compare(pos, 4, "true") == 0) return true;
    if (json.compare(pos, 5, "false") == 0) return false;
    return fallback;
}

float extract_json_float(const std::string& json, const std::string& key, float fallback) {
    size_t pos = find_key_pos(json, key);
    if (pos == std::string::npos) return fallback;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size()) return fallback;
    const char* start = json.c_str() + pos;
    char* end = nullptr;
    double val = std::strtod(start, &end);
    if (end == start || !std::isfinite(val)) return fallback;
    return static_cast<float>(val);
}

ShaderParamsConfig clamp_shader_params(ShaderParamsConfig p) {
    p.cut_mad_thresh = std::clamp(p.cut_mad_thresh, 0.05f, 0.80f);
    p.cut_hist_thresh = std::clamp(p.cut_hist_thresh, 0.10f, 0.99f);
    p.occ_thresh = std::clamp(p.occ_thresh, 0.25f, 12.0f);
    p.hud_diff_thresh = std::clamp(p.hud_diff_thresh, 0.0f, 0.25f);
    p.hud_edge_thresh = std::clamp(p.hud_edge_thresh, 0.01f, 999.0f);
    p.min_frame_score = std::clamp(p.min_frame_score, 0.0f, 95.0f);
    return p;
}

std::vector<std::string> extract_json_object_array(const std::string& json, const std::string& key) {
    std::vector<std::string> objs;
    size_t pos = find_key_pos(json, key);
    if (pos == std::string::npos) return objs;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '[') return objs;

    bool in_str = false;
    int arr_depth = 0;
    int obj_depth = 0;
    size_t obj_start = std::string::npos;

    for (size_t i = pos; i < json.size(); ++i) {
        char c = json[i];
        if (in_str) {
            if (c == '\\' && i + 1 < json.size()) {
                ++i;
            } else if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (c == '"') {
            in_str = true;
        } else if (c == '[') {
            ++arr_depth;
        } else if (c == ']') {
            --arr_depth;
            if (arr_depth <= 0) break;
        } else if (c == '{') {
            if (obj_depth == 0) {
                obj_start = i;
            }
            ++obj_depth;
        } else if (c == '}') {
            --obj_depth;
            if (obj_depth == 0 && obj_start != std::string::npos) {
                objs.push_back(json.substr(obj_start, i - obj_start + 1));
                obj_start = std::string::npos;
            }
        }
    }
    return objs;
}

std::filesystem::path exe_directory() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(std::wstring(buf, len)).parent_path();
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) == 0) {
            std::error_code ec;
            auto canonical = std::filesystem::weakly_canonical(std::filesystem::path(buf.c_str()), ec);
            if (!ec && !canonical.empty()) {
                return canonical.parent_path();
            }
            return std::filesystem::path(buf.c_str()).parent_path();
        }
    }
    return std::filesystem::current_path();
#else
    std::error_code ec;
    auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !exe.empty()) {
        return exe.parent_path();
    }
    return std::filesystem::current_path();
#endif
}

} // namespace

std::filesystem::path default_settings_path() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        return std::filesystem::path(std::wstring(buf, n)) / L"OpenFrameGen" / L"settings.json";
    }
    return std::filesystem::path("settings.json");
#elif defined(__APPLE__)
    const char* home = std::getenv("HOME");
    if (home && home[0] != '\0') {
        return std::filesystem::path(home) / "Library" / "Application Support" / "OpenFrameGen" / "settings.json";
    }
    return std::filesystem::path("settings.json");
#else
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0] != '\0') {
        return std::filesystem::path(xdg) / "open-framegen" / "settings.json";
    }
    const char* home = std::getenv("HOME");
    if (home && home[0] != '\0') {
        return std::filesystem::path(home) / ".config" / "open-framegen" / "settings.json";
    }
    return std::filesystem::path("settings.json");
#endif
}

std::filesystem::path default_community_profiles_dir() {
    const std::filesystem::path exe_dir = exe_directory();
    const std::filesystem::path candidates[] = {
        exe_dir / "profiles" / "community",
        exe_dir / "profiles",
        exe_dir.parent_path() / "Resources" / "profiles" / "community",
        exe_dir.parent_path() / "share" / "open-framegen" / "profiles" / "community",
        std::filesystem::current_path() / "profiles" / "community",
        std::filesystem::current_path() / "profiles",
    };
    std::error_code ec;
    for (const auto& cand : candidates) {
        if (std::filesystem::exists(cand, ec) && std::filesystem::is_directory(cand, ec)) {
            return cand;
        }
    }
    return exe_dir / "profiles";
}

bool parse_profile_json(const std::string& json_obj, WindowProfile& out_prof) {
    WindowProfile p{};
    p.name = trim_ascii(extract_json_string(json_obj, "name", ""));
    p.window_filter = trim_ascii(extract_json_string(json_obj, "window_filter", ""));
    p.exe_name = trim_ascii(extract_json_string(json_obj, "exe_name", ""));
    p.target_fps_mode = trim_ascii(extract_json_string(json_obj, "target_fps_mode", "144"));
    p.backend = to_lower_ascii(trim_ascii(extract_json_string(json_obj, "backend", "auto")));
    p.quality = to_lower_ascii(trim_ascii(extract_json_string(json_obj, "quality", "auto")));
    p.hud_strength = to_lower_ascii(trim_ascii(extract_json_string(json_obj, "hud_strength", "standard")));
    p.vrr_clamp = extract_json_bool(json_obj, "vrr_clamp", false);
    p.allow_tearing = extract_json_bool(json_obj, "allow_tearing", false);
    p.show_fps_overlay = extract_json_bool(json_obj, "show_fps_overlay", false);
    p.shader_params.cut_mad_thresh = extract_json_float(json_obj, "cut_mad_thresh", p.shader_params.cut_mad_thresh);
    p.shader_params.cut_hist_thresh = extract_json_float(json_obj, "cut_hist_thresh", p.shader_params.cut_hist_thresh);
    p.shader_params.occ_thresh = extract_json_float(json_obj, "occ_thresh", p.shader_params.occ_thresh);
    p.shader_params.hud_diff_thresh = extract_json_float(json_obj, "hud_diff_thresh", p.shader_params.hud_diff_thresh);
    p.shader_params.hud_edge_thresh = extract_json_float(json_obj, "hud_edge_thresh", p.shader_params.hud_edge_thresh);
    p.shader_params.min_frame_score = extract_json_float(json_obj, "min_frame_score", p.shader_params.min_frame_score);
    p.shader_params.neural = extract_json_bool(json_obj, "neural", p.shader_params.neural);
    p.shader_params = clamp_shader_params(p.shader_params);
    p.notes = trim_ascii(extract_json_string(json_obj, "notes", ""));

    if (p.window_filter.empty() && p.exe_name.empty()) {
        return false;
    }
    if (p.name.empty()) {
        p.name = !p.window_filter.empty() ? p.window_filter : p.exe_name;
    }
    TargetRateConfig rate_chk{};
    if (!parse_target_fps_mode(p.target_fps_mode, rate_chk)) {
        p.target_fps_mode = "144";
    }
    if (p.backend != "auto" && p.backend != "nvof" && p.backend != "hlsl") {
        p.backend = "auto";
    }
    QualityPreset q_chk = QualityPreset::Auto;
    if (!parse_quality_preset(p.quality, q_chk)) {
        p.quality = "auto";
    }
    if (p.hud_strength != "standard" && p.hud_strength != "strong" &&
        p.hud_strength != "off" && p.hud_strength != "custom") {
        p.hud_strength = "standard";
    }

    out_prof = std::move(p);
    return true;
}

std::vector<WindowProfile> load_community_profiles(const std::filesystem::path& dir) {
    std::vector<WindowProfile> out;
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) {
        return out;
    }

    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const auto ext = to_lower_ascii(entry.path().extension().string());
        const auto stem = to_lower_ascii(entry.path().stem().string());
        if (ext != ".json") continue;
        if (stem == "schema" || (!stem.empty() && stem[0] == '_')) continue;
        files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());

    for (const auto& fp : files) {
        std::ifstream ifs(fp);
        if (!ifs.is_open()) continue;
        std::ostringstream oss;
        oss << ifs.rdbuf();
        WindowProfile p{};
        if (parse_profile_json(oss.str(), p)) {
            p.is_community = true;
            out.push_back(std::move(p));
        }
    }
    return out;
}

std::string export_profile_json(
    const WindowProfile& prof,
    const std::string& tested_gpu,
    const std::string& tested_resolution,
    int tested_source_fps) {
    const ShaderParamsConfig pp = clamp_shader_params(prof.shader_params);
    const std::string gpu_entry = tested_gpu.empty() ? std::string("Your GPU Model Here") : tested_gpu;
    const std::string res_entry = tested_resolution.empty()
        ? std::string("Your Resolution Here (e.g. 1920x1080)")
        : tested_resolution;
    const int src_fps_entry = (tested_source_fps > 0) ? tested_source_fps : 0;
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(4)
        << "{\n"
        << "  \"schema_version\": 1,\n"
        << "  \"name\": \"" << json_escape(prof.name.empty() ? prof.window_filter : prof.name) << "\",\n"
        << "  \"window_filter\": \"" << json_escape(prof.window_filter) << "\",\n"
        << "  \"exe_name\": \"" << json_escape(prof.exe_name) << "\",\n"
        << "  \"target_fps_mode\": \"" << json_escape(prof.target_fps_mode) << "\",\n"
        << "  \"backend\": \"" << json_escape(prof.backend) << "\",\n"
        << "  \"quality\": \"" << json_escape(prof.quality) << "\",\n"
        << "  \"hud_strength\": \"" << json_escape(prof.hud_strength) << "\",\n"
        << "  \"vrr_clamp\": " << (prof.vrr_clamp ? "true" : "false") << ",\n"
        << "  \"allow_tearing\": " << (prof.allow_tearing ? "true" : "false") << ",\n"
        << "  \"show_fps_overlay\": " << (prof.show_fps_overlay ? "true" : "false") << ",\n"
        << "  \"cut_mad_thresh\": " << pp.cut_mad_thresh << ",\n"
        << "  \"cut_hist_thresh\": " << pp.cut_hist_thresh << ",\n"
        << "  \"occ_thresh\": " << pp.occ_thresh << ",\n"
        << "  \"hud_diff_thresh\": " << pp.hud_diff_thresh << ",\n"
        << "  \"hud_edge_thresh\": " << pp.hud_edge_thresh << ",\n"
        << "  \"min_frame_score\": " << pp.min_frame_score << ",\n"
        << "  \"neural\": " << (pp.neural ? "true" : "false") << ",\n"
        << "  \"notes\": \"" << json_escape(prof.notes) << "\",\n"
        << "  \"tested_hardware\": [\n"
        << "    {\n"
        << "      \"gpu\": \"" << json_escape(gpu_entry) << "\",\n"
        << "      \"resolution\": \"" << json_escape(res_entry) << "\",\n"
        << "      \"source_fps\": " << src_fps_entry << "\n"
        << "    }\n"
        << "  ]\n"
        << "}\n";
    return oss.str();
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
    {
        TargetRateConfig rate_chk{};
        if (!parse_target_fps_mode(s.target_fps_mode, rate_chk)) {
            s.target_fps_mode = "auto";
        }
    }
    s.backend = extract_json_string(raw, "backend", s.backend);
    s.quality = extract_json_string(raw, "quality", s.quality);
    s.adapter = extract_json_string(raw, "adapter", s.adapter);
    s.hud_strength = extract_json_string(raw, "hud_strength", s.hud_strength);
    s.vrr_clamp = extract_json_bool(raw, "vrr_clamp", s.vrr_clamp);
    s.allow_tearing = extract_json_bool(raw, "allow_tearing", s.allow_tearing);
    s.auto_attach = extract_json_bool(raw, "auto_attach", s.auto_attach);
    s.auto_detect_games = extract_json_bool(raw, "auto_detect_games", s.auto_detect_games);
    for (const auto& ac_exe : extract_json_string_array(raw, "allowed_anticheat_games")) {
        add_allowed_anticheat_game(s, ac_exe);
    }
    s.show_fps_overlay = extract_json_bool(raw, "show_fps_overlay", s.show_fps_overlay);
    s.start_minimized = extract_json_bool(raw, "start_minimized", s.start_minimized);
    s.check_updates_on_startup = extract_json_bool(raw, "check_updates_on_startup", s.check_updates_on_startup);
    s.auto_install_updates = extract_json_bool(raw, "auto_install_updates", s.auto_install_updates);
    s.last_auto_update_version = extract_json_string(raw, "last_auto_update_version", s.last_auto_update_version);
    s.shader_params.cut_mad_thresh = extract_json_float(raw, "cut_mad_thresh", s.shader_params.cut_mad_thresh);
    s.shader_params.cut_hist_thresh = extract_json_float(raw, "cut_hist_thresh", s.shader_params.cut_hist_thresh);
    s.shader_params.occ_thresh = extract_json_float(raw, "occ_thresh", s.shader_params.occ_thresh);
    s.shader_params.hud_diff_thresh = extract_json_float(raw, "hud_diff_thresh", s.shader_params.hud_diff_thresh);
    s.shader_params.hud_edge_thresh = extract_json_float(raw, "hud_edge_thresh", s.shader_params.hud_edge_thresh);
    s.shader_params.min_frame_score = extract_json_float(raw, "min_frame_score", s.shader_params.min_frame_score);
    s.shader_params.neural = extract_json_bool(raw, "neural", s.shader_params.neural);
    s.shader_params = clamp_shader_params(s.shader_params);

    for (const auto& obj : extract_json_object_array(raw, "profiles")) {
        WindowProfile p{};
        if (parse_profile_json(obj, p)) {
            p.is_community = false;
            s.profiles.push_back(std::move(p));
        }
    }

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
    const ShaderParamsConfig sp = clamp_shader_params(s.shader_params);
    ofs << std::fixed << std::setprecision(4)
        << "{\n"
        << "  \"window_filter\": \"" << json_escape(s.window_filter) << "\",\n"
        << "  \"target_fps_mode\": \"" << json_escape(s.target_fps_mode) << "\",\n"
        << "  \"backend\": \"" << json_escape(s.backend) << "\",\n"
        << "  \"quality\": \"" << json_escape(s.quality) << "\",\n"
        << "  \"adapter\": \"" << json_escape(s.adapter) << "\",\n"
        << "  \"hud_strength\": \"" << json_escape(s.hud_strength) << "\",\n"
        << "  \"vrr_clamp\": " << (s.vrr_clamp ? "true" : "false") << ",\n"
        << "  \"allow_tearing\": " << (s.allow_tearing ? "true" : "false") << ",\n"
        << "  \"auto_attach\": " << (s.auto_attach ? "true" : "false") << ",\n"
        << "  \"auto_detect_games\": " << (s.auto_detect_games ? "true" : "false") << ",\n"
        << "  \"allowed_anticheat_games\": [";
    if (!s.allowed_anticheat_games.empty()) {
        ofs << "\n";
        bool first_ac = true;
        for (const auto& ac_exe : s.allowed_anticheat_games) {
            const std::string norm = normalize_anticheat_exe(ac_exe);
            if (norm.empty()) continue;
            if (!first_ac) ofs << ",\n";
            ofs << "    \"" << json_escape(norm) << "\"";
            first_ac = false;
        }
        if (!first_ac) {
            ofs << "\n  ],\n";
        } else {
            ofs << "],\n";
        }
    } else {
        ofs << "],\n";
    }
    ofs << "  \"show_fps_overlay\": " << (s.show_fps_overlay ? "true" : "false") << ",\n"
        << "  \"start_minimized\": " << (s.start_minimized ? "true" : "false") << ",\n"
        << "  \"check_updates_on_startup\": " << (s.check_updates_on_startup ? "true" : "false") << ",\n"
        << "  \"auto_install_updates\": " << (s.auto_install_updates ? "true" : "false") << ",\n"
        << "  \"last_auto_update_version\": \"" << json_escape(s.last_auto_update_version) << "\",\n"
        << "  \"cut_mad_thresh\": " << sp.cut_mad_thresh << ",\n"
        << "  \"cut_hist_thresh\": " << sp.cut_hist_thresh << ",\n"
        << "  \"occ_thresh\": " << sp.occ_thresh << ",\n"
        << "  \"hud_diff_thresh\": " << sp.hud_diff_thresh << ",\n"
        << "  \"hud_edge_thresh\": " << sp.hud_edge_thresh << ",\n"
        << "  \"min_frame_score\": " << sp.min_frame_score << ",\n"
        << "  \"neural\": " << (sp.neural ? "true" : "false") << ",\n"
        << "  \"profiles\": [";

    if (!s.profiles.empty()) {
        ofs << "\n";
        for (size_t i = 0; i < s.profiles.size(); ++i) {
            const auto& p = s.profiles[i];
            const ShaderParamsConfig pp = clamp_shader_params(p.shader_params);
            ofs << "    {\n"
                << "      \"name\": \"" << json_escape(p.name) << "\",\n"
                << "      \"window_filter\": \"" << json_escape(p.window_filter) << "\",\n"
                << "      \"exe_name\": \"" << json_escape(p.exe_name) << "\",\n"
                << "      \"target_fps_mode\": \"" << json_escape(p.target_fps_mode) << "\",\n"
                << "      \"backend\": \"" << json_escape(p.backend) << "\",\n"
                << "      \"quality\": \"" << json_escape(p.quality) << "\",\n"
                << "      \"hud_strength\": \"" << json_escape(p.hud_strength) << "\",\n"
                << "      \"vrr_clamp\": " << (p.vrr_clamp ? "true" : "false") << ",\n"
                << "      \"allow_tearing\": " << (p.allow_tearing ? "true" : "false") << ",\n"
                << "      \"show_fps_overlay\": " << (p.show_fps_overlay ? "true" : "false") << ",\n"
                << "      \"cut_mad_thresh\": " << pp.cut_mad_thresh << ",\n"
                << "      \"cut_hist_thresh\": " << pp.cut_hist_thresh << ",\n"
                << "      \"occ_thresh\": " << pp.occ_thresh << ",\n"
                << "      \"hud_diff_thresh\": " << pp.hud_diff_thresh << ",\n"
                << "      \"hud_edge_thresh\": " << pp.hud_edge_thresh << ",\n"
                << "      \"min_frame_score\": " << pp.min_frame_score << ",\n"
                << "      \"neural\": " << (pp.neural ? "true" : "false") << "\n"
                << "    }" << (i + 1 < s.profiles.size() ? "," : "") << "\n";
        }
        ofs << "  ]\n";
    } else {
        ofs << "]\n";
    }
    ofs << "}\n";
    return ofs.good();
}

std::vector<WindowProfile> merged_profiles(
    const UserSettings& s,
    const std::vector<WindowProfile>& community_profiles) {
    std::vector<WindowProfile> merged = s.profiles;
    for (const auto& cp : community_profiles) {
        const std::string c_name = to_lower_ascii(cp.name);
        const std::string c_exe = to_lower_ascii(cp.exe_name);
        const std::string c_filt = to_lower_ascii(cp.window_filter);
        bool overridden = false;
        for (const auto& up : s.profiles) {
            if (!c_name.empty() && to_lower_ascii(up.name) == c_name) {
                overridden = true;
                break;
            }
            if (!c_exe.empty() && to_lower_ascii(up.exe_name) == c_exe) {
                overridden = true;
                break;
            }
            if (!c_filt.empty() && to_lower_ascii(up.window_filter) == c_filt) {
                overridden = true;
                break;
            }
        }
        if (!overridden) {
            merged.push_back(cp);
        }
    }
    return merged;
}

const WindowProfile* find_profile_by_query(
    const std::vector<WindowProfile>& profiles,
    const std::string& query) {
    const std::string q_l = to_lower_ascii(trim_ascii(query));
    if (q_l.empty()) {
        return nullptr;
    }
    for (const auto& p : profiles) {
        if (to_lower_ascii(trim_ascii(p.name)) == q_l ||
            (!p.window_filter.empty() && to_lower_ascii(trim_ascii(p.window_filter)) == q_l) ||
            (!p.exe_name.empty() && to_lower_ascii(trim_ascii(p.exe_name)) == q_l)) {
            return &p;
        }
    }
    return find_matching_profile_in_list(profiles, query, query);
}

const WindowProfile* find_matching_profile_in_list(
    const std::vector<WindowProfile>& profiles,
    const std::string& window_title,
    const std::string& exe_name) {
    const std::string exe_l = to_lower_ascii(trim_ascii(exe_name));
    if (!exe_l.empty()) {
        for (const auto& p : profiles) {
            const std::string p_exe = to_lower_ascii(trim_ascii(p.exe_name));
            if (!p_exe.empty() && p_exe == exe_l) {
                return &p;
            }
        }
    }

    const std::string title_l = to_lower_ascii(window_title);
    if (title_l.empty()) return nullptr;

    const WindowProfile* best = nullptr;
    size_t best_len = 0;
    for (const auto& p : profiles) {
        const std::string filt_l = to_lower_ascii(p.window_filter);
        if (!filt_l.empty() && title_l.find(filt_l) != std::string::npos) {
            if (filt_l.size() > best_len) {
                best = &p;
                best_len = filt_l.size();
            }
        }
    }
    return best;
}

const WindowProfile* find_matching_profile(
    const UserSettings& s,
    const std::string& window_title,
    const std::string& exe_name) {
    return find_matching_profile_in_list(s.profiles, window_title, exe_name);
}

void upsert_profile(UserSettings& s, const WindowProfile& prof) {
    if (prof.window_filter.empty() && prof.exe_name.empty()) return;
    WindowProfile normalized = prof;
    normalized.is_community = false;
    if (normalized.name.empty()) {
        normalized.name = !normalized.window_filter.empty() ? normalized.window_filter : normalized.exe_name;
    }
    const std::string name_l = to_lower_ascii(normalized.name);
    const std::string filt_l = to_lower_ascii(normalized.window_filter);
    const std::string exe_l = to_lower_ascii(normalized.exe_name);

    for (auto& existing : s.profiles) {
        if (to_lower_ascii(existing.name) == name_l ||
            (!filt_l.empty() && to_lower_ascii(existing.window_filter) == filt_l) ||
            (!exe_l.empty() && to_lower_ascii(existing.exe_name) == exe_l)) {
            existing = normalized;
            return;
        }
    }
    s.profiles.push_back(std::move(normalized));
}

bool remove_profile(UserSettings& s, const std::string& name) {
    const std::string needle = to_lower_ascii(name);
    for (auto it = s.profiles.begin(); it != s.profiles.end(); ++it) {
        if (to_lower_ascii(it->name) == needle ||
            (!it->window_filter.empty() && to_lower_ascii(it->window_filter) == needle) ||
            (!it->exe_name.empty() && to_lower_ascii(it->exe_name) == needle)) {
            s.profiles.erase(it);
            return true;
        }
    }
    return false;
}

void apply_profile_to_settings(UserSettings& s, const WindowProfile& prof) {
    if (!prof.window_filter.empty()) {
        s.window_filter = prof.window_filter;
    } else if (!prof.exe_name.empty()) {
        s.window_filter = prof.exe_name;
    }
    s.target_fps_mode = prof.target_fps_mode;
    s.backend = prof.backend;
    s.quality = prof.quality;
    s.hud_strength = prof.hud_strength;
    s.vrr_clamp = prof.vrr_clamp;
    s.allow_tearing = prof.allow_tearing;
    s.show_fps_overlay = prof.show_fps_overlay;
    s.shader_params = prof.shader_params;
}

WindowProfile profile_from_settings(const UserSettings& s, const std::string& name, const std::string& exe_name) {
    WindowProfile p{};
    p.name = name.empty() ? (s.window_filter.empty() ? exe_name : s.window_filter) : name;
    p.window_filter = s.window_filter;
    p.exe_name = exe_name;
    p.target_fps_mode = s.target_fps_mode;
    p.backend = s.backend;
    p.quality = s.quality;
    p.hud_strength = s.hud_strength;
    p.vrr_clamp = s.vrr_clamp;
    p.allow_tearing = s.allow_tearing;
    p.show_fps_overlay = s.show_fps_overlay;
    p.shader_params = s.shader_params;
    p.is_community = false;
    return p;
}

bool parse_target_fps_mode(const std::string& mode, TargetRateConfig& out_rate) {
    std::string trimmed = trim_ascii(mode);
    std::string lower = to_lower_ascii(trimmed);
    if (lower.empty()) {
        return false;
    }

    out_rate.auto_display_hz = false;
    out_rate.multiplier = 0.0;

    if (lower == "auto" || lower.find("auto (") == 0) {
        out_rate.auto_display_hz = true;
        return true;
    }

    const size_t x_pos = lower.find('x');
    if (x_pos != std::string::npos) {
        const std::string num_str = trim_ascii(lower.substr(0, x_pos));
        const std::string suffix = trim_ascii(lower.substr(x_pos + 1));
        if (num_str.empty() || (!suffix.empty() && suffix[0] != '(')) {
            return false;
        }
        try {
            size_t consumed = 0;
            double mult = std::stod(num_str, &consumed);
            if (consumed == num_str.size() && mult >= 1.1 && mult <= 8.0) {
                out_rate.multiplier = mult;
                return true;
            }
        } catch (...) {
            return false;
        }
        return false;
    }

    try {
        size_t consumed = 0;
        double hz = std::stod(lower, &consumed);
        if (consumed == lower.size() && hz >= 24.0 && hz <= 500.0) {
            out_rate.target_fps = hz;
            return true;
        }
    } catch (...) {
        return false;
    }
    return false;
}

bool parse_quality_preset(const std::string& mode, QualityPreset& out_quality) {
    const std::string lower = to_lower_ascii(trim_ascii(mode));
    if (lower == "auto" || lower.find("auto (") == 0) {
        out_quality = QualityPreset::Auto;
        return true;
    }
    if (lower == "quality" || lower == "high") {
        out_quality = QualityPreset::Quality;
        return true;
    }
    if (lower == "balanced" || lower == "medium") {
        out_quality = QualityPreset::Balanced;
        return true;
    }
    if (lower == "performance" || lower == "fast" || lower == "handheld") {
        out_quality = QualityPreset::Performance;
        return true;
    }
    return false;
}

ShaderParamsConfig resolve_shader_params(const std::string& hud_strength, const ShaderParamsConfig& stored) {
    ShaderParamsConfig out = clamp_shader_params(stored);
    const std::string h = to_lower_ascii(trim_ascii(hud_strength));
    if (h == "strong") {
        out.hud_diff_thresh = 0.025f;
        out.hud_edge_thresh = 0.08f;
    } else if (h == "off") {
        out.hud_diff_thresh = 0.0f;
        out.hud_edge_thresh = 999.0f;
    } else if (h == "standard" || h.empty()) {
        ShaderParamsConfig def{};
        out.hud_diff_thresh = def.hud_diff_thresh;
        out.hud_edge_thresh = def.hud_edge_thresh;
    }
    return out;
}

void apply_shader_params_to_settings(UserSettings& s, const ShaderParamsConfig& params) {
    const ShaderParamsConfig clamped = clamp_shader_params(params);
    s.shader_params = clamped;
    const auto near_f = [](float a, float b) { return std::abs(a - b) < 1e-4f; };
    ShaderParamsConfig def{};
    if (near_f(clamped.hud_diff_thresh, def.hud_diff_thresh) && near_f(clamped.hud_edge_thresh, def.hud_edge_thresh)) {
        s.hud_strength = "standard";
    } else if (near_f(clamped.hud_diff_thresh, 0.025f) && near_f(clamped.hud_edge_thresh, 0.08f)) {
        s.hud_strength = "strong";
    } else if (near_f(clamped.hud_diff_thresh, 0.0f) && clamped.hud_edge_thresh >= 900.0f) {
        s.hud_strength = "off";
    } else {
        s.hud_strength = "custom";
    }
}

std::string normalize_anticheat_exe(const std::string& exe_name) {
    std::string s = to_lower_ascii(trim_ascii(exe_name));
    if (s.empty()) {
        return {};
    }
    for (unsigned char c : s) {
        if (c < 0x20u || c == '\\' || c == '/' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            return {};
        }
    }
    auto ends_with = [&](const char* suf) -> bool {
        const size_t slen = std::strlen(suf);
        return s.size() > slen && s.compare(s.size() - slen, slen, suf) == 0;
    };
    if (!ends_with(".exe") && !ends_with(".des")) {
        return {};
    }
    const size_t dot = s.rfind('.');
    const std::string stem = trim_ascii(s.substr(0, dot));
    if (stem.empty() || stem == "." || stem == "..") {
        return {};
    }
    return s;
}

bool is_anticheat_game_allowed(const UserSettings& s, const std::string& exe_name) {
    const std::string norm = normalize_anticheat_exe(exe_name);
    if (norm.empty()) {
        return false;
    }
    for (const auto& allowed : s.allowed_anticheat_games) {
        if (normalize_anticheat_exe(allowed) == norm) {
            return true;
        }
    }
    return false;
}

bool is_anticheat_game_allowed(const UserSettings& s, const std::wstring& exe_name) {
    if (exe_name.empty()) {
        return false;
    }
#ifdef _WIN32
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, exe_name.c_str(), static_cast<int>(exe_name.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return false;
    }
    std::string u8(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, exe_name.c_str(), static_cast<int>(exe_name.size()), u8.data(), needed, nullptr, nullptr);
    return is_anticheat_game_allowed(s, u8);
#else
    std::string u8;
    u8.reserve(exe_name.size());
    for (wchar_t wc : exe_name) {
        const uint32_t cp = static_cast<uint32_t>(wc);
        if (cp < 0x80u) {
            u8.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            u8.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            u8.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            u8.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            u8.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            u8.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            u8.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            u8.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            u8.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            u8.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return is_anticheat_game_allowed(s, u8);
#endif
}

bool add_allowed_anticheat_game(UserSettings& s, const std::string& exe_name) {
    const std::string norm = normalize_anticheat_exe(exe_name);
    if (norm.empty()) {
        return false;
    }
    for (const auto& existing : s.allowed_anticheat_games) {
        if (normalize_anticheat_exe(existing) == norm) {
            return true;
        }
    }
    s.allowed_anticheat_games.push_back(norm);
    return true;
}

bool remove_allowed_anticheat_game(UserSettings& s, const std::string& exe_name) {
    const std::string norm = normalize_anticheat_exe(exe_name);
    if (norm.empty()) {
        return false;
    }
    for (auto it = s.allowed_anticheat_games.begin(); it != s.allowed_anticheat_games.end(); ++it) {
        if (normalize_anticheat_exe(*it) == norm) {
            s.allowed_anticheat_games.erase(it);
            return true;
        }
    }
    return false;
}

} // namespace ofg
