#include "common/vfs_index.hpp"
#include "common/ini_util.hpp"
#include "common/pe_scanner.hpp"
#include "common/zip_reader.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <unordered_set>

namespace grml::vfs {

namespace {

bool dirExists(const std::wstring& path) noexcept
{
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
}

bool fileExists(const std::wstring& path) noexcept
{
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

std::wstring toLowerWide(std::wstring s)
{
    for (wchar_t& ch : s) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch + (L'a' - L'A'));
        } else if (ch == L'/') {
            ch = L'\\';
        }
    }
    return s;
}

std::wstring normalizeRelKey(const std::wstring& rel)
{
    std::wstring out;
    out.reserve(rel.size());
    for (wchar_t ch : rel) {
        if (ch == L'/') ch = L'\\';
        else if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch + (L'a' - L'A'));
        if (ch == L'\\' && !out.empty() && out.back() == L'\\') continue;
        out.push_back(ch);
    }
    return out;
}

std::wstring sanitizeIdForPath(const std::string& id)
{
    std::wstring out;
    out.reserve(id.size());
    for (char c : id) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back(static_cast<wchar_t>(c));
        } else {
            out.push_back(L'_');
        }
    }
    return out;
}

std::string jsonEscape(std::string_view s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:   out += c; break;
        }
    }
    return out;
}

// Reads a section whose entries are bare keys (one path per line, no '='),
// e.g. the [EnabledFiles] allowlist. Lines may optionally use "key = value";
// only the key (text before '=') is taken. Matching is case-insensitive.
std::vector<std::string> readBareSectionKeys(const std::string& text, std::string_view targetLower)
{
    std::vector<std::string> out;
    bool in = false;
    size_t pos = 0;
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        pos = 3;
    }
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t b = 0;
        while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
        std::string t = line.substr(b);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t.front() == '[' && t.back() == ']') {
            std::string name = t.substr(1, t.size() - 2);
            for (char& c : name) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            in = (name == targetLower);
            continue;
        }
        if (!in) continue;
        const size_t eq = t.find('=');
        std::string rawKey = (eq == std::string::npos) ? t : t.substr(0, eq);
        while (!rawKey.empty() && (rawKey.back() == ' ' || rawKey.back() == '\t')) rawKey.pop_back();

        std::string norm;
        norm.reserve(rawKey.size());
        for (char c : rawKey) {
            if (c == '/') c = '\\';
            if (c == '\\' && (norm.empty() || norm.back() == '\\')) continue;
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            norm.push_back(c);
        }
        while (!norm.empty() && norm.back() == '\\') norm.pop_back();
        if (!norm.empty()) out.push_back(std::move(norm));
    }
    return out;
}

// Returns true if the text contains a "[name]" section header (case-insensitive).
// Distinguishes an absent section (legacy config) from a present-but-empty one.
bool hasBareSection(const std::string& text, std::string_view targetLower)
{
    size_t pos = 0;
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        pos = 3;
    }
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t b = 0;
        while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
        std::string t = line.substr(b);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t.front() == '[' && t.back() == ']') {
            std::string name = t.substr(1, t.size() - 2);
            for (char& c : name) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (name == targetLower) return true;
        }
    }
    return false;
}

// Appends a "[name]" section of bare keys (sorted for stable, readable output).
void appendBareSection(std::string& text, std::string_view name, const std::unordered_set<std::string>& keys)
{
    if (keys.empty()) return;
    std::vector<std::string> sorted(keys.begin(), keys.end());
    std::sort(sorted.begin(), sorted.end());
    text += "\n[" + std::string(name) + "]\n";
    for (const auto& k : sorted) {
        text += k;
        text += '\n';
    }
}

size_t countFilesRecursive(const std::wstring& baseDir)
{
    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileW((baseDir + L"\\*").c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return 0;
    size_t count = 0;
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            count += countFilesRecursive(baseDir + L"\\" + ffd.cFileName);
        } else {
            ++count;
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
    return count;
}

// A file discovered inside a pack: normalized VFS map key, original-case source
// path (including the media_soviet\/override\/<folder>\ wrapper, or the zip name
// for zipped files), and the on-disk target.
struct CollectedFile {
    std::wstring key;
    std::wstring origin;
    std::wstring fullPath;
};

void collectFilesRecursive(const std::wstring& baseDir,
                           const std::wstring& keyPrefix,     // always L"media_soviet"
                           const std::wstring& originPrefix,  // wrapper path relative to pack root
                           std::vector<CollectedFile>& outFiles)
{
    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileW((baseDir + L"\\*").c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
        const std::wstring fullPath  = baseDir + L"\\" + ffd.cFileName;
        const std::wstring relKey    = keyPrefix + L"\\" + ffd.cFileName;
        const std::wstring relOrigin = originPrefix.empty() ? ffd.cFileName
                                                            : (originPrefix + L"\\" + ffd.cFileName);
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            collectFilesRecursive(fullPath, relKey, relOrigin, outFiles);
        } else {
            outFiles.push_back(CollectedFile{normalizeRelKey(relKey), relOrigin, fullPath});
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
}

uint64_t fileSizeBytes(const std::wstring& path)
{
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
}

// Returns true if `dir` itself is a bare-root media_soviet folder: all of its
// immediate subdirectories are known media_soviet folders and at least one is a
// strong (game-specific) signal. Used to catch layouts like <root>/UIReskin/cwc/...
bool isBareRootMediaDir(const std::wstring& dir)
{
    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileW((dir + L"\\*").c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return false;
    bool anyDir = false, strong = false, allKnown = true;
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        anyDir = true;
        const std::string name = wideToUtf8(ffd.cFileName);
        std::string low = name;
        for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (!zip::isKnownMediaFolder(low)) allKnown = false;
        if (zip::isStrongMediaFolder(low)) strong = true;
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
    return anyDir && allKnown && strong;
}

// Recursively discovers media content under a mod root at the *path* level,
// anticipating the layouts modders actually ship:
//   - any directory named "media_soviet" or "override" at ANY depth
//     (e.g. MyMod/media_soviet/..., patches/override/...)
//   - a "bare root" directory whose subfolders are all known media_soviet folders
//     (e.g. UIReskin/cwc/..., MyMod/editor/...)
//   - any *.zip, at ANY depth, whose central directory holds media_soviet/... or
//     override/... entries, OR a bare-root zip (root mirrors media_soviet/)
// Once a wrapper/bare-root directory is found its subtree is treated as content
// and is not searched further. Hidden entries (".vfs_cache", ".git", ...) are
// skipped. outTotalFiles accumulates a best-effort file count for the UI.
void discoverContentRecursive(const std::wstring& dir,
                              const std::wstring& relDir,
                              std::vector<std::pair<std::wstring, std::wstring>>& outContentDirs,
                              std::vector<ZipSource>& outZips,
                              size_t& outTotalFiles,
                              int depth)
{
    if (depth > 8) return; // bound pathological nesting

    // If this directory itself is a bare-root media_soviet folder (its subfolders
    // are all known media folders), treat the whole subtree as content.
    if (isBareRootMediaDir(dir)) {
        outContentDirs.emplace_back(dir, relDir);
        outTotalFiles += countFilesRecursive(dir);
        return;
    }

    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileW((dir + L"\\*").c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
        if (ffd.cFileName[0] == L'.') continue;

        const std::wstring full = dir + L"\\" + ffd.cFileName;
        const std::wstring rel  = relDir.empty() ? ffd.cFileName : (relDir + L"\\" + ffd.cFileName);
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            const std::wstring nameLower = toLowerWide(ffd.cFileName);
            if (nameLower == L"media_soviet" || nameLower == L"override") {
                outContentDirs.emplace_back(full, rel);
                outTotalFiles += countFilesRecursive(full);
                // Do not descend into a wrapper: its contents are game assets.
            } else {
                discoverContentRecursive(full, rel, outContentDirs, outZips, outTotalFiles, depth + 1);
            }
        } else {
            const std::wstring nameLower = toLowerWide(ffd.cFileName);
            if (nameLower.size() > 4 &&
                nameLower.compare(nameLower.size() - 4, 4, L".zip") == 0) {
                const bool allowBare = zip::isBareRootMediaZip(full);
                const size_t cnt = zip::countMediaEntries(full, allowBare);
                if (cnt > 0) {
                    outZips.push_back(ZipSource{full, rel, allowBare});
                    outTotalFiles += cnt;
                }
            }
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
}

void scanLocalPacks(const std::wstring& overridesDir, std::vector<PackInfo>& discovered)
{
    if (overridesDir.empty() || !dirExists(overridesDir)) return;

    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileW((overridesDir + L"\\*").c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
        if (ffd.cFileName[0] == L'.') continue;

        const std::wstring fullItem   = overridesDir + L"\\" + ffd.cFileName;
        const bool         isDir      = (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const std::string  nameUtf8   = wideToUtf8(ffd.cFileName);

        std::vector<std::pair<std::wstring, std::wstring>> contentDirs;
        std::vector<ZipSource> zips;
        size_t totalFiles = 0;

        if (isDir) {
            discoverContentRecursive(fullItem, std::wstring{}, contentDirs, zips, totalFiles, 0);
            if (contentDirs.empty() && zips.empty()) continue;
        } else {
            // A loose *.zip placed directly in media_overrides\ is its own pack.
            const std::wstring nameLower = toLowerWide(ffd.cFileName);
            if (nameLower.size() > 4 &&
                nameLower.compare(nameLower.size() - 4, 4, L".zip") == 0) {
                const bool allowBare = zip::isBareRootMediaZip(fullItem);
                const size_t cnt = zip::countMediaEntries(fullItem, allowBare);
                if (cnt == 0) continue;
                zips.push_back(ZipSource{fullItem, ffd.cFileName, allowBare});
                totalFiles = cnt;
            } else {
                continue;
            }
        }

        PackInfo info;
        info.id          = "local:" + nameUtf8;
        info.displayName = nameUtf8;
        info.source      = PackSource::Local;
        info.rootDir     = isDir ? fullItem : overridesDir;
        info.zipPath     = zips.empty() ? std::wstring{} : zips.front().full;
        info.zipPaths    = std::move(zips);
        info.contentDirs = std::move(contentDirs);
        info.totalFiles  = totalFiles;
        discovered.push_back(std::move(info));
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
}

void scanWorkshopPacks(const std::filesystem::path& wsRootPath, std::vector<PackInfo>& discovered)
{
    const std::wstring wsRoot = wsRootPath.wstring();
    if (wsRoot.empty() || !dirExists(wsRoot)) return;

    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileW((wsRoot + L"\\*").c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;

        const std::wstring packRoot = wsRoot + L"\\" + ffd.cFileName;

        std::vector<std::pair<std::wstring, std::wstring>> contentDirs;
        std::vector<ZipSource> zips;
        size_t totalFiles = 0;
        discoverContentRecursive(packRoot, std::wstring{}, contentDirs, zips, totalFiles, 0);
        if (contentDirs.empty() && zips.empty()) continue;

        const std::string wsIdUtf8 = wideToUtf8(ffd.cFileName);
        const std::string title    = readWorkshopItemTitle(std::filesystem::path(packRoot));
        PackInfo info;
        info.id          = "ws:" + wsIdUtf8;
        info.displayName = title.empty() ? ("Workshop " + wsIdUtf8) : (title + " [" + wsIdUtf8 + "]");
        info.source      = PackSource::Workshop;
        info.rootDir     = packRoot;
        info.zipPath     = zips.empty() ? std::wstring{} : zips.front().full;
        info.zipPaths    = std::move(zips);
        info.contentDirs = std::move(contentDirs);
        info.totalFiles  = totalFiles;
        discovered.push_back(std::move(info));
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
}

} // namespace

VfsIndex& VfsIndex::get() noexcept
{
    static VfsIndex instance;
    return instance;
}

void VfsIndex::build(const std::filesystem::path& loaderDir,
                     const std::filesystem::path& gameDir,
                     bool extractZips,
                     const std::filesystem::path& workshopRootOverride,
                     const std::filesystem::path& overridesRootOverride)
{
    m_map.clear();
    m_packs.clear();
    m_conflicts.clear();

    const auto iniPath = loaderDir / L"grml_vfs.ini";
    IniFile cfg;
    cfg.loadFromFile(iniPath);

    m_enabled.store(cfg.getBool("settings", "enabled", true), std::memory_order_relaxed);
    m_scanWorkshop = true;

    std::vector<std::string> configuredOrder;
    if (const auto* prio = cfg.sectionKeys("Priority")) {
        std::vector<std::pair<int, std::string>> numbered;
        numbered.reserve(prio->size());
        for (const auto& [k, v] : *prio) {
            if (!v.empty()) {
                numbered.emplace_back(std::atoi(k.c_str()), v);
            }
        }
        std::sort(numbered.begin(), numbered.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        for (auto& [idx, val] : numbered) {
            configuredOrder.push_back(std::move(val));
        }
    }

    const std::wstring overridesDirW = !overridesRootOverride.empty()
        ? overridesRootOverride.wstring()
        : (gameDir.empty() ? std::wstring{} : (gameDir / L"media_overrides").wstring());
    const std::filesystem::path wsRoot = !workshopRootOverride.empty()
        ? workshopRootOverride
        : (gameDir.empty() ? workshopRootFromGameExe({}) : workshopRootFromGameExe(gameDir / L"SOVIET64.exe"));

    std::vector<PackInfo> discovered;
    if (!overridesDirW.empty()) {
        scanLocalPacks(overridesDirW, discovered);
    }
    if (!wsRoot.empty()) {
        scanWorkshopPacks(wsRoot, discovered);
    }

    std::sort(discovered.begin(), discovered.end(), [](const PackInfo& a, const PackInfo& b) {
        return a.id < b.id;
    });

    std::unordered_map<std::string, size_t> idToIndex;
    for (size_t i = 0; i < discovered.size(); ++i) {
        idToIndex[discovered[i].id] = i;
    }

    std::vector<bool> placed(discovered.size(), false);
    std::vector<PackInfo> ordered;
    ordered.reserve(discovered.size());

    for (const auto& id : configuredOrder) {
        const auto it = idToIndex.find(id);
        if (it != idToIndex.end() && !placed[it->second]) {
            placed[it->second] = true;
            ordered.push_back(std::move(discovered[it->second]));
        }
    }
    for (size_t i = 0; i < discovered.size(); ++i) {
        if (!placed[i]) {
            ordered.push_back(std::move(discovered[i]));
        }
    }

    // Opt-in default: packs start disabled unless explicitly enabled in grml_vfs.ini
    for (auto& p : ordered) {
        p.enabled = cfg.getBool("Enabled", p.id, false);
    }

    m_packs = std::move(ordered);

    // Per-file allowlist: [EnabledFiles] holds the relative paths to load (one
    // bare path per line). Anything not listed is irrelevant and never enters
    // the VFS map. When the section is entirely absent (legacy config written
    // before per-file controls existed), fall back to "all files of enabled
    // packs" so upgraded configs keep loading their overrides.
    std::unordered_set<std::string> enabledFiles;
    bool perFileAllowlist = false;
    {
        std::string iniRaw;
        if (grml::readFileBytesW(iniPath, iniRaw)) {
            perFileAllowlist = hasBareSection(iniRaw, "enabledfiles");
            for (auto& k : readBareSectionKeys(iniRaw, "enabledfiles")) {
                enabledFiles.insert(std::move(k));
            }
        }
    }

    std::unordered_map<std::wstring, size_t, TransparentWStringHash, std::equal_to<>> winnerPackIdx;
    std::unordered_map<std::wstring, size_t, TransparentWStringHash, std::equal_to<>> conflictIdxByRel;

    for (size_t packIdx = 0; packIdx < m_packs.size(); ++packIdx) {
        auto& pack = m_packs[packIdx];

        // Collect the file list for every pack (so the UI can show/select files
        // even before the pack is enabled). Zip packs are only listed when
        // extraction is allowed.
        std::vector<CollectedFile> files;

        // Folder layouts: every media_soviet/ or override/ directory discovered
        // at any depth contributes files (both map into the media_soviet\ space).
        // The original wrapper path (relative to the pack root) is kept as origin.
        for (const auto& [contentDir, originPrefix] : pack.contentDirs) {
            if (dirExists(contentDir)) collectFilesRecursive(contentDir, L"media_soviet", originPrefix, files);
        }

        // Zip layouts: every media .zip discovered at any depth, extracted on
        // demand into a per-pack cache dir (the first zip keeps the legacy
        // cache path so existing single-zip caches are reused). The zip's path
        // relative to the pack root is prepended to each entry's origin so the
        // UI shows e.g. "media_soviet.zip\media_soviet\x.ini".
        if (extractZips) {
            for (size_t zi = 0; zi < pack.zipPaths.size(); ++zi) {
                const ZipSource& src = pack.zipPaths[zi];
                std::wstring cacheDir = overridesDirW + L"\\.vfs_cache\\" + sanitizeIdForPath(pack.id);
                if (zi > 0) cacheDir += L"_" + std::to_wstring(zi);
                std::vector<zip::ExtractedFile> extracted;
                zip::extractMediaEntries(src.full, cacheDir, extracted, src.allowBareRoot);
                files.reserve(files.size() + extracted.size());
                for (auto& e : extracted) {
                    std::wstring origin = src.rel.empty() ? e.origin : (src.rel + L"\\" + e.origin);
                    files.push_back(CollectedFile{std::move(e.key), std::move(origin), std::move(e.fullPath)});
                }
            }
        }

        // NOTE: files are intentionally NOT collapsed by key. A mod may ship
        // several media_soviet/ (or override/) folders — even with the same
        // relative file name — and each is kept as a distinct entry identified
        // by its original source path (origin). The effective VFS map still
        // merges by normalized key with first-wins semantics below.

        pack.totalFiles = files.size();
        pack.files.clear();
        pack.files.reserve(files.size());
        for (auto& f : files) {
            PackFile pf;
            pf.key     = wideToUtf8(f.key);
            pf.origin  = wideToUtf8(f.origin);
            pf.display = wideToUtf8(f.origin);
            pf.size    = fileSizeBytes(f.fullPath);
            // A file only counts as enabled when its pack is enabled AND (in
            // per-file mode) it is in the allowlist. The allowlist may hold the
            // normalized key (legacy) or the original source path (current).
            const bool inAllowlist =
                enabledFiles.find(pf.key) != enabledFiles.end() ||
                enabledFiles.find(wideToUtf8(toLowerWide(f.origin))) != enabledFiles.end();
            pf.enabled = pack.enabled && (!perFileAllowlist || inAllowlist);
            pack.files.push_back(std::move(pf));
        }

        // Only enabled packs contribute to the effective VFS map / conflicts.
        if (!pack.enabled) continue;

        for (auto& f : files) {
            if (perFileAllowlist &&
                enabledFiles.find(wideToUtf8(f.key)) == enabledFiles.end() &&
                enabledFiles.find(wideToUtf8(toLowerWide(f.origin))) == enabledFiles.end()) {
                continue;  // not in allowlist (neither by key nor by origin)
            }

            auto existing = m_map.find(f.key);
            if (existing == m_map.end()) {
                m_map.emplace(f.key, std::move(f.fullPath));
                winnerPackIdx.emplace(std::move(f.key), packIdx);
                ++pack.indexedFiles;
            } else {
                const size_t winIdx = winnerPackIdx[f.key];
                if (winIdx == packIdx) continue;
                ++pack.conflictCount;
                auto cIt = conflictIdxByRel.find(f.key);
                if (cIt == conflictIdxByRel.end()) {
                    ++m_packs[winIdx].conflictCount;
                    ConflictEntry entry;
                    entry.relativePath = wideToUtf8(f.key);
                    entry.winningPack  = m_packs[winIdx].displayName;
                    entry.overriddenPacks.push_back(pack.displayName);
                    conflictIdxByRel.emplace(f.key, m_conflicts.size());
                    m_conflicts.push_back(std::move(entry));
                } else {
                    m_conflicts[cIt->second].overriddenPacks.push_back(pack.displayName);
                }
            }
        }
    }

    // Build the immediate-children directory index from the effective VFS map,
    // pre-caching file attributes/sizes so FindFirstFile enumeration never hits
    // disk per override child and distinguishes override-only subdirectories.
    m_dirIndex.clear();
    for (const auto& [key, full] : m_map) {
        size_t pos = 0;
        while (true) {
            const size_t sep = key.find(L'\\', pos);
            if (sep == std::wstring::npos) break;
            const std::wstring dir = key.substr(0, sep);
            const size_t next = key.find(L'\\', sep + 1);
            const bool isDir = (next != std::wstring::npos);
            const std::wstring name = isDir ? key.substr(sep + 1, next - (sep + 1)) : key.substr(sep + 1);
            if (!name.empty()) {
                DirChild child;
                child.name        = name;
                child.isDirectory = isDir;
                if (isDir) {
                    child.fileAttributes = FILE_ATTRIBUTE_DIRECTORY;
                } else {
                    WIN32_FILE_ATTRIBUTE_DATA fad{};
                    if (GetFileAttributesExW(full.c_str(), GetFileExInfoStandard, &fad)) {
                        child.fileAttributes     = fad.dwFileAttributes & ~FILE_ATTRIBUTE_DIRECTORY;
                        if (child.fileAttributes == 0) child.fileAttributes = FILE_ATTRIBUTE_NORMAL;
                        child.fileSizeHigh       = fad.nFileSizeHigh;
                        child.fileSizeLow        = fad.nFileSizeLow;
                        child.creationTimeLow    = fad.ftCreationTime.dwLowDateTime;
                        child.creationTimeHigh   = fad.ftCreationTime.dwHighDateTime;
                        child.lastAccessTimeLow  = fad.ftLastAccessTime.dwLowDateTime;
                        child.lastAccessTimeHigh = fad.ftLastAccessTime.dwHighDateTime;
                        child.lastWriteTimeLow   = fad.ftLastWriteTime.dwLowDateTime;
                        child.lastWriteTimeHigh  = fad.ftLastWriteTime.dwHighDateTime;
                    } else {
                        child.fileAttributes = FILE_ATTRIBUTE_NORMAL;
                    }
                }
                m_dirIndex[dir].push_back(std::move(child));
            }
            pos = sep + 1;
        }
    }
    for (auto& kv : m_dirIndex) {
        auto& vec = kv.second;
        std::sort(vec.begin(), vec.end(), [](const DirChild& a, const DirChild& b) {
            if (a.name != b.name) return a.name < b.name;
            return a.isDirectory > b.isDirectory; // prefer directory if both somehow appear
        });
        vec.erase(std::unique(vec.begin(), vec.end(),
                              [](const DirChild& a, const DirChild& b) { return a.name == b.name; }),
                  vec.end());
    }

    m_built = true;
    m_generation.fetch_add(1, std::memory_order_release);
}

bool VfsIndex::saveConfig(const std::filesystem::path& loaderDir,
                          bool enabled,
                          const std::vector<std::string>& orderedIds,
                          const std::unordered_map<std::string, bool>& enabledMap,
                          const std::unordered_set<std::string>& enabledFiles)
{
    IniFile cfg;
    cfg.setBool("settings", "enabled", enabled);

    for (size_t i = 0; i < orderedIds.size(); ++i) {
        char keyBuf[32]{};
        std::snprintf(keyBuf, sizeof(keyBuf), "%zu", i);
        cfg.setString("Priority", keyBuf, orderedIds[i]);
        const auto it = enabledMap.find(orderedIds[i]);
        const bool isOn = (it != enabledMap.end()) ? it->second : false;
        cfg.setBool("Enabled", orderedIds[i], isOn);
    }

    const std::filesystem::path iniPath = loaderDir / L"grml_vfs.ini";

    // Write the standard sections first, then append [EnabledFiles] as a plain
    // list of paths (no "= 1") by post-processing the serialized file.
    if (!cfg.saveToFile(iniPath)) return false;

    std::string text;
    if (!grml::readFileBytesW(iniPath, text)) return false;
    appendBareSection(text, "EnabledFiles", enabledFiles);
    return grml::writeFileBytesW(iniPath, text);
}

std::string VfsIndex::serializeJson() const
{
    std::string out = "{";
    out += "\"enabled\":" + std::string(isEnabled() ? "true" : "false") + ",";
    out += "\"scanWorkshop\":" + std::string(m_scanWorkshop ? "true" : "false") + ",";
    out += "\"indexedFiles\":" + std::to_string(m_map.size()) + ",";
    out += "\"conflictCount\":" + std::to_string(m_conflicts.size()) + ",";
    out += "\"packs\":[";
    for (size_t i = 0; i < m_packs.size(); ++i) {
        if (i > 0) out += ',';
        const auto& p = m_packs[i];
        out += "{";
        out += "\"id\":\"" + jsonEscape(p.id) + "\",";
        out += "\"displayName\":\"" + jsonEscape(p.displayName) + "\",";
        out += "\"source\":\"" + std::string(p.source == PackSource::Workshop ? "Workshop" : "Local") + "\",";
        out += "\"rootDir\":\"" + jsonEscape(wideToUtf8(p.rootDir)) + "\",";
        out += "\"zipPath\":\"" + jsonEscape(wideToUtf8(p.zipPath)) + "\",";
        out += "\"enabled\":" + std::string(p.enabled ? "true" : "false") + ",";
        out += "\"indexedFiles\":" + std::to_string(p.indexedFiles) + ",";
        out += "\"totalFiles\":" + std::to_string(p.totalFiles) + ",";
        out += "\"conflictCount\":" + std::to_string(p.conflictCount) + ",";
        out += "\"files\":[";
        for (size_t j = 0; j < p.files.size(); ++j) {
            if (j > 0) out += ',';
            const auto& f = p.files[j];
            out += "{\"key\":\"" + jsonEscape(f.key) + "\",";
            out += "\"origin\":\"" + jsonEscape(f.origin) + "\",";
            out += "\"display\":\"" + jsonEscape(f.display) + "\",";
            out += "\"size\":" + std::to_string(f.size) + ",";
            out += "\"enabled\":" + std::string(f.enabled ? "true" : "false") + "}";
        }
        out += "]";
        out += "}";
    }
    out += "],\"conflicts\":[";
    const size_t maxC = (std::min<size_t>)(m_conflicts.size(), 100);
    for (size_t i = 0; i < maxC; ++i) {
        if (i > 0) out += ',';
        const auto& c = m_conflicts[i];
        out += "{";
        out += "\"relativePath\":\"" + jsonEscape(c.relativePath) + "\",";
        out += "\"winningPack\":\"" + jsonEscape(c.winningPack) + "\",";
        out += "\"overriddenPacks\":[";
        for (size_t j = 0; j < c.overriddenPacks.size(); ++j) {
            if (j > 0) out += ',';
            out += "\"" + jsonEscape(c.overriddenPacks[j]) + "\"";
        }
        out += "]}";
    }
    out += "]}";
    return out;
}

} // namespace grml::vfs
