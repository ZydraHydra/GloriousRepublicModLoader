// ============================================================================
// config_registry.cpp — Path-based mod settings INI -> configs/<id>.ini map
// ============================================================================
#include "runtime/config_registry.hpp"

#include "common/ini_util.hpp"

#include <algorithm>
#include <mutex>
#include <vector>

namespace grml {

namespace {

std::mutex g_mutex;

inline wchar_t lowerAscii(wchar_t c) noexcept
{
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + (L'a' - L'A')) : c;
}

inline bool isSep(wchar_t c) noexcept
{
    return c == L'\\' || c == L'/';
}

} // namespace

std::wstring normalizeConfigKey(std::wstring_view path)
{
    std::wstring out;
    out.reserve(path.size());
    for (const wchar_t raw : path) {
        const wchar_t c = isSep(raw) ? L'\\' : lowerAscii(raw);
        if (c == L'\\' && !out.empty() && out.back() == L'\\') continue;
        out.push_back(c);
    }
    return out;
}

std::wstring_view stripPluginsPrefix(std::wstring_view path)
{
    // Match "plugins\" or "plugins/" (already case-normalized by caller when used
    // for matching, but be tolerant of case here too).
    if (path.size() < 8) return path;
    const wchar_t p[7] = {L'p', L'l', L'u', L'g', L'i', L'n', L's'};
    for (size_t i = 0; i < 7; ++i) {
        if (lowerAscii(path[i]) != p[i]) return path;
    }
    if (!isSep(path[7])) return path;
    return path.substr(8);
}

bool isGameOrSavePath(std::wstring_view normalizedPath)
{
    // Any path containing a "media_soviet" segment is game config or a save file.
    constexpr std::wstring_view needle = L"media_soviet";
    if (normalizedPath.size() < needle.size()) return false;
    for (size_t i = 0; i + needle.size() <= normalizedPath.size(); ++i) {
        if (lowerAscii(normalizedPath[i]) != L'm') continue;
        if (i != 0 && !isSep(normalizedPath[i - 1])) continue;
        size_t j = 1;
        for (; j < needle.size(); ++j) {
            if (lowerAscii(normalizedPath[i + j]) != needle[j]) break;
        }
        if (j == needle.size() && (i + needle.size() == normalizedPath.size() ||
                                   isSep(normalizedPath[i + needle.size()]))) {
            return true;
        }
    }
    return false;
}

ConfigRegistry& ConfigRegistry::get() noexcept
{
    static ConfigRegistry inst;
    return inst;
}

void ConfigRegistry::clear() noexcept
{
    std::lock_guard lock(g_mutex);
    m_byPath.clear();
}

void ConfigRegistry::rebuild(
    const std::vector<std::pair<std::string, std::filesystem::path>>& dlls,
    const std::filesystem::path& dataRoot)
{
    std::lock_guard lock(g_mutex);
    m_byPath.clear();
    if (dataRoot.empty()) return;

    for (const auto& [id, dllPath] : dlls) {
        if (id.empty() || dllPath.empty()) continue;

        // The mod's declared settings INI: <DllStem>.ini next to the DLL, else the
        // single *.ini in the DLL folder. (Mirrors findModIniPath's common cases
        // without pulling the full UI schema in here.)
        std::error_code ec;
        const std::filesystem::path dir = dllPath.parent_path();
        std::filesystem::path defaultIni;

        const auto stemIni = dir / (dllPath.stem().wstring() + L".ini");
        if (std::filesystem::is_regular_file(stemIni, ec)) {
            defaultIni = stemIni;
        } else {
            std::vector<std::filesystem::path> dirInis;
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (!entry.is_regular_file(ec)) continue;
                const auto ext = entry.path().extension().wstring();
                if (ext != L".ini" && ext != L".INI") continue;
                dirInis.push_back(entry.path());
            }
            if (dirInis.size() == 1) defaultIni = dirInis.front();
        }
        if (defaultIni.empty()) continue;

        ConfigRedirectEntry entry;
        entry.id            = id;
        entry.defaultPath   = defaultIni;
        entry.canonicalPath = resolvePluginConfigPath(dataRoot, id);
        if (entry.canonicalPath.empty()) continue;

        const std::wstring key = normalizeConfigKey(defaultIni.wstring());
        if (key.empty()) continue;
        m_byPath.emplace(key, std::move(entry));
    }
}

const ConfigRedirectEntry* ConfigRegistry::lookup(std::wstring_view normalizedPath) const
{
    if (normalizedPath.empty()) return nullptr;

    // 1. Direct absolute-path match.
    auto it = m_byPath.find(std::wstring(normalizedPath));
    if (it != m_byPath.end()) return &it->second;

    // 2. `plugins\`-relative form -> match by the remainder against the tail of a
    //    registered absolute path (other-loader style `plugins\name.ini`).
    std::wstring_view rel = stripPluginsPrefix(normalizedPath);
    if (!rel.empty() && rel.size() != normalizedPath.size()) {
        // rel must be a suffix of some registered key at a separator boundary.
        for (const auto& [key, entry] : m_byPath) {
            (void)entry;
            if (key.size() > rel.size() &&
                key.compare(key.size() - rel.size(), rel.size(), rel) == 0 &&
                key[key.size() - rel.size() - 1] == L'\\') {
                return &entry;
            }
        }
    }
    return nullptr;
}

} // namespace grml