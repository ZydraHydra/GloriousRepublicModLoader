#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include "launcher/http_server.hpp"
#include "launcher/launcher_api.hpp"
#include "launcher/launcher_log.hpp"
#include "launcher/mcp_server.hpp"
#include "common/ini_util.hpp"
#include "common/json_min.hpp"
#include "common/offset_resolver.hpp"
#include "common/pe_scanner.hpp"
#include "common/vfs_index.hpp"
#include "common/zip_reader.hpp"
#include "embedded_grml_offsets.hpp"
#include "embedded_ui_assets.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace grml::http_server {

namespace {

SOCKET                g_listenSock = INVALID_SOCKET;
std::thread           g_acceptThread;
std::atomic<bool>     g_running{false};
std::atomic<bool>     g_mcpEnabled{false};
std::atomic<uint16_t> g_activePort{0};
std::filesystem::path g_loaderDir;
std::mutex            g_apiMutex;

uint32_t g_lastLaunchPid    = 0;
uint64_t g_lastLaunchMs     = 0;

struct CachedModRef {
    std::string id;
    std::string name;
    std::string dllPath;
};
std::vector<CachedModRef> g_cachedMods;

uint64_t nowMs()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

std::string urlDecode(std::string_view in)
{
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            auto hexVal = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            const int hi = hexVal(in[i + 1]);
            const int lo = hexVal(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        } else if (in[i] == '+') {
            out.push_back(' ');
            continue;
        }
        out.push_back(in[i]);
    }
    return out;
}

std::unordered_map<std::string, std::string> parseQuery(std::string_view qs)
{
    std::unordered_map<std::string, std::string> out;
    size_t pos = 0;
    while (pos < qs.size()) {
        const size_t amp = qs.find('&', pos);
        const std::string_view part = (amp == std::string_view::npos)
            ? qs.substr(pos)
            : qs.substr(pos, amp - pos);
        const size_t eq = part.find('=');
        if (eq != std::string_view::npos) {
            out[urlDecode(part.substr(0, eq))] = urlDecode(part.substr(eq + 1));
        } else if (!part.empty()) {
            out[urlDecode(part)] = "";
        }
        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }
    return out;
}

std::vector<std::string> readLogTail(const std::filesystem::path& dataDir, size_t maxLines)
{
    std::string raw;
    if (!grml::readFileBytesW(dataDir / L"grml.log", raw)) return {};
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t eol = raw.find('\n', pos);
        if (eol == std::string::npos) eol = raw.size();
        std::string_view line(raw.data() + pos, eol - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!line.empty()) lines.emplace_back(line);
        pos = eol + 1;
    }
    if (lines.size() > maxLines) {
        lines.erase(lines.begin(), lines.begin() + static_cast<ptrdiff_t>(lines.size() - maxLines));
    }
    return lines;
}

std::string readPlaylistsRawJson(const std::filesystem::path& dataDir)
{
    std::string raw;
    if (!grml::readFileBytesW(dataDir / L"grml_playlists.json", raw) || raw.empty()) {
        return "[]";
    }
    const auto parsed = grml::parseJson(raw);
    if (!parsed || !parsed->isArray()) return "[]";
    return raw;
}

// Lists the runtime log (grml.log) plus archived logs under <dataDir>\logs.
std::string buildLogsListJson(const std::filesystem::path& dataDir)
{
    std::string out = "[";
    bool first = true;
    auto add = [&](const std::string& name, uint64_t size, bool runtime) {
        if (!first) out += ',';
        first = false;
        out += "{\"name\":\"" + grml::launcher_api::jsonEscape(name) + "\",";
        out += "\"size\":" + std::to_string(size) + ",";
        out += "\"runtime\":" + std::string(runtime ? "true" : "false") + "}";
    };

    std::error_code ec;
    const auto runtimePath = dataDir / L"grml.log";
    if (std::filesystem::exists(runtimePath, ec)) {
        const auto sz = std::filesystem::file_size(runtimePath, ec);
        add("grml.log", ec ? 0 : static_cast<uint64_t>(sz), true);
    }

    const auto launcherLogPath = dataDir / L"grml_launcher.log";
    if (std::filesystem::exists(launcherLogPath, ec)) {
        const auto sz = std::filesystem::file_size(launcherLogPath, ec);
        add("grml_launcher.log", ec ? 0 : static_cast<uint64_t>(sz), true);
    }

    const auto logsDir = dataDir / L"logs";
    if (std::filesystem::is_directory(logsDir, ec)) {
        std::vector<std::pair<std::string, uint64_t>> files;
        for (const auto& e : std::filesystem::directory_iterator(logsDir, ec)) {
            if (!e.is_regular_file(ec)) continue;
            const auto p = e.path();
            if (p.extension() != L".log") continue;
            const auto sz = e.file_size(ec);
            files.emplace_back(grml::wideToUtf8(p.filename().wstring()), ec ? 0 : static_cast<uint64_t>(sz));
        }
        std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
            return a.first > b.first;  // newest (timestamped) first
        });
        for (const auto& [n, s] : files) add(n, s, false);
    }

    out += "]";
    return out;
}

// Reads a single log file's content (runtime grml.log or an archived logs\<name>).
std::string readLogFileJson(const std::filesystem::path& dataDir, const std::string& name)
{
    std::filesystem::path p;
    if (name == "grml.log") {
        p = dataDir / L"grml.log";
    } else if (name == "grml_launcher.log") {
        p = dataDir / L"grml_launcher.log";
    } else {
        std::string base = name;
        const auto slash = base.find_last_of("/\\");
        if (slash != std::string::npos) base = base.substr(slash + 1);
        if (base.empty() || base.find("..") != std::string::npos || base.find('/') != std::string::npos) {
            return "{\"ok\":false,\"error\":\"Invalid log name\"}";
        }
        p = dataDir / L"logs" / grml::utf8ToWide(base);
    }
    std::string raw;
    if (!grml::readFileBytesW(p, raw)) {
        return "{\"ok\":false,\"error\":\"Log not found\"}";
    }
    return "{\"ok\":true,\"name\":\"" + grml::launcher_api::jsonEscape(name) +
           "\",\"content\":\"" + grml::launcher_api::jsonEscape(raw) + "\"}";
}

std::string readSessionLastSave(const std::filesystem::path& dataDir)
{
    std::string raw;
    if (!grml::readFileBytesW(dataDir / L"grml_session.json", raw)) return {};
    const auto parsed = grml::parseJson(raw);
    if (!parsed || !parsed->isObject()) return {};
    if (const auto* s = parsed->get("last_loaded_save")) {
        return s->asString();
    }
    return {};
}

std::string readSessionTimestamp(const std::filesystem::path& dataDir)
{
    std::string raw;
    if (!grml::readFileBytesW(dataDir / L"grml_session.json", raw)) return {};
    const auto parsed = grml::parseJson(raw);
    if (!parsed || !parsed->isObject()) return {};
    if (const auto* s = parsed->get("timestamp_utc")) {
        return s->asString();
    }
    return {};
}

std::string findMostRecentSaveFolderFromGameDir(const std::filesystem::path& gameDir,
                                                const std::filesystem::path& dataDir)
{
    grml::IniFile cfg;
    cfg.loadFromFile(dataDir / L"grml.ini");
    const std::filesystem::path savesRoot = grml::resolveEffectiveGamePaths(gameDir, cfg).saveRoot;
    if (savesRoot.empty()) return {};
    std::error_code ec;
    std::filesystem::file_time_type bestTime{};
    std::string bestName;

    if (std::filesystem::exists(savesRoot, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(savesRoot, ec)) {
            if (entry.is_directory(ec)) {
                const std::filesystem::path hdr = entry.path() / L"header.bin";
                if (!std::filesystem::exists(hdr, ec)) continue;
                const auto wt = std::filesystem::last_write_time(hdr, ec);
                if (!ec && (bestName.empty() || wt > bestTime)) {
                    bestTime = wt;
                    bestName = grml::wideToUtf8(entry.path().filename().wstring());
                }
            } else if (entry.is_regular_file(ec) && grml::vfs::zip::isZipFilePath(entry.path())) {
                if (!grml::vfs::zip::hasSaveHeader(entry.path().wstring())) continue;
                const auto wt = std::filesystem::last_write_time(entry.path(), ec);
                if (!ec && (bestName.empty() || wt > bestTime)) {
                    bestTime = wt;
                    bestName = grml::wideToUtf8(entry.path().stem().wstring());
                }
            }
        }
    }

    const std::string sessionSave = readSessionLastSave(dataDir);
    if (!sessionSave.empty()) {
        const std::wstring sessW = grml::utf8ToWide(sessionSave);
        const bool existsDir = std::filesystem::exists(savesRoot / sessW / L"header.bin", ec);
        const bool existsZip = !existsDir && std::filesystem::exists(savesRoot / (sessW + L".zip"), ec);
        if (existsDir || existsZip) {
            const auto sessTime = std::filesystem::last_write_time(dataDir / L"grml_session.json", ec);
            if (bestName.empty() || (!ec && sessTime > bestTime)) {
                return sessionSave;
            }
        }
    }
    return bestName;
}

std::filesystem::path g_cachedGameDir;

std::string findMostRecentSaveFolder(const std::string& discoverJson, const std::filesystem::path& dataDir)
{
    const auto parsed = grml::parseJson(discoverJson);
    std::filesystem::path gameExe;
    if (parsed && parsed->isObject()) {
        if (const auto* g = parsed->get("gameExe")) {
            const std::string gs = g->asString();
            if (!gs.empty()) gameExe = std::filesystem::path(grml::utf8ToWide(gs));
        }
    }
    if (gameExe.empty() || !gameExe.has_parent_path()) return {};
    g_cachedGameDir = gameExe.parent_path();
    return findMostRecentSaveFolderFromGameDir(g_cachedGameDir, dataDir);
}

std::string toLowerAscii(std::string s)
{
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return s;
}

std::vector<int> parseSemverParts(std::string_view v)
{
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.remove_prefix(1);
    std::vector<int> parts;
    size_t i = 0;
    while (i < v.size()) {
        if (v[i] < '0' || v[i] > '9') {
            if (v[i] == '-') break;
            ++i;
            continue;
        }
        int num = 0;
        while (i < v.size() && v[i] >= '0' && v[i] <= '9') {
            num = num * 10 + (v[i] - '0');
            ++i;
        }
        parts.push_back(num);
    }
    return parts;
}

bool isNewerSemver(std::string_view candidate, std::string_view current)
{
    const auto a = parseSemverParts(candidate);
    const auto b = parseSemverParts(current);
    const size_t n = std::max(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const int av = (i < a.size()) ? a[i] : 0;
        const int bv = (i < b.size()) ? b[i] : 0;
        if (av != bv) return av > bv;
    }
    return false;
}

std::string checkGitHubReleaseJson()
{
    const std::string curVer = GRML_BUILD_VERSION;
    const std::wstring ua = L"GloriousRepublicModLoader/" + grml::utf8ToWide(curVer);

    HINTERNET hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        return "{\"ok\":false,\"currentVersion\":\"" + grml::launcher_api::jsonEscape(curVer) +
               "\",\"error\":\"WinHttpOpen failed\"}";
    }
    WinHttpSetTimeouts(hSession, 4000, 4000, 4000, 5000);

    HINTERNET hConnect = WinHttpConnect(hSession, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return "{\"ok\":false,\"currentVersion\":\"" + grml::launcher_api::jsonEscape(curVer) +
               "\",\"error\":\"Failed to connect to GitHub\"}";
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"GET",
        L"/repos/ZydraHydra/GloriousRepublicModLoader/releases/latest",
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return "{\"ok\":false,\"currentVersion\":\"" + grml::launcher_api::jsonEscape(curVer) +
               "\",\"error\":\"WinHttpOpenRequest failed\"}";
    }

    const wchar_t* hdrs = L"Accept: application/vnd.github+json\r\n";
    BOOL sent = WinHttpSendRequest(hRequest, hdrs, static_cast<DWORD>(-1L),
                                   WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (sent) sent = WinHttpReceiveResponse(hRequest, nullptr);

    DWORD statusCode = 0;
    DWORD szStatus   = sizeof(statusCode);
    if (sent) {
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &szStatus, WINHTTP_NO_HEADER_INDEX);
    }

    std::string body;
    if (sent && statusCode == 200) {
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
            std::string chunk(avail, '\0');
            DWORD read = 0;
            if (WinHttpReadData(hRequest, chunk.data(), avail, &read) && read > 0) {
                chunk.resize(read);
                body += chunk;
            } else {
                break;
            }
            if (body.size() > 512 * 1024) break;
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (!sent) {
        return "{\"ok\":false,\"currentVersion\":\"" + grml::launcher_api::jsonEscape(curVer) +
               "\",\"error\":\"GitHub request failed\"}";
    }
    if (statusCode == 404) {
        return "{\"ok\":true,\"currentVersion\":\"" + grml::launcher_api::jsonEscape(curVer) +
               "\",\"latestVersion\":\"" + grml::launcher_api::jsonEscape(curVer) +
               "\",\"updateAvailable\":false,\"noReleases\":true,"
               "\"releaseUrl\":\"https://github.com/ZydraHydra/GloriousRepublicModLoader/releases\"}";
    }
    if (statusCode != 200) {
        return "{\"ok\":false,\"currentVersion\":\"" + grml::launcher_api::jsonEscape(curVer) +
               "\",\"error\":\"GitHub HTTP " + std::to_string(statusCode) + "\"}";
    }

    const auto parsed = grml::parseJson(body);
    if (!parsed || !parsed->isObject()) {
        return "{\"ok\":false,\"currentVersion\":\"" + grml::launcher_api::jsonEscape(curVer) +
               "\",\"error\":\"Invalid GitHub response\"}";
    }
    std::string tag = parsed->get("tag_name") ? parsed->get("tag_name")->asString() : "";
    std::string latest = tag;
    if (!latest.empty() && (latest[0] == 'v' || latest[0] == 'V')) latest.erase(0, 1);
    const std::string htmlUrl = parsed->get("html_url")
        ? parsed->get("html_url")->asString()
        : "https://github.com/ZydraHydra/GloriousRepublicModLoader/releases";
    const std::string relName = parsed->get("name") ? parsed->get("name")->asString() : tag;
    const bool newer = !latest.empty() && isNewerSemver(latest, curVer);

    return "{\"ok\":true,\"currentVersion\":\"" + grml::launcher_api::jsonEscape(curVer) +
           "\",\"latestVersion\":\"" + grml::launcher_api::jsonEscape(latest.empty() ? curVer : latest) +
           "\",\"tagName\":\"" + grml::launcher_api::jsonEscape(tag) +
           "\",\"releaseName\":\"" + grml::launcher_api::jsonEscape(relName) +
           "\",\"releaseUrl\":\"" + grml::launcher_api::jsonEscape(htmlUrl) +
           "\",\"updateAvailable\":" + std::string(newer ? "true" : "false") + "}";
}

std::string buildLocalesListJson(const std::filesystem::path& loaderDir,
                                 const std::filesystem::path& dataDir)
{
    struct LocaleEntry {
        std::string code;
        std::string name;
        std::string nativeName;
    };
    std::unordered_map<std::string, LocaleEntry> byCode;

    auto ingestJson = [&](std::string_view fallbackCode, std::string_view bytes) {
        const auto root = grml::parseJson(bytes);
        if (!root || !root->isObject()) return;
        std::string code(fallbackCode);
        std::string name(fallbackCode);
        std::string nativeName(fallbackCode);
        if (const auto* meta = root->get("_meta"); meta && meta->isObject()) {
            if (const auto* c = meta->get("code")) {
                const auto s = c->asString();
                if (!s.empty()) code = s;
            }
            if (const auto* n = meta->get("name")) {
                const auto s = n->asString();
                if (!s.empty()) name = s;
            }
            if (const auto* nn = meta->get("nativeName")) {
                const auto s = nn->asString();
                if (!s.empty()) nativeName = s;
            }
        }
        if (code.empty()) return;
        byCode[code] = LocaleEntry{code, name, nativeName};
    };

    for (const auto& a : grml::generated::embeddedUiAssets()) {
        const std::string_view p(a.urlPath);
        if (!p.starts_with("/locales/") || !p.ends_with(".json")) continue;
        const auto rel = p.substr(9); // after "/locales/"
        if (rel.find('/') != std::string_view::npos) continue;
        const std::string fallbackCode(rel.substr(0, rel.size() - 5));
        ingestJson(fallbackCode, std::string_view(reinterpret_cast<const char*>(a.data), a.size));
    }

    auto scanDir = [&](const std::filesystem::path& dir) {
        std::error_code ec;
        if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) return;
        for (const auto& ent : std::filesystem::directory_iterator(dir, ec)) {
            if (ec || !ent.is_regular_file(ec)) continue;
            if (ent.path().extension() != L".json") continue;
            std::string bytes;
            if (!grml::readFileBytesW(ent.path(), bytes)) continue;
            const std::string fallbackCode = grml::wideToUtf8(ent.path().stem().wstring());
            ingestJson(fallbackCode, bytes);
        }
    };

    scanDir(loaderDir / L"locales");
    scanDir(dataDir / L"locales");

    std::vector<LocaleEntry> list;
    list.reserve(byCode.size());
    for (auto& [k, v] : byCode) list.push_back(std::move(v));
    std::sort(list.begin(), list.end(), [](const LocaleEntry& a, const LocaleEntry& b) {
        if (a.code == "en" && b.code != "en") return true;
        if (b.code == "en" && a.code != "en") return false;
        return a.code < b.code;
    });

    std::string out = "{\"locales\":[";
    for (size_t i = 0; i < list.size(); ++i) {
        if (i > 0) out += ',';
        out += "{\"code\":\"" + grml::launcher_api::jsonEscape(list[i].code) + "\"";
        out += ",\"name\":\"" + grml::launcher_api::jsonEscape(list[i].name) + "\"";
        out += ",\"nativeName\":\"" + grml::launcher_api::jsonEscape(list[i].nativeName) + "\"}";
    }
    out += "]}";
    return out;
}

std::string updateOffsetsOtaJson(const std::filesystem::path& loaderDir,
                                 const std::filesystem::path& dataDir)
{
    grml::IniFile cfg;
    cfg.loadFromFile(dataDir / L"grml.ini");
    const std::string rawUrl = cfg.getString(
        "general",
        "offsets_ota_url",
        "https://raw.githubusercontent.com/ZydraHydra/GloriousRepublicModLoader/main/config/grml_offsets.ini");

    const std::wstring wideUrl = grml::utf8ToWide(rawUrl);
    URL_COMPONENTS uc{};
    uc.dwStructSize     = sizeof(uc);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength  = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wideUrl.c_str(), static_cast<DWORD>(wideUrl.size()), 0, &uc) ||
        uc.dwHostNameLength == 0 || uc.dwUrlPathLength == 0) {
        return "{\"ok\":false,\"error\":\"Invalid OTA URL\"}";
    }
    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    const std::wstring urlPath(uc.lpszUrlPath, uc.dwUrlPathLength);
    const bool isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);

    const std::wstring ua = L"GloriousRepublicModLoader/" + grml::utf8ToWide(GRML_BUILD_VERSION);
    HINTERNET hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return "{\"ok\":false,\"error\":\"WinHttpOpen failed\"}";
    WinHttpSetTimeouts(hSession, 4000, 4000, 4000, 5000);

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return "{\"ok\":false,\"error\":\"Failed to connect to GitHub raw host\"}";
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"GET", urlPath.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, isHttps ? WINHTTP_FLAG_SECURE : 0);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return "{\"ok\":false,\"error\":\"WinHttpOpenRequest failed\"}";
    }

    BOOL sent = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (sent) sent = WinHttpReceiveResponse(hRequest, nullptr);

    DWORD statusCode = 0;
    DWORD szStatus   = sizeof(statusCode);
    if (sent) {
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &szStatus, WINHTTP_NO_HEADER_INDEX);
    }

    std::string body;
    if (sent && statusCode == 200) {
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
            std::string chunk(avail, '\0');
            DWORD read = 0;
            if (WinHttpReadData(hRequest, chunk.data(), avail, &read) && read > 0) {
                chunk.resize(read);
                body += chunk;
            } else {
                break;
            }
            if (body.size() > 1024 * 1024) break;
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (!sent) return "{\"ok\":false,\"error\":\"GitHub OTA request failed\"}";
    if (statusCode != 200) {
        return "{\"ok\":false,\"error\":\"GitHub OTA HTTP " + std::to_string(statusCode) + "\"}";
    }

    // Strip UTF-8 BOM if present
    if (body.size() >= 3 &&
        static_cast<unsigned char>(body[0]) == 0xEF &&
        static_cast<unsigned char>(body[1]) == 0xBB &&
        static_cast<unsigned char>(body[2]) == 0xBF) {
        body.erase(0, 3);
    }

    grml::IniFile parsed;
    if (!parsed.loadFromMemory(body) || parsed.sectionOrder().empty()) {
        return "{\"ok\":false,\"error\":\"Downloaded grml_offsets.ini is empty or invalid\"}";
    }
    const auto defs = grml::offsets::collectOffsetDefinitions(parsed);
    if (defs.empty() && !parsed.sectionKeys("signatures") && !parsed.sectionKeys("builds")) {
        return "{\"ok\":false,\"error\":\"Downloaded file is not a valid grml_offsets.ini\"}";
    }

    grml::IniFile prevIni;
    uint64_t prevHash = 0;
    grml::offsets::loadMergedOffsetsIni(loaderDir, dataDir, grml::generated::kEmbeddedGrmlOffsetsIni,
                                        prevIni, prevHash);

    std::filesystem::path targetPath = loaderDir / L"grml_offsets.ini";
    if (!grml::writeFileBytesW(targetPath, body)) {
        targetPath = dataDir / L"grml_offsets.ini";
        if (!grml::writeFileBytesW(targetPath, body)) {
            return "{\"ok\":false,\"error\":\"Failed to write grml_offsets.ini\"}";
        }
    }

    // Invalidate PE-hash RVA cache so next launch or /api/state re-verifies cleanly
    DeleteFileW((dataDir / L"grml_offset_cache.ini").c_str());

    grml::IniFile newIni;
    uint64_t newHash = 0;
    grml::offsets::loadMergedOffsetsIni(loaderDir, dataDir, grml::generated::kEmbeddedGrmlOffsetsIni,
                                        newIni, newHash);
    const bool updated = (newHash != prevHash);

    char prevBuf[32]{}, newBuf[32]{};
    std::snprintf(prevBuf, sizeof(prevBuf), "0x%016llX", static_cast<unsigned long long>(prevHash));
    std::snprintf(newBuf, sizeof(newBuf), "0x%016llX", static_cast<unsigned long long>(newHash));

    return "{\"ok\":true,\"updated\":" + std::string(updated ? "true" : "false") +
           ",\"previousHash\":\"" + std::string(prevBuf) + "\"" +
           ",\"hash\":\"" + std::string(newBuf) + "\"" +
           ",\"entryCount\":" + std::to_string(defs.size()) +
           ",\"path\":\"" + grml::launcher_api::jsonEscape(grml::wideToUtf8(targetPath.wstring())) + "\"}";
}

bool winHttpPostForm(const wchar_t* host,
                     const wchar_t* path,
                     const std::string& formBody,
                     DWORD& outStatus,
                     std::string& outBody,
                     std::string& outError)
{
    outStatus = 0;
    outBody.clear();
    outError.clear();

    const std::wstring ua = L"GloriousRepublicModLoader/" + grml::utf8ToWide(GRML_BUILD_VERSION);
    HINTERNET hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        outError = "WinHttpOpen failed";
        return false;
    }
    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 10000);

    HINTERNET hConnect = WinHttpConnect(hSession, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        outError = "Failed to connect to Steam Web API";
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"POST", path, nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        outError = "WinHttpOpenRequest failed";
        return false;
    }

    const wchar_t* hdrs = L"Content-Type: application/x-www-form-urlencoded\r\n";
    BOOL sent = WinHttpSendRequest(
        hRequest, hdrs, static_cast<DWORD>(-1L),
        const_cast<char*>(formBody.data()),
        static_cast<DWORD>(formBody.size()),
        static_cast<DWORD>(formBody.size()),
        0);
    if (sent) sent = WinHttpReceiveResponse(hRequest, nullptr);

    if (sent) {
        DWORD szStatus = sizeof(outStatus);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &outStatus, &szStatus, WINHTTP_NO_HEADER_INDEX);
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
            std::string chunk(avail, '\0');
            DWORD read = 0;
            if (WinHttpReadData(hRequest, chunk.data(), avail, &read) && read > 0) {
                chunk.resize(read);
                outBody += chunk;
            } else {
                break;
            }
            if (outBody.size() > 2 * 1024 * 1024) break;
        }
    } else {
        outError = "Steam Web API request failed";
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return sent == TRUE;
}

std::string extractSteamCollectionId(std::string_view input)
{
    auto trimWs = [](std::string_view sv) {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n'))
            sv.remove_prefix(1);
        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n'))
            sv.remove_suffix(1);
        return sv;
    };
    input = trimWs(input);
    if (input.empty()) return {};

    // Check for ?id=123456 or &id=123456 in Steam Workshop URLs
    const size_t idPos = input.find("id=");
    if (idPos != std::string_view::npos) {
        std::string digits;
        for (size_t i = idPos + 3; i < input.size(); ++i) {
            if (input[i] >= '0' && input[i] <= '9') digits.push_back(input[i]);
            else break;
        }
        return digits;
    }

    // Otherwise require pure digits
    std::string digits;
    for (char c : input) {
        if (c < '0' || c > '9') return {};
        digits.push_back(c);
    }
    return digits;
}

std::string fetchSteamCollectionJson(const std::string& rawInput, int& outHttpStatus)
{
    outHttpStatus = 200;
    const std::string collectionId = extractSteamCollectionId(rawInput);
    if (collectionId.empty()) {
        outHttpStatus = 400;
        return "{\"ok\":false,\"error\":\"Invalid Steam Workshop collection URL or ID.\"}";
    }

    auto fetchCollectionChildren = [&](const std::string& colId,
                                       std::vector<std::string>& outItemIds,
                                       std::vector<std::string>& outSubCollectionIds,
                                       std::string& err) -> bool {
        DWORD status = 0;
        std::string respBody;
        const std::string form = "collectioncount=1&publishedfileids%5B0%5D=" + colId;
        if (!winHttpPostForm(L"api.steampowered.com",
                             L"/ISteamRemoteStorage/GetCollectionDetails/v1/",
                             form, status, respBody, err)) {
            return false;
        }
        if (status != 200) {
            err = "Steam API HTTP " + std::to_string(status);
            return false;
        }
        const auto parsed = grml::parseJson(respBody);
        const auto* responseObj = parsed ? parsed->get("response") : nullptr;
        const auto* detailsArr  = responseObj ? responseObj->get("collectiondetails") : nullptr;
        if (!detailsArr || !detailsArr->isArray() ||
            std::get<grml::JsonArray>(detailsArr->data).empty()) {
            err = "Unexpected Steam collection response.";
            return false;
        }
        const auto& entry = std::get<grml::JsonArray>(detailsArr->data)[0];
        const int resCode = entry.get("result") ? entry.get("result")->asInt(0) : 0;
        if (resCode != 1) {
            err = "Steam collection not found or is private (result " + std::to_string(resCode) + ").";
            return false;
        }
        const auto* children = entry.get("children");
        if (children && children->isArray()) {
            for (const auto& ch : std::get<grml::JsonArray>(children->data)) {
                if (!ch.isObject()) continue;
                const std::string childId = ch.get("publishedfileid") ? ch.get("publishedfileid")->asString() : "";
                const int fileType        = ch.get("filetype") ? ch.get("filetype")->asInt(0) : 0;
                if (childId.empty()) continue;
                if (fileType == 2) {
                    outSubCollectionIds.push_back(childId);
                } else {
                    outItemIds.push_back(childId);
                }
            }
        }
        return true;
    };

    std::vector<std::string> rawItemIds;
    std::vector<std::string> subCollectionIds;
    std::string err;
    if (!fetchCollectionChildren(collectionId, rawItemIds, subCollectionIds, err)) {
        outHttpStatus = 502;
        return "{\"ok\":false,\"error\":\"" + grml::launcher_api::jsonEscape(err) + "\"}";
    }

    // Resolve 1 level of nested sub-collections if present
    for (const auto& subId : subCollectionIds) {
        std::vector<std::string> ignoredNested;
        std::string subErr;
        fetchCollectionChildren(subId, rawItemIds, ignoredNested, subErr);
    }

    // Deduplicate while preserving order
    std::vector<std::string> workshopIds;
    std::unordered_set<std::string> seen;
    for (const auto& id : rawItemIds) {
        if (seen.insert(id).second) {
            workshopIds.push_back(id);
        }
    }

    // Fetch collection title via GetPublishedFileDetails
    std::string title;
    {
        DWORD status = 0;
        std::string respBody;
        std::string metaErr;
        const std::string form = "itemcount=1&publishedfileids%5B0%5D=" + collectionId;
        if (winHttpPostForm(L"api.steampowered.com",
                             L"/ISteamRemoteStorage/GetPublishedFileDetails/v1/",
                             form, status, respBody, metaErr) && status == 200) {
            const auto parsed = grml::parseJson(respBody);
            const auto* responseObj = parsed ? parsed->get("response") : nullptr;
            const auto* detailsArr  = responseObj ? responseObj->get("publishedfiledetails") : nullptr;
            if (detailsArr && detailsArr->isArray() &&
                !std::get<grml::JsonArray>(detailsArr->data).empty()) {
                const auto& item0 = std::get<grml::JsonArray>(detailsArr->data)[0];
                if (const auto* t = item0.get("title")) {
                    title = t->asString();
                }
            }
        }
    }
    if (title.empty()) {
        title = "Steam Collection " + collectionId;
    }

    const std::string colUrl = "https://steamcommunity.com/sharedfiles/filedetails/?id=" + collectionId;
    std::string out = "{\"ok\":true,\"collectionId\":\"" + grml::launcher_api::jsonEscape(collectionId) +
                      "\",\"collectionUrl\":\"" + grml::launcher_api::jsonEscape(colUrl) +
                      "\",\"title\":\"" + grml::launcher_api::jsonEscape(title) +
                      "\",\"workshopIds\":[";
    for (size_t i = 0; i < workshopIds.size(); ++i) {
        if (i > 0) out += ',';
        out += "\"" + grml::launcher_api::jsonEscape(workshopIds[i]) + "\"";
    }
    out += "]}";
    return out;
}

std::string buildSuspectsJson(const std::vector<std::string>& logTail,
                              const std::string& werJson,
                              const std::vector<CachedModRef>& mods)
{
    struct Suspect {
        std::string severity;
        std::string modId;
        std::string modName;
        std::string reason;
        std::string source;
        std::string faultingModule;
    };
    std::vector<Suspect> out;
    std::vector<std::string> seen;

    auto add = [&](Suspect s) {
        const std::string k = s.severity + "|" + s.modName + "|" + s.reason;
        for (const auto& x : seen) if (x == k) return;
        seen.push_back(k);
        out.push_back(std::move(s));
    };

    const std::regex cgRe(R"(\[CrashGuard\]\s+FATAL\s+(0x[0-9A-Fa-f]+)\s+in\s+(\S+)\s+\([^)]+\)\s+->\s+Suspect mod:\s+(\S+)\s+\(([^)]+)\)\s+\[([^\]]+)\])");
    const std::regex errRe(R"(^\[[^\]]+\]\s+\[(ERROR|FATAL)\]\s+\[([^\]]+)\]\s+(.*)$)");

    for (const auto& line : logTail) {
        std::smatch m;
        if (std::regex_search(line, m, cgRe)) {
            add({"crash", m[4].str(), m[3].str(),
                 "Unhandled exception " + m[1].str() + " in " + m[2].str(),
                 "CrashGuard", m[5].str()});
            continue;
        }
        if (std::regex_match(line, m, errRe)) {
            const std::string sev = (m[1].str() == "FATAL") ? "crash" : "error";
            const std::string tag = m[2].str();
            const std::string msg = m[3].str();
            const std::string msgLo = toLowerAscii(msg);
            std::string matchedId;
            std::string matchedName = tag;
            for (const auto& mod : mods) {
                const std::string modNameLo = toLowerAscii(mod.name);
                const std::string modIdLo   = toLowerAscii(mod.id);
                std::string dllBase = std::filesystem::path(grml::utf8ToWide(mod.dllPath)).filename().string();
                if ((!modNameLo.empty() && msgLo.find(modNameLo) != std::string::npos) ||
                    (!modIdLo.empty() && msgLo.find(modIdLo) != std::string::npos) ||
                    (!dllBase.empty() && msgLo.find(toLowerAscii(dllBase)) != std::string::npos)) {
                    matchedId   = mod.id;
                    matchedName = mod.name;
                    break;
                }
            }
            add({sev, matchedId, matchedName, msg, "grml.log", ""});
        }
    }

    const auto wer = grml::parseJson(werJson);
    if (wer && wer->isObject() && wer->get("found") && wer->get("found")->asBool(false)) {
        const std::string modName = wer->get("faultingModuleName") ? wer->get("faultingModuleName")->asString() : "";
        const std::string modPath = wer->get("faultingModulePath") ? wer->get("faultingModulePath")->asString() : "";
        const std::string excCode = wer->get("exceptionCode") ? wer->get("exceptionCode")->asString() : "";
        const std::string offset  = wer->get("faultOffset") ? wer->get("faultOffset")->asString() : "";
        const std::string modNameLo = toLowerAscii(modName);
        const std::string modPathLo = toLowerAscii(modPath);
        std::string matchedId;
        std::string dispName = modName;
        for (const auto& mod : mods) {
            const std::string dllBase = toLowerAscii(std::filesystem::path(grml::utf8ToWide(mod.dllPath)).filename().string());
            if ((!dllBase.empty() && dllBase == modNameLo) ||
                (!modPathLo.empty() && toLowerAscii(mod.dllPath) == modPathLo)) {
                matchedId = mod.id;
                dispName  = mod.name;
                break;
            }
        }
        add({"crash", matchedId, dispName,
             "Windows WER: " + excCode + " at " + modName + " +" + offset,
             "Windows Event Log", modPath.empty() ? modName : modPath});
    }

    std::string j = "[";
    for (size_t i = 0; i < out.size(); ++i) {
        if (i > 0) j += ',';
        j += "{";
        j += "\"severity\":\"" + grml::launcher_api::jsonEscape(out[i].severity) + "\",";
        if (out[i].modId.empty()) j += "\"modId\":null,";
        else j += "\"modId\":\"" + grml::launcher_api::jsonEscape(out[i].modId) + "\",";
        j += "\"modName\":\"" + grml::launcher_api::jsonEscape(out[i].modName) + "\",";
        j += "\"reason\":\"" + grml::launcher_api::jsonEscape(out[i].reason) + "\",";
        j += "\"source\":\"" + grml::launcher_api::jsonEscape(out[i].source) + "\",";
        j += "\"faultingModule\":\"" + grml::launcher_api::jsonEscape(out[i].faultingModule) + "\"";
        j += "}";
    }
    j += "]";
    return j;
}

void updateCachedModsFromDiscoverJson(const std::string& discoverJson)
{
    const auto root = grml::parseJson(discoverJson);
    if (!root || !root->isObject()) return;
    const auto* modsArr = root->get("mods");
    if (!modsArr || !modsArr->isArray()) return;
    g_cachedMods.clear();
    for (const auto& item : std::get<grml::JsonArray>(modsArr->data)) {
        if (!item.isObject()) continue;
        CachedModRef m;
        m.id      = item.get("id") ? item.get("id")->asString() : "";
        m.name    = item.get("name") ? item.get("name")->asString() : "";
        // Crash attribution is a display surface: prefer the Workshop title.
        if (const auto* dn = item.get("displayName")) {
            const std::string display = dn->asString();
            if (!display.empty()) m.name = display;
        }
        m.dllPath = item.get("dllPath") ? item.get("dllPath")->asString() : "";
        if (!m.id.empty()) g_cachedMods.push_back(std::move(m));
    }
}

void sendHttpResponse(SOCKET sock, int statusCode, const char* statusText,
                      std::string_view contentType, std::string_view body,
                      std::string_view extraHeaders = {})
{
    std::string hdr;
    hdr.reserve(512 + extraHeaders.size());
    char top[256]{};
    const int topLen = std::snprintf(
        top, sizeof(top),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %.*s\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store\r\n",
        statusCode, statusText,
        static_cast<int>(contentType.size()), contentType.data(),
        body.size());
    hdr.append(top, static_cast<size_t>(topLen));
    if (!extraHeaders.empty()) hdr.append(extraHeaders);
    hdr.append("Connection: close\r\n\r\n");

    send(sock, hdr.data(), static_cast<int>(hdr.size()), 0);
    size_t sent = 0;
    while (sent < body.size()) {
        const int chunk = static_cast<int>(std::min<size_t>(body.size() - sent, 65536));
        const int n = send(sock, body.data() + sent, chunk, 0);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
}

std::string getHttpHeader(std::string_view hdrView, std::string_view lowerName)
{
    const std::string hdrLo = toLowerAscii(std::string(hdrView));
    const std::string needle = std::string("\r\n") + std::string(lowerName) + ":";
    size_t pos = hdrLo.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    while (pos < hdrView.size() && (hdrView[pos] == ' ' || hdrView[pos] == '\t')) ++pos;
    const size_t eol = hdrView.find("\r\n", pos);
    const size_t end = (eol == std::string_view::npos) ? hdrView.size() : eol;
    std::string val(hdrView.substr(pos, end - pos));
    while (!val.empty() && (val.back() == ' ' || val.back() == '\t')) val.pop_back();
    return val;
}

bool isLocalOriginAllowed(std::string_view origin)
{
    if (origin.empty()) return true;
    const std::string lo = toLowerAscii(std::string(origin));
    auto checkPrefix = [&](std::string_view p) {
        if (lo.rfind(p, 0) != 0) return false;
        if (lo.size() == p.size()) return true;
        const char next = lo[p.size()];
        return next == ':' || next == '/';
    };
    return checkPrefix("http://127.0.0.1") ||
           checkPrefix("http://localhost") ||
           checkPrefix("http://[::1]") ||
           checkPrefix("https://127.0.0.1") ||
           checkPrefix("https://localhost");
}

void writeMcpDiscoveryFile(const std::filesystem::path& dataDir, uint16_t port, bool enabled)
{
    const std::filesystem::path mcpJsonPath = dataDir / L"grml_mcp.json";
    if (!enabled || port == 0) {
        DeleteFileW(mcpJsonPath.c_str());
        return;
    }
    const std::string json =
        "{\n"
        "  \"enabled\": true,\n"
        "  \"port\": " + std::to_string(port) + ",\n"
        "  \"mcpUrl\": \"http://127.0.0.1:" + std::to_string(port) + "/mcp\",\n"
        "  \"pid\": " + std::to_string(GetCurrentProcessId()) + "\n"
        "}\n";
    grml::writeFileBytesW(mcpJsonPath, json);
}

// ============================================================================
// SteamCMD batch download service
// ============================================================================
// Reuses an existing SteamCMD install (and its cached login, if any) to
// download Workshop items for app 784150 into the game's workshop folder.
// Runs as a single background job at a time; the UI polls for progress.
// ============================================================================

struct SteamCmdResult {
    std::string id;
    bool        ok{false};
    std::string error;
};

struct SteamCmdJob {
    std::atomic<bool>       active{false};
    std::atomic<int>        completed{0};
    std::atomic<int>        total{0};
    std::string             currentId;
    uint64_t                currentStartedMs{0};
    std::vector<SteamCmdResult> results;
    std::mutex              m;
};

std::unordered_map<std::string, std::shared_ptr<SteamCmdJob>> g_steamJobs;
std::mutex                                                    g_steamJobsMutex;
std::atomic<uint64_t>                                         g_steamJobSeq{0};

bool pathExists(const std::filesystem::path& p)
{
    std::error_code ec;
    return std::filesystem::exists(p, ec) && !ec;
}

bool isNonEmptyDir(const std::filesystem::path& p)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(p, ec) || ec) return false;
    auto it = std::filesystem::directory_iterator(p, ec);
    return !ec && it != std::filesystem::directory_iterator{};
}

// Best-effort recursive size of a directory (0 if missing). Bounded to avoid
// pathological trees.
uint64_t dirSizeBytes(const std::filesystem::path& p)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(p, ec) || ec) return 0;
    uint64_t total = 0;
    std::filesystem::recursive_directory_iterator it(p, ec), end;
    while (!ec && it != end) {
        const auto& e = *it;
        if (e.is_regular_file(ec)) total += static_cast<uint64_t>(e.file_size(ec));
        it.increment(ec);
        if (total > (64ull << 20)) break;  // cap ~64 MB scanned
    }
    return total;
}

// Resolve the SteamCMD executable: explicit setting first, then PATH, then
// common install locations. Returns empty if not found.
std::filesystem::path findSteamCmdExe(const std::filesystem::path& settingPath)
{
    if (!settingPath.empty() && pathExists(settingPath)) return settingPath;

    // Search PATH for steamcmd.exe.
    const char* pathEnv = std::getenv("PATH");
    if (pathEnv) {
        std::string_view paths(pathEnv);
        size_t start = 0;
        while (start <= paths.size()) {
            size_t end = paths.find(';', start);
            if (end == std::string_view::npos) end = paths.size();
            std::string_view dir = paths.substr(start, end - start);
            if (!dir.empty()) {
                std::error_code ec;
                std::filesystem::path cand = std::filesystem::path(std::string(dir)) / L"steamcmd.exe";
                if (std::filesystem::is_regular_file(cand, ec)) return cand;
            }
            if (end == paths.size()) break;
            start = end + 1;
        }
    }

    const wchar_t* common[] = {
        L"C:\\steamcmd\\steamcmd.exe",
        L"C:\\Program Files (x86)\\steamcmd\\steamcmd.exe",
        L"C:\\Program Files\\steamcmd\\steamcmd.exe",
        L"C:\\SteamCMD\\steamcmd.exe",
    };
    for (const wchar_t* c : common) {
        std::error_code ec;
        std::filesystem::path cand(c);
        if (std::filesystem::is_regular_file(cand, ec)) return cand;
    }
    return {};
}

// Reads the most-recent cached login account from <steamcmd>\config\loginusers.vdf.
std::string readCachedLoginUser(const std::filesystem::path& steamCmdExe)
{
    const std::filesystem::path vdf = steamCmdExe.parent_path() / L"config" / L"loginusers.vdf";
    std::string raw;
    if (!grml::readFileBytesW(vdf, raw)) return {};

    auto quotedAfter = [](const std::string& line, std::string_view key) -> std::string {
        const size_t k = line.find(key);
        if (k == std::string::npos) return {};
        const size_t q1 = line.find('"', k + key.size());
        if (q1 == std::string::npos) return {};
        const size_t q2 = line.find('"', q1 + 1);
        if (q2 == std::string::npos) return {};
        return line.substr(q1 + 1, q2 - q1 - 1);
    };

    std::string curAccount;
    std::string recentAccount;
    size_t pos = 0;
    while (pos <= raw.size()) {
        size_t e = raw.find('\n', pos);
        if (e == std::string::npos) e = raw.size();
        const std::string line = raw.substr(pos, e - pos);
        pos = e + 1;
        if (line.find("AccountName") != std::string::npos) {
            const std::string a = quotedAfter(line, "AccountName");
            if (!a.empty()) curAccount = a;
        } else if (line.find("MostRecent") != std::string::npos) {
            const std::string v = quotedAfter(line, "MostRecent");
            if (v == "1" && !curAccount.empty()) recentAccount = curAccount;
        }
    }
    return recentAccount;
}

// Resolves where SteamCMD downloads should be placed: the configured
// steamcmd_dest_path (only when steamcmd_dest_enabled=1), otherwise the game's
// media_soviet\workshop_wip folder (native local Workshop content). Returns the
// path and a source tag.
std::pair<std::filesystem::path, std::string> resolveSteamCmdDest()
{
    grml::IniFile cfg;
    cfg.loadFromFile(grml::getAppDataDir(g_loaderDir) / L"grml.ini");
    const bool enabled = cfg.getBool("general", "steamcmd_dest_enabled", false);
    const std::string setting = enabled ? cfg.getString("general", "steamcmd_dest_path", "") : "";
    if (!setting.empty()) {
        const std::filesystem::path p = grml::utf8ToWide(setting);
        if (pathExists(p)) return {p, "setting"};
    }
    const grml::EffectiveGamePaths eff = grml::resolveEffectiveGamePaths(g_cachedGameDir, cfg);
    if (!eff.workshopWipRoot.empty()) return {eff.workshopWipRoot, "default"};
    if (!eff.overridesRoot.empty()) return {eff.overridesRoot, "default"};
    return {std::filesystem::path{}, "none"};
}

// Resolves the SteamCMD executable, honouring steamcmd_enabled (off → auto).
std::pair<std::filesystem::path, std::string> resolveSteamCmdExe()
{
    grml::IniFile cfg;
    cfg.loadFromFile(grml::getAppDataDir(g_loaderDir) / L"grml.ini");
    const bool enabled = cfg.getBool("general", "steamcmd_enabled", false);
    const std::string setting = enabled ? cfg.getString("general", "steamcmd_path", "") : "";
    const std::filesystem::path settingPath = setting.empty() ? std::filesystem::path{} : std::filesystem::path(grml::utf8ToWide(setting));
    const std::filesystem::path exe = findSteamCmdExe(settingPath);
    const std::string source = exe.empty() ? "none"
        : ((!settingPath.empty() && pathExists(settingPath)) ? "setting" : "auto");
    return {exe, source};
}

// Reads the bare [EnabledFiles] keys from grml_vfs.ini (one path per line).
std::vector<std::string> readEnabledFilesSection(const std::filesystem::path& iniPath)
{
    std::vector<std::string> keys;
    std::string raw;
    if (!grml::readFileBytesW(iniPath, raw)) return keys;
    bool inSection = false;
    size_t pos = 0;
    while (pos <= raw.size()) {
        size_t e = raw.find('\n', pos);
        if (e == std::string::npos) e = raw.size();
        std::string line = raw.substr(pos, e - pos);
        pos = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (line.empty()) continue;
        if (line[0] == '[') {
            inSection = (line.rfind("[EnabledFiles]", 0) == 0);
            continue;
        }
        if (inSection) keys.push_back(line);
    }
    return keys;
}

// Enables the given "local:<id>" packs (and their files, in per-file mode) and
// triggers a background VFS rebuild so the game loads them.
void enableVfsPacks(const std::vector<std::string>& packIds)
{
    if (packIds.empty()) return;
    const std::filesystem::path loaderDir = g_loaderDir;
    const std::filesystem::path iniPath   = loaderDir / L"grml_vfs.ini";

    const std::vector<std::string> existingFiles = readEnabledFilesSection(iniPath);
    const bool perFileMode = !existingFiles.empty();

    // Discover packs (no zip extraction) so we can see the new packs' files.
    grml::vfs::VfsIndex::get().build(loaderDir, g_cachedGameDir, false, {}, {});

    std::vector<std::string> orderedIds;
    std::unordered_map<std::string, bool> enabledMap;
    std::unordered_set<std::string> enabledFiles(existingFiles.begin(), existingFiles.end());
    const bool globalEnabled = grml::vfs::VfsIndex::get().isEnabled();

    for (const auto& p : grml::vfs::VfsIndex::get().packs()) {
        orderedIds.push_back(p.id);
        bool on = p.enabled;
        for (const auto& want : packIds) {
            if (p.id == want) {
                on = true;
                if (perFileMode) {
                    for (const auto& f : p.files) enabledFiles.insert(f.key);
                }
            }
        }
        enabledMap[p.id] = on;
    }

    grml::vfs::VfsIndex::saveConfig(loaderDir, globalEnabled, orderedIds, enabledMap, enabledFiles);
    grml::launcher_api::rebuildVfs(loaderDir, {});
    grml::launcher_log::info("vfs: auto-enabled packs=" + std::to_string(packIds.size()) +
                             (perFileMode ? " (per-file)" : " (legacy)"));
}

// Parses grml_launcher.log for successfully downloaded IDs ("steamcmd: id=<id> ok").
std::vector<std::string> parseDownloadedIds(const std::filesystem::path& dataDir)
{
    std::vector<std::string> ids;
    std::string raw;
    if (!grml::readFileBytesW(dataDir / L"grml_launcher.log", raw)) return ids;
    std::set<std::string> seen;
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t eol = raw.find('\n', pos);
        const std::string line = raw.substr(pos, (eol == std::string::npos ? raw.size() : eol) - pos);
        pos = (eol == std::string::npos) ? raw.size() : eol + 1;
        const size_t k = line.find("steamcmd: id=");
        if (k == std::string::npos) continue;
        const size_t s = k + 13;
        size_t e = s;
        while (e < line.size() && line[e] >= '0' && line[e] <= '9') ++e;
        if (e == s) continue;
        const std::string id = line.substr(s, e - s);
        // Must be an "ok" line (not failed/warn).
        if (line.find(" ok") == std::string::npos) continue;
        if (seen.insert(id).second) ids.push_back(id);
    }
    return ids;
}

// Deletes the given downloaded item folders and prunes them from the VFS config.
std::vector<std::string> cleanupDownloaded(const std::filesystem::path& loaderDir,
                                           const std::vector<std::string>& ids)
{
    std::vector<std::string> removed;
    if (ids.empty()) return removed;
    const auto destPair = resolveSteamCmdDest();
    const std::filesystem::path dest = destPair.first;
    const std::filesystem::path iniPath = loaderDir / L"grml_vfs.ini";
    const std::vector<std::string> existingFiles = readEnabledFilesSection(iniPath);
    const bool perFileMode = !existingFiles.empty();

    // Snapshot current VFS state before deleting.
    grml::vfs::VfsIndex::get().build(loaderDir, g_cachedGameDir, false, {}, {});
    const bool globalEnabled = grml::vfs::VfsIndex::get().isEnabled();

    std::vector<std::string> orderedIds;
    std::unordered_map<std::string, bool> enabledMap;
    std::unordered_set<std::string> enabledFiles(existingFiles.begin(), existingFiles.end());

    for (const auto& p : grml::vfs::VfsIndex::get().packs()) {
        bool isRemoved = false;
        for (const auto& id : ids) if (p.id == "local:" + id) isRemoved = true;
        if (isRemoved) {
            if (perFileMode) {
                for (const auto& f : p.files) {
                    enabledFiles.erase(f.key);
                    enabledFiles.erase(f.origin);
                }
            }
            continue;  // drop from order/enabled
        }
        orderedIds.push_back(p.id);
        enabledMap[p.id] = p.enabled;
    }

    // Delete the folders.
    for (const auto& id : ids) {
        if (dest.empty()) break;
        std::error_code ec;
        const std::filesystem::path target = dest / grml::utf8ToWide(id);
        if (std::filesystem::is_directory(target, ec)) {
            const auto n = std::filesystem::remove_all(target, ec);
            if (!ec) {
                removed.push_back(id);
                grml::launcher_log::info("cleanup: removed id=" + id + " files=" + std::to_string(n) +
                                         " from " + grml::wideToUtf8(dest.wstring()));
            } else {
                grml::launcher_log::warn("cleanup: id=" + id + " remove failed: " + ec.message());
            }
        }
    }

    grml::vfs::VfsIndex::saveConfig(loaderDir, globalEnabled, orderedIds, enabledMap, enabledFiles);
    grml::launcher_api::rebuildVfs(loaderDir, {});
    grml::launcher_log::info("cleanup: done removed=" + std::to_string(removed.size()) + "/" +
                             std::to_string(ids.size()));
    return removed;
}

// Runs one workshop_download_item and copies the result into workshopRoot.
bool runSteamCmdItem(const std::filesystem::path& steamCmdExe,
                     const std::string& loginUser,
                     const std::string& id,
                     const std::filesystem::path& stagingDir,
                     const std::filesystem::path& workshopRoot,
                     std::string& errOut)
{
    std::error_code ec;
    // SteamCMD always downloads Workshop content into its OWN steamapps folder.
    const std::filesystem::path contentDir = steamCmdExe.parent_path() / L"steamapps" / L"workshop" / L"content" / L"784150";
    const std::filesystem::path itemSrc    = contentDir / grml::utf8ToWide(id);
    // Fallback (in case a build honours force_install_dir into the staging dir).
    const std::filesystem::path itemSrcAlt = stagingDir / L"steamapps" / L"workshop" / L"content" / L"784150" / grml::utf8ToWide(id);
    const std::filesystem::path logPath    = stagingDir / (L"steamcmd_" + grml::utf8ToWide(id) + L".log");

    HANDLE hLog = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hLog == INVALID_HANDLE_VALUE) hLog = nullptr;
    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    const std::wstring user = loginUser.empty() ? L"anonymous" : grml::utf8ToWide(loginUser);
    const std::wstring cmd = L"\"" + steamCmdExe.wstring() + L"\" +login " + user +
                             L" +workshop_download_item 784150 " + grml::utf8ToWide(id) + L" +quit";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hLog ? hLog : nullptr;
    si.hStdError  = hLog ? hLog : nullptr;
    si.hStdInput  = hNul;

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    grml::launcher_log::info("steamcmd: id=" + id + " login=" + (loginUser.empty() ? "anonymous" : loginUser) +
                             " exe=" + grml::wideToUtf8(steamCmdExe.wstring()));

    BOOL ok = CreateProcessW(steamCmdExe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, steamCmdExe.parent_path().wstring().c_str(), &si, &pi);
    if (hNul) CloseHandle(hNul);
    if (!ok) {
        if (hLog) CloseHandle(hLog);
        errOut = "CreateProcessW failed";
        grml::launcher_log::error("steamcmd: id=" + id + " CreateProcessW failed");
        return false;
    }

    constexpr DWORD kTimeoutMs = 15u * 60u * 1000u;
    const DWORD wr = WaitForSingleObject(pi.hProcess, kTimeoutMs);
    const bool timedOut = (wr == WAIT_TIMEOUT);
    DWORD exitCode = 1;
    if (!timedOut) GetExitCodeProcess(pi.hProcess, &exitCode);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (hLog) CloseHandle(hLog);

    // Tail of the captured SteamCMD output, for diagnostics.
    std::string outTail;
    {
        std::string raw;
        if (grml::readFileBytesW(logPath, raw)) {
            const size_t n = std::min<size_t>(raw.size(), 400);
            outTail = raw.substr(raw.size() - n);
        }
    }
    auto lastLine = [&]() -> std::string {
        std::string s = outTail;
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        const size_t p = s.find_last_of('\n');
        return p == std::string::npos ? s : s.substr(p + 1);
    };

    if (timedOut) {
        errOut = "timed out";
        grml::launcher_log::warn("steamcmd: id=" + id + " timed out");
        return false;
    }

    const std::filesystem::path src = isNonEmptyDir(itemSrc) ? itemSrc
                                      : (isNonEmptyDir(itemSrcAlt) ? itemSrcAlt : std::filesystem::path{});
    if (src.empty()) {
        errOut = (exitCode != 0) ? "steamcmd exit " + std::to_string(exitCode)
                                 : "no content downloaded";
        if (!outTail.empty()) errOut += " — " + lastLine();
        grml::launcher_log::warn("steamcmd: id=" + id + " failed: " + errOut);
        return false;
    }

    // Copy the downloaded item into the game's workshop folder.
    const std::filesystem::path itemDst = workshopRoot / grml::utf8ToWide(id);
    std::filesystem::create_directories(workshopRoot, ec);
    ec.clear();
    std::filesystem::copy(src, itemDst,
                          std::filesystem::copy_options::recursive |
                              std::filesystem::copy_options::overwrite_existing,
                          ec);
    if (ec) {
        errOut = "copy failed";
        grml::launcher_log::error("steamcmd: id=" + id + " copy failed: " + ec.message());
        return false;
    }
    grml::launcher_log::info("steamcmd: id=" + id + " ok (exit " + std::to_string(exitCode) + ") -> " +
                             grml::wideToUtf8(itemDst.wstring()));
    return true;
}

void steamCmdWorker(std::string jobId,
                    std::vector<std::string> ids,
                    std::filesystem::path steamCmdExe,
                    std::string loginUser,
                    std::filesystem::path stagingDir,
                    std::filesystem::path destDir,
                    bool autoEnableVfs)
{
    auto jobIt = [&]() -> std::shared_ptr<SteamCmdJob> {
        std::lock_guard lk(g_steamJobsMutex);
        const auto it = g_steamJobs.find(jobId);
        return it == g_steamJobs.end() ? nullptr : it->second;
    };

    std::error_code ec;
    std::filesystem::create_directories(stagingDir, ec);
    std::filesystem::create_directories(destDir, ec);

    grml::launcher_log::info("steamcmd: job " + jobId + " start (" + std::to_string(ids.size()) +
                             " ids, login=" + (loginUser.empty() ? "anonymous" : loginUser) +
                             ", dest=" + grml::wideToUtf8(destDir.wstring()) + ")");

    std::vector<std::string> okIds;
    for (const auto& id : ids) {
        {
            auto job = jobIt();
            std::lock_guard lk(job->m);
            job->currentId = id;
            job->currentStartedMs = nowMs();
        }
        std::string err;
        bool ok = runSteamCmdItem(steamCmdExe, loginUser, id, stagingDir, destDir, err);
        // Retry once with anonymous if a cached account was used and failed.
        if (!ok && !loginUser.empty()) {
            ok = runSteamCmdItem(steamCmdExe, std::string{}, id, stagingDir, destDir, err);
            if (ok) err.clear();
        }
        if (ok) okIds.push_back(id);
        {
            auto job = jobIt();
            std::lock_guard lk(job->m);
            job->results.push_back({id, ok, err});
            job->completed.fetch_add(1);
        }
    }

    // Auto-enable in the VFS only for the media_overrides destination; the game
    // loads workshop_wip (and other folders) natively.
    if (autoEnableVfs && !okIds.empty()) {
        std::vector<std::string> packIds;
        for (const auto& id : okIds) packIds.push_back("local:" + id);
        enableVfsPacks(packIds);
    }

    auto job = jobIt();
    {
        std::lock_guard lk(job->m);
        job->currentId.clear();
    }
    job->active.store(false);

    int okCount = 0;
    {
        std::lock_guard lk(job->m);
        for (const auto& r : job->results) if (r.ok) ++okCount;
    }
    grml::launcher_log::info("steamcmd: job " + jobId + " done (" + std::to_string(okCount) + "/" +
                             std::to_string(ids.size()) + " installed)");
}

std::string steamCmdStatusJson()
{
    grml::IniFile cfg;
    cfg.loadFromFile(grml::getAppDataDir(g_loaderDir) / L"grml.ini");
    const bool enabled     = cfg.getBool("general", "steamcmd_enabled", false);
    const bool destEnabled = cfg.getBool("general", "steamcmd_dest_enabled", false);

    const auto exePair = resolveSteamCmdExe();
    const std::filesystem::path exe = exePair.first;
    const bool installed = !exe.empty();
    const std::string resolved = installed ? grml::wideToUtf8(exe.wstring()) : std::string{};
    const std::string source = exePair.second;
    const std::string cachedUser = installed ? readCachedLoginUser(exe) : std::string{};
    const auto destPair = resolveSteamCmdDest();
    const std::string destPath = destPair.first.empty() ? std::string{} : grml::wideToUtf8(destPair.first.wstring());
    const std::string destSource = destPair.second;

    std::string out = "{";
    out += "\"ok\":true,";
    out += "\"installed\":" + std::string(installed ? "true" : "false") + ",";
    out += "\"enabled\":" + std::string(enabled ? "true" : "false") + ",";
    out += "\"destEnabled\":" + std::string(destEnabled ? "true" : "false") + ",";
    out += "\"path\":\"" + grml::launcher_api::jsonEscape(resolved) + "\",";
    out += "\"source\":\"" + grml::launcher_api::jsonEscape(source) + "\",";
    out += "\"cachedUser\":\"" + grml::launcher_api::jsonEscape(cachedUser) + "\",";
    out += "\"destPath\":\"" + grml::launcher_api::jsonEscape(destPath) + "\",";
    out += "\"destSource\":\"" + grml::launcher_api::jsonEscape(destSource) + "\"";
    out += "}";
    return out;
}

void handleClient(SOCKET client)
{
    std::string reqBuf;
    reqBuf.reserve(4096);
    char tmp[4096];
    size_t headerEnd = std::string::npos;
    for (;;) {
        const int n = recv(client, tmp, sizeof(tmp), 0);
        if (n <= 0) break;
        reqBuf.append(tmp, static_cast<size_t>(n));
        headerEnd = reqBuf.find("\r\n\r\n");
        if (headerEnd != std::string::npos) break;
        if (reqBuf.size() > 1024 * 1024) break;
    }
    if (headerEnd == std::string::npos) {
        closesocket(client);
        return;
    }

    const std::string_view hdrView(reqBuf.data(), headerEnd);
    const size_t firstEol = hdrView.find("\r\n");
    const std::string_view reqLine = (firstEol == std::string_view::npos) ? hdrView : hdrView.substr(0, firstEol);

    const size_t sp1 = reqLine.find(' ');
    const size_t sp2 = (sp1 != std::string_view::npos) ? reqLine.find(' ', sp1 + 1) : std::string_view::npos;
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) {
        sendHttpResponse(client, 400, "Bad Request", "text/plain", "Bad Request");
        closesocket(client);
        return;
    }

    const std::string method(reqLine.substr(0, sp1));
    const std::string_view target = reqLine.substr(sp1 + 1, sp2 - (sp1 + 1));
    const size_t qPos = target.find('?');
    const std::string path(qPos == std::string_view::npos ? target : target.substr(0, qPos));
    const auto query = parseQuery(qPos == std::string_view::npos ? std::string_view{} : target.substr(qPos + 1));

    size_t contentLength = 0;
    {
        const std::string hdrLo = toLowerAscii(std::string(hdrView));
        const size_t clPos = hdrLo.find("content-length:");
        if (clPos != std::string::npos) {
            contentLength = static_cast<size_t>(std::strtoull(hdrLo.c_str() + clPos + 15, nullptr, 10));
        }
    }
    std::string body = reqBuf.substr(headerEnd + 4);
    while (body.size() < contentLength && body.size() < 4 * 1024 * 1024) {
        const int n = recv(client, tmp, sizeof(tmp), 0);
        if (n <= 0) break;
        body.append(tmp, static_cast<size_t>(n));
    }
    if (body.size() > contentLength && contentLength > 0) {
        body.resize(contentLength);
    }

    const std::filesystem::path dataDir = grml::getAppDataDir(g_loaderDir);

    if (method == "GET" && path == "/api/state") {
        std::lock_guard lock(g_apiMutex);
        const auto it = query.find("game");
        const std::filesystem::path gameOverride = (it != query.end())
            ? std::filesystem::path(grml::utf8ToWide(it->second))
            : std::filesystem::path{};
        const std::string discoverJson = grml::launcher_api::buildDiscoverJson(g_loaderDir, gameOverride, /*asyncVfs=*/true);
        updateCachedModsFromDiscoverJson(discoverJson);

        const auto logs = readLogTail(dataDir, 250);
        std::string logJson = "[";
        for (size_t i = 0; i < logs.size(); ++i) {
            if (i > 0) logJson += ',';
            logJson += "\"" + grml::launcher_api::jsonEscape(logs[i]) + "\"";
        }
        logJson += "]";

        // Parse grmlIni and vfs slices from discoverJson via json_min or extract top-level keys
        // Since discoverJson already contains "grmlIni" and "vfs", embed discovery and let JS/extract read them,
        // OR extract raw slices cleanly:
        const std::string playlistsJson = readPlaylistsRawJson(dataDir);
        const std::string latestSave = findMostRecentSaveFolder(discoverJson, dataDir);
        const std::string resp =
            "{\"discovery\":" + discoverJson +
            ",\"logTail\":" + logJson +
            ",\"playlists\":" + playlistsJson +
            ",\"latestSave\":\"" + grml::launcher_api::jsonEscape(latestSave) + "\"}";
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", resp);
    } else if (method == "GET" && path == "/api/vfs") {
        // Non-blocking read of the background-scanned Media VFS cache.
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8",
                         grml::launcher_api::getVfsStateJson());
    } else if (method == "GET" && path == "/api/latest-save") {
        std::lock_guard lock(g_apiMutex);
        std::filesystem::path gameDir = g_cachedGameDir;
        const auto it = query.find("game");
        if (it != query.end() && !it->second.empty()) {
            const std::filesystem::path gameOverride(grml::utf8ToWide(it->second));
            if (gameOverride.has_parent_path()) gameDir = gameOverride.parent_path();
        }
        const std::string latestSave = findMostRecentSaveFolderFromGameDir(gameDir, dataDir);
        const std::string resp =
            "{\"latestSave\":\"" + grml::launcher_api::jsonEscape(latestSave) + "\"}";
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", resp);
    } else if (method == "GET" && path == "/api/locales") {
        std::lock_guard lock(g_apiMutex);
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8",
                         buildLocalesListJson(g_loaderDir, dataDir));
    } else if (method == "GET" && path == "/api/check-update") {
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", checkGitHubReleaseJson());
    } else if (method == "POST" && path == "/api/update-offsets") {
        std::lock_guard lock(g_apiMutex);
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8",
                         updateOffsetsOtaJson(g_loaderDir, dataDir));
    } else if (method == "GET" && path == "/api/saves") {
        std::lock_guard lock(g_apiMutex);
        const auto it = query.find("game");
        const std::filesystem::path gameOverride = (it != query.end())
            ? std::filesystem::path(grml::utf8ToWide(it->second))
            : std::filesystem::path{};
        const std::string savesJson = grml::launcher_api::buildInspectSavesJson(g_loaderDir, gameOverride);
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", savesJson);
    } else if (method == "GET" && path == "/api/diagnostics") {
        std::lock_guard lock(g_apiMutex);
        const bool checkEvents  = query.count("checkEvents") && query.at("checkEvents") == "1";
        const bool checkProcess = checkEvents || (query.count("checkProcess") && query.at("checkProcess") == "1");
        const auto logs = readLogTail(dataDir, 250);
        std::vector<uint32_t> pids;
        if (checkProcess) pids = grml::launcher_api::getRunningSovietPids();
        const bool running = !pids.empty();
        bool lastPidAlive = false;
        for (uint32_t p : pids) if (p == g_lastLaunchPid) lastPidAlive = true;
        const bool exitedAfterLaunch = checkProcess && g_lastLaunchPid != 0 && !lastPidAlive &&
                                       ((nowMs() - g_lastLaunchMs) < 120000);
        bool hasCrashGuard = false;
        for (const auto& l : logs) if (l.find("[CrashGuard]") != std::string::npos) { hasCrashGuard = true; break; }
        std::string werJson = "{\"found\":false}";
        if (checkEvents || (exitedAfterLaunch && !hasCrashGuard)) {
            werJson = grml::launcher_api::buildCrashEventsJson();
        }
        const bool crashDetected = hasCrashGuard || exitedAfterLaunch || (werJson.find("\"found\":true") != std::string::npos);
        const std::string lastSave = crashDetected ? readSessionLastSave(dataDir) : std::string{};
        const std::string sessionTs = readSessionTimestamp(dataDir);
        const std::string suspects = buildSuspectsJson(logs, werJson, g_cachedMods);

        SYSTEMTIME st{};
        GetLocalTime(&st);
        char timeBuf[32]{};
        std::snprintf(timeBuf, sizeof(timeBuf), "%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);

        std::string pidsJson = "[";
        for (size_t i = 0; i < pids.size(); ++i) {
            if (i > 0) pidsJson += ',';
            pidsJson += std::to_string(pids[i]);
        }
        pidsJson += "]";

        std::string logJson = "[";
        for (size_t i = 0; i < logs.size(); ++i) {
            if (i > 0) logJson += ',';
            logJson += "\"" + grml::launcher_api::jsonEscape(logs[i]) + "\"";
        }
        logJson += "]";

        std::string resp = "{";
        resp += "\"running\":" + std::string(running ? "true" : "false") + ",";
        resp += "\"pids\":" + pidsJson + ",";
        resp += "\"lastLaunchPid\":" + (g_lastLaunchPid ? std::to_string(g_lastLaunchPid) : "null") + ",";
        resp += "\"exitedUnexpectedly\":" + std::string(exitedAfterLaunch ? "true" : "false") + ",";
        resp += "\"crashDetected\":" + std::string(crashDetected ? "true" : "false") + ",";
        resp += "\"lastLoadedSave\":\"" + grml::launcher_api::jsonEscape(lastSave) + "\",";
        resp += "\"sessionTimestamp\":\"" + grml::launcher_api::jsonEscape(sessionTs) + "\",";
        resp += "\"logTail\":" + logJson + ",";
        resp += "\"suspects\":" + suspects + ",";
        resp += "\"werCrash\":" + (werJson.find("\"found\":true") != std::string::npos ? werJson : "null") + ",";
        resp += "\"checkedAt\":\"" + std::string(timeBuf) + "\"";
        resp += "}";
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", resp);
    } else if (method == "GET" && path == "/api/logs") {
        std::lock_guard lock(g_apiMutex);
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", buildLogsListJson(dataDir));
    } else if (method == "GET" && path == "/api/log") {
        std::lock_guard lock(g_apiMutex);
        const auto it = query.find("name");
        const std::string name = (it != query.end()) ? it->second : std::string("grml.log");
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", readLogFileJson(dataDir, name));
    } else if (method == "POST" && path == "/api/config") {
        std::lock_guard lock(g_apiMutex);
        std::string outJson;
        const bool ok = grml::launcher_api::saveConfigFromJson(g_loaderDir, body, outJson);
        if (ok) {
            grml::IniFile cfg;
            cfg.loadFromFile(dataDir / L"grml.ini");
            const bool nowEnabled = cfg.getBool("general", "mcp_enabled", false);
            g_mcpEnabled.store(nowEnabled, std::memory_order_relaxed);
            writeMcpDiscoveryFile(dataDir, g_activePort.load(std::memory_order_relaxed), nowEnabled);
        }
        sendHttpResponse(client, ok ? 200 : 500, ok ? "OK" : "Error", "application/json; charset=utf-8", outJson);
    } else if (method == "POST" && path == "/api/vfs") {
        std::lock_guard lock(g_apiMutex);
        std::string outJson;
        const bool ok = grml::launcher_api::saveVfsFromJson(g_loaderDir, body, outJson);
        if (ok) {
            // Settings changed: rebuild the Media VFS index in the background so
            // the asset view can poll /api/vfs until it reflects the new state.
            grml::launcher_api::rebuildVfs(g_loaderDir, {});
        }
        sendHttpResponse(client, ok ? 200 : 500, ok ? "OK" : "Error", "application/json; charset=utf-8", outJson);
    } else if (method == "GET" && path == "/api/mod-ini") {
        std::lock_guard lock(g_apiMutex);
        const auto it = query.find("iniPath");
        const std::filesystem::path iniPath = (it != query.end())
            ? std::filesystem::path(grml::utf8ToWide(it->second))
            : std::filesystem::path{};
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", grml::launcher_api::readIniJson(iniPath));
    } else if (method == "POST" && path == "/api/mod-ini") {
        std::lock_guard lock(g_apiMutex);
        std::string outJson;
        const bool ok = grml::launcher_api::saveIniFromJson(body, outJson);
        sendHttpResponse(client, ok ? 200 : 500, ok ? "OK" : "Error", "application/json; charset=utf-8", outJson);
    } else if (method == "POST" && path == "/api/generate-schema") {
        std::lock_guard lock(g_apiMutex);
        std::string outJson;
        const bool ok = grml::launcher_api::generateSchemaFromJson(body, outJson);
        sendHttpResponse(client, ok ? 200 : 500, ok ? "OK" : "Error", "application/json; charset=utf-8", outJson);
    } else if (method == "GET" && path == "/api/mod-image") {
        const auto it = query.find("path");
        const std::string imgPath = (it != query.end()) ? it->second : "";
        const std::string lo = toLowerAscii(imgPath);
        const char* mime = nullptr;
        if (lo.ends_with(".png")) mime = "image/png";
        else if (lo.ends_with(".webp")) mime = "image/webp";
        else if (lo.ends_with(".jpg") || lo.ends_with(".jpeg")) mime = "image/jpeg";
        std::string bytes;
        if (!mime || !grml::readFileBytesW(grml::utf8ToWide(imgPath), bytes)) {
            sendHttpResponse(client, 404, "Not Found", "text/plain", "Not Found");
        } else {
            sendHttpResponse(client, 200, "OK", mime, bytes);
        }
    } else if (method == "GET" && path == "/api/browse-game") {
        const auto it = query.find("current");
        std::wstring initialDir;
        if (it != query.end() && !it->second.empty()) {
            const std::filesystem::path p = grml::utf8ToWide(it->second);
            if (std::filesystem::exists(p.parent_path())) {
                initialDir = p.parent_path().wstring();
            }
        }
        wchar_t fileBuf[MAX_PATH * 4]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize     = sizeof(ofn);
        ofn.lpstrFilter     = L"SOVIET64.exe\0SOVIET64.exe\0Executables (*.exe)\0*.exe\0All Files\0*.*\0";
        ofn.lpstrFile       = fileBuf;
        ofn.nMaxFile        = _countof(fileBuf);
        ofn.lpstrInitialDir = initialDir.empty() ? nullptr : initialDir.c_str();
        ofn.lpstrTitle      = L"Locate SOVIET64.exe";
        ofn.Flags           = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            const std::string chosen = grml::wideToUtf8(fileBuf);
            sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8",
                             "{\"ok\":true,\"path\":\"" + grml::launcher_api::jsonEscape(chosen) + "\"}");
        } else {
            sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", "{\"ok\":false,\"cancelled\":true}");
        }
    } else if (method == "GET" && path == "/api/browse-folder") {
        const auto it = query.find("current");
        std::wstring initialDir;
        if (it != query.end() && !it->second.empty()) {
            const std::filesystem::path p = grml::utf8ToWide(it->second);
            std::error_code ec;
            if (std::filesystem::is_directory(p, ec)) {
                initialDir = p.wstring();
            } else if (p.has_parent_path() && std::filesystem::is_directory(p.parent_path(), ec)) {
                initialDir = p.parent_path().wstring();
            }
        }
        const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::string chosenUtf8;
        bool picked = false;
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) && dlg) {
            DWORD opts = 0;
            if (SUCCEEDED(dlg->GetOptions(&opts))) {
                dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
            }
            dlg->SetTitle(L"Select Folder");
            if (!initialDir.empty()) {
                IShellItem* initItem = nullptr;
                if (SUCCEEDED(SHCreateItemFromParsingName(initialDir.c_str(), nullptr, IID_PPV_ARGS(&initItem))) && initItem) {
                    dlg->SetFolder(initItem);
                    initItem->Release();
                }
            }
            if (SUCCEEDED(dlg->Show(nullptr))) {
                IShellItem* resItem = nullptr;
                if (SUCCEEDED(dlg->GetResult(&resItem)) && resItem) {
                    PWSTR pszPath = nullptr;
                    if (SUCCEEDED(resItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
                        chosenUtf8 = grml::wideToUtf8(pszPath);
                        picked = !chosenUtf8.empty();
                        CoTaskMemFree(pszPath);
                    }
                    resItem->Release();
                }
            }
            dlg->Release();
        }
        if (SUCCEEDED(coHr)) CoUninitialize();
        if (picked) {
            sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8",
                             "{\"ok\":true,\"path\":\"" + grml::launcher_api::jsonEscape(chosenUtf8) + "\"}");
        } else {
            sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", "{\"ok\":false,\"cancelled\":true}");
        }
    } else if (method == "GET" && path == "/api/steamcmd-status") {
        std::lock_guard lock(g_apiMutex);
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", steamCmdStatusJson());
    } else if (method == "POST" && path == "/api/steamcmd-download") {
        std::lock_guard lock(g_apiMutex);
        const auto root = grml::parseJson(body);
        std::vector<std::string> ids;
        if (root && root->get("ids") && root->get("ids")->isArray()) {
            ids = root->get("ids")->asStringArray();
        }
        if (ids.empty()) {
            sendHttpResponse(client, 400, "Bad Request", "application/json", "{\"ok\":false,\"error\":\"No ids\"}");
            return;
        }
        const auto exePair = resolveSteamCmdExe();
        const std::filesystem::path exe = exePair.first;
        if (exe.empty()) {
            grml::launcher_log::warn("steamcmd: download requested but steamcmd.exe not found");
            sendHttpResponse(client, 400, "Bad Request", "application/json",
                             "{\"ok\":false,\"error\":\"SteamCMD not found\"}");
            return;
        }
        const auto destPair = resolveSteamCmdDest();
        const std::filesystem::path destDir = destPair.first;
        if (destDir.empty()) {
            grml::launcher_log::warn("steamcmd: download requested but destination folder not resolved");
            sendHttpResponse(client, 400, "Bad Request", "application/json",
                             "{\"ok\":false,\"error\":\"Destination folder not resolved\"}");
            return;
        }
        // Only auto-enable in the VFS when downloading into media_overrides.
        bool autoEnableVfs = false;
        {
            grml::IniFile vcfg;
            vcfg.loadFromFile(dataDir / L"grml.ini");
            const grml::EffectiveGamePaths eff = grml::resolveEffectiveGamePaths(g_cachedGameDir, vcfg);
            autoEnableVfs = (!eff.overridesRoot.empty() && destDir == eff.overridesRoot);
        }
        // Only one job at a time (SteamCMD is single-instance).
        {
            std::lock_guard lk(g_steamJobsMutex);
            for (const auto& kv : g_steamJobs) {
                if (kv.second->active.load()) {
                    sendHttpResponse(client, 409, "Conflict", "application/json",
                                     "{\"ok\":false,\"error\":\"A download is already running\"}");
                    return;
                }
            }
        }
        const std::string jobId = "s" + std::to_string(++g_steamJobSeq);
        auto job = std::make_shared<SteamCmdJob>();
        job->total.store(static_cast<int>(ids.size()));
        job->active.store(true);
        {
            std::lock_guard lk(g_steamJobsMutex);
            g_steamJobs[jobId] = job;
        }
        const std::string loginUser = readCachedLoginUser(exe);
        const std::filesystem::path stagingDir = dataDir / L"steamcmd_stage";
        std::thread(steamCmdWorker, jobId, ids, exe, loginUser, stagingDir, destDir, autoEnableVfs).detach();
        sendHttpResponse(client, 200, "OK", "application/json",
                         "{\"ok\":true,\"jobId\":\"" + jobId + "\"}");
    } else if (method == "GET" && path == "/api/steamcmd-job") {
        std::lock_guard lock(g_apiMutex);
        const auto it = query.find("id");
        const std::string jobId = (it != query.end()) ? it->second : std::string{};
        std::shared_ptr<SteamCmdJob> job;
        {
            std::lock_guard lk(g_steamJobsMutex);
            const auto j = g_steamJobs.find(jobId);
            if (j != g_steamJobs.end()) job = j->second;
        }
        if (!job) {
            sendHttpResponse(client, 200, "OK", "application/json", "{\"ok\":false,\"error\":\"Job not found\"}");
            return;
        }
        std::string currentId;
        uint64_t currentStartedMs = 0;
        std::vector<SteamCmdResult> results;
        {
            std::lock_guard lk(job->m);
            currentId = job->currentId;
            currentStartedMs = job->currentStartedMs;
            results = job->results;
        }
        const bool active = job->active.load();
        const uint64_t elapsedMs = (active && currentStartedMs) ? (nowMs() - currentStartedMs) : 0;

        // Live SteamCMD output tail for the active item.
        std::string currentOutput;
        uint64_t currentBytes = 0;
        if (active && !currentId.empty()) {
            std::string raw;
            const std::filesystem::path logPath = dataDir / L"steamcmd_stage" / (L"steamcmd_" + grml::utf8ToWide(currentId) + L".log");
            if (grml::readFileBytesW(logPath, raw)) {
                const size_t n = std::min<size_t>(raw.size(), 400);
                std::string tail = raw.substr(raw.size() - n);
                while (!tail.empty() && (tail.back() == '\n' || tail.back() == '\r')) tail.pop_back();
                const size_t p = tail.find_last_of('\n');
                currentOutput = (p == std::string::npos) ? tail : tail.substr(p + 1);
            }
            const auto exePair = resolveSteamCmdExe();
            if (!exePair.first.empty()) {
                currentBytes = dirSizeBytes(exePair.first.parent_path() / L"steamapps" / L"workshop" / L"content" / L"784150" / grml::utf8ToWide(currentId));
            }
        }

        std::string out = "{";
        out += "\"ok\":true,";
        out += "\"active\":" + std::string(active ? "true" : "false") + ",";
        out += "\"indeterminate\":" + std::string(active ? "true" : "false") + ",";
        out += "\"completed\":" + std::to_string(job->completed.load()) + ",";
        out += "\"total\":" + std::to_string(job->total.load()) + ",";
        out += "\"elapsedMs\":" + std::to_string(elapsedMs) + ",";
        out += "\"currentBytes\":" + std::to_string(currentBytes) + ",";
        out += "\"currentOutput\":\"" + grml::launcher_api::jsonEscape(currentOutput) + "\",";
        out += "\"currentId\":\"" + grml::launcher_api::jsonEscape(currentId) + "\",";
        out += "\"results\":[";
        for (size_t i = 0; i < results.size(); ++i) {
            if (i > 0) out += ',';
            out += "{\"id\":\"" + grml::launcher_api::jsonEscape(results[i].id) + "\",";
            out += "\"ok\":" + std::string(results[i].ok ? "true" : "false") + ",";
            out += "\"error\":\"" + grml::launcher_api::jsonEscape(results[i].error) + "\"}";
        }
        out += "]}";
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", out);
    } else if (method == "GET" && path == "/api/steamcmd-cleanup-preview") {
        std::lock_guard lock(g_apiMutex);
        const auto ids = parseDownloadedIds(dataDir);
        const auto destPair = resolveSteamCmdDest();
        const std::filesystem::path dest = destPair.first;
        std::vector<std::string> existing;
        for (const auto& id : ids) {
            std::error_code ec;
            if (std::filesystem::is_directory(dest / grml::utf8ToWide(id), ec)) existing.push_back(id);
        }
        std::string out = "{";
        out += "\"ok\":true,";
        out += "\"destPath\":\"" + grml::launcher_api::jsonEscape(dest.empty() ? std::string{} : grml::wideToUtf8(dest.wstring())) + "\",";
        out += "\"ids\":[";
        for (size_t i = 0; i < existing.size(); ++i) { if (i) out += ','; out += "\"" + grml::launcher_api::jsonEscape(existing[i]) + "\""; }
        out += "]}";
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", out);
    } else if (method == "POST" && path == "/api/steamcmd-cleanup") {
        std::lock_guard lock(g_apiMutex);
        const auto root = grml::parseJson(body);
        std::vector<std::string> ids;
        if (root && root->get("ids") && root->get("ids")->isArray()) ids = root->get("ids")->asStringArray();
        const auto removed = cleanupDownloaded(g_loaderDir, ids);
        std::string out = "{\"ok\":true,\"removed\":[";
        for (size_t i = 0; i < removed.size(); ++i) { if (i) out += ','; out += "\"" + grml::launcher_api::jsonEscape(removed[i]) + "\""; }
        out += "]}";
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", out);
    } else if (method == "GET" && path == "/api/browse-steamcmd") {
        const auto it = query.find("current");
        std::wstring initialDir;
        if (it != query.end() && !it->second.empty()) {
            const std::filesystem::path p = grml::utf8ToWide(it->second);
            if (std::filesystem::exists(p.parent_path())) initialDir = p.parent_path().wstring();
        }
        wchar_t fileBuf[MAX_PATH * 4]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize     = sizeof(ofn);
        ofn.lpstrFilter     = L"SteamCMD (steamcmd.exe)\0steamcmd.exe\0Executables (*.exe)\0*.exe\0All Files\0*.*\0";
        ofn.lpstrFile       = fileBuf;
        ofn.nMaxFile        = _countof(fileBuf);
        ofn.lpstrInitialDir = initialDir.empty() ? nullptr : initialDir.c_str();
        ofn.lpstrTitle      = L"Locate steamcmd.exe";
        ofn.Flags           = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            const std::string chosen = grml::wideToUtf8(fileBuf);
            sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8",
                             "{\"ok\":true,\"path\":\"" + grml::launcher_api::jsonEscape(chosen) + "\"}");
        } else {
            sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", "{\"ok\":false,\"cancelled\":true}");
        }
    } else if (method == "POST" && path == "/api/open-url") {
        const auto root = grml::parseJson(body);
        const std::string openUrl = (root && root->get("url")) ? root->get("url")->asString() : "";
        if (openUrl.rfind("https://steamcommunity.com/", 0) != 0 &&
            openUrl.rfind("steam://url/CommunityFilePage/", 0) != 0 &&
            openUrl.rfind("https://github.com/ZydraHydra/GloriousRepublicModLoader", 0) != 0 &&
            openUrl.rfind("https://zydrahydra.github.io/GloriousRepublicModLoader", 0) != 0) {
            sendHttpResponse(client, 400, "Bad Request", "application/json", "{\"ok\":false,\"error\":\"Unsupported URL\"}");
        } else {
            auto isSteamRunning = []() -> bool {
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
                if (snap == INVALID_HANDLE_VALUE) return false;
                PROCESSENTRY32W pe{};
                pe.dwSize = sizeof(pe);
                bool found = false;
                if (Process32FirstW(snap, &pe)) {
                    do {
                        if (_wcsicmp(pe.szExeFile, L"steam.exe") == 0) {
                            found = true;
                            break;
                        }
                    } while (Process32NextW(snap, &pe));
                }
                CloseHandle(snap);
                return found;
            };

            std::string targetUrl = openUrl;
            bool openedInSteam = (openUrl.rfind("steam://", 0) == 0);
            if (openUrl.rfind("https://steamcommunity.com/", 0) == 0 &&
                openUrl.find("filedetails/") != std::string::npos) {
                const std::string wsId = extractSteamCollectionId(openUrl);
                if (!wsId.empty() && isSteamRunning()) {
                    targetUrl = "steam://url/CommunityFilePage/" + wsId;
                    openedInSteam = true;
                }
            }
            ShellExecuteW(nullptr, L"open", grml::utf8ToWide(targetUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            sendHttpResponse(client, 200, "OK", "application/json",
                             std::string("{\"ok\":true,\"openedInSteam\":") + (openedInSteam ? "true" : "false") + "}");
        }
    } else if (method == "POST" && path == "/api/open-folder") {
        const auto root = grml::parseJson(body);
        const std::string targetPath = (root && root->get("path")) ? root->get("path")->asString() : "";
        std::error_code ec;
        const std::filesystem::path wpath = grml::utf8ToWide(targetPath);
        if (targetPath.empty() || (!std::filesystem::is_directory(wpath, ec) && !std::filesystem::is_regular_file(wpath, ec))) {
            sendHttpResponse(client, 400, "Bad Request", "application/json",
                             "{\"ok\":false,\"error\":\"Path not found\"}");
        } else {
            ShellExecuteW(nullptr, L"open", wpath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            sendHttpResponse(client, 200, "OK", "application/json", "{\"ok\":true}");
        }
    } else if (method == "POST" && path == "/api/playlists") {
        std::lock_guard lock(g_apiMutex);
        const auto req = grml::parseJson(body);
        const std::string action = (req && req->get("action")) ? req->get("action")->asString() : "";
        const std::string name   = (req && req->get("name")) ? req->get("name")->asString() : "";
        const auto reqNames      = (req && req->get("names")) ? req->get("names")->asStringArray() : std::vector<std::string>{};
        std::unordered_set<std::string> deleteSet;
        if (action == "delete") {
            deleteSet.insert(reqNames.begin(), reqNames.end());
        }

        struct PlaylistRecord {
            std::string name;
            std::vector<std::string> enabledIds;
            std::vector<std::string> loadOrder;
            std::vector<std::string> workshopIds;
            std::string source;
            std::string collectionId;
            std::string collectionUrl;
        };

        const auto existing = grml::parseJson(readPlaylistsRawJson(dataDir));
        std::vector<PlaylistRecord> items;
        int replaceIdx = -1;
        if (existing && existing->isArray()) {
            for (const auto& el : std::get<grml::JsonArray>(existing->data)) {
                if (!el.isObject()) continue;
                const std::string n = el.get("name") ? el.get("name")->asString() : "";
                if (n.empty() || deleteSet.count(n)) continue;
                if (action == "delete" && n == name) continue;
                PlaylistRecord rec;
                rec.name          = n;
                rec.enabledIds    = el.get("enabledIds") ? el.get("enabledIds")->asStringArray() : std::vector<std::string>{};
                rec.loadOrder     = el.get("loadOrder") ? el.get("loadOrder")->asStringArray() : std::vector<std::string>{};
                rec.workshopIds   = el.get("workshopIds") ? el.get("workshopIds")->asStringArray() : std::vector<std::string>{};
                rec.source        = el.get("source") ? el.get("source")->asString() : "";
                rec.collectionId  = el.get("collectionId") ? el.get("collectionId")->asString() : "";
                rec.collectionUrl = el.get("collectionUrl") ? el.get("collectionUrl")->asString() : "";
                if (action != "reorder" && n == name) {
                    replaceIdx = static_cast<int>(items.size());
                }
                items.push_back(std::move(rec));
            }
        }
        if (action == "reorder") {
            std::vector<PlaylistRecord> reordered;
            reordered.reserve(items.size());
            std::vector<bool> used(items.size(), false);
            for (const auto& targetName : reqNames) {
                for (size_t i = 0; i < items.size(); ++i) {
                    if (!used[i] && items[i].name == targetName) {
                        used[i] = true;
                        reordered.push_back(std::move(items[i]));
                        break;
                    }
                }
            }
            for (size_t i = 0; i < items.size(); ++i) {
                if (!used[i]) {
                    reordered.push_back(std::move(items[i]));
                }
            }
            items = std::move(reordered);
        } else if (action != "delete" && !name.empty()) {
            PlaylistRecord rec;
            rec.name          = name;
            rec.enabledIds    = (req && req->get("enabledIds")) ? req->get("enabledIds")->asStringArray() : std::vector<std::string>{};
            rec.loadOrder     = (req && req->get("loadOrder")) ? req->get("loadOrder")->asStringArray() : std::vector<std::string>{};
            rec.workshopIds   = (req && req->get("workshopIds")) ? req->get("workshopIds")->asStringArray() : std::vector<std::string>{};
            rec.source        = (req && req->get("source")) ? req->get("source")->asString() : "";
            rec.collectionId  = (req && req->get("collectionId")) ? req->get("collectionId")->asString() : "";
            rec.collectionUrl = (req && req->get("collectionUrl")) ? req->get("collectionUrl")->asString() : "";
            if (replaceIdx >= 0) {
                items[static_cast<size_t>(replaceIdx)] = std::move(rec);
            } else {
                items.push_back(std::move(rec));
            }
        }

        auto appendJsonStrArr = [](std::string& dst, const std::vector<std::string>& arr) {
            dst += '[';
            for (size_t j = 0; j < arr.size(); ++j) {
                if (j > 0) dst += ',';
                dst += "\"" + grml::launcher_api::jsonEscape(arr[j]) + "\"";
            }
            dst += ']';
        };

        std::string out = "[\n";
        for (size_t i = 0; i < items.size(); ++i) {
            if (i > 0) out += ",\n";
            const auto& r = items[i];
            out += "  {\"name\":\"" + grml::launcher_api::jsonEscape(r.name) + "\",\"enabledIds\":";
            appendJsonStrArr(out, r.enabledIds);
            if (!r.loadOrder.empty()) {
                out += ",\"loadOrder\":";
                appendJsonStrArr(out, r.loadOrder);
            }
            if (!r.workshopIds.empty()) {
                out += ",\"workshopIds\":";
                appendJsonStrArr(out, r.workshopIds);
            }
            if (!r.source.empty()) {
                out += ",\"source\":\"" + grml::launcher_api::jsonEscape(r.source) + "\"";
            }
            if (!r.collectionId.empty()) {
                out += ",\"collectionId\":\"" + grml::launcher_api::jsonEscape(r.collectionId) + "\"";
            }
            if (!r.collectionUrl.empty()) {
                out += ",\"collectionUrl\":\"" + grml::launcher_api::jsonEscape(r.collectionUrl) + "\"";
            }
            out += "}";
        }
        out += "\n]\n";
        grml::writeFileBytesW(dataDir / L"grml_playlists.json", out);
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", "{\"ok\":true,\"playlists\":" + out + "}");
    } else if (method == "POST" && path == "/api/playlists/import-steam") {
        const auto req = grml::parseJson(body);
        const std::string colInput = (req && req->get("collection")) ? req->get("collection")->asString() : "";
        int status = 200;
        const std::string resJson = fetchSteamCollectionJson(colInput, status);
        sendHttpResponse(client, status, status == 200 ? "OK" : "Error",
                         "application/json; charset=utf-8", resJson);
    } else if (method == "GET" && path == "/api/mcp-info") {
        const bool en = g_mcpEnabled.load(std::memory_order_relaxed);
        const uint16_t port = g_activePort.load(std::memory_order_relaxed);
        const std::string resp =
            "{\"enabled\":" + std::string(en ? "true" : "false") +
            ",\"port\":" + std::to_string(port) +
            ",\"mcpUrl\":\"http://127.0.0.1:" + std::to_string(port) + "/mcp\"}";
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", resp);
    } else if (path == "/mcp") {
        const std::string origin = getHttpHeader(hdrView, "origin");
        if (!isLocalOriginAllowed(origin)) {
            sendHttpResponse(client, 403, "Forbidden", "application/json; charset=utf-8",
                             "{\"error\":\"Forbidden origin\"}");
        } else if (!g_mcpEnabled.load(std::memory_order_relaxed)) {
            sendHttpResponse(client, 403, "Forbidden", "application/json; charset=utf-8",
                             "{\"error\":\"MCP server is disabled in GRML Settings (mcp_enabled=0).\"}");
        } else if (method == "POST") {
            std::lock_guard lock(g_apiMutex);
            const std::string sid = getHttpHeader(hdrView, "mcp-session-id");
            const auto mcpRes = grml::mcp::handlePost(g_loaderDir, sid, body);
            std::string extra;
            if (!mcpRes.sessionId.empty()) {
                extra = "Mcp-Session-Id: " + mcpRes.sessionId + "\r\n";
            }
            sendHttpResponse(client, mcpRes.statusCode, mcpRes.statusText.c_str(),
                             mcpRes.contentType, mcpRes.body, extra);
        } else if (method == "GET") {
            const char* sseHdr =
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: text/event-stream\r\n"
                "Cache-Control: no-cache\r\n"
                "Connection: keep-alive\r\n\r\n";
            send(client, sseHdr, static_cast<int>(std::strlen(sseHdr)), 0);
            const char* ping = ": connected\n\n";
            if (send(client, ping, static_cast<int>(std::strlen(ping)), 0) > 0) {
                int ticks = 0;
                while (g_running.load(std::memory_order_relaxed)) {
                    Sleep(500);
                    if (++ticks >= 30) {
                        ticks = 0;
                        const char* ka = ": keepalive\n\n";
                        if (send(client, ka, static_cast<int>(std::strlen(ka)), 0) <= 0) break;
                    }
                }
            }
        } else if (method == "DELETE") {
            const std::string sid = getHttpHeader(hdrView, "mcp-session-id");
            grml::mcp::closeSession(sid);
            sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", "{\"ok\":true}");
        } else {
            sendHttpResponse(client, 405, "Method Not Allowed", "text/plain", "Method Not Allowed");
        }
    } else if (method == "GET" && path == "/api/backup-progress") {
        sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8",
                         grml::launcher_api::buildBackupProgressJson());
    } else if (method == "POST" && path == "/api/launch") {
        std::lock_guard lock(g_apiMutex);
        const auto req = grml::parseJson(body);
        const std::string autoLoadSave = (req && req->get("autoLoadSave"))
            ? req->get("autoLoadSave")->asString()
            : std::string{};
        const std::filesystem::path sessionPath = dataDir / L"grml_session.json";
        if (!autoLoadSave.empty()) {
            const std::string sessionJson =
                "{\n  \"last_loaded_save\": \"\",\n  \"auto_load_save\": \"" +
                grml::launcher_api::jsonEscape(autoLoadSave) + "\"\n}\n";
            grml::writeFileBytesW(sessionPath, sessionJson);
        } else {
            DeleteFileW(sessionPath.c_str());
        }
        const std::filesystem::path gameExe = (req && req->get("gameExe"))
            ? std::filesystem::path(grml::utf8ToWide(req->get("gameExe")->asString()))
            : std::filesystem::path{};
        const auto tempDisabledIds = (req && req->get("tempDisabledIds"))
            ? req->get("tempDisabledIds")->asStringArray()
            : std::vector<std::string>{};
        const auto res = grml::launcher_api::launchGame(g_loaderDir, gameExe, tempDisabledIds);
        if (res.ok && res.processId != 0) {
            g_lastLaunchPid = res.processId;
            g_lastLaunchMs  = nowMs();
        }
        sendHttpResponse(client, res.ok ? 200 : 500, res.ok ? "OK" : "Error",
                         "application/json; charset=utf-8", res.json);
    } else if (method == "GET") {
        const std::string lookup = (path == "/") ? "/index.html" : path;
        // Allow external locale JSON files in %LOCALAPPDATA%\GRML\locales\ or <loaderDir>\locales\
        // to override or extend embedded translations without rebuilding.
        if (lookup.starts_with("/locales/") && lookup.ends_with(".json")) {
            const std::string rel = lookup.substr(9);
            if (!rel.empty() && rel.find('/') == std::string::npos &&
                rel.find('\\') == std::string::npos && rel.find("..") == std::string::npos) {
                const std::wstring wrel = grml::utf8ToWide(rel);
                std::string extBytes;
                if (grml::readFileBytesW(dataDir / L"locales" / wrel, extBytes) ||
                    grml::readFileBytesW(g_loaderDir / L"locales" / wrel, extBytes)) {
                    sendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", extBytes);
                    closesocket(client);
                    return;
                }
            }
        }
        const auto assets = grml::generated::embeddedUiAssets();
        const grml::generated::EmbeddedUiAsset* matched  = nullptr;
        const grml::generated::EmbeddedUiAsset* fallback = nullptr;
        for (const auto& a : assets) {
            if (lookup == a.urlPath) { matched = &a; break; }
            if (std::strcmp(a.urlPath, "/index.html") == 0) fallback = &a;
        }
        const auto* chosen = matched ? matched : fallback;
        if (!chosen) {
            sendHttpResponse(client, 404, "Not Found", "text/plain", "UI assets not embedded");
        } else {
            sendHttpResponse(client, 200, "OK", chosen->mimeType,
                             std::string_view(reinterpret_cast<const char*>(chosen->data), chosen->size));
        }
    } else {
        sendHttpResponse(client, 404, "Not Found", "text/plain", "Not Found");
    }

    closesocket(client);
}

void acceptLoop()
{
    while (g_running.load(std::memory_order_relaxed)) {
        SOCKET client = accept(g_listenSock, nullptr, nullptr);
        if (client == INVALID_SOCKET) break;
        std::thread(handleClient, client).detach();
    }
}

} // namespace

bool start(const std::filesystem::path& loaderDir, uint16_t& outPort, const StartOptions& opts)
{
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;

    g_loaderDir = loaderDir;
    const std::filesystem::path dataDir = grml::getAppDataDir(loaderDir);
    grml::IniFile cfg;
    cfg.loadFromFile(dataDir / L"grml.ini");
    const bool mcpEnabled = (opts.mcpOverride >= 0)
        ? (opts.mcpOverride == 1)
        : cfg.getBool("general", "mcp_enabled", false);
    g_mcpEnabled.store(mcpEnabled, std::memory_order_relaxed);

    uint16_t bindPort = opts.preferredPort;
    if (bindPort == 0 && mcpEnabled) {
        const int cfgPort = cfg.getInt("general", "mcp_port", 38420);
        if (cfgPort > 0 && cfgPort <= 65535) bindPort = static_cast<uint16_t>(cfgPort);
    }

    g_listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_listenSock == INVALID_SOCKET) return false;

    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons(bindPort);
    if (bind(g_listenSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        if (!opts.forcePort && bindPort != 0) {
            addr.sin_port = 0;
            if (bind(g_listenSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
                closesocket(g_listenSock);
                g_listenSock = INVALID_SOCKET;
                return false;
            }
        } else {
            closesocket(g_listenSock);
            g_listenSock = INVALID_SOCKET;
            return false;
        }
    }
    if (listen(g_listenSock, SOMAXCONN) == SOCKET_ERROR) {
        closesocket(g_listenSock);
        g_listenSock = INVALID_SOCKET;
        return false;
    }

    int len = sizeof(addr);
    getsockname(g_listenSock, reinterpret_cast<sockaddr*>(&addr), &len);
    outPort = ntohs(addr.sin_port);
    g_activePort.store(outPort, std::memory_order_relaxed);
    writeMcpDiscoveryFile(dataDir, outPort, mcpEnabled);

    g_running.store(true, std::memory_order_relaxed);
    g_acceptThread = std::thread(acceptLoop);

    // Kick off the Media VFS (asset override) scan immediately in the background
    // so it is ready by the time the user opens the asset view. This never blocks
    // the server or the plugin page.
    grml::launcher_api::rebuildVfs(loaderDir, {});
    return true;
}

void stop()
{
    g_running.store(false, std::memory_order_relaxed);
    if (g_listenSock != INVALID_SOCKET) {
        closesocket(g_listenSock);
        g_listenSock = INVALID_SOCKET;
    }
    if (g_acceptThread.joinable()) {
        g_acceptThread.join();
    }
    if (!g_loaderDir.empty()) {
        writeMcpDiscoveryFile(grml::getAppDataDir(g_loaderDir), 0, false);
    }
    g_activePort.store(0, std::memory_order_relaxed);
    WSACleanup();
}

bool isMcpEnabled()
{
    return g_mcpEnabled.load(std::memory_order_relaxed);
}

uint16_t activePort()
{
    return g_activePort.load(std::memory_order_relaxed);
}

} // namespace grml::http_server
