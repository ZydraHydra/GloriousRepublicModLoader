#pragma once
// ============================================================================
// zip_reader.hpp — Self-contained, loader-lock-safe ZIP reader (Store/Deflate)
// ============================================================================

#include <cstddef>
#include <cwctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grml::vfs::zip {

struct SaveArchiveContents {
    bool        hasHeader{false};
    bool        hasBuildings{false};
    bool        headerTruncated{false};
    std::string headerBytes;
    std::string scriptIniBytes;
    std::string statsIniBytes;       // full stats.ini (bounded read) for statistics parsing
    std::string statsIniTailBytes;   // legacy 256 KB tail (kept for backwards compatibility)
};

inline bool isZipFilePath(const std::filesystem::path& p) noexcept
{
    const std::wstring ext = p.extension().wstring();
    return ext.size() == 4 &&
           ext[0] == L'.' &&
           std::towlower(ext[1]) == L'z' &&
           std::towlower(ext[2]) == L'i' &&
           std::towlower(ext[3]) == L'p';
}

// Inspects the ZIP Central Directory without decompressing any data.
// Returns the number of media files. When allowBareRoot is set, entries that
// live directly under the archive root (no media_soviet/ or override/ wrapper)
// are also counted, provided their top-level folder is a known media_soviet
// subfolder (e.g. a mod that packs cwc/... menu/... at the zip root).
size_t countMediaEntries(const std::wstring& zipPath, bool allowBareRoot);

// Decides whether a zip's root should be treated as media_soviet/ — a "bare
// root" layout with no media_soviet/ or override/ wrapper. True when the
// archive has no wrapper, every top-level folder is a known media_soviet
// subfolder, and either the file is named media_soviet*.zip or it contains a
// game-specific folder (cwc, dlc1/dlc2, buildings_types, shaders_d3d11, ...).
bool isBareRootMediaZip(const std::wstring& zipPath);

// Returns true if `nameLower` (lowercase) is a standard media_soviet/ top-level
// folder name (or a known prefix family such as terrain*/elc*/dlc*/tutorial_map*).
bool isKnownMediaFolder(std::string_view nameLower);

// Returns true if `nameLower` is a game-specific folder that strongly implies a
// media_soviet/ layout (cwc, dlc1/dlc2, buildings_types, shaders_d3d11, ...).
bool isStrongMediaFolder(std::string_view nameLower);

// One media file extracted from a zip.
struct ExtractedFile {
    std::wstring key;       // normalized "media_soviet\..." VFS map key (lowercase)
    std::wstring origin;    // original entry path within the archive (original case,
                            // e.g. "override\x.ini" or "MyMod\media_soviet\x.ini")
    std::wstring fullPath;  // extracted on-disk path
};

// Extracts media_soviet/ and override/ entries from zipPath into cacheDir\media_soviet\...
// When allowBareRoot is set, root-level entries under known media_soviet folders
// are extracted too (key = "media_soviet\<entry>").
// Uses a .cache_stamp file (size + mtime) to skip re-extraction when unchanged.
// Appends one ExtractedFile per media entry to outFiles.
bool extractMediaEntries(const std::wstring& zipPath,
                         const std::wstring& cacheDir,
                         std::vector<ExtractedFile>& outFiles,
                         bool allowBareRoot);

// Checks whether a zipped WRSR save contains header.bin without decompressing.
bool hasSaveHeader(const std::wstring& zipPath);

// Reads header.bin, script.ini, and the 256 KB tail of stats.ini from a zipped WRSR save.
bool readSaveArchive(const std::wstring& zipPath, SaveArchiveContents& out);

} // namespace grml::vfs::zip