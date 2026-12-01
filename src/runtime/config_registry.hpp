#pragma once
// ============================================================================
// config_registry.hpp — Maps a mod's own settings INI to its canonical
//                      %LOCALAPPDATA%\GRML\configs\<id>.ini copy.
// ============================================================================
// Path-based and default-deny: only a registered mod settings INI (the file a
// mod declares via its manifest/schema or <DllStem>.ini next to its DLL) is ever
// eligible for redirection. The game's own INIs (media_soviet\config.ini, static
// asset INIs) and save files (media_soviet\save\...) are never registered and so
// always pass through untouched.
//
// A leading `plugins\` / `plugins/` is treated as a virtual loader prefix (GRML
// itself has no plugins folder, but RML/Tesmio/other loaders use one) and is
// stripped before matching, so `plugins\waittime.ini` resolves to the mod's own
// `waittime.ini`.
// ============================================================================
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

namespace grml {

struct ConfigRedirectEntry {
    std::string              id;           // plugin id
    std::filesystem::path    defaultPath;  // mod's own settings INI (real location)
    std::filesystem::path    canonicalPath;// %LOCALAPPDATA%\GRML\configs\<id>.ini
    bool                     seeded{false};// first-write seed done (atomic-ish)
};

class ConfigRegistry {
public:
    static ConfigRegistry& get() noexcept;

    // Rebuilds the registry from discovered plugins. `defaultIniForId` returns the
    // mod's declared settings INI path for a plugin id (empty when none).
    void rebuild(const std::vector<std::pair<std::string, std::filesystem::path>>& dlls,
                 const std::filesystem::path& dataRoot);

    void clear() noexcept;

    // Path-based lookup. `normalizedPath` must be a normalized (lowercase, '\\')
    // absolute path OR a `plugins\`-relative form. Returns nullptr when the path is
    // not a registered mod settings INI.
    const ConfigRedirectEntry* lookup(std::wstring_view normalizedPath) const;

    bool empty() const noexcept { return m_byPath.empty(); }
    size_t size() const noexcept { return m_byPath.size(); }

private:
    // defaultIniNorm (lowercase, '\\') -> entry
    std::unordered_map<std::wstring, ConfigRedirectEntry> m_byPath;
};

// Normalizes a path for registry matching: lowercase ASCII, '/' -> '\\', collapses
// duplicate separators. Does NOT touch the filesystem.
std::wstring normalizeConfigKey(std::wstring_view path);

// If `path` begins with a `plugins\` / `plugins/` prefix, returns the remainder;
// otherwise returns `path` unchanged.
std::wstring_view stripPluginsPrefix(std::wstring_view path);

// True when the path is a save-folder / game-config path that must never be
// redirected (contains a `media_soviet` segment).
bool isGameOrSavePath(std::wstring_view normalizedPath);

} // namespace grml