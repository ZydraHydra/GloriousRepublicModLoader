#pragma once
// ============================================================================
// ini_util.hpp — UTF-8 (BOM-safe) INI reader/writer using wide Win32 paths
// ============================================================================
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace grml {

class IniFile {
public:
    bool loadFromMemory(std::string_view text);
    bool loadFromFile(const std::filesystem::path& path);
    bool saveToFile(const std::filesystem::path& path) const;

    void merge(const IniFile& overlay);

    std::string getString(std::string_view section, std::string_view key, std::string_view fallback = "") const;
    int         getInt(std::string_view section, std::string_view key, int fallback = 0) const;
    double      getDouble(std::string_view section, std::string_view key, double fallback = 0.0) const;
    bool        getBool(std::string_view section, std::string_view key, bool fallback = false) const;

    void setString(std::string_view section, std::string_view key, std::string_view value);
    void setInt(std::string_view section, std::string_view key, int value);
    void setDouble(std::string_view section, std::string_view key, double value);
    void setBool(std::string_view section, std::string_view key, bool value);

    const std::unordered_map<std::string, std::string>* sectionKeys(std::string_view section) const;
    std::vector<std::string> sectionOrder() const;

private:
    struct SectionData {
        std::vector<std::string>                     keyOrder;
        std::unordered_map<std::string, std::string> kv;
    };
    std::vector<std::string>                      m_sectionOrder;
    std::unordered_map<std::string, SectionData>  m_sections;
};

// Wide / UTF-8 conversion helpers (CP_UTF8, safe for non-ASCII Windows paths)
std::wstring utf8ToWide(std::string_view s);
std::string  wideToUtf8(std::wstring_view w);

// Win32 wide file I/O helpers (no ANSI truncation)
bool readFileBytesW(const std::filesystem::path& path, std::string& outBytes);
bool writeFileBytesW(const std::filesystem::path& path, std::string_view bytes);

// Reads the human-readable Workshop item name ($ITEM_NAME) from an item's
// workshopconfig.ini (UTF-8). Returns "" when the file, key or value is missing.
// Display-only helper: never use this for identity or path resolution.
std::string readWorkshopItemTitle(const std::filesystem::path& workshopItemDir);

// Resolves %LOCALAPPDATA%\GRML (creating it if needed), falling back to fallbackDir.
std::filesystem::path getAppDataDir(const std::filesystem::path& fallbackDir = {});

// Sanitizes a plugin id into a safe file stem (A-Z a-z 0-9 . _ -; others -> '_').
// Returns "" when the result would be empty.
std::string sanitizePluginIdStem(std::string_view pluginId);

// Resolves the canonical, update-safe per-plugin config path
// `%LOCALAPPDATA%\GRML\configs\<sanitized id>.ini` (creating the configs dir).
// This is the single source of truth for where a mod's user-modified settings live.
// Returns an empty path when dataRoot is empty or the id sanitizes to nothing.
std::filesystem::path resolvePluginConfigPath(const std::filesystem::path& dataRoot,
                                              std::string_view pluginId);

// Seeds `canonicalPath` from `defaultIniPath` when the canonical file is missing
// (copy-once). No-op when the canonical already exists or the default is absent.
// Returns true when the canonical exists afterwards.
bool ensurePluginConfigSeeded(const std::filesystem::path& canonicalPath,
                              const std::filesystem::path& defaultIniPath);

// Pre-write snapshot: if `path` is a file under `…\GRML\configs\` (and not under
// `…\configs\backups\`), copies the CURRENT file to a timestamped snapshot
// `…\configs\backups\<id>\<YYYY-MM-DD_HH-MM-SS>.ini` and prunes the oldest beyond
// `max_save_backups` (read from `…\GRML\grml.ini`, default 3). No-op when the file
// does not exist yet. Safe against reentrancy (uses CopyFileExW, not CreateFileW).
void backupConfigFile(const std::filesystem::path& path);

// One-time migration: moves legacy `configs\backup\*.ini` into the rotating layout
// `configs\backups\<id>\<mtime-timestamp>.ini`. No-op when there is nothing to move.
void migrateConfigBackups(const std::filesystem::path& dataRoot);

struct IniKeyUpdate {
    std::string section;
    std::string key;
    std::string value;
};

// Updates key=value pairs in-place inside an existing .ini file while preserving
// comments (; / #), blank lines, and original section/key casing.
bool updateIniFilePreservingComments(const std::filesystem::path& path,
                                     const std::vector<IniKeyUpdate>& updates);

// Removes an entire [section] (header + its keys) from an .ini file while
// preserving every other section, comment, and blank line. No-op if the file
// or section is missing. Returns true on success.
bool removeIniSection(const std::filesystem::path& path, std::string_view section);

// Ensures every key in embeddedDefaultIni exists in targetIniPath (preserving
// existing user values, comments, and formatting). Creates targetIniPath if missing.
bool syncDefaultIniKeys(const std::filesystem::path& targetIniPath,
                        std::string_view embeddedDefaultIni);

} // namespace grml
