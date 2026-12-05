#pragma once
// ============================================================================
// vfs_index.hpp — GRML Asset Overrides (Media VFS) scanner & priority map
// ============================================================================
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace grml::vfs {

enum class PackSource {
    Local,
    Workshop,
};

struct PackFile {
    std::string  key;       // normalized VFS map key (lowercase, '\\', "media_soviet\\...")
    std::string  origin;    // original source path (original case), e.g. "override\\x.ini"
                            // or "MyMod\\media_soviet\\x.ini" or "media_soviet.zip\\media_soviet\\x.ini"
    std::string  display;   // shown in the UI (currently == origin)
    uint64_t     size{0};   // file size in bytes (best-effort; 0 for unknown)
    bool         enabled{true};
};

struct ZipSource {
    std::wstring full;                    // full path to the .zip
    std::wstring rel;                     // path relative to the pack root (for origin display)
    bool         allowBareRoot{false};    // treat the archive root as media_soviet/ (no wrapper)
};

struct PackInfo {
    std::string  id;           // e.g. "local:MyPack" or "ws:123456789"
    std::string  displayName;
    PackSource   source{PackSource::Local};
    std::wstring rootDir;
    std::wstring zipPath;                            // primary zip (first found) — display / back-compat
    std::vector<ZipSource> zipPaths;                 // every media .zip discovered (any depth)
    std::vector<std::pair<std::wstring, std::wstring>> contentDirs;  // (full path, wrapper path relative to pack root)
    bool         enabled{false};
    size_t       indexedFiles{0};
    size_t       totalFiles{0};
    size_t       conflictCount{0};
    std::vector<PackFile> files;  // per-file list (populated during build)
};

struct ConflictEntry {
    std::string              relativePath;
    std::string              winningPack;
    std::vector<std::string> overriddenPacks;
};

struct TransparentWStringHash {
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

struct DirChild {
    std::wstring name;
    bool         isDirectory{false};
    uint32_t     fileAttributes{0};
    uint32_t     fileSizeHigh{0};
    uint32_t     fileSizeLow{0};
    uint32_t     creationTimeLow{0};
    uint32_t     creationTimeHigh{0};
    uint32_t     lastAccessTimeLow{0};
    uint32_t     lastAccessTimeHigh{0};
    uint32_t     lastWriteTimeLow{0};
    uint32_t     lastWriteTimeHigh{0};
};

using VfsMap      = std::unordered_map<std::wstring, std::wstring, TransparentWStringHash, std::equal_to<>>;
using DirIndexMap = std::unordered_map<std::wstring, std::vector<DirChild>, TransparentWStringHash, std::equal_to<>>;

class VfsIndex {
public:
    static VfsIndex& get() noexcept;

    // Scans local media_overrides\ and Steam Workshop 784150 media_soviet/override packs,
    // merges saved state from <loaderDir>\grml_vfs.ini, and builds the immutable VFS map.
    void build(const std::filesystem::path& loaderDir,
               const std::filesystem::path& gameDir,
               bool extractZips = true,
               const std::filesystem::path& workshopRootOverride = {},
               const std::filesystem::path& overridesRootOverride = {});

    // Persists updated settings + pack order/enabled flags to <loaderDir>\grml_vfs.ini.
    // enabledFiles is the allowlist of relative paths to load (the VFS map keys).
    static bool saveConfig(const std::filesystem::path& loaderDir,
                           bool enabled,
                           const std::vector<std::string>& orderedIds,
                           const std::unordered_map<std::string, bool>& enabledMap,
                           const std::unordered_set<std::string>& enabledFiles = {});

    [[nodiscard]] bool isEnabled() const noexcept { return m_enabled.load(std::memory_order_relaxed); }
    void setEnabled(bool on) noexcept
    {
        m_enabled.store(on, std::memory_order_relaxed);
        m_generation.fetch_add(1, std::memory_order_release);
    }
    [[nodiscard]] uint32_t generation() const noexcept { return m_generation.load(std::memory_order_acquire); }

    [[nodiscard]] const VfsMap& map() const noexcept { return m_map; }
    [[nodiscard]] const std::vector<PackInfo>& packs() const noexcept { return m_packs; }
    [[nodiscard]] const std::vector<ConflictEntry>& conflicts() const noexcept { return m_conflicts; }
    [[nodiscard]] size_t indexedFileCount() const noexcept { return m_map.size(); }
    [[nodiscard]] size_t conflictCount() const noexcept { return m_conflicts.size(); }
    [[nodiscard]] bool isBuilt() const noexcept { return m_built; }

    // Immediate-children index derived from the VFS map: dirKey (lowercase, '\\',
    // no trailing separator) -> immediate child entries with pre-cached metadata.
    // Used to merge override-only entries into FindFirstFile directory enumeration.
    [[nodiscard]] const DirIndexMap& dirIndex() const noexcept
    {
        return m_dirIndex;
    }

    [[nodiscard]] std::string serializeJson() const;

private:
    VfsIndex() = default;

    std::atomic<bool>          m_enabled{true};
    std::atomic<uint32_t>      m_generation{1};
    bool                       m_scanWorkshop{true};
    VfsMap                     m_map;
    std::vector<PackInfo>      m_packs;
    std::vector<ConflictEntry> m_conflicts;
    bool                       m_built{false};
    DirIndexMap                m_dirIndex;
};

} // namespace grml::vfs
