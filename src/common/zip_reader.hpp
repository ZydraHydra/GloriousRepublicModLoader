#pragma once
// ============================================================================
// zip_reader.hpp — Self-contained, loader-lock-safe ZIP reader (Store/Deflate)
// ============================================================================

#include <cstddef>
#include <cwctype>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace grml::vfs::zip {

struct SaveArchiveContents {
    bool        hasHeader{false};
    bool        hasBuildings{false};
    bool        headerTruncated{false};
    std::string headerBytes;
    std::string scriptIniBytes;
    std::string statsIniTailBytes;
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
// Returns the number of files inside media_soviet/ or override/ subtrees.
size_t countMediaEntries(const std::wstring& zipPath);

// Extracts media_soviet/ and override/ entries from zipPath into cacheDir\media_soviet\...
// Uses a .cache_stamp file (size + mtime) to skip re-extraction when unchanged.
// Appends (normalized_rel_key, full_extracted_path) to outFiles.
bool extractMediaEntries(const std::wstring& zipPath,
                         const std::wstring& cacheDir,
                         std::vector<std::pair<std::wstring, std::wstring>>& outFiles);

// Checks whether a zipped WRSR save contains header.bin without decompressing.
bool hasSaveHeader(const std::wstring& zipPath);

// Reads header.bin, script.ini, and the 256 KB tail of stats.ini from a zipped WRSR save.
bool readSaveArchive(const std::wstring& zipPath, SaveArchiveContents& out);

} // namespace grml::vfs::zip