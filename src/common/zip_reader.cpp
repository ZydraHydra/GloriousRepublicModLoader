// ============================================================================
// zip_reader.cpp â€” Clean-room ZIP Central Directory & RFC 1951 Inflate reader
// ============================================================================
#include "zip_reader.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>


namespace grml::vfs::zip {

namespace {

[[nodiscard]] uint16_t readU16(const uint8_t* p) noexcept
{
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

[[nodiscard]] uint32_t readU32(const uint8_t* p) noexcept
{
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

struct ZipEntryMeta {
    std::string name;
    uint16_t    method{0};
    uint32_t    compSize{0};
    uint32_t    uncompSize{0};
    uint32_t    localHeaderOffset{0};
};

// Reads a byte range [offset, offset + len) from an open file handle into out.
// Used to stream only the ZIP central directory / individual entry payloads so
// multi-gigabyte workshop archives (e.g. a 691 MB media_soviet.zip) never have
// to be loaded into memory in full.
bool readRange(HANDLE hFile, uint64_t offset, size_t len, std::vector<uint8_t>& out)
{
    out.resize(len);
    if (len == 0) {
        return true;
    }
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN)) {
        return false;
    }
    size_t totalRead = 0;
    while (totalRead < len) {
        const DWORD chunk = static_cast<DWORD>((std::min)(len - totalRead, size_t{64 * 1024 * 1024}));
        DWORD       got   = 0;
        if (!ReadFile(hFile, out.data() + totalRead, chunk, &got, nullptr) || got == 0) {
            return false;
        }
        totalRead += got;
    }
    return true;
}

// Parses central-directory records from a buffer that begins exactly at the
// first central-directory header (cdOffset) and spans cdSize bytes.
bool parseCentralDirectoryBuffer(const uint8_t* cd, size_t cdSize, std::vector<ZipEntryMeta>& outEntries)
{
    outEntries.clear();
    outEntries.reserve(1024);
    size_t pos = 0;
    const size_t cdEnd = cdSize;
    while (pos + 46 <= cdEnd) {
        if (readU32(cd + pos) != 0x02014B50u) {
            break;
        }
        const uint16_t method    = readU16(cd + pos + 10);
        const uint32_t compSize  = readU32(cd + pos + 20);
        const uint32_t uncompSz  = readU32(cd + pos + 24);
        const uint16_t nameLen   = readU16(cd + pos + 28);
        const uint16_t extraLen  = readU16(cd + pos + 30);
        const uint16_t commLen   = readU16(cd + pos + 32);
        const uint32_t localOff  = readU32(cd + pos + 42);

        if (pos + 46 + nameLen + extraLen + commLen > cdEnd) {
            break;
        }

        ZipEntryMeta meta;
        meta.name.assign(reinterpret_cast<const char*>(cd + pos + 46), nameLen);
        meta.method            = method;
        meta.compSize          = compSize;
        meta.uncompSize        = uncompSz;
        meta.localHeaderOffset = localOff;
        outEntries.push_back(std::move(meta));

        pos += 46 + nameLen + extraLen + commLen;
    }
    return !outEntries.empty();
}

// Locates the End Of Central Directory record (0x06054b50) within a buffer that
// ends at the end of the archive, returning its offset via outEocd.
bool findEocd(const uint8_t* data, size_t size, size_t& outEocd)
{
    if (size < 22) {
        return false;
    }
    const size_t minOff = (size > 65557) ? (size - 65557) : 0;
    for (size_t i = size - 22;; --i) {
        if (data[i] == 0x50 && data[i + 1] == 0x4B && data[i + 2] == 0x05 && data[i + 3] == 0x06) {
            const uint16_t commentLen = readU16(data + i + 20);
            if (i + 22 + commentLen == size) {
                outEocd = i;
                return true;
            }
        }
        if (i == minOff) {
            break;
        }
    }
    return false;
}

// Parses the central directory from a fully-mapped archive buffer.
bool parseCentralDirectory(const uint8_t* data, size_t size, std::vector<ZipEntryMeta>& outEntries)
{
    size_t eocd = 0;
    if (!findEocd(data, size, eocd)) {
        return false;
    }
    const uint32_t cdSize   = readU32(data + eocd + 12);
    const uint32_t cdOffset = readU32(data + eocd + 16);
    if (static_cast<uint64_t>(cdOffset) + cdSize > eocd) {
        return false;
    }
    return parseCentralDirectoryBuffer(data + cdOffset, cdSize, outEntries);
}

// Parses the central directory from an open handle by reading only the EOCD
// tail and the central-directory bytes (never the whole archive). This lets the
// scanner handle arbitrarily large media_soviet.zip packs (e.g. 691 MB) that
// exceed the old whole-file read cap.
bool parseCentralDirectoryHandle(HANDLE hFile, uint64_t fileSize, std::vector<ZipEntryMeta>& outEntries)
{
    if (fileSize < 22) {
        return false;
    }
    const uint64_t tailLen = (std::min<uint64_t>)(fileSize, 65557);
    std::vector<uint8_t> tail;
    if (!readRange(hFile, fileSize - tailLen, static_cast<size_t>(tailLen), tail)) {
        return false;
    }
    size_t eocd = 0;
    if (!findEocd(tail.data(), tail.size(), eocd)) {
        return false;
    }
    const uint32_t cdSize   = readU32(tail.data() + eocd + 12);
    const uint32_t cdOffset = readU32(tail.data() + eocd + 16);
    if (static_cast<uint64_t>(cdOffset) + cdSize > fileSize) {
        return false;
    }
    std::vector<uint8_t> cd;
    if (!readRange(hFile, cdOffset, cdSize, cd)) {
        return false;
    }
    return parseCentralDirectoryBuffer(cd.data(), cd.size(), outEntries);
}

// Returns the index just past the first path segment equal to `name`, or npos.
size_t findWrapperSegment(const std::string& normLower, std::string_view name)
{
    size_t start = 0;
    for (;;) {
        const size_t slash = normLower.find('/', start);
        const size_t end   = (slash == std::string::npos) ? normLower.size() : slash;
        if (end > start && normLower.compare(start, end - start, name) == 0) {
            return end;
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return std::string::npos;
}

// Normalizes an entry name to lowercase '/' separators, collapsing duplicate
// slashes and stripping leading "./" or "/". Used for both wrapper detection
// and bare-root top-folder checks.
std::string normalizeEntryLower(const std::string& entryName)
{
    std::string norm;
    norm.reserve(entryName.size());
    for (char c : entryName) {
        char lo = (c == '\\') ? '/' : ((c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c);
        if (lo == '/' && !norm.empty() && norm.back() == '/') {
            continue;
        }
        norm.push_back(lo);
    }
    size_t i = 0;
    for (;;) {
        if (i + 2 <= norm.size() && norm[i] == '.' && norm[i + 1] == '/') { i += 2; continue; }
        if (i < norm.size() && norm[i] == '/') { i += 1; continue; }
        break;
    }
    if (i > 0) norm.erase(0, i);
    return norm;
}

// isKnownMediaFolder / isStrongMediaFolder are defined in the public namespace
// (below) so the scanner in vfs_index.cpp can reuse them for bare-root folders.

// Extracts, for a media entry:
//   outKey    — normalized "media_soviet\..." VFS key (lowercase, '\' separators)
//   outOrigin — the original entry path within the archive (original case, '\'
//               separators), e.g. "override\x.ini" or "MyMod\media_soviet\x.ini"
// The media_soviet/ or override/ wrapper segment is recognized at ANY depth
// (archive root, inside one top-level folder, or nested deeper). "media_soviet"
// is preferred over "override" when both appear. When allowBareRoot is set and
// no wrapper exists, a top-level known media_soviet folder is treated as the
// media_soviet root (key = "media_soviet\<entry>").
bool extractMediaRelPath(const std::string& entryName, std::wstring& outKey, std::wstring& outOrigin,
                         bool allowBareRoot)
{
    if (entryName.empty() || entryName.back() == '/' || entryName.back() == '\\') {
        return false;
    }

    std::string normLower;
    std::string normOrig;
    normLower.reserve(entryName.size());
    normOrig.reserve(entryName.size());
    for (char c : entryName) {
        char lo = (c == '\\') ? '/' : ((c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c);
        char orig = (c == '\\') ? '/' : c;
        if (lo == '/' && !normLower.empty() && normLower.back() == '/') {
            continue; // collapse duplicate slashes (keeps both strings in sync)
        }
        normLower.push_back(lo);
        normOrig.push_back(orig);
    }

    // Strip any leading "./" or "/" segments (keeps both strings aligned).
    auto stripLead = [](std::string& s) {
        size_t i = 0;
        for (;;) {
            if (i + 2 <= s.size() && s[i] == '.' && s[i + 1] == '/') { i += 2; continue; }
            if (i < s.size() && s[i] == '/') { i += 1; continue; }
            break;
        }
        if (i > 0) s.erase(0, i);
    };
    stripLead(normLower);
    stripLead(normOrig);

    // Reject path traversal
    if (normLower.find("..") != std::string::npos) {
        return false;
    }

    size_t tailStart = findWrapperSegment(normLower, "media_soviet");
    if (tailStart == std::string::npos) {
        tailStart = findWrapperSegment(normLower, "override");
    }
    if (tailStart != std::string::npos) {
        // The wrapper must be followed by a separator and at least one path segment.
        if (tailStart >= normLower.size() || normLower[tailStart] != '/') {
            return false;
        }
        ++tailStart;
        if (tailStart >= normLower.size()) {
            return false;
        }
    } else if (allowBareRoot) {
        // Bare root: the first segment must be a known media_soviet folder.
        const size_t firstSlash = normLower.find('/');
        const std::string firstSeg = normLower.substr(0, firstSlash);
        if (!isKnownMediaFolder(firstSeg)) {
            return false;
        }
        tailStart = 0;
    } else {
        return false;
    }

    std::string keyUtf8 = "media_soviet\\" + normLower.substr(tailStart);
    for (char& c : keyUtf8) {
        if (c == '/') c = '\\';
    }
    std::string origUtf8 = normOrig;
    for (char& c : origUtf8) {
        if (c == '/') c = '\\';
    }

    auto toWide = [](const std::string& s, std::wstring& out) -> bool {
        const int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        if (needed <= 1) {
            return false;
        }
        out.resize(static_cast<size_t>(needed - 1));
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), needed);
        return true;
    };
    return toWide(keyUtf8, outKey) && toWide(origUtf8, outOrigin);
}

// â”€â”€ Clean-room RFC 1951 Inflate (Deflate decompression) â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
struct BitReader {
    const uint8_t* data;
    size_t         size;
    size_t         bytePos{0};
    uint32_t       bitBuf{0};
    int            bitCount{0};

    bool ensure(int n) noexcept
    {
        while (bitCount < n) {
            if (bytePos >= size) {
                return false;
            }
            bitBuf |= static_cast<uint32_t>(data[bytePos++]) << bitCount;
            bitCount += 8;
        }
        return true;
    }

    bool readBits(int n, uint32_t& out) noexcept
    {
        if (n == 0) {
            out = 0;
            return true;
        }
        if (!ensure(n)) {
            return false;
        }
        out = bitBuf & ((1u << n) - 1u);
        bitBuf >>= n;
        bitCount -= n;
        return true;
    }

    void alignToByte() noexcept
    {
        const int discard = bitCount & 7;
        bitBuf >>= discard;
        bitCount -= discard;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    std::array<uint16_t, kMaxBits + 1> counts{};
    std::vector<uint16_t>              symbols;

    bool build(const uint8_t* lengths, size_t numSyms)
    {
        counts.fill(0);
        for (size_t i = 0; i < numSyms; ++i) {
            if (lengths[i] > kMaxBits) {
                return false;
            }
            ++counts[lengths[i]];
        }
        if (counts[0] == numSyms) {
            symbols.clear();
            return true;
        }

        std::array<uint16_t, kMaxBits + 1> offsets{};
        uint16_t                           total = 0;
        for (int b = 1; b <= kMaxBits; ++b) {
            offsets[b] = total;
            total      = static_cast<uint16_t>(total + counts[b]);
        }
        symbols.resize(total);
        for (size_t i = 0; i < numSyms; ++i) {
            if (lengths[i] != 0) {
                symbols[offsets[lengths[i]]++] = static_cast<uint16_t>(i);
            }
        }
        return true;
    }

    bool decode(BitReader& br, uint16_t& outSym) const noexcept
    {
        int      code  = 0;
        int      first = 0;
        int      index = 0;
        uint32_t bit   = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            if (!br.readBits(1, bit)) {
                return false;
            }
            code |= static_cast<int>(bit);
            const int count = counts[len];
            if (code - count < first) {
                outSym = symbols[static_cast<size_t>(index + (code - first))];
                return true;
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

bool inflateDeflate(const uint8_t* src, size_t srcLen, size_t expectedOutLen, std::vector<uint8_t>& out)
{
    static constexpr uint16_t kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr uint16_t kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    static constexpr uint8_t kCodeOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };

    out.clear();
    out.reserve(expectedOutLen);
    BitReader br{src, srcLen};

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.readBits(1, bfinal) || !br.readBits(2, btype)) {
            return false;
        }

        if (btype == 0) {
            br.alignToByte();
            if (br.bytePos + 4 > br.size) {
                return false;
            }
            const uint16_t len  = readU16(br.data + br.bytePos);
            const uint16_t nlen = readU16(br.data + br.bytePos + 2);
            br.bytePos += 4;
            if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen || br.bytePos + len > br.size) {
                return false;
            }
            out.insert(out.end(), br.data + br.bytePos, br.data + br.bytePos + len);
            br.bytePos += len;
        } else if (btype == 1 || btype == 2) {
            HuffTable litTable;
            HuffTable distTable;

            if (btype == 1) {
                std::array<uint8_t, 288> litLens{};
                for (size_t i = 0; i <= 143; ++i) litLens[i] = 8;
                for (size_t i = 144; i <= 255; ++i) litLens[i] = 9;
                for (size_t i = 256; i <= 279; ++i) litLens[i] = 7;
                for (size_t i = 280; i <= 287; ++i) litLens[i] = 8;
                std::array<uint8_t, 32> distLens{};
                distLens.fill(5);
                if (!litTable.build(litLens.data(), 288) || !distTable.build(distLens.data(), 32)) {
                    return false;
                }
            } else {
                uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!br.readBits(5, hlit) || !br.readBits(5, hdist) || !br.readBits(4, hclen)) {
                    return false;
                }
                const size_t numLit  = hlit + 257;
                const size_t numDist = hdist + 1;
                const size_t numCode = hclen + 4;
                if (numLit > 286 || numDist > 30) {
                    return false;
                }

                std::array<uint8_t, 19> codeLens{};
                for (size_t i = 0; i < numCode; ++i) {
                    uint32_t v = 0;
                    if (!br.readBits(3, v)) {
                        return false;
                    }
                    codeLens[kCodeOrder[i]] = static_cast<uint8_t>(v);
                }

                HuffTable codeTable;
                if (!codeTable.build(codeLens.data(), 19)) {
                    return false;
                }

                std::vector<uint8_t> allLens(numLit + numDist, 0);
                size_t idx = 0;
                while (idx < allLens.size()) {
                    uint16_t sym = 0;
                    if (!codeTable.decode(br, sym)) {
                        return false;
                    }
                    if (sym < 16) {
                        allLens[idx++] = static_cast<uint8_t>(sym);
                    } else {
                        uint32_t rep = 0;
                        uint8_t  val = 0;
                        if (sym == 16) {
                            if (idx == 0 || !br.readBits(2, rep)) {
                                return false;
                            }
                            rep += 3;
                            val = allLens[idx - 1];
                        } else if (sym == 17) {
                            if (!br.readBits(3, rep)) {
                                return false;
                            }
                            rep += 3;
                        } else {
                            if (!br.readBits(7, rep)) {
                                return false;
                            }
                            rep += 11;
                        }
                        if (idx + rep > allLens.size()) {
                            return false;
                        }
                        for (uint32_t r = 0; r < rep; ++r) {
                            allLens[idx++] = val;
                        }
                    }
                }
                if (!litTable.build(allLens.data(), numLit) ||
                    !distTable.build(allLens.data() + numLit, numDist)) {
                    return false;
                }
            }

            for (;;) {
                uint16_t sym = 0;
                if (!litTable.decode(br, sym)) {
                    return false;
                }
                if (sym < 256) {
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    const size_t lIdx = sym - 257;
                    if (lIdx >= 29) {
                        return false;
                    }
                    uint32_t extra = 0;
                    if (!br.readBits(kLenExtra[lIdx], extra)) {
                        return false;
                    }
                    const size_t matchLen = kLenBase[lIdx] + extra;

                    uint16_t dSym = 0;
                    if (!distTable.decode(br, dSym) || dSym >= 30) {
                        return false;
                    }
                    uint32_t dExtra = 0;
                    if (!br.readBits(kDistExtra[dSym], dExtra)) {
                        return false;
                    }
                    const size_t dist = kDistBase[dSym] + dExtra;
                    if (dist == 0 || dist > out.size()) {
                        return false;
                    }
                    for (size_t k = 0; k < matchLen; ++k) {
                        out.push_back(out[out.size() - dist]);
                    }
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);

    return true;
}

void ensureDirRecursive(const std::wstring& dir)
{
    if (dir.empty()) {
        return;
    }
    const DWORD attrs = GetFileAttributesW(dir.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return;
    }
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        ensureDirRecursive(dir.substr(0, slash));
    }
    CreateDirectoryW(dir.c_str(), nullptr);
}

bool writeWholeFile(const std::wstring& path, const uint8_t* data, size_t len)
{
    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        ensureDirRecursive(path.substr(0, slash));
    }
    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }
    size_t writtenTotal = 0;
    while (writtenTotal < len) {
        const DWORD chunk = static_cast<DWORD>((std::min)(len - writtenTotal, size_t{64 * 1024 * 1024}));
        DWORD       wrote = 0;
        if (!WriteFile(hFile, data + writtenTotal, chunk, &wrote, nullptr)) {
            CloseHandle(hFile);
            return false;
        }
        writtenTotal += wrote;
    }
    CloseHandle(hFile);
    return true;
}

} // namespace

// Standard media_soviet/ top-level folder names (lowercase). A bare-root
// archive/folder is only recognized when its top-level folders are all here.
bool isKnownMediaFolder(std::string_view nameLower)
{
    static const std::unordered_set<std::string> s = {
        "airplanes","buildings","buildings_types","cabins","campaign1","campaign2",
        "clouds","containers","controlimages","cwc","dlc1","dlc2","editor",
        "elc2","elc3","elc4","elc5","fences","fontsbitmap","grass","gui","gui_editor",
        "helicopters","media","menu","movies","music","notification","particleeffect",
        "paths","phystest","research","resources","save","save_cloud","save_terraineditor",
        "scenarios","screenshots","scripts","shaders_d3d11","ships","signs","sounds",
        "sounds_gui","terrain_editor","terrain_heightmaps","terrain_reload","terrain_svk",
        "terrain3","terrain4","terrain5","terrain6","terrainblank","texts","tiles_normal",
        "trains","trees","tutorials","vehicles","waterriver","weathers","worker","workers2",
        "workshop_subscribed","workshop_wip","buildingeditor","buildingeditoringame"
    };
    if (s.count(std::string(nameLower))) return true;
    // Prefix families that are numerous / version-specific.
    if (nameLower.rfind("tutorial_map", 0) == 0) return true;
    if (nameLower.rfind("terrain", 0) == 0) return true;
    if (nameLower.rfind("elc", 0) == 0) return true;
    if (nameLower.rfind("dlc", 0) == 0) return true;
    return false;
}

// Game-specific folders that are a strong signal the root mirrors media_soviet/
// (used to avoid misclassifying generic folders like "resources"/"menu").
bool isStrongMediaFolder(std::string_view nameLower)
{
    static const std::unordered_set<std::string> s = {
        "cwc","dlc1","dlc2","elc2","elc3","elc4","elc5","buildings_types",
        "shaders_d3d11","tiles_normal","worker","workers2","terrain3","terrain4",
        "terrain5","terrain6","terrainblank","terrain_svk","terrain_heightmaps",
        "buildingeditor","buildingeditoringame"
    };
    return s.count(std::string(nameLower)) > 0;
}

size_t countMediaEntries(const std::wstring& zipPath, bool allowBareRoot)
{
    HANDLE hFile = CreateFileW(zipPath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return 0;
    }
    LARGE_INTEGER fsz{};
    if (!GetFileSizeEx(hFile, &fsz) || fsz.QuadPart <= 0) {
        CloseHandle(hFile);
        return 0;
    }
    std::vector<ZipEntryMeta> entries;
    const bool ok = parseCentralDirectoryHandle(hFile, static_cast<uint64_t>(fsz.QuadPart), entries);
    CloseHandle(hFile);
    if (!ok) {
        return 0;
    }
    size_t count = 0;
    std::wstring dummyKey, dummyOrigin;
    for (const auto& e : entries) {
        if (extractMediaRelPath(e.name, dummyKey, dummyOrigin, allowBareRoot)) {
            ++count;
        }
    }
    return count;
}

bool isBareRootMediaZip(const std::wstring& zipPath)
{
    HANDLE hFile = CreateFileW(zipPath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER fsz{};
    if (!GetFileSizeEx(hFile, &fsz) || fsz.QuadPart <= 0) {
        CloseHandle(hFile);
        return false;
    }
    std::vector<ZipEntryMeta> entries;
    const bool ok = parseCentralDirectoryHandle(hFile, static_cast<uint64_t>(fsz.QuadPart), entries);
    CloseHandle(hFile);
    if (!ok) {
        return false;
    }

    bool hasWrapper = false;
    bool anyTopDir  = false;
    bool allKnown   = true;
    bool strong     = false;
    std::unordered_set<std::string> seenTop;
    for (const auto& e : entries) {
        std::string norm = normalizeEntryLower(e.name);
        if (norm.empty()) continue;
        // Directory entries ("cwc/") still inform the top-folder set.
        const bool isDirEntry = (e.name.back() == '/' || e.name.back() == '\\');
        if (findWrapperSegment(norm, "media_soviet") != std::string::npos ||
            findWrapperSegment(norm, "override") != std::string::npos) {
            hasWrapper = true;
        }
        const size_t slash = norm.find('/');
        if (slash != std::string::npos) {
            anyTopDir = true;
            const std::string top = norm.substr(0, slash);
            if (seenTop.insert(top).second) {
                if (!isKnownMediaFolder(top)) allKnown = false;
                if (isStrongMediaFolder(top)) strong = true;
            }
        }
        (void)isDirEntry;
    }

    if (hasWrapper || !anyTopDir || !allKnown) {
        return false;
    }

    // Zip stem (filename without .zip), lowercased (ASCII-only is sufficient).
    std::wstring name = zipPath;
    const size_t sep = name.find_last_of(L"\\/");
    if (sep != std::wstring::npos) name = name.substr(sep + 1);
    std::string stem;
    stem.reserve(name.size());
    for (wchar_t wc : name) {
        char c = (wc < 128) ? static_cast<char>(wc) : '?';
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        stem.push_back(c);
    }
    const std::string dot = ".zip";
    if (stem.size() >= dot.size() && stem.compare(stem.size() - dot.size(), dot.size(), dot) == 0) {
        stem.resize(stem.size() - dot.size());
    }

    return stem == "media_soviet" || strong;
}

bool extractMediaEntries(const std::wstring& zipPath,
                         const std::wstring& cacheDir,
                         std::vector<ExtractedFile>& outFiles,
                         bool allowBareRoot)
{
    HANDLE hFile = CreateFileW(zipPath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER fsz{};
    FILETIME      ft{};
    const bool statOk = GetFileSizeEx(hFile, &fsz) && GetFileTime(hFile, nullptr, nullptr, &ft);
    if (!statOk || fsz.QuadPart <= 0) {
        CloseHandle(hFile);
        return false;
    }
    const uint64_t curSize  = static_cast<uint64_t>(fsz.QuadPart);
    const uint64_t curMtime = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;

    char expectedStamp[64]{};
    std::snprintf(expectedStamp, sizeof(expectedStamp), "%llu:%llu",
                  static_cast<unsigned long long>(curSize),
                  static_cast<unsigned long long>(curMtime));

    // Parse the central directory (cheap) so we always know each media entry's
    // original path — even on a cache hit, where the files are not re-read.
    std::vector<ZipEntryMeta> entries;
    if (!parseCentralDirectoryHandle(hFile, curSize, entries)) {
        CloseHandle(hFile);
        return false;
    }

    struct Pending {
        std::wstring key;
        std::wstring origin;
        size_t       entryIdx;
    };
    std::vector<Pending> pending;
    pending.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        std::wstring key, origin;
        if (extractMediaRelPath(entries[i].name, key, origin, allowBareRoot)) {
            pending.push_back(Pending{std::move(key), std::move(origin), i});
        }
    }

    const std::wstring stampPath = cacheDir + L"\\.cache_stamp";

    // Cache hit: reuse the already-extracted files without decompressing, but
    // still report accurate key/origin pairs from the central directory.
    bool cacheHit = false;
    {
        HANDLE hStamp = CreateFileW(stampPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hStamp != INVALID_HANDLE_VALUE) {
            char  buf[64]{};
            DWORD got = 0;
            ReadFile(hStamp, buf, sizeof(buf) - 1, &got, nullptr);
            CloseHandle(hStamp);
            cacheHit = (std::string_view(buf, got) == expectedStamp);
        }
    }
    if (cacheHit) {
        bool allPresent = true;
        for (const auto& p : pending) {
            const DWORD attrs = GetFileAttributesW((cacheDir + L"\\" + p.key).c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                allPresent = false;
                break;
            }
        }
        if (allPresent) {
            outFiles.reserve(pending.size());
            for (const auto& p : pending) {
                outFiles.push_back(ExtractedFile{p.key, p.origin, cacheDir + L"\\" + p.key});
            }
            CloseHandle(hFile);
            return !outFiles.empty();
        }
        // Otherwise fall through and re-extract everything.
    }

    // Stream one entry at a time: read its local header, then only its compressed
    // payload, inflate, and write. This keeps peak memory proportional to the
    // largest single entry instead of the whole (possibly multi-GB) archive.
    std::vector<uint8_t> localHdr;
    std::vector<uint8_t> payload;
    std::vector<uint8_t> decomp;
    size_t extractedCount = 0;
    for (const auto& p : pending) {
        const ZipEntryMeta& e = entries[p.entryIdx];
        if (!readRange(hFile, e.localHeaderOffset, 30, localHdr) ||
            readU32(localHdr.data()) != 0x04034B50u) {
            continue;
        }
        const uint16_t lNameLen  = readU16(localHdr.data() + 26);
        const uint16_t lExtraLen = readU16(localHdr.data() + 28);
        const uint64_t dataStart = static_cast<uint64_t>(e.localHeaderOffset) + 30 + lNameLen + lExtraLen;
        if (dataStart + e.compSize > curSize ||
            !readRange(hFile, dataStart, e.compSize, payload)) {
            continue;
        }

        const uint8_t* writePtr = nullptr;
        size_t         writeLen = 0;
        if (e.method == 0) {
            writePtr = payload.data();
            writeLen = e.compSize;
        } else if (e.method == 8) {
            if (!inflateDeflate(payload.data(), e.compSize, e.uncompSize, decomp)) {
                // inflate failed for entry
                continue;
            }
            writePtr = decomp.data();
            writeLen = decomp.size();
        } else {
            continue;
        }

        const std::wstring outPath = cacheDir + L"\\" + p.key;
        if (writeWholeFile(outPath, writePtr, writeLen)) {
            outFiles.push_back(ExtractedFile{p.key, p.origin, outPath});
            ++extractedCount;
        }
    }
    CloseHandle(hFile);

    if (extractedCount > 0) {
        writeWholeFile(stampPath, reinterpret_cast<const uint8_t*>(expectedStamp), std::strlen(expectedStamp));
    }
    return extractedCount > 0;
}

bool matchesSaveMember(const std::string& entryName, std::string_view targetLower)
{
    if (entryName.empty() || entryName.back() == '/' || entryName.back() == '\\') {
        return false;
    }
    std::string norm;
    norm.reserve(entryName.size());
    for (char c : entryName) {
        if (c == '\\') c = '/';
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        if (c == '/' && !norm.empty() && norm.back() == '/') continue;
        norm.push_back(c);
    }
    while (norm.rfind("./", 0) == 0) norm.erase(0, 2);
    while (!norm.empty() && norm.front() == '/') norm.erase(0, 1);

    if (norm == targetLower) return true;
    if (norm.size() <= targetLower.size() + 1) return false;
    const size_t slashPos = norm.size() - targetLower.size() - 1;
    if (norm[slashPos] != '/') return false;
    if (norm.compare(slashPos + 1, targetLower.size(), targetLower) != 0) return false;
    return norm.find('/') == slashPos;
}

bool extractEntryToString(const uint8_t* data, size_t dataSize, const ZipEntryMeta& e, std::string& out)
{
    out.clear();
    if (static_cast<uint64_t>(e.localHeaderOffset) + 30 > dataSize ||
        readU32(data + e.localHeaderOffset) != 0x04034B50u) {
        return false;
    }
    const uint16_t lNameLen  = readU16(data + e.localHeaderOffset + 26);
    const uint16_t lExtraLen = readU16(data + e.localHeaderOffset + 28);
    const size_t   dataStart = static_cast<size_t>(e.localHeaderOffset) + 30 + lNameLen + lExtraLen;
    if (dataStart + e.compSize > dataSize) {
        return false;
    }

    const uint8_t* payload = data + dataStart;
    if (e.method == 0) {
        out.assign(reinterpret_cast<const char*>(payload), e.compSize);
        return true;
    }
    if (e.method == 8) {
        std::vector<uint8_t> decomp;
        if (!inflateDeflate(payload, e.compSize, e.uncompSize, decomp)) {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(decomp.data()), decomp.size());
        return true;
    }
    return false;
}

bool inspectSaveZipImpl(const std::wstring& zipPath, bool extractPayloads, SaveArchiveContents& out)
{
    out = {};
    HANDLE hFile = CreateFileW(zipPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER fsz{};
    if (!GetFileSizeEx(hFile, &fsz) || fsz.QuadPart < 22 || fsz.QuadPart > 2LL * 1024LL * 1024LL * 1024LL) {
        CloseHandle(hFile);
        return false;
    }
    const size_t fileSize = static_cast<size_t>(fsz.QuadPart);

    HANDLE hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!hMap) {
        CloseHandle(hFile);
        return false;
    }
    const auto* view = static_cast<const uint8_t*>(MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0));
    if (!view) {
        CloseHandle(hMap);
        CloseHandle(hFile);
        return false;
    }

    bool ok = false;
    std::vector<ZipEntryMeta> entries;
    if (parseCentralDirectory(view, fileSize, entries)) {
        const ZipEntryMeta* hdrEntry    = nullptr;
        const ZipEntryMeta* scriptEntry = nullptr;
        const ZipEntryMeta* statsEntry  = nullptr;

        for (const auto& e : entries) {
            if (matchesSaveMember(e.name, "header.bin")) {
                out.hasHeader       = true;
                out.headerTruncated = (e.uncompSize < 16);
                hdrEntry            = &e;
            } else if (matchesSaveMember(e.name, "buildings.bin")) {
                out.hasBuildings = true;
            } else if (matchesSaveMember(e.name, "script.ini")) {
                scriptEntry = &e;
            } else if (matchesSaveMember(e.name, "stats.ini")) {
                statsEntry = &e;
            }
        }

        if (out.hasHeader && hdrEntry) {
            ok = true;
            if (extractPayloads) {
                if (hdrEntry->uncompSize > 0 && hdrEntry->uncompSize <= 8u * 1024u * 1024u) {
                    extractEntryToString(view, fileSize, *hdrEntry, out.headerBytes);
                }
                if (scriptEntry && scriptEntry->uncompSize > 0 && scriptEntry->uncompSize <= 2u * 1024u * 1024u) {
                    extractEntryToString(view, fileSize, *scriptEntry, out.scriptIniBytes);
                }
                if (statsEntry && statsEntry->uncompSize > 0 && statsEntry->uncompSize <= 64u * 1024u * 1024u) {
                    std::string fullStats;
                    if (extractEntryToString(view, fileSize, *statsEntry, fullStats)) {
                        // Keep a bounded full copy for statistics parsing.
                        constexpr size_t kMaxStatsBytes = 8u * 1024u * 1024u;
                        if (fullStats.size() > kMaxStatsBytes) {
                            out.statsIniBytes.assign(fullStats.data(), kMaxStatsBytes);
                        } else {
                            out.statsIniBytes = fullStats;
                        }
                        // Legacy 256 KB tail.
                        constexpr size_t kTailBytes = 262144;
                        if (fullStats.size() > kTailBytes) {
                            out.statsIniTailBytes.assign(
                                fullStats.data() + (fullStats.size() - kTailBytes), kTailBytes);
                        } else {
                            out.statsIniTailBytes = std::move(fullStats);
                        }
                    }
                }
            }
        }
    }

    UnmapViewOfFile(view);
    CloseHandle(hMap);
    CloseHandle(hFile);
    return ok;
}

bool hasSaveHeader(const std::wstring& zipPath)
{
    SaveArchiveContents ignored{};
    return inspectSaveZipImpl(zipPath, false, ignored);
}

bool readSaveArchive(const std::wstring& zipPath, SaveArchiveContents& out)
{
    return inspectSaveZipImpl(zipPath, true, out);
}

} // namespace grml::vfs::zip
