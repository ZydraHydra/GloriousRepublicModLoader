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
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace grml {

struct ConfigWStringHash {
    using is_transparent = void;

    [[nodiscard]] size_t operator()(std::wstring_view sv) const noexcept
    {
        return std::hash<std::wstring_view>{}(sv);
    }

    [[nodiscard]] size_t operator()(const std::wstring& s) const noexcept
    {
        return std::hash<std::wstring_view>{}(s);
    }
};

struct ConfigPluginSource {
    std::string           id;
    std::filesystem::path dllPath;
    std::filesystem::path manifestPath;
};

struct ConfigRedirectEntry {
    std::string              id;            // plugin id
    std::filesystem::path    defaultPath;   // mod's own settings INI (real location)
    std::filesystem::path    canonicalPath; // %LOCALAPPDATA%\GRML\configs\<id>.ini
    std::wstring             canonicalKey;  // pre-normalized lowercase '\\' canonicalPath
    mutable std::atomic<bool> canonicalExists{false};
    mutable std::atomic<bool> seeded{false}; // first-write seed done

    ConfigRedirectEntry() = default;
    ConfigRedirectEntry(const ConfigRedirectEntry& o)
        : id(o.id),
          defaultPath(o.defaultPath),
          canonicalPath(o.canonicalPath),
          canonicalKey(o.canonicalKey),
          canonicalExists(o.canonicalExists.load(std::memory_order_relaxed)),
          seeded(o.seeded.load(std::memory_order_relaxed))
    {}
    ConfigRedirectEntry& operator=(const ConfigRedirectEntry& o)
    {
        if (this != &o) {
            id            = o.id;
            defaultPath   = o.defaultPath;
            canonicalPath = o.canonicalPath;
            canonicalKey  = o.canonicalKey;
            canonicalExists.store(o.canonicalExists.load(std::memory_order_relaxed), std::memory_order_relaxed);
            seeded.store(o.seeded.load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
        return *this;
    }
    ConfigRedirectEntry(ConfigRedirectEntry&& o) noexcept
        : id(std::move(o.id)),
          defaultPath(std::move(o.defaultPath)),
          canonicalPath(std::move(o.canonicalPath)),
          canonicalKey(std::move(o.canonicalKey)),
          canonicalExists(o.canonicalExists.load(std::memory_order_relaxed)),
          seeded(o.seeded.load(std::memory_order_relaxed))
    {}
    ConfigRedirectEntry& operator=(ConfigRedirectEntry&& o) noexcept
    {
        if (this != &o) {
            id            = std::move(o.id);
            defaultPath   = std::move(o.defaultPath);
            canonicalPath = std::move(o.canonicalPath);
            canonicalKey  = std::move(o.canonicalKey);
            canonicalExists.store(o.canonicalExists.load(std::memory_order_relaxed), std::memory_order_relaxed);
            seeded.store(o.seeded.load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
        return *this;
    }
};

class ConfigRegistry {
public:
    static ConfigRegistry& get() noexcept;

    // Rebuilds the registry from discovered plugins.
    void rebuild(const std::vector<std::pair<std::string, std::filesystem::path>>& dlls,
                 const std::filesystem::path& dataRoot);
    void rebuild(const std::vector<ConfigPluginSource>& plugins,
                 const std::filesystem::path& dataRoot);

    void clear() noexcept;

    // Marks the canonical config for `pluginId` as present on disk (e.g. after
    // F9 overlay seeds/saves configs/<id>.ini), so hot reads need not stat disk.
    void markCanonicalPresent(std::string_view pluginId) const noexcept;

    // Path-based lookup. `normalizedPath` must be a normalized (lowercase, '\\')
    // absolute path OR a `plugins\`-relative form. Returns nullptr when the path is
    // not a registered mod settings INI.
    const ConfigRedirectEntry* lookup(std::wstring_view normalizedPath) const;

    bool empty() const noexcept { return m_byPath.empty(); }
    size_t size() const noexcept { return m_byPath.size(); }

private:
    // defaultIniNorm (lowercase, '\\') -> entry
    std::unordered_map<std::wstring, ConfigRedirectEntry, ConfigWStringHash, std::equal_to<>> m_byPath;
};

// Normalizes a path for registry matching: lowercase ASCII, '/' -> '\\', collapses
// duplicate separators. Does NOT touch the filesystem.
std::wstring normalizeConfigKey(std::wstring_view path);

// Zero-alloc variant writing into a caller-provided buffer. Returns normalized length
// (excluding NUL), or 0 if empty or buffer is too small.
size_t normalizeConfigKeyInto(std::wstring_view path, wchar_t* out, size_t cap) noexcept;

// If `path` begins with a `plugins\` / `plugins/` prefix, returns the remainder;
// otherwise returns `path` unchanged.
std::wstring_view stripPluginsPrefix(std::wstring_view path);

// True when the path is a save-folder / game-config path that must never be
// redirected (contains a `media_soviet` segment).
bool isGameOrSavePath(std::wstring_view normalizedPath);

} // namespace grml