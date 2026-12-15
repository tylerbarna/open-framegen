#include "app/updater.h"

#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cwctype>
#include <fstream>
#include <sstream>
#include <vector>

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

bool http_get_to_string_or_file(
    const std::string& url,
    const std::string& accept_header,
    const std::string& user_agent,
    std::string* out_body,
    const std::filesystem::path* out_file,
    std::string& out_error,
    DWORD* out_status = nullptr) {
    if (!is_trusted_github_asset_url(url)) {
        out_error = "Refusing untrusted update URL: " + url;
        return false;
    }

    const std::wstring url_w = utf8_to_wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(host));
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(path));

    if (!WinHttpCrackUrl(url_w.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        out_error = "Invalid HTTPS URL";
        return false;
    }

    const std::wstring ua_w = utf8_to_wide(user_agent);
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
    WinHttpQueryHeaders(
        h_req,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &status_code,
        &status_sz,
        WINHTTP_NO_HEADER_INDEX);
    if (out_status) {
        *out_status = status_code;
    }

    // Verify any HTTP redirect target stays on trusted GitHub release hosts.
    wchar_t final_url[4096]{};
    DWORD final_url_sz = sizeof(final_url);
    if (WinHttpQueryOption(h_req, WINHTTP_OPTION_URL, final_url, &final_url_sz)) {
        const std::string final_u8 = wide_to_utf8(final_url);
        if (!is_trusted_github_asset_url(final_u8)) {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "Redirected to untrusted update host";
            return false;
        }
    }

    if (status_code < 200 || status_code >= 300) {
        WinHttpCloseHandle(h_req);
        WinHttpCloseHandle(h_conn);
        WinHttpCloseHandle(h_session);
        out_error = "GitHub returned HTTP " + std::to_string(status_code);
        return false;
    }

    std::ofstream ofs;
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
    }

    std::vector<char> buf(65536);
    DWORD avail = 0;
    for (;;) {
        if (!WinHttpQueryDataAvailable(h_req, &avail)) {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "Network read failed while querying response data";
            return false;
        }
        if (avail == 0) {
            break;
        }
        DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
        DWORD read = 0;
        if (!WinHttpReadData(h_req, buf.data(), to_read, &read)) {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "Network read failed while reading response data";
            return false;
        }
        if (read == 0) {
            break;
        }
        if (out_body) {
            out_body->append(buf.data(), read);
        }
        if (out_file) {
            ofs.write(buf.data(), static_cast<std::streamsize>(read));
        }
    }

    if (out_file) {
        ofs.flush();
        if (!ofs.good()) {
            WinHttpCloseHandle(h_req);
            WinHttpCloseHandle(h_conn);
            WinHttpCloseHandle(h_session);
            out_error = "Disk write failed while downloading update";
            return false;
        }
    }

    WinHttpCloseHandle(h_req);
    WinHttpCloseHandle(h_conn);
    WinHttpCloseHandle(h_session);
    return true;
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

std::string ps_escape_single(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char c : in) {
        if (c == '\'') out += "''";
        else out += c;
    }
    return out;
}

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
    const std::string low = to_lower_ascii(trim_ascii(url));
    if (low.compare(0, 8, "https://") != 0) {
        return false;
    }
    const size_t host_start = 8;
    const size_t slash = low.find('/', host_start);
    const std::string host = (slash == std::string::npos)
        ? low.substr(host_start)
        : low.substr(host_start, slash - host_start);

    return host == "api.github.com" ||
           host == "github.com" ||
           host == "objects.githubusercontent.com" ||
           host == "release-assets.githubusercontent.com";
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
    const std::wstring na = normalize_dir_for_compare(a);
    const std::wstring nb = normalize_dir_for_compare(b);
    return !na.empty() && na == nb;
}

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
    unsigned long caller_pid,
    const std::filesystem::path& asset_path,
    const std::filesystem::path& install_dir,
    const std::filesystem::path& stage_dir,
    bool using_installer,
    bool relaunch_gui) {
    const std::string asset_u8 = wide_to_utf8(asset_path.wstring());
    const std::string install_u8 = wide_to_utf8(install_dir.wstring());
    const std::string log_u8 = wide_to_utf8((stage_dir / L"update.log").wstring());

    std::ostringstream ps;
    ps << "$ErrorActionPreference = 'Stop'\n"
       << "$logFile = '" << ps_escape_single(log_u8) << "'\n"
       << "function Write-UpdateLog([string]$msg) {\n"
       << "  try { Add-Content -Path $logFile -Value (\"[$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')] $msg\") -Encoding UTF8 } catch {}\n"
       << "}\n"
       << "try {\n"
       << "  try { Wait-Process -Id " << caller_pid << " -Timeout 15 -ErrorAction SilentlyContinue } catch {}\n"
       << "  Start-Sleep -Milliseconds 300\n";

    if (using_installer) {
        ps << "  $pkg = '" << ps_escape_single(asset_u8) << "'\n"
           << "  $dst = '" << ps_escape_single(install_u8) << "'\n"
           << "  Write-UpdateLog \"Running installer: $pkg\"\n"
           << "  $proc = Start-Process -FilePath $pkg -ArgumentList @('/SILENT','/CLOSEAPPLICATIONS') -Wait -PassThru\n"
           << "  if ($null -eq $proc -or $proc.ExitCode -ne 0) {\n"
           << "    $code = if ($proc) { $proc.ExitCode } else { -1 }\n"
           << "    throw \"Installer exited with code $code.\"\n"
           << "  }\n"
           << "  Remove-Item -Path $pkg -Force -ErrorAction SilentlyContinue\n"
           << "  Write-UpdateLog 'Installer completed successfully.'\n";
        if (relaunch_gui) {
            ps << "  $appDir = $dst\n"
               << "  foreach ($rk in @('HKCU:\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{8D6B4F43-2E68-4A9E-B1F2-5C8C7F9C1021}_is1','HKLM:\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{8D6B4F43-2E68-4A9E-B1F2-5C8C7F9C1021}_is1')) {\n"
               << "    if (Test-Path $rk) {\n"
               << "      $loc = (Get-ItemProperty $rk -ErrorAction SilentlyContinue).InstallLocation\n"
               << "      if ($loc) { $appDir = $loc.TrimEnd('\\'); break }\n"
               << "    }\n"
               << "  }\n"
               << "  $gui = Join-Path $appDir 'OpenFrameGen.exe'\n"
               << "  if ((Test-Path $gui) -and -not (Get-Process -Name 'OpenFrameGen' -ErrorAction SilentlyContinue)) {\n"
               << "    Start-Process -FilePath $gui -WorkingDirectory $appDir\n"
               << "  }\n";
        }
    } else {
        const std::string extract_u8 = wide_to_utf8((stage_dir / L"extracted").wstring());
        ps << "  $pkg = '" << ps_escape_single(asset_u8) << "'\n"
           << "  $ext = '" << ps_escape_single(extract_u8) << "'\n"
           << "  $dst = '" << ps_escape_single(install_u8) << "'\n"
           << "  Write-UpdateLog \"Applying portable ZIP update to $dst\"\n"
           << "  foreach ($pn in @('OpenFrameGen', 'open-framegen', 'ofg-bench')) {\n"
           << "    $procs = @(Get-Process -Name $pn -ErrorAction SilentlyContinue)\n"
           << "    if ($procs.Count -gt 0) {\n"
           << "      $procs | Stop-Process -Force -ErrorAction SilentlyContinue\n"
           << "      $procs | Wait-Process -Timeout 5 -ErrorAction SilentlyContinue\n"
           << "    }\n"
           << "  }\n"
           << "  Start-Sleep -Milliseconds 300\n"
           << "  if (Test-Path $ext) { Remove-Item $ext -Recurse -Force }\n"
           << "  Expand-Archive -Path $pkg -DestinationPath $ext -Force\n"
           << "  Copy-Item -Path (Join-Path $ext '*') -Destination $dst -Recurse -Force\n"
           << "  Remove-Item -Path $ext -Recurse -Force -ErrorAction SilentlyContinue\n"
           << "  Remove-Item -Path $pkg -Force -ErrorAction SilentlyContinue\n"
           << "  Write-UpdateLog 'Portable update completed successfully.'\n";
        if (relaunch_gui) {
            const std::string gui_u8 = wide_to_utf8((install_dir / L"OpenFrameGen.exe").wstring());
            ps << "  if (Test-Path '" << ps_escape_single(gui_u8) << "') {\n"
               << "    Start-Process -FilePath '" << ps_escape_single(gui_u8) << "' -WorkingDirectory $dst\n"
               << "  }\n";
        }
    }

    ps << "} catch {\n"
       << "  $errMsg = $_.Exception.Message\n"
       << "  Write-UpdateLog \"Update failed: $errMsg\"\n"
       << "  [Console]::Error.WriteLine(\"OpenFrameGen update failed: $errMsg\")\n";
    if (relaunch_gui) {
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
    out_result.release_url = extract_json_string(json, "html_url", "https://github.com/tylerbarna/open-framegen/releases");
    out_result.release_notes = extract_json_string(json, "body");
    out_result.update_available = (compare_semver(cur, lat) < 0);

    for (const auto& asset : extract_json_object_array(json, "assets")) {
        const std::string raw_name = extract_json_string(asset, "name");
        const std::string name = wide_to_utf8(std::filesystem::path(utf8_to_wide(raw_name)).filename().wstring());
        const std::string dl = extract_json_string(asset, "browser_download_url");
        if (name.empty() || name != raw_name || !is_trusted_github_asset_url(dl)) {
            continue;
        }
        const std::string low = to_lower_ascii(name);
        if (low.size() >= 9 && low.compare(low.size() - 9, 9, "setup.exe") == 0) {
            out_result.installer_name = name;
            out_result.installer_url = dl;
        } else if (low.size() >= 10 && low.compare(low.size() - 10, 10, "-win64.zip") == 0) {
            out_result.zip_name = name;
            out_result.zip_url = dl;
        } else if (low.size() >= 10 && low.compare(low.size() - 10, 10, "sha256.txt") == 0) {
            out_result.sha256_url = dl;
        }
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
}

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

UpdateApplyResult download_and_apply_update(const UpdateCheckResult& info, bool relaunch_gui) {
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
    GetTempPathW(MAX_PATH, tmp_buf);
    const std::filesystem::path stage_dir = std::filesystem::path(tmp_buf) / L"OpenFrameGen-Update";
    std::error_code ec;
    std::filesystem::create_directories(stage_dir, ec);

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
            static_cast<unsigned long>(pid),
            asset_path,
            install_dir,
            stage_dir,
            using_installer,
            relaunch_gui);
        ps.write(script.data(), static_cast<std::streamsize>(script.size()));
        if (!ps.good()) {
            out.error = "Failed to write update helper script.";
            return out;
        }
    }

    const std::wstring ps_args = L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" + script_path.wstring() + L"\"";
    HINSTANCE rc = ShellExecuteW(nullptr, L"open", L"powershell.exe", ps_args.c_str(), stage_dir.wstring().c_str(), SW_HIDE);
    if (reinterpret_cast<INT_PTR>(rc) <= 32) {
        out.error = "Failed to launch update helper.";
        return out;
    }

    out.launched = true;
    out.used_installer = using_installer;
    out.message = "Verified SHA-256 and started update to v" + info.latest_version + ".";
    return out;
}

} // namespace ofg
