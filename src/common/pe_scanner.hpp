#pragma once
// ============================================================================
// pe_scanner.hpp — PE inspection, SHA-256 & single-pass .text AOB scanner
// ============================================================================
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace grml {

struct PeModuleInfo {
    uint8_t* base{nullptr};
    size_t   imageSize{0};
    uint32_t timeDateStamp{0};
    uint32_t addressOfEntryPoint{0};
    uint8_t* textBase{nullptr};
    size_t   textSize{0};
    uint8_t* runtimeFuncs{nullptr};
    uint32_t runtimeFuncCount{0};
};

struct AobPatternRequest {
    std::string name;
    std::string patternStr;
    void**      outAddr{nullptr};
    bool        required{false};

    // Populated by runSinglePassAobScan:
    size_t matchCount{0};
    void*  firstMatch{nullptr};
};

struct AobScanSummary {
    size_t totalPatterns{0};
    size_t uniqueMatches{0};
    size_t missingCount{0};
    size_t ambiguousCount{0};
};

// Inspects a loaded PE32+ (AMD64) image in memory.
bool inspectLoadedPe(uint8_t* moduleBase, PeModuleInfo& out);

// Reads an on-disk PE file and checks AMD64 DLL flag + exports list.
struct DiskPeExports {
    bool                     isValidAmd64Dll{false};
    std::vector<std::string> exports;
};
DiskPeExports inspectDiskPeExports(const std::filesystem::path& path);

// Computes lowercase hex SHA-256 of a file using BCrypt (wide-path safe).
std::string computeFileSha256(const std::filesystem::path& path);

// Executes a single sequential pass over [scanBase, scanBase + scanSize)
// evaluating all patterns in `requests` simultaneously. Sets *outAddr ONLY
// when matchCount == 1; otherwise sets *outAddr = nullptr.
AobScanSummary runSinglePassAobScan(const uint8_t* scanBase,
                                    size_t scanSize,
                                    std::vector<AobPatternRequest>& requests);

// Parses a hex AOB pattern string ("48 8B ?? ??") into byte and mask vectors.
bool parseAobPattern(std::string_view patStr,
                     std::vector<uint8_t>& bytes,
                     std::vector<uint8_t>& masks);

// O(1) verification that `patStr` matches at `addr` inside [textBase, textBase + textSize).
bool verifyAobAtAddress(const uint8_t* addr,
                        const uint8_t* textBase,
                        size_t textSize,
                        std::string_view patStr) noexcept;

// Reads VS_FIXEDFILEINFO FileVersion ("A.B.C.D") from an executable, or "" if absent.
std::string readPeFileVersion(const std::filesystem::path& exePath);

// Reads a NUL-terminated ASCII string carried by a named data export of an
// on-disk PE32+ (e.g. Tesmio's `TsmPluginTargetVersion[]`). Returns "" when the
// export is absent, is not a readable string, or the file is not a valid PE.
// Used to detect a mod's declared game target without loading the DLL.
std::string readDiskPeExportString(const std::filesystem::path& path, const char* exportName);

// Computes 64-bit FNV-1a hash of an arbitrary byte view.
uint64_t fnv1a64(std::string_view data) noexcept;

// Resolves RIP-relative disp32 target from an instruction site.
void* resolveRipRelativeDisp32(void* site, uint32_t dispOff, uint32_t nextIpOff) noexcept;

// Looks up `.pdata` RUNTIME_FUNCTION bounds for a given RVA.
bool lookupRuntimeFunctionRva(const PeModuleInfo& pe, uint32_t rva, uint32_t& outBegin, uint32_t& outEnd) noexcept;

// Steam / WRSR wide-path discovery helpers (app 784150)
class IniFile;
struct EffectiveGamePaths {
    bool devMode{false};
    std::filesystem::path saveRoot;
    std::filesystem::path workshopRoot;
    std::filesystem::path workshopWipRoot;
    std::filesystem::path overridesRoot;
};

struct SteamDefaultPaths {
    std::filesystem::path saveRoot;
    std::filesystem::path workshopRoot;
    std::filesystem::path workshopWipRoot;
    std::filesystem::path overridesRoot;
};

// Pure: derives the same-library workshop dir (".../steamapps/workshop/content/
// 784150") from a game exe path, or empty if the exe is not in a
// ".../steamapps/common/<GameDir>" layout. Does not touch the filesystem.
std::filesystem::path sameLibraryWorkshopRoot(const std::filesystem::path& gameExe);

// True only when the path is a directory containing at least one entry. An
// existing-but-empty workshop folder must not count as found.
bool isNonEmptyDir(const std::filesystem::path& dir, std::error_code& ec);

// Parses a Steam "libraryfolders.vdf" and returns the library root paths it
// contains (native Windows or Linux format strings, converted via utf8ToWide).
std::vector<std::filesystem::path> parseLibraryFoldersVdf(const std::filesystem::path& vdfPath);

// ── Proton/Wine auto-discovery helpers (pure, unit-testable) ─────────────────
// Converts a Linux host path to the equivalent Wine/Proton path reachable from
// inside the prefix (e.g. "/run/media/x/Steam" -> "Z:\run\media\x\Steam").
// Paths that already look like Windows paths (drive letter + ':') pass through
// unchanged. Empty input yields an empty path.
std::filesystem::path linuxPathToWine(const std::filesystem::path& linuxPath);

// Splits a Unix-style ':'-separated path list (e.g. STEAM_COMPAT_LIBRARY_PATHS)
// into individual paths. Empty segments are skipped. On Windows a drive-letter
// colon is NOT treated as a separator only when it is part of a segment; this
// helper is intended for Linux-format env values where ':' is the separator.
std::vector<std::filesystem::path> splitUnixPathList(const std::string& value);

// Given a Proton STEAM_COMPAT_INSTALL_PATH (the game install dir), returns the
// Steam library root (the parent of "steamapps") when the path ends with
// "steamapps/common/<GameDir>"; otherwise returns an empty path.
std::filesystem::path libraryRootFromInstallPath(const std::filesystem::path& installPath);

// Builds the candidate host "libraryfolders.vdf" paths for a Linux Steam install
// from HOME / XDG_DATA_HOME (native Steam, ~/.steam/steam, and Flatpak layouts).
std::vector<std::filesystem::path> protonLibraryVdfCandidates(
    const std::filesystem::path& home,
    const std::filesystem::path& xdgDataHome);

// One probed Steam library candidate, for diagnostics on weird setups.
struct SteamLibraryProbe {
    std::filesystem::path path;   // the candidate that was tested
    std::string           source; // "registry", "hardcoded", "proton-env", "proton-vdf", "drive", "libraryfolders"
    bool                  found{false}; // whether it existed and was accepted
};

// Discovers Steam library roots. When `trace` is non-null, every probed candidate
// (accepted or not) is appended to it so callers can log what was found/skipped.
std::vector<std::filesystem::path> discoverSteamLibraries(
    std::vector<SteamLibraryProbe>* trace = nullptr);
std::filesystem::path discoverWrsrGameExe(const std::filesystem::path& baseDir,
                                          const std::filesystem::path& configuredPath);
std::filesystem::path workshopRootFromGameExe(const std::filesystem::path& gameExe);
SteamDefaultPaths discoverSteamDefaultPaths();
EffectiveGamePaths resolveEffectiveGamePaths(const std::filesystem::path& gameExeOrDir,
                                             const IniFile& grmlConfig);

} // namespace grml
