#include "app/updater.h"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>
#else
#include <array>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cwctype>
#include <fstream>
#include <sstream>
#include <string_view>
#include <vector>

extern char** environ;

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

#ifdef _WIN32
std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}
#endif

size_t find_key_pos(const std::string& obj, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    bool in_str = false;
    int depth = 0;
    for (size_t i = 0; i < obj.size(); ++i) {
        char c = obj[i];
        if (in_str) {
            if (c == '\\' && i + 1 < obj.size()) ++i;
            else if (c == '"') in_str = false;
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

std::string extract_json_string(const std::string& json, const std::string& key, const std::string& fallback = {}) {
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
                bool ok = true;
                for (int k = 1; k <= 4; ++k) {
                    char hc = json[i + k];
                    cp <<= 4;
                    if (hc >= '0' && hc <= '9') cp |= static_cast<unsigned int>(hc - '0');
                    else if (hc >= 'a' && hc <= 'f') cp |= static_cast<unsigned int>(hc - 'a' + 10);
                    else if (hc >= 'A' && hc <= 'F') cp |= static_cast<unsigned int>(hc - 'A' + 10);
                    else { ok = false; break; }
                }
                if (ok) {
                    i += 4;
                    if (cp < 0x80u) val += static_cast<char>(cp);
                    else if (cp < 0x800u) {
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

bool extract_json_bool(const std::string& json, const std::string& key, bool fallback = false) {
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
            if (c == '\\' && i + 1 < json.size()) ++i;
            else if (c == '"') in_str = false;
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
            if (obj_depth == 0) obj_start = i;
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

constexpr size_t kMaxInMemoryResponseBytes = 16u * 1024u * 1024u;
constexpr int kMaxHttpRedirects = 5;
constexpr const char* kDefaultReleasesUrl = "https://github.com/tylerbarna/open-framegen/releases";

bool has_disallowed_url_chars(const std::string& s) {
    for (unsigned char uc : s) {
        if (uc <= 0x20u || uc == 0x7Fu || uc == '\\') {
            return true;
        }
    }
    return false;
}

bool has_dot_dot_segment(const std::string& path_only) {
    size_t i = 0;
    while (i < path_only.size()) {
        while (i < path_only.size() && path_only[i] == '/') ++i;
        if (i >= path_only.size()) break;
        const size_t next = path_only.find('/', i);
        const std::string seg = (next == std::string::npos)
            ? path_only.substr(i)
            : path_only.substr(i, next - i);
        if (seg == "..") {
            return true;
        }
        if (next == std::string::npos) break;
        i = next + 1;
    }
    return false;
}

#ifdef _WIN32
bool http_get_to_string_or_file(
    const std::string& url,
    const std::string& accept_header,
    const std::string& user_agent,
    std::string* out_body,
    const std::filesystem::path* out_file,
    std::string& out_error,
    DWORD* out_status = nullptr) {
    std::string current_url = trim_ascii(url);
    const std::wstring ua_w = utf8_to_wide(user_agent);

    for (int hop = 0; hop <= kMaxHttpRedirects; ++hop) {
        if (!is_trusted_github_asset_url(current_url)) {
            out_error = (hop == 0)
                ? ("Refusing untrusted update URL: " + current_url)
                : ("Redirected to untrusted update host: " + current_url);
            return false;
        }

        const std::wstring url_w = utf8_to_wide(current_url);
        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof(uc);
        wchar_t host[256]{};
        wchar_t path[4096]{};
        uc.lpszHostName = host;
        uc.dwHostNameLength = static_cast<DWORD>(std::size(host));
        uc.lpszUrlPath = path;
        uc.dwUrlPathLength = static_cast<DWORD>(std::size(path));

        if (!WinHttpCrackUrl(url_w.c_str(), 0, 0, &uc) ||
            uc.nScheme != INTERNET_SCHEME_HTTPS ||
            uc.dwHostNameLength == 0 ||
            uc.dwUserNameLength != 0 ||
            uc.dwPasswordLength != 0) {
            out_error = "Invalid HTTPS URL";
            return false;
        }

        HINTERNET h_session = WinHttpOpen(ua_w.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!h_session) {
            h_session = WinHttpOpen(ua_w.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        }
        if (!h_session) {
            out_error = "WinHttpOpen failed";
            return false;
        }
        WinHttpSetTimeouts(h_session, 8000, 8000, 10000, 30000);

        HINTERNET h_conn = WinHttpConnect(h_session, host, uc.nPort, 0);
        if (!h_conn) {
            WinHttpCloseHandle(h_session);
            out_error = "Failed to connect to GitHub";
            return false;
        }

        HINTERNET h_req = WinHttpOpenRequest(
            h_conn,
            L"GET",
            path[0] ? path : L"/",
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            WINHTTP_FLAG_SECURE);
        if (!h_req) {
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "WinHttpOpenRequest failed";
            return false;
        }

        DWORD redir_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(h_req, WINHTTP_OPTION_REDIRECT_POLICY, &redir_policy, sizeof(redir_policy))) {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "WinHttpSetOption(REDIRECT_POLICY) failed";
            return false;
        }

        if (!accept_header.empty()) {
            std::wstring hdr = L"Accept: " + utf8_to_wide(accept_header) + L"\r\n";
            WinHttpAddRequestHeaders(h_req, hdr.c_str(), static_cast<DWORD>(hdr.size()), WINHTTP_ADDREQ_FLAG_ADD);
        }

        BOOL sent = WinHttpSendRequest(h_req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        if (!sent || !WinHttpReceiveResponse(h_req, nullptr)) {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "Network request failed";
            return false;
        }

        DWORD status_code = 0;
        DWORD status_sz = sizeof(status_code);
        if (!WinHttpQueryHeaders(
                h_req,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &status_code,
                &status_sz,
                WINHTTP_NO_HEADER_INDEX)) {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "Failed to read HTTP status code";
            return false;
        }
        if (out_status) {
            *out_status = status_code;
        }

        wchar_t final_url[4096]{};
        DWORD final_url_sz = sizeof(final_url);
        if (!WinHttpQueryOption(h_req, WINHTTP_OPTION_URL, final_url, &final_url_sz)) {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "Failed to verify final request URL";
            return false;
        }
        const std::string final_u8 = wide_to_utf8(final_url);
        if (!is_trusted_github_asset_url(final_u8)) {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "Request resolved to untrusted update host";
            return false;
        }

        if (status_code == 301 || status_code == 302 || status_code == 303 ||
            status_code == 307 || status_code == 308) {
            if (hop >= kMaxHttpRedirects) {
                WinHttpCloseHandle(h_req);
                WinHttpCloseHandle(h_conn);
                WinHttpCloseHandle(h_session);
                out_error = "Too many HTTP redirects";
                return false;
            }
            DWORD loc_sz = 0;
            WinHttpQueryHeaders(h_req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &loc_sz, WINHTTP_NO_HEADER_INDEX);
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || loc_sz == 0 || loc_sz > 16384) {
                WinHttpCloseHandle(h_req);
                WinHttpCloseHandle(h_conn);
                WinHttpCloseHandle(h_session);
                out_error = "Redirect missing valid Location header";
                return false;
            }
            std::wstring loc_w(loc_sz / sizeof(wchar_t), L'\0');
            if (!WinHttpQueryHeaders(h_req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, loc_w.data(), &loc_sz, WINHTTP_NO_HEADER_INDEX)) {
                WinHttpCloseHandle(h_req);
                WinHttpCloseHandle(h_conn);
                WinHttpCloseHandle(h_session);
                out_error = "Failed to read redirect Location header";
                return false;
            }
            while (!loc_w.empty() && loc_w.back() == L'\0') {
                loc_w.pop_back();
            }

            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);

            const std::string next_url = resolve_redirect_url(current_url, wide_to_utf8(loc_w));
            if (!is_trusted_github_asset_url(next_url)) {
                out_error = "Redirected to untrusted update host";
                return false;
            }
            current_url = next_url;
            continue;
        }

        if (status_code < 200 || status_code >= 300) {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "GitHub returned HTTP " + std::to_string(status_code);
            return false;
        }

        if (out_body) {
            out_body->clear();
        }

        std::ofstream ofs;
        bool file_opened = false;
        if (out_file) {
            std::error_code ec;
            if (out_file->has_parent_path()) {
                std::filesystem::create_directories(out_file->parent_path(), ec);
            }
            ofs.open(*out_file, std::ios::binary | std::ios::trunc);
            if (!ofs.is_open()) {
                WinHttpCloseHandle(h_req);
                WinHttpCloseHandle(h_conn);
                WinHttpCloseHandle(h_session);
                out_error = "Unable to write downloaded file";
                return false;
            }
            file_opened = true;
        }

        auto fail_transfer = [&](const std::string& msg) -> bool {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            if (file_opened) {
                ofs.close();
                std::error_code rm_ec;
                std::filesystem::remove(*out_file, rm_ec);
            }
            if (out_body) {
                out_body->clear();
            }
            out_error = msg;
            return false;
        };

        std::vector<char> buf(65536);
        DWORD avail = 0;
        for (;;) {
            if (!WinHttpQueryDataAvailable(h_req, &avail)) {
                return fail_transfer("Network read failed while querying response data");
            }
            if (avail == 0) {
                break;
            }
            DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
            DWORD read = 0;
            if (!WinHttpReadData(h_req, buf.data(), to_read, &read)) {
                return fail_transfer("Network read failed while reading response data");
            }
            if (read == 0) {
                break;
            }
            if (out_body) {
                if (out_body->size() + static_cast<size_t>(read) > kMaxInMemoryResponseBytes) {
                    return fail_transfer("Response exceeded 16 MB in-memory size limit");
                }
                out_body->append(buf.data(), read);
            }
            if (out_file) {
                ofs.write(buf.data(), static_cast<std::streamsize>(read));
                if (!ofs.good()) {
                    return fail_transfer("Disk write failed while downloading update");
                }
            }
        }

        if (out_file) {
            ofs.flush();
            if (!ofs.good()) {
                return fail_transfer("Disk write failed while downloading update");
            }
            ofs.close();
        }

        WinHttpCloseHandle(h_req);
        WinHttpCloseHandle(h_conn);
        WinHttpCloseHandle(h_session);
        return true;
    }

    out_error = "Too many HTTP redirects";
    return false;
}

std::filesystem::path current_exe_dir() {
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(std::wstring(buf, len)).parent_path();
}

std::wstring normalize_dir_for_compare(const std::filesystem::path& p) {
    if (p.empty()) {
        return {};
    }
    std::wstring s = p.lexically_normal().wstring();
    for (wchar_t& ch : s) {
        if (ch == L'/') {
            ch = L'\\';
        } else {
            ch = static_cast<wchar_t>(std::towlower(ch));
        }
    }
    while (s.size() > 1 && s.back() == L'\\') {
        if (s.size() == 3 && s[1] == L':') {
            break;
        }
        s.pop_back();
    }
    return s;
}

bool query_reg_string(HKEY hk, const wchar_t* value_name, std::wstring& out_value) {
    out_value.clear();
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(hk, value_name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ) ||
        bytes < sizeof(wchar_t)) {
        return false;
    }
    std::wstring buf(bytes / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(hk, value_name, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &bytes) != ERROR_SUCCESS) {
        return false;
    }
    while (!buf.empty() && buf.back() == L'\0') {
        buf.pop_back();
    }
    out_value = std::move(buf);
    return !out_value.empty();
}

bool is_inno_setup_installed_at(const std::filesystem::path& exe_dir) {
    const wchar_t* keys[] = {
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{8D6B4F43-2E68-4A9E-B1F2-5C8C7F9C1021}_is1",
    };
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        for (const wchar_t* sub : keys) {
            HKEY hk = nullptr;
            if (RegOpenKeyExW(root, sub, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
                std::wstring reg_loc;
                bool matched = false;
                if (query_reg_string(hk, L"InstallLocation", reg_loc) &&
                    is_inno_install_dir_match(reg_loc, exe_dir)) {
                    matched = true;
                } else if (query_reg_string(hk, L"Inno Setup: App Path", reg_loc) &&
                           is_inno_install_dir_match(reg_loc, exe_dir)) {
                    matched = true;
                }
                RegCloseKey(hk);
                if (matched) {
                    return true;
                }
            }
        }
    }
    return false;
}

std::wstring quote_win32_arg(const std::wstring& arg) {
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            out.push_back(c);
            backslashes = 0;
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::vector<wchar_t> build_child_env_block(const std::vector<std::pair<std::wstring, std::wstring>>& overrides) {
    std::vector<std::wstring> drive_entries;
    std::vector<std::pair<std::wstring, std::wstring>> vars;

    auto is_override = [&](const std::wstring& name) {
        for (const auto& ov : overrides) {
            if (CompareStringOrdinal(name.c_str(), -1, ov.first.c_str(), -1, TRUE) == CSTR_EQUAL) {
                return true;
            }
        }
        return false;
    };

    if (LPWCH raw = GetEnvironmentStringsW()) {
        for (const wchar_t* cur = raw; *cur != L'\0'; ) {
            const size_t len = wcslen(cur);
            std::wstring entry(cur, len);
            cur += len + 1;
            if (!entry.empty() && entry[0] == L'=') {
                drive_entries.push_back(std::move(entry));
                continue;
            }
            const size_t eq = entry.find(L'=');
            if (eq == std::wstring::npos || eq == 0) {
                continue;
            }
            std::wstring key = entry.substr(0, eq);
            std::wstring val = entry.substr(eq + 1);
            if (!is_override(key)) {
                vars.emplace_back(std::move(key), std::move(val));
            }
        }
        FreeEnvironmentStringsW(raw);
    }

    for (const auto& ov : overrides) {
        vars.push_back(ov);
    }

    std::sort(vars.begin(), vars.end(), [](const auto& a, const auto& b) {
        return CompareStringOrdinal(a.first.c_str(), -1, b.first.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });

    std::vector<wchar_t> block;
    for (const auto& de : drive_entries) {
        block.insert(block.end(), de.begin(), de.end());
        block.push_back(L'\0');
    }
    for (const auto& kv : vars) {
        block.insert(block.end(), kv.first.begin(), kv.first.end());
        block.push_back(L'=');
        block.insert(block.end(), kv.second.begin(), kv.second.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}
#endif

} // namespace

SemVer parse_semver(const std::string& raw) {
    std::string s = trim_ascii(raw);
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) {
        s.erase(s.begin());
    }
    const size_t dash = s.find_first_of("-+");
    if (dash != std::string::npos) {
        s = s.substr(0, dash);
    }

    int parts[3] = {0, 0, 0};
    int idx = 0;
    size_t pos = 0;
    while (pos < s.size() && idx < 3) {
        const size_t dot = s.find('.', pos);
        const std::string seg = (dot == std::string::npos) ? s.substr(pos) : s.substr(pos, dot - pos);
        if (seg.empty()) {
            return SemVer{};
        }
        for (char c : seg) {
            if (c < '0' || c > '9') {
                return SemVer{};
            }
        }
        try {
            parts[idx] = std::stoi(seg);
        } catch (...) {
            return SemVer{};
        }
        ++idx;
        if (dot == std::string::npos) {
            pos = s.size();
            break;
        }
        pos = dot + 1;
    }

    if (idx < 2 || pos < s.size()) {
        return SemVer{};
    }
    return SemVer{parts[0], parts[1], parts[2], true};
}

int compare_semver(const SemVer& a, const SemVer& b) {
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;
    return 0;
}

bool is_trusted_github_asset_url(const std::string& url) {
    const std::string trimmed = trim_ascii(url);
    if (trimmed.empty() || has_disallowed_url_chars(trimmed)) {
        return false;
    }
    const std::string low = to_lower_ascii(trimmed);
    if (low.compare(0, 8, "https://") != 0) {
        return false;
    }
    const size_t host_start = 8;
    const size_t delim = low.find_first_of("/?#", host_start);
    const std::string authority = (delim == std::string::npos)
        ? low.substr(host_start)
        : low.substr(host_start, delim - host_start);
    if (authority.empty() || authority.find('@') != std::string::npos) {
        return false;
    }

    std::string host = authority;
    const size_t colon = authority.find(':');
    if (colon != std::string::npos) {
        if (authority.substr(colon) != ":443") {
            return false;
        }
        host = authority.substr(0, colon);
    }

    if (delim == std::string::npos || low[delim] != '/') {
        return false;
    }
    const size_t path_end = low.find_first_of("?#", delim);
    const std::string path_only = (path_end == std::string::npos)
        ? low.substr(delim)
        : low.substr(delim, path_end - delim);
    if (has_dot_dot_segment(path_only)) {
        return false;
    }

    if (host == "objects.githubusercontent.com" ||
        host == "release-assets.githubusercontent.com") {
        return path_only.size() > 1;
    }
    if (host == "github.com") {
        constexpr std::string_view kRepoPrefix = "/tylerbarna/open-framegen/";
        return path_only.compare(0, kRepoPrefix.size(), kRepoPrefix) == 0;
    }
    if (host == "api.github.com") {
        constexpr std::string_view kApiExact = "/repos/tylerbarna/open-framegen";
        constexpr std::string_view kApiPrefix = "/repos/tylerbarna/open-framegen/";
        return path_only == kApiExact ||
               path_only.compare(0, kApiPrefix.size(), kApiPrefix) == 0;
    }
    return false;
}

bool is_trusted_release_page_url(const std::string& url) {
    const std::string trimmed = trim_ascii(url);
    if (trimmed.empty() || has_disallowed_url_chars(trimmed)) {
        return false;
    }
    const std::string low = to_lower_ascii(trimmed);
    const std::string prefix = "https://github.com/tylerbarna/open-framegen";
    if (low.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    if (low.size() == prefix.size()) {
        return true;
    }
    const char next = low[prefix.size()];
    if (next != '/' && next != '?' && next != '#') {
        return false;
    }
    const size_t path_start = 18; // strlen("https://github.com")
    const size_t path_end = low.find_first_of("?#", path_start);
    const std::string path_only = (path_end == std::string::npos)
        ? low.substr(path_start)
        : low.substr(path_start, path_end - path_start);
    return !has_dot_dot_segment(path_only);
}

std::string sanitize_release_page_url(const std::string& url) {
    const std::string trimmed = trim_ascii(url);
    if (is_trusted_release_page_url(trimmed)) {
        return trimmed;
    }
    return kDefaultReleasesUrl;
}

std::string resolve_redirect_url(const std::string& base_url, const std::string& location) {
    const std::string loc = trim_ascii(location);
    if (loc.empty() || has_disallowed_url_chars(loc)) {
        return {};
    }
    const std::string loc_low = to_lower_ascii(loc);
    if (loc_low.compare(0, 8, "https://") == 0 || loc_low.compare(0, 7, "http://") == 0) {
        return loc;
    }
    if (loc.compare(0, 2, "//") == 0) {
        return "https:" + loc;
    }
    if (loc[0] == '/') {
        const std::string base = trim_ascii(base_url);
        const std::string base_low = to_lower_ascii(base);
        if (base_low.compare(0, 8, "https://") != 0) {
            return {};
        }
        const size_t delim = base.find_first_of("/?#", 8);
        const std::string origin = (delim == std::string::npos) ? base : base.substr(0, delim);
        return origin + loc;
    }
    return {};
}

bool paths_match_normalized(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) {
        return false;
    }
    std::error_code ec1;
    std::error_code ec2;
    std::error_code ec3;
    if (std::filesystem::exists(a, ec1) && std::filesystem::exists(b, ec2) &&
        std::filesystem::equivalent(a, b, ec3) && !ec3) {
        return true;
    }
#ifdef _WIN32
    const std::wstring na = normalize_dir_for_compare(a);
    const std::wstring nb = normalize_dir_for_compare(b);
    return !na.empty() && na == nb;
#else
    return a.lexically_normal() == b.lexically_normal();
#endif
}

#ifdef _WIN32
bool is_inno_install_dir_match(const std::wstring& reg_install_location, const std::filesystem::path& exe_dir) {
    size_t a = 0;
    while (a < reg_install_location.size() &&
           (std::iswspace(reg_install_location[a]) || reg_install_location[a] == L'"')) {
        ++a;
    }
    size_t b = reg_install_location.size();
    while (b > a &&
           (std::iswspace(reg_install_location[b - 1]) || reg_install_location[b - 1] == L'"')) {
        --b;
    }
    if (a >= b) {
        return false;
    }
    return paths_match_normalized(std::filesystem::path(reg_install_location.substr(a, b - a)), exe_dir);
}

std::string build_update_helper_script(
    bool using_installer,
    bool relaunch_gui,
    bool unattended,
    bool relaunch_minimized) {
    const std::string gui_args = relaunch_minimized ? " -ArgumentList '--minimized'" : "";
    std::ostringstream ps;
    ps << "param(\n"
       << "  [int]$CallerPid = $(if ($env:OFG_UPDATE_CALLER_PID) { [int]$env:OFG_UPDATE_CALLER_PID } else { 0 }),\n"
       << "  [string]$AssetPath = $env:OFG_UPDATE_ASSET_PATH,\n"
       << "  [string]$InstallDir = $env:OFG_UPDATE_INSTALL_DIR,\n"
       << "  [string]$StageDir = $env:OFG_UPDATE_STAGE_DIR\n"
       << ")\n"
       << "$ErrorActionPreference = 'Stop'\n"
       << "if ([string]::IsNullOrWhiteSpace($AssetPath) -or [string]::IsNullOrWhiteSpace($InstallDir) -or [string]::IsNullOrWhiteSpace($StageDir)) {\n"
       << "  throw 'Missing required update parameters.'\n"
       << "}\n"
       << "$logFile = Join-Path $StageDir 'update.log'\n"
       << "function Write-UpdateLog([string]$msg) {\n"
       << "  try { Add-Content -LiteralPath $logFile -Value (\"[$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')] $msg\") -Encoding UTF8 } catch {}\n"
       << "}\n"
       << "$backup = Join-Path $StageDir 'backup'\n"
       << "$added = @()\n"
       << "$copying = $false\n"
       << "try {\n"
       << "  if ($CallerPid -gt 0) {\n"
       << "    try { Wait-Process -Id $CallerPid -Timeout 15 -ErrorAction SilentlyContinue } catch {}\n"
       << "  }\n"
       << "  Start-Sleep -Milliseconds 300\n";

    if (using_installer) {
        ps << "  $pkg = $AssetPath\n"
           << "  $dst = $InstallDir\n"
           << "  Write-UpdateLog \"Running installer: $pkg\"\n"
           << "  $proc = Start-Process -FilePath $pkg -ArgumentList "
           << (unattended ? "@('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/CLOSEAPPLICATIONS')"
                          : "@('/SILENT','/CLOSEAPPLICATIONS')")
           << " -Wait -PassThru\n"
           << "  if ($null -eq $proc -or $proc.ExitCode -ne 0) {\n"
           << "    $code = if ($proc) { $proc.ExitCode } else { -1 }\n"
           << "    throw \"Installer exited with code $code.\"\n"
           << "  }\n"
           << "  Remove-Item -LiteralPath $pkg -Force -ErrorAction SilentlyContinue\n"
           << "  Write-UpdateLog 'Installer completed successfully.'\n";
        if (relaunch_gui) {
            ps << "  $appDir = $dst\n"
               << "  foreach ($rk in @('HKCU:\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{8D6B4F43-2E68-4A9E-B1F2-5C8C7F9C1021}_is1','HKLM:\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{8D6B4F43-2E68-4A9E-B1F2-5C8C7F9C1021}_is1')) {\n"
               << "    if (Test-Path -LiteralPath $rk) {\n"
               << "      $loc = (Get-ItemProperty -LiteralPath $rk -ErrorAction SilentlyContinue).InstallLocation\n"
               << "      if ($loc) { $appDir = $loc.TrimEnd('\\'); break }\n"
               << "    }\n"
               << "  }\n"
               << "  $gui = Join-Path $appDir 'OpenFrameGen.exe'\n"
               << "  if ((Test-Path -LiteralPath $gui) -and -not (Get-Process -Name 'OpenFrameGen' -ErrorAction SilentlyContinue)) {\n"
               << "    Start-Process -FilePath $gui -WorkingDirectory $appDir" << gui_args << "\n"
               << "  }\n";
        }
    } else {
        ps << "  $pkg = $AssetPath\n"
           << "  $ext = Join-Path $StageDir 'extracted'\n"
           << "  $dst = $InstallDir\n"
           << "  Write-UpdateLog \"Applying portable ZIP update to $dst\"\n"
           << "  foreach ($pn in @('OpenFrameGen', 'open-framegen', 'ofg-bench')) {\n"
           << "    $procs = @(Get-Process -Name $pn -ErrorAction SilentlyContinue)\n"
           << "    if ($procs.Count -gt 0) {\n"
           << "      $procs | Stop-Process -Force -ErrorAction SilentlyContinue\n"
           << "      $procs | Wait-Process -Timeout 5 -ErrorAction SilentlyContinue\n"
           << "    }\n"
           << "  }\n"
           << "  Start-Sleep -Milliseconds 300\n"
           << "  if (Test-Path -LiteralPath $ext) { Remove-Item -LiteralPath $ext -Recurse -Force }\n"
           // Not Expand-Archive: started from PowerShell 7, this script would find version 7's
           // module first, which does not work in Windows PowerShell 5.1.
           << "  Add-Type -AssemblyName System.IO.Compression.FileSystem\n"
           << "  [System.IO.Compression.ZipFile]::ExtractToDirectory($pkg, $ext)\n"
           << "  if (Test-Path -LiteralPath $backup) { Remove-Item -LiteralPath $backup -Recurse -Force }\n"
           << "  New-Item -ItemType Directory -Path $backup -Force | Out-Null\n"
           << "  $root = (Get-Item -LiteralPath $ext).FullName.TrimEnd('\\')\n"
           << "  foreach ($f in @(Get-ChildItem -LiteralPath $ext -Recurse -Force | Where-Object { -not $_.PSIsContainer })) {\n"
           << "    $rel = $f.FullName.Substring($root.Length + 1)\n"
           << "    $old = Join-Path $dst $rel\n"
           << "    if (Test-Path -LiteralPath $old) {\n"
           << "      $keep = Join-Path $backup $rel\n"
           << "      [void][System.IO.Directory]::CreateDirectory([System.IO.Path]::GetDirectoryName($keep))\n"
           << "      Copy-Item -LiteralPath $old -Destination $keep -Force\n"
           << "    } else { $added += $old }\n"
           << "  }\n"
           << "  $copying = $true\n"
           << "  Get-ChildItem -LiteralPath $ext -Force | ForEach-Object {\n"
           << "    Copy-Item -LiteralPath $_.FullName -Destination $dst -Recurse -Force\n"
           << "  }\n"
           << "  $copying = $false\n"
           << "  Remove-Item -LiteralPath $backup -Recurse -Force -ErrorAction SilentlyContinue\n"
           << "  Remove-Item -LiteralPath $ext -Recurse -Force -ErrorAction SilentlyContinue\n"
           << "  Remove-Item -LiteralPath $pkg -Force -ErrorAction SilentlyContinue\n"
           << "  Write-UpdateLog 'Portable update completed successfully.'\n";
        if (relaunch_gui) {
            ps << "  $gui = Join-Path $dst 'OpenFrameGen.exe'\n"
               << "  if (Test-Path -LiteralPath $gui) {\n"
               << "    Start-Process -FilePath $gui -WorkingDirectory $dst" << gui_args << "\n"
               << "  }\n";
        }
    }

    ps << "} catch {\n"
       << "  $errMsg = $_.Exception.Message\n"
       << "  Write-UpdateLog \"Update failed: $errMsg\"\n"
       << "  [Console]::Error.WriteLine(\"OpenFrameGen update failed: $errMsg\")\n"
       // Put the previous version back, file by file: one locked file must not stop the rest.
       << "  if ($copying) {\n"
       << "    $broot = (Get-Item -LiteralPath $backup).FullName.TrimEnd('\\')\n"
       << "    foreach ($f in @(Get-ChildItem -LiteralPath $backup -Recurse -Force | Where-Object { -not $_.PSIsContainer })) {\n"
       << "      $rel = $f.FullName.Substring($broot.Length + 1)\n"
       << "      try { Copy-Item -LiteralPath $f.FullName -Destination (Join-Path $InstallDir $rel) -Force } catch { Write-UpdateLog \"Could not restore ${rel}: $($_.Exception.Message)\" }\n"
       << "    }\n"
       << "    foreach ($n in $added) { Remove-Item -LiteralPath $n -Force -ErrorAction SilentlyContinue }\n"
       << "    Write-UpdateLog 'Restored the previous version.'\n"
       << "  }\n";
    if (relaunch_gui) {
        ps << "  try {\n"
           << "    $gui = Join-Path $InstallDir 'OpenFrameGen.exe'\n"
           << "    if ((Test-Path -LiteralPath $gui) -and -not (Get-Process -Name 'OpenFrameGen' -ErrorAction SilentlyContinue)) {\n"
           << "      Start-Process -FilePath $gui -WorkingDirectory $InstallDir" << gui_args << "\n"
           << "    }\n"
           << "  } catch {}\n";
    }
    if (relaunch_gui && !unattended) {
        ps << "  try {\n"
           << "    Add-Type -AssemblyName System.Windows.Forms -ErrorAction Stop\n"
           << "    [void][System.Windows.Forms.MessageBox]::Show(\n"
           << "      \"OpenFrameGen could not complete the update:`n`n$errMsg`n`nDetails logged to: $logFile\",\n"
           << "      'OpenFrameGen Update Failed',\n"
           << "      [System.Windows.Forms.MessageBoxButtons]::OK,\n"
           << "      [System.Windows.Forms.MessageBoxIcon]::Error\n"
           << "    )\n"
           << "  } catch {}\n";
    }
    ps << "  exit 1\n"
       << "}\n";

    return ps.str();
}

std::wstring build_powershell_file_command_line(
    const std::filesystem::path& ps_exe,
    const std::filesystem::path& script_path) {
    return quote_win32_arg(ps_exe.wstring()) +
           L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File " +
           quote_win32_arg(script_path.wstring());
}
#endif

namespace {

bool ends_with_ascii(const std::string& s, const char* suf) {
    const size_t slen = std::strlen(suf);
    return s.size() >= slen && s.compare(s.size() - slen, slen, suf) == 0;
}

} // namespace

bool can_self_update(const UpdateCheckResult& info) {
    return info.success && info.update_available && !info.sha256_url.empty() &&
           (!info.installer_url.empty() || !info.zip_url.empty());
}

AutoUpdateAction decide_auto_update(
    const UpdateCheckResult& info,
    bool auto_install,
    const std::string& last_attempted_version,
    const std::string& last_notified_version) {
    if (!info.success || !info.update_available || info.latest_version.empty()) {
        return AutoUpdateAction::None;
    }
    if (auto_install && can_self_update(info) && info.latest_version != last_attempted_version) {
        return AutoUpdateAction::Install;
    }
    return info.latest_version != last_notified_version ? AutoUpdateAction::Notify : AutoUpdateAction::None;
}

bool parse_github_release_json(
    const std::string& json,
    const std::string& current_version,
    UpdateCheckResult& out_result) {
    out_result = UpdateCheckResult{};
    out_result.current_version = current_version;

    if (extract_json_bool(json, "draft", false)) {
        out_result.error = "Latest release is still a draft";
        return false;
    }
    if (extract_json_bool(json, "prerelease", false)) {
        out_result.error = "Latest release is marked as a prerelease";
        return false;
    }

    const std::string tag = extract_json_string(json, "tag_name");
    if (tag.empty()) {
        out_result.error = "Release metadata missing tag_name";
        return false;
    }
    const SemVer cur = parse_semver(current_version);
    const SemVer lat = parse_semver(tag);
    if (!cur.valid || !lat.valid) {
        out_result.error = "Unable to parse release version: " + tag;
        return false;
    }

    out_result.latest_version = std::to_string(lat.major) + "." + std::to_string(lat.minor) + "." + std::to_string(lat.patch);
    out_result.release_url = sanitize_release_page_url(extract_json_string(json, "html_url", kDefaultReleasesUrl));
    out_result.release_notes = extract_json_string(json, "body");
    out_result.update_available = (compare_semver(cur, lat) < 0);

    std::string fallback_sha256_url;
    std::string mac_primary_sha_url;
    std::string mac_universal_sha_url;
    bool mac_using_universal = false;
    (void)mac_primary_sha_url;
    (void)mac_universal_sha_url;
    (void)mac_using_universal;
    for (const auto& asset : extract_json_object_array(json, "assets")) {
        const std::string raw_name = extract_json_string(asset, "name");
        if (raw_name.empty() ||
            raw_name == "." ||
            raw_name == ".." ||
            raw_name.find('/') != std::string::npos ||
            raw_name.find('\\') != std::string::npos) {
            continue;
        }
        const std::string dl = extract_json_string(asset, "browser_download_url");
        if (!is_trusted_github_asset_url(dl)) {
            continue;
        }
        const std::string low = to_lower_ascii(raw_name);
#ifdef _WIN32
        if (ends_with_ascii(low, "setup.exe")) {
            out_result.installer_name = raw_name;
            out_result.installer_url = dl;
        } else if (ends_with_ascii(low, "-win64.zip")) {
            out_result.zip_name = raw_name;
            out_result.zip_url = dl;
        } else if (ends_with_ascii(low, "-win64-sha256.txt")) {
            out_result.sha256_url = dl;
        } else if (ends_with_ascii(low, "sha256.txt") || low == "sha256sums.txt") {
            fallback_sha256_url = dl;
        }
#elif defined(__APPLE__)
#if defined(__aarch64__) || defined(__arm64__)
        constexpr const char* kPrimaryPkg = "-macos-arm64.tar.gz";
        constexpr const char* kPrimarySha = "-macos-arm64-sha256.txt";
#else
        constexpr const char* kPrimaryPkg = "-macos-x86_64.tar.gz";
        constexpr const char* kPrimarySha = "-macos-x86_64-sha256.txt";
#endif
        if (ends_with_ascii(low, kPrimaryPkg)) {
            out_result.zip_name = raw_name;
            out_result.zip_url = dl;
            mac_using_universal = false;
        } else if (out_result.zip_url.empty() && ends_with_ascii(low, "-macos-universal.tar.gz")) {
            out_result.zip_name = raw_name;
            out_result.zip_url = dl;
            mac_using_universal = true;
        } else if (ends_with_ascii(low, kPrimarySha)) {
            mac_primary_sha_url = dl;
        } else if (ends_with_ascii(low, "-macos-universal-sha256.txt")) {
            mac_universal_sha_url = dl;
        } else if (ends_with_ascii(low, "sha256.txt") || low == "sha256sums.txt") {
            fallback_sha256_url = dl;
        }
#else
#if defined(__aarch64__) || defined(__arm64__)
        constexpr const char* kPrimaryPkg = "-linux-aarch64.tar.gz";
        constexpr const char* kPrimarySha = "-linux-aarch64-sha256.txt";
#else
        constexpr const char* kPrimaryPkg = "-linux-x86_64.tar.gz";
        constexpr const char* kPrimarySha = "-linux-x86_64-sha256.txt";
#endif
        if (ends_with_ascii(low, kPrimaryPkg)) {
            out_result.zip_name = raw_name;
            out_result.zip_url = dl;
        } else if (ends_with_ascii(low, kPrimarySha)) {
            out_result.sha256_url = dl;
        } else if (ends_with_ascii(low, "sha256.txt") || low == "sha256sums.txt") {
            fallback_sha256_url = dl;
        }
#endif
    }
#ifdef __APPLE__
    out_result.sha256_url = mac_using_universal
        ? (!mac_universal_sha_url.empty() ? mac_universal_sha_url : mac_primary_sha_url)
        : (!mac_primary_sha_url.empty() ? mac_primary_sha_url : mac_universal_sha_url);
#endif
    if (out_result.sha256_url.empty()) {
        out_result.sha256_url = fallback_sha256_url;
    }

    out_result.success = true;
    return true;
}

std::string parse_sha256_manifest(const std::string& manifest_text, const std::string& filename) {
    const std::string target_l = to_lower_ascii(trim_ascii(filename));
    std::istringstream iss(manifest_text);
    std::string line;
    while (std::getline(iss, line)) {
        line = trim_ascii(line);
        if (line.empty()) continue;
        size_t sp = line.find_first_of(" \t");
        if (sp == std::string::npos || sp != 64) continue;
        std::string hash = to_lower_ascii(line.substr(0, 64));
        bool hex_ok = true;
        for (char c : hash) {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                hex_ok = false;
                break;
            }
        }
        if (!hex_ok) continue;

        std::string rest = trim_ascii(line.substr(sp));
        if (!rest.empty() && rest[0] == '*') {
            rest.erase(rest.begin());
        }
        const std::string base = to_lower_ascii(std::filesystem::path(rest).filename().string());
        if (base == target_l) {
            return hash;
        }
    }
    return {};
}

bool compute_file_sha256_hex(const std::filesystem::path& file_path, std::string& out_hex, std::string& out_error) {
    std::ifstream ifs(file_path, std::ios::binary);
    if (!ifs.is_open()) {
        out_error = "Failed to open file for SHA-256 verification";
        return false;
    }

#ifdef _WIN32
    BCRYPT_ALG_HANDLE h_alg = nullptr;
    BCRYPT_HASH_HANDLE h_hash = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&h_alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (st < 0 || !h_alg) {
        out_error = "BCryptOpenAlgorithmProvider(SHA256) failed";
        return false;
    }

    DWORD hash_obj_sz = 0;
    DWORD res_sz = 0;
    st = BCryptGetProperty(h_alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hash_obj_sz), sizeof(hash_obj_sz), &res_sz, 0);
    if (st < 0 || hash_obj_sz == 0) {
        BCryptCloseAlgorithmProvider(h_alg, 0);
        out_error = "BCryptGetProperty(OBJECT_LENGTH) failed";
        return false;
    }

    std::vector<UCHAR> hash_obj(hash_obj_sz);
    st = BCryptCreateHash(h_alg, &h_hash, hash_obj.data(), hash_obj_sz, nullptr, 0, 0);
    if (st < 0 || !h_hash) {
        BCryptCloseAlgorithmProvider(h_alg, 0);
        out_error = "BCryptCreateHash failed";
        return false;
    }

    std::vector<char> buf(65536);
    while (ifs) {
        ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = ifs.gcount();
        if (got > 0) {
            st = BCryptHashData(h_hash, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(got), 0);
            if (st < 0) {
                BCryptDestroyHash(h_hash);
                BCryptCloseAlgorithmProvider(h_alg, 0);
                out_error = "BCryptHashData failed";
                return false;
            }
        }
    }

    UCHAR digest[32]{};
    st = BCryptFinishHash(h_hash, digest, sizeof(digest), 0);
    BCryptDestroyHash(h_hash);
    BCryptCloseAlgorithmProvider(h_alg, 0);
    if (st < 0) {
        out_error = "BCryptFinishHash failed";
        return false;
    }

    out_hex.clear();
    out_hex.reserve(64);
    for (UCHAR b : digest) {
        char hx[3]{};
        std::snprintf(hx, sizeof(hx), "%02x", static_cast<unsigned int>(b));
        out_hex += hx;
    }
    return true;
#else
    static constexpr uint32_t kRoundK[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    auto rotr = [](uint32_t x, uint32_t n) -> uint32_t { return (x >> n) | (x << (32u - n)); };
    std::array<uint32_t, 8> state = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    auto transform = [&](const uint8_t blk[64]) {
        uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(blk[i * 4 + 0]) << 24) |
                   (static_cast<uint32_t>(blk[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(blk[i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(blk[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7u) ^ rotr(w[i - 15], 18u) ^ (w[i - 15] >> 3u);
            const uint32_t s1 = rotr(w[i - 2], 17u) ^ rotr(w[i - 2], 19u) ^ (w[i - 2] >> 10u);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6u) ^ rotr(e, 11u) ^ rotr(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + S1 + ch + kRoundK[i] + w[i];
            const uint32_t S0 = rotr(a, 2u) ^ rotr(a, 13u) ^ rotr(a, 22u);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = S0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    };

    uint8_t block[64]{};
    size_t block_len = 0;
    uint64_t total_bits = 0;
    std::vector<uint8_t> io_buf(65536);
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(io_buf.data()), static_cast<std::streamsize>(io_buf.size()));
        const std::streamsize got = ifs.gcount();
        for (std::streamsize i = 0; i < got; ++i) {
            block[block_len++] = io_buf[static_cast<size_t>(i)];
            total_bits += 8ULL;
            if (block_len == 64) {
                transform(block);
                block_len = 0;
            }
        }
    }
    if (ifs.bad()) {
        out_error = "Failed while reading file for SHA-256 verification";
        return false;
    }

    block[block_len++] = 0x80u;
    if (block_len > 56) {
        while (block_len < 64) block[block_len++] = 0u;
        transform(block);
        block_len = 0;
    }
    while (block_len < 56) block[block_len++] = 0u;
    for (int i = 7; i >= 0; --i) {
        block[56 + (7 - i)] = static_cast<uint8_t>((total_bits >> (i * 8)) & 0xFFu);
    }
    transform(block);

    out_hex.clear();
    out_hex.reserve(64);
    for (uint32_t word : state) {
        char hx[9]{};
        std::snprintf(hx, sizeof(hx), "%08x", word);
        out_hex += hx;
    }
    return true;
#endif
}

#ifdef _WIN32
UpdateCheckResult check_for_updates(const std::string& current_version) {
    UpdateCheckResult res{};
    res.current_version = current_version;

    std::string body;
    std::string err;
    DWORD status = 0;
    const std::string ua = "OpenFrameGen/" + current_version;
    if (!http_get_to_string_or_file(
            "https://api.github.com/repos/tylerbarna/open-framegen/releases/latest",
            "application/vnd.github+json",
            ua,
            &body,
            nullptr,
            err,
            &status)) {
        if (status == 404) {
            res.error = "No published GitHub releases found yet.";
        } else {
            res.error = err;
        }
        return res;
    }

    if (!parse_github_release_json(body, current_version, res)) {
        return res;
    }
    return res;
}

UpdateApplyResult download_and_apply_update(
    const UpdateCheckResult& info,
    bool relaunch_gui,
    const UnattendedUpdate& unattended) {
    UpdateApplyResult out{};
    if (!info.success || !info.update_available) {
        out.error = "No newer release is available.";
        return out;
    }

    const std::filesystem::path install_dir = current_exe_dir();
    const bool prefer_installer = is_inno_setup_installed_at(install_dir) && !info.installer_url.empty();
    const std::string asset_url = prefer_installer
        ? info.installer_url
        : (!info.zip_url.empty() ? info.zip_url : info.installer_url);
    const std::string asset_name = prefer_installer
        ? info.installer_name
        : (!info.zip_name.empty() ? info.zip_name : info.installer_name);
    const bool using_installer = (!asset_url.empty() && asset_url == info.installer_url);

    if (asset_url.empty() || asset_name.empty()) {
        out.error = "Release does not contain a downloadable Windows asset.";
        return out;
    }
    if (info.sha256_url.empty()) {
        out.error = "Release is missing a SHA-256 manifest; refusing unverified download.";
        return out;
    }

    wchar_t tmp_buf[MAX_PATH]{};
    const DWORD tmp_len = GetTempPathW(MAX_PATH, tmp_buf);
    if (tmp_len == 0 || tmp_len >= MAX_PATH) {
        out.error = "Unable to resolve a valid temporary directory for update staging.";
        return out;
    }
    const std::filesystem::path stage_dir = std::filesystem::path(std::wstring(tmp_buf, tmp_len)) / L"OpenFrameGen-Update";
    std::error_code ec;
    std::filesystem::create_directories(stage_dir, ec);
    if (!std::filesystem::is_directory(stage_dir, ec)) {
        out.error = "Unable to create update staging directory.";
        return out;
    }

    const std::string ua = "OpenFrameGen/" + info.current_version;
    std::string manifest_txt;
    std::string err;
    if (!http_get_to_string_or_file(info.sha256_url, "text/plain", ua, &manifest_txt, nullptr, err)) {
        out.error = "Failed to download SHA-256 manifest: " + err;
        return out;
    }
    const std::string expected_sha = parse_sha256_manifest(manifest_txt, asset_name);
    if (expected_sha.empty()) {
        out.error = "SHA-256 manifest does not contain an entry for " + asset_name;
        return out;
    }

    const std::string safe_name = std::filesystem::path(utf8_to_wide(asset_name)).filename().string();
    if (safe_name.empty() || safe_name == "." || safe_name == "..") {
        out.error = "Invalid release asset filename.";
        return out;
    }
    const std::filesystem::path asset_path = stage_dir / utf8_to_wide(safe_name);
    if (!http_get_to_string_or_file(asset_url, "application/octet-stream", ua, nullptr, &asset_path, err)) {
        out.error = "Failed to download " + asset_name + ": " + err;
        return out;
    }

    std::string actual_sha;
    if (!compute_file_sha256_hex(asset_path, actual_sha, err)) {
        std::filesystem::remove(asset_path, ec);
        out.error = err;
        return out;
    }
    if (actual_sha != expected_sha) {
        std::filesystem::remove(asset_path, ec);
        out.error = "SHA-256 verification failed for " + asset_name;
        return out;
    }

    const std::filesystem::path script_path = stage_dir / L"apply_update.ps1";
    const DWORD pid = GetCurrentProcessId();
    {
        std::ofstream ps(script_path, std::ios::binary | std::ios::trunc);
        if (!ps.is_open()) {
            out.error = "Failed to write update helper script.";
            return out;
        }
        // Write UTF-8 BOM so Windows PowerShell 5.1 parses non-ASCII user paths accurately.
        static constexpr char kUtf8Bom[3] = {'\xEF', '\xBB', '\xBF'};
        ps.write(kUtf8Bom, 3);
        const std::string script = build_update_helper_script(
            using_installer, relaunch_gui, unattended.enabled, unattended.relaunch_minimized);
        ps.write(script.data(), static_cast<std::streamsize>(script.size()));
        if (!ps.good()) {
            out.error = "Failed to write update helper script.";
            return out;
        }
    }

    wchar_t sys_dir[MAX_PATH]{};
    const UINT sys_len = GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (sys_len == 0 || sys_len >= MAX_PATH) {
        out.error = "Unable to resolve Windows System32 directory.";
        return out;
    }
    const std::filesystem::path ps_exe =
        std::filesystem::path(std::wstring(sys_dir, sys_len)) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";

    std::wstring cmd_line = build_powershell_file_command_line(ps_exe, script_path);
    std::vector<wchar_t> env_block = build_child_env_block({
        {L"OFG_UPDATE_CALLER_PID", std::to_wstring(pid)},
        {L"OFG_UPDATE_ASSET_PATH", asset_path.wstring()},
        {L"OFG_UPDATE_INSTALL_DIR", install_dir.wstring()},
        {L"OFG_UPDATE_STAGE_DIR", stage_dir.wstring()},
    });

    if (unattended.ready && !unattended.ready()) {
        std::filesystem::remove(asset_path, ec);
        out.deferred = true;
        return out;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(
            ps_exe.c_str(),
            cmd_line.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
            env_block.data(),
            stage_dir.c_str(),
            &si,
            &pi)) {
        out.error = "Failed to launch update helper.";
        return out;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    out.launched = true;
    out.used_installer = using_installer;
    out.message = "Verified SHA-256 and started update to v" + info.latest_version + ".";
    return out;
}
#else

namespace {

std::filesystem::path posix_exe_dir() {
#ifdef __APPLE__
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) == 0) {
            std::error_code ec;
            auto can = std::filesystem::weakly_canonical(std::filesystem::path(buf.c_str()), ec);
            return (!ec && !can.empty()) ? can.parent_path() : std::filesystem::path(buf.c_str()).parent_path();
        }
    }
#else
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !p.empty()) {
        return p.parent_path();
    }
#endif
    return std::filesystem::current_path();
}

std::filesystem::path create_unique_posix_temp_dir(const char* prefix) {
    std::string tmpl = std::string("/tmp/") + prefix + "XXXXXX";
    char* created = mkdtemp(tmpl.data());
    if (!created) {
        return {};
    }
    return std::filesystem::path(created);
}

struct ScopedPosixDirCleanup {
    std::filesystem::path dir;
    bool active = true;
    ~ScopedPosixDirCleanup() {
        if (active && !dir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    }
};

bool posix_curl_fetch(
    const std::string& url,
    const std::string& accept_header,
    const std::string& user_agent,
    std::string* out_body,
    const std::filesystem::path* out_file,
    std::string& out_error,
    long* out_status) {
    const std::filesystem::path fetch_dir = create_unique_posix_temp_dir("open-framegen-fetch-");
    if (fetch_dir.empty()) {
        out_error = "Unable to create temporary directory for network request";
        return false;
    }
    ScopedPosixDirCleanup fetch_cleanup{fetch_dir, true};

    std::string current_url = trim_ascii(url);
    for (int hop = 0; hop <= kMaxHttpRedirects; ++hop) {
        if (!is_trusted_github_asset_url(current_url)) {
            out_error = (hop == 0)
                ? ("Refusing untrusted update URL: " + current_url)
                : ("Redirected to untrusted update host: " + current_url);
            return false;
        }

        // Invoke curl without a shell and with redirects disabled so every hop is URL-validated.
        const std::filesystem::path hdr_tmp =
            fetch_dir / ("hdr_" + std::to_string(hop) + ".txt");
        const std::filesystem::path body_tmp =
            out_file ? *out_file
                     : (fetch_dir / ("body_" + std::to_string(hop) + ".tmp"));

        // Build curl argv before fork() so the child only calls async-signal-safe functions.
        std::vector<std::string> args = {
            "curl",
            "-sS",
            "--proto", "=https",
            "--max-redirs", "0",
            "--connect-timeout", "8",
            "--max-time", "30",
            "-A", user_agent,
            "-D", hdr_tmp.string(),
            "-o", body_tmp.string(),
            "-w", "%{http_code}",
        };
        if (!accept_header.empty()) {
            args.push_back("-H");
            args.push_back("Accept: " + accept_header);
        }
        args.push_back(current_url);

        std::vector<char*> c_args;
        c_args.reserve(args.size() + 1);
        for (auto& a : args) {
            c_args.push_back(a.data());
        }
        c_args.push_back(nullptr);

        int status_pipe[2] = {-1, -1};
        if (pipe(status_pipe) != 0) {
            out_error = "Failed to create pipe for curl";
            return false;
        }

        pid_t pid = fork();
        if (pid < 0) {
            close(status_pipe[0]);
            close(status_pipe[1]);
            out_error = "Failed to fork curl";
            return false;
        }
        if (pid == 0) {
            close(status_pipe[0]);
            dup2(status_pipe[1], STDOUT_FILENO);
            close(status_pipe[1]);

            execvp("curl", c_args.data());
            _exit(127);
        }

        close(status_pipe[1]);
        std::string status_str;
        char rbuf[128]{};
        ssize_t n = 0;
        while ((n = read(status_pipe[0], rbuf, sizeof(rbuf))) > 0) {
            status_str.append(rbuf, static_cast<size_t>(n));
        }
        close(status_pipe[0]);

        int wait_st = 0;
        waitpid(pid, &wait_st, 0);

        std::string headers_raw;
        {
            std::ifstream hfs(hdr_tmp);
            std::ostringstream oss;
            oss << hfs.rdbuf();
            headers_raw = oss.str();
        }
        std::error_code ec;
        std::filesystem::remove(hdr_tmp, ec);

        if (!WIFEXITED(wait_st) || WEXITSTATUS(wait_st) != 0) {
            std::filesystem::remove(body_tmp, ec);
            out_error = "Network request failed (curl exit " + std::to_string(WEXITSTATUS(wait_st)) + ")";
            return false;
        }

        long code = 0;
        try {
            code = std::stol(trim_ascii(status_str));
        } catch (...) {
            code = 0;
        }
        if (out_status) {
            *out_status = code;
        }

        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
            std::filesystem::remove(body_tmp, ec);
            std::string location;
            std::istringstream iss(headers_raw);
            std::string line;
            while (std::getline(iss, line)) {
                const std::string low = to_lower_ascii(line);
                if (low.compare(0, 9, "location:") == 0) {
                    location = trim_ascii(line.substr(9));
                }
            }
            const std::string next_url = resolve_redirect_url(current_url, location);
            if (!is_trusted_github_asset_url(next_url)) {
                out_error = "Redirected to untrusted update host";
                return false;
            }
            current_url = next_url;
            continue;
        }

        if (code < 200 || code >= 300) {
            std::filesystem::remove(body_tmp, ec);
            out_error = "GitHub returned HTTP " + std::to_string(code);
            return false;
        }

        if (out_body) {
            std::ifstream bfs(body_tmp, std::ios::binary);
            std::ostringstream oss;
            oss << bfs.rdbuf();
            std::filesystem::remove(body_tmp, ec);
            const std::string body = oss.str();
            if (body.size() > kMaxInMemoryResponseBytes) {
                out_error = "Response exceeded 16 MB in-memory size limit";
                return false;
            }
            *out_body = body;
        }
        return true;
    }

    out_error = "Too many HTTP redirects";
    return false;
}

} // namespace

UpdateCheckResult check_for_updates(const std::string& current_version) {
    UpdateCheckResult res{};
    res.current_version = current_version;

    std::string body;
    std::string err;
    long status = 0;
    const std::string ua = "OpenFrameGen/" + current_version;
    if (!posix_curl_fetch(
            "https://api.github.com/repos/tylerbarna/open-framegen/releases/latest",
            "application/vnd.github+json",
            ua,
            &body,
            nullptr,
            err,
            &status)) {
        res.error = (status == 404) ? "No published GitHub releases found yet." : err;
        return res;
    }

    parse_github_release_json(body, current_version, res);
    return res;
}

UpdateApplyResult download_and_apply_update(
    const UpdateCheckResult& info,
    bool relaunch_gui,
    const UnattendedUpdate& /*unattended: the automatic path is Windows only*/) {
    UpdateApplyResult out{};
    if (!info.success || !info.update_available) {
        out.error = "No newer release is available.";
        return out;
    }
    if (info.zip_url.empty() || info.zip_name.empty()) {
        out.error = "Release does not contain a downloadable package for this platform.";
        return out;
    }
    if (info.sha256_url.empty()) {
        out.error = "Release is missing a SHA-256 manifest; refusing unverified download.";
        return out;
    }

    const std::string safe_name = std::filesystem::path(info.zip_name).filename().string();
    if (safe_name.empty() || safe_name == "." || safe_name == "..") {
        out.error = "Invalid release asset filename.";
        return out;
    }

    const std::filesystem::path stage_dir = create_unique_posix_temp_dir("open-framegen-update-");
    if (stage_dir.empty()) {
        out.error = "Unable to create update staging directory.";
        return out;
    }
    ScopedPosixDirCleanup stage_cleanup{stage_dir, true};
    std::error_code ec;

    const std::string ua = "OpenFrameGen/" + info.current_version;
    std::string manifest_txt;
    std::string err;
    long st = 0;
    if (!posix_curl_fetch(info.sha256_url, "text/plain", ua, &manifest_txt, nullptr, err, &st)) {
        out.error = "Failed to download SHA-256 manifest: " + err;
        return out;
    }
    const std::string expected_sha = parse_sha256_manifest(manifest_txt, safe_name);
    if (expected_sha.empty()) {
        out.error = "SHA-256 manifest does not contain an entry for " + safe_name;
        return out;
    }

    const std::filesystem::path asset_path = stage_dir / safe_name;
    if (!posix_curl_fetch(info.zip_url, "application/octet-stream", ua, nullptr, &asset_path, err, &st)) {
        out.error = "Failed to download " + info.zip_name + ": " + err;
        return out;
    }

    std::string actual_sha;
    if (!compute_file_sha256_hex(asset_path, actual_sha, err)) {
        std::filesystem::remove(asset_path, ec);
        out.error = err;
        return out;
    }
    if (actual_sha != expected_sha) {
        std::filesystem::remove(asset_path, ec);
        out.error = "SHA-256 verification failed for " + info.zip_name;
        return out;
    }

    const std::filesystem::path install_dir = posix_exe_dir();
    if (access(install_dir.c_str(), W_OK) != 0) {
        stage_cleanup.active = false;
        out.launched = true;
        out.message = "Verified SHA-256 for " + asset_path.string() +
                      ". Install directory (" + install_dir.string() +
                      ") is read-only; extract manually with tar -xzf.";
        return out;
    }

    const std::filesystem::path script_path = stage_dir / "apply_update.sh";
    {
        std::ofstream sh(script_path, std::ios::trunc);
        if (!sh.is_open()) {
            out.error = "Failed to write update helper script.";
            return out;
        }
        sh << "#!/bin/sh\n"
           << "set -eu\n"
           << "STAGE_DIR=\"${OFG_UPDATE_STAGE_DIR}\"\n"
           << "cleanup() {\n"
           << "  rm -rf \"$STAGE_DIR\"\n"
           << "}\n"
           << "trap cleanup EXIT\n"
           << "CALLER_PID=\"${OFG_UPDATE_CALLER_PID:-0}\"\n"
           << "ASSET=\"${OFG_UPDATE_ASSET_PATH}\"\n"
           << "DST=\"${OFG_UPDATE_INSTALL_DIR}\"\n"
           << "RELAUNCH=\"${OFG_UPDATE_RELAUNCH_GUI:-0}\"\n"
           << "while [ \"$CALLER_PID\" -gt 0 ] 2>/dev/null && kill -0 \"$CALLER_PID\" 2>/dev/null; do sleep 0.2; done\n"
           << "sleep 0.2\n"
           << "rm -f \"$DST/OpenFrameGen\" \"$DST/open-framegen\" \"$DST/ofg-bench\"\n"
           << "tar -xzf \"$ASSET\" -C \"$DST\"\n"
           << "rm -f \"$ASSET\"\n"
           << "if [ \"$RELAUNCH\" = \"1\" ] && [ -x \"$DST/OpenFrameGen\" ]; then\n"
           << "  nohup \"$DST/OpenFrameGen\" >/dev/null 2>&1 &\n"
           << "fi\n";
        if (!sh.good()) {
            out.error = "Failed to write update helper script.";
            return out;
        }
    }
    chmod(script_path.c_str(), 0700);

    const pid_t caller_pid = getpid();
    const std::string script_str = script_path.string();
    std::vector<std::string> env_storage;
    if (environ) {
        for (char** ep = environ; *ep != nullptr; ++ep) {
            std::string entry(*ep);
            if (entry.compare(0, 11, "OFG_UPDATE_") != 0) {
                env_storage.push_back(std::move(entry));
            }
        }
    }
    env_storage.push_back("OFG_UPDATE_CALLER_PID=" + std::to_string(caller_pid));
    env_storage.push_back("OFG_UPDATE_ASSET_PATH=" + asset_path.string());
    env_storage.push_back("OFG_UPDATE_INSTALL_DIR=" + install_dir.string());
    env_storage.push_back("OFG_UPDATE_STAGE_DIR=" + stage_dir.string());
    env_storage.push_back(std::string("OFG_UPDATE_RELAUNCH_GUI=") + (relaunch_gui ? "1" : "0"));

    std::vector<char*> envp;
    envp.reserve(env_storage.size() + 1);
    for (auto& kv : env_storage) {
        envp.push_back(kv.data());
    }
    envp.push_back(nullptr);

    pid_t pid = fork();
    if (pid < 0) {
        out.error = "Failed to fork update helper.";
        return out;
    }
    if (pid == 0) {
        setsid();
        pid_t grandchild = fork();
        if (grandchild < 0) {
            _exit(1);
        }
        if (grandchild > 0) {
            _exit(0);
        }
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        const char* argv_sh[] = {"/bin/sh", script_str.c_str(), nullptr};
        execve("/bin/sh", const_cast<char* const*>(argv_sh), envp.data());
        _exit(127);
    }
    int wst = 0;
    if (waitpid(pid, &wst, 0) < 0 || !WIFEXITED(wst) || WEXITSTATUS(wst) != 0) {
        out.error = "Failed to detach update helper.";
        return out;
    }

    stage_cleanup.active = false;
    out.launched = true;
    out.message = "Verified SHA-256 and started update to v" + info.latest_version + ".";
    return out;
}
#endif

} // namespace ofg
