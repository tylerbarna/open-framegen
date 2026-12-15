#include "app/user_settings.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <fstream>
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

std::string extract_json_string(const std::string& json, const std::string& key, const std::string& fallback) {
    size_t pos = find_key_pos(json, key);
    if (pos == std::string::npos) return fallback;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '"') return fallback;

    std::string val;
    for (size_t i = pos + 1; i < json.size(); ++i) {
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
            return val;
        } else {
            val += c;
        }
    }
    return fallback;
}

bool extract_json_bool(const std::string& json, const std::string& key, bool fallback) {
    size_t pos = find_key_pos(json, key);
    if (pos == std::string::npos) return fallback;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (json.compare(pos, 4, "true") == 0) return true;
    if (json.compare(pos, 5, "false") == 0) return false;
    return fallback;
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
    s.quality = extract_json_string(raw, "quality", s.quality);
    s.adapter = extract_json_string(raw, "adapter", s.adapter);
    s.hud_strength = extract_json_string(raw, "hud_strength", s.hud_strength);
    s.vrr_clamp = extract_json_bool(raw, "vrr_clamp", s.vrr_clamp);
    s.allow_tearing = extract_json_bool(raw, "allow_tearing", s.allow_tearing);
    s.auto_attach = extract_json_bool(raw, "auto_attach", s.auto_attach);
    s.show_fps_overlay = extract_json_bool(raw, "show_fps_overlay", s.show_fps_overlay);
    s.start_minimized = extract_json_bool(raw, "start_minimized", s.start_minimized);

    for (const auto& obj : extract_json_object_array(raw, "profiles")) {
        WindowProfile p{};
        p.name = extract_json_string(obj, "name", "");
        p.window_filter = extract_json_string(obj, "window_filter", "");
        p.target_fps_mode = extract_json_string(obj, "target_fps_mode", "144");
        p.backend = extract_json_string(obj, "backend", "auto");
        p.quality = extract_json_string(obj, "quality", "auto");
        p.hud_strength = extract_json_string(obj, "hud_strength", "standard");
        p.vrr_clamp = extract_json_bool(obj, "vrr_clamp", false);
        p.allow_tearing = extract_json_bool(obj, "allow_tearing", false);
        p.show_fps_overlay = extract_json_bool(obj, "show_fps_overlay", false);
        if (!p.window_filter.empty()) {
            if (p.name.empty()) p.name = p.window_filter;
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
    ofs << "{\n"
        << "  \"window_filter\": \"" << json_escape(s.window_filter) << "\",\n"
        << "  \"target_fps_mode\": \"" << json_escape(s.target_fps_mode) << "\",\n"
        << "  \"backend\": \"" << json_escape(s.backend) << "\",\n"
        << "  \"quality\": \"" << json_escape(s.quality) << "\",\n"
        << "  \"adapter\": \"" << json_escape(s.adapter) << "\",\n"
        << "  \"hud_strength\": \"" << json_escape(s.hud_strength) << "\",\n"
        << "  \"vrr_clamp\": " << (s.vrr_clamp ? "true" : "false") << ",\n"
        << "  \"allow_tearing\": " << (s.allow_tearing ? "true" : "false") << ",\n"
        << "  \"auto_attach\": " << (s.auto_attach ? "true" : "false") << ",\n"
        << "  \"show_fps_overlay\": " << (s.show_fps_overlay ? "true" : "false") << ",\n"
        << "  \"start_minimized\": " << (s.start_minimized ? "true" : "false") << ",\n"
        << "  \"profiles\": [";

    if (!s.profiles.empty()) {
        ofs << "\n";
        for (size_t i = 0; i < s.profiles.size(); ++i) {
            const auto& p = s.profiles[i];
            ofs << "    {\n"
                << "      \"name\": \"" << json_escape(p.name) << "\",\n"
                << "      \"window_filter\": \"" << json_escape(p.window_filter) << "\",\n"
                << "      \"target_fps_mode\": \"" << json_escape(p.target_fps_mode) << "\",\n"
                << "      \"backend\": \"" << json_escape(p.backend) << "\",\n"
                << "      \"quality\": \"" << json_escape(p.quality) << "\",\n"
                << "      \"hud_strength\": \"" << json_escape(p.hud_strength) << "\",\n"
                << "      \"vrr_clamp\": " << (p.vrr_clamp ? "true" : "false") << ",\n"
                << "      \"allow_tearing\": " << (p.allow_tearing ? "true" : "false") << ",\n"
                << "      \"show_fps_overlay\": " << (p.show_fps_overlay ? "true" : "false") << "\n"
                << "    }" << (i + 1 < s.profiles.size() ? "," : "") << "\n";
        }
        ofs << "  ]\n";
    } else {
        ofs << "]\n";
    }
    ofs << "}\n";
    return ofs.good();
}

const WindowProfile* find_matching_profile(const UserSettings& s, const std::string& window_title) {
    const std::string title_l = to_lower_ascii(window_title);
    if (title_l.empty()) return nullptr;

    const WindowProfile* best = nullptr;
    size_t best_len = 0;
    for (const auto& p : s.profiles) {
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

void upsert_profile(UserSettings& s, const WindowProfile& prof) {
    if (prof.window_filter.empty()) return;
    WindowProfile normalized = prof;
    if (normalized.name.empty()) {
        normalized.name = normalized.window_filter;
    }
    const std::string name_l = to_lower_ascii(normalized.name);
    const std::string filt_l = to_lower_ascii(normalized.window_filter);

    for (auto& existing : s.profiles) {
        if (to_lower_ascii(existing.name) == name_l ||
            to_lower_ascii(existing.window_filter) == filt_l) {
            existing = normalized;
            return;
        }
    }
    s.profiles.push_back(std::move(normalized));
}

bool remove_profile(UserSettings& s, const std::string& name) {
    const std::string needle = to_lower_ascii(name);
    for (auto it = s.profiles.begin(); it != s.profiles.end(); ++it) {
        if (to_lower_ascii(it->name) == needle || to_lower_ascii(it->window_filter) == needle) {
            s.profiles.erase(it);
            return true;
        }
    }
    return false;
}

void apply_profile_to_settings(UserSettings& s, const WindowProfile& prof) {
    s.window_filter = prof.window_filter;
    s.target_fps_mode = prof.target_fps_mode;
    s.backend = prof.backend;
    s.quality = prof.quality;
    s.hud_strength = prof.hud_strength;
    s.vrr_clamp = prof.vrr_clamp;
    s.allow_tearing = prof.allow_tearing;
    s.show_fps_overlay = prof.show_fps_overlay;
}

WindowProfile profile_from_settings(const UserSettings& s, const std::string& name) {
    WindowProfile p{};
    p.name = name.empty() ? s.window_filter : name;
    p.window_filter = s.window_filter;
    p.target_fps_mode = s.target_fps_mode;
    p.backend = s.backend;
    p.quality = s.quality;
    p.hud_strength = s.hud_strength;
    p.vrr_clamp = s.vrr_clamp;
    p.allow_tearing = s.allow_tearing;
    p.show_fps_overlay = s.show_fps_overlay;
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

} // namespace ofg
