#include "runtime/vfs_redirect.hpp"
#include "runtime/hook_manager.hpp"
#include "runtime/ring_logger.hpp"
#include "runtime/config_registry.hpp"
#include "common/vfs_index.hpp"
#include "common/ini_util.hpp"

#include <windows.h>
#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace grml::vfs_redirect {

namespace {

using PFN_CreateFileA          = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using PFN_CreateFile2          = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, DWORD, LPCREATEFILE2_EXTENDED_PARAMETERS);
using PFN_GetFileAttributesW   = DWORD(WINAPI*)(LPCWSTR);
using PFN_GetFileAttributesA   = DWORD(WINAPI*)(LPCSTR);
using PFN_GetFileAttributesExW = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using PFN_GetFileAttributesExA = BOOL(WINAPI*)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using PFN_FindFirstFileW       = HANDLE(WINAPI*)(LPCWSTR, LPWIN32_FIND_DATAW);
using PFN_FindFirstFileA       = HANDLE(WINAPI*)(LPCSTR, LPWIN32_FIND_DATAA);
using PFN_FindFirstFileExW     = HANDLE(WINAPI*)(LPCWSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
using PFN_CreateDirectoryW     = BOOL(WINAPI*)(LPCWSTR, LPSECURITY_ATTRIBUTES);
using PFN_CreateDirectoryA     = BOOL(WINAPI*)(LPCSTR, LPSECURITY_ATTRIBUTES);
using PFN_DeleteFileW          = BOOL(WINAPI*)(LPCWSTR);
using PFN_DeleteFileA          = BOOL(WINAPI*)(LPCSTR);
using PFN_RemoveDirectoryW     = BOOL(WINAPI*)(LPCWSTR);
using PFN_RemoveDirectoryA     = BOOL(WINAPI*)(LPCSTR);
using PFN_MoveFileW            = BOOL(WINAPI*)(LPCWSTR, LPCWSTR);
using PFN_MoveFileExW          = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, DWORD);
using PFN_FindNextFileW    = BOOL(WINAPI*)(HANDLE, LPWIN32_FIND_DATAW);
using PFN_FindNextFileA    = BOOL(WINAPI*)(HANDLE, LPWIN32_FIND_DATAA);
using PFN_FindClose        = BOOL(WINAPI*)(HANDLE);

PFN_CreateFileA          g_origCreateFileA          = nullptr;
PFN_CreateFile2          g_origCreateFile2          = nullptr;
PFN_GetFileAttributesW   g_origGetFileAttributesW   = nullptr;
PFN_GetFileAttributesA   g_origGetFileAttributesA   = nullptr;
PFN_GetFileAttributesExW g_origGetFileAttributesExW = nullptr;
PFN_GetFileAttributesExA g_origGetFileAttributesExA = nullptr;
PFN_FindFirstFileW       g_origFindFirstFileW       = nullptr;
PFN_FindFirstFileA       g_origFindFirstFileA       = nullptr;
PFN_FindFirstFileExW     g_origFindFirstFileExW     = nullptr;
PFN_CreateDirectoryW     g_origCreateDirectoryW     = nullptr;
PFN_CreateDirectoryA     g_origCreateDirectoryA     = nullptr;
PFN_DeleteFileW          g_origDeleteFileW          = nullptr;
PFN_DeleteFileA          g_origDeleteFileA          = nullptr;
PFN_RemoveDirectoryW     g_origRemoveDirectoryW     = nullptr;
PFN_RemoveDirectoryA     g_origRemoveDirectoryA     = nullptr;
PFN_MoveFileW            g_origMoveFileW            = nullptr;
PFN_MoveFileExW          g_origMoveFileExW          = nullptr;
PFN_FindNextFileW        g_origFindNextFileW        = nullptr;
PFN_FindNextFileA        g_origFindNextFileA        = nullptr;
PFN_FindClose            g_origFindClose            = nullptr;

std::vector<void*>    g_hookTargets;
std::atomic<bool>     g_installed{false};
std::atomic<bool>     g_active{false};
std::atomic<bool>     g_devActive{false};
std::atomic<uint64_t> g_redirectHits{0};
std::atomic<uint64_t> g_devRedirectHits{0};
std::atomic<bool>     g_trace{false};

struct DevRule {
    bool    active{false};
    bool    isSave{false};
    const wchar_t* segment{nullptr};
    size_t  segmentLen{0};
    wchar_t targetW[kNormBufCap]{};
    size_t  targetLenW{0};
};

DevRule g_devRules[3]{};

thread_local int g_bypassDepth = 0;

struct ScopedBypass {
    ScopedBypass() noexcept { ++g_bypassDepth; }
    ~ScopedBypass() noexcept { --g_bypassDepth; }
};

[[nodiscard]] inline wchar_t toLowerAscii(wchar_t c) noexcept
{
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + (L'a' - L'A')) : c;
}

[[nodiscard]] inline bool isSep(wchar_t c) noexcept
{
    return c == L'\\' || c == L'/';
}

[[nodiscard]] const wchar_t* findMediaSovietSegment(const wchar_t* path) noexcept
{
    constexpr wchar_t kNeedle[]  = L"media_soviet";
    constexpr size_t  kNeedleLen = 12;
    for (const wchar_t* p = path; *p != L'\0'; ++p) {
        if (toLowerAscii(*p) != L'm') continue;
        if (p != path && !isSep(p[-1])) continue;
        size_t i = 1;
        for (; i < kNeedleLen; ++i) {
            const wchar_t ch = p[i];
            if (ch == L'\0' || toLowerAscii(ch) != kNeedle[i]) break;
        }
        if (i == kNeedleLen && isSep(p[kNeedleLen])) return p;
    }
    return nullptr;
}

[[nodiscard]] const wchar_t* findSegmentBoundary(const wchar_t* path,
                                                 const wchar_t* needle,
                                                 size_t needleLen) noexcept
{
    for (const wchar_t* p = path; *p != L'\0'; ++p) {
        if (toLowerAscii(*p) != needle[0]) continue;
        if (p != path && !isSep(p[-1])) continue;
        size_t i = 1;
        for (; i < needleLen; ++i) {
            const wchar_t ch = p[i];
            if (ch == L'\0') break;
            const wchar_t normCh = (ch == L'/') ? L'\\' : toLowerAscii(ch);
            if (normCh != needle[i]) break;
        }
        if (i == needleLen && (p[needleLen] == L'\0' || isSep(p[needleLen]))) {
            return p;
        }
    }
    return nullptr;
}

[[nodiscard]] bool startsWithPathPrefix(const wchar_t* path,
                                        const wchar_t* prefix,
                                        size_t prefixLen) noexcept
{
    if (prefixLen == 0) return false;
    for (size_t i = 0; i < prefixLen; ++i) {
        const wchar_t a = (path[i] == L'/') ? L'\\' : toLowerAscii(path[i]);
        const wchar_t b = (prefix[i] == L'/') ? L'\\' : toLowerAscii(prefix[i]);
        if (a == L'\0' || a != b) return false;
    }
    return path[prefixLen] == L'\0' || isSep(path[prefixLen]);
}

[[nodiscard]] inline char toLowerAsciiA(char c) noexcept
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

[[nodiscard]] bool containsAsciiCaseInsensitive(const char* haystack, const char* needleLower, size_t needleLen) noexcept
{
    if (!haystack) return false;
    for (const char* p = haystack; *p != '\0'; ++p) {
        if (toLowerAsciiA(*p) != needleLower[0]) continue;
        size_t i = 1;
        for (; i < needleLen; ++i) {
            const char c = p[i];
            if (c == '\0' || toLowerAsciiA(c) != needleLower[i]) break;
        }
        if (i == needleLen) return true;
    }
    return false;
}

[[nodiscard]] bool endsWithIniA(const char* s) noexcept
{
    if (!s) return false;
    const size_t len = std::strlen(s);
    if (len < 4) return false;
    return s[len - 4] == '.' &&
           toLowerAsciiA(s[len - 3]) == 'i' &&
           toLowerAsciiA(s[len - 2]) == 'n' &&
           toLowerAsciiA(s[len - 1]) == 'i';
}

[[nodiscard]] bool mayNeedVfsOrConfigA(const char* lpFileName, bool checkConfig) noexcept
{
    if (!lpFileName || !*lpFileName) return false;
    if (checkConfig && !grml::ConfigRegistry::get().empty() && endsWithIniA(lpFileName)) {
        return true;
    }
    if (g_active.load(std::memory_order_relaxed) &&
        containsAsciiCaseInsensitive(lpFileName, "media_soviet", 12)) {
        return true;
    }
    if (g_devActive.load(std::memory_order_relaxed) &&
        (containsAsciiCaseInsensitive(lpFileName, "media_soviet", 12) ||
         containsAsciiCaseInsensitive(lpFileName, "784150", 6))) {
        return true;
    }
    return false;
}

[[nodiscard]] const char* tryResolveDevA(
    const char* lpFileName,
    wchar_t (&wideIn)[kNormBufCap],
    wchar_t (&outW)[kNormBufCap],
    char (&outA)[kNormBufCap],
    bool* outHasWide = nullptr) noexcept
{
    if (outHasWide) *outHasWide = false;
    if (!lpFileName) return nullptr;
    const int wLen = MultiByteToWideChar(CP_ACP, 0, lpFileName, -1, wideIn, static_cast<int>(kNormBufCap));
    if (wLen <= 0) return nullptr;
    if (outHasWide) *outHasWide = true;
    const wchar_t* resolvedW = tryResolveDevPathW(wideIn, outW);
    if (!resolvedW) return nullptr;
    const int aLen = WideCharToMultiByte(CP_ACP, 0, resolvedW, -1, outA, static_cast<int>(kNormBufCap), nullptr, nullptr);
    return (aLen > 0) ? outA : nullptr;
}

HANDLE WINAPI detourCreateFileA(LPCSTR                lpFileName,
                                DWORD                 dwDesiredAccess,
                                DWORD                 dwShareMode,
                                LPSECURITY_ATTRIBUTES lpSecurityAttributes,
                                DWORD                 dwCreationDisposition,
                                DWORD                 dwFlagsAndAttributes,
                                HANDLE                hTemplateFile)
{
    if (g_bypassDepth == 0 && mayNeedVfsOrConfigA(lpFileName, true)) {
        const bool isWriteOpen = (dwDesiredAccess & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
        const bool isReadOnly  = !isWriteOpen && (dwCreationDisposition == OPEN_EXISTING);
        wchar_t wideIn[kNormBufCap];
        wchar_t normBuf[kNormBufCap];
        wchar_t cfgBuf[kNormBufCap];
        const int wLen = MultiByteToWideChar(CP_ACP, 0, lpFileName, -1, wideIn, static_cast<int>(kNormBufCap));
        if (wLen > 0) {
            if (const wchar_t* cr = tryResolveConfigW(wideIn, cfgBuf, isWriteOpen)) {
                ScopedBypass bypass;
                return CreateFileW(cr, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
                                   dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
            }
            if (isReadOnly) {
                if (const wchar_t* redirected = tryResolveReadOnlyW(wideIn, normBuf)) {
                    ScopedBypass bypass;
                    return CreateFileW(redirected, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
                                       dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
                }
            }
            if (const wchar_t* redirected = tryResolveDevPathW(wideIn, normBuf)) {
                ScopedBypass bypass;
                return CreateFileW(redirected, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
                                   dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
            }
        }
    }
    return g_origCreateFileA(lpFileName, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
                             dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

HANDLE WINAPI detourCreateFile2(LPCWSTR                           lpFileName,
                                DWORD                             dwDesiredAccess,
                                DWORD                             dwShareMode,
                                DWORD                             dwCreationDisposition,
                                LPCREATEFILE2_EXTENDED_PARAMETERS pCreateExParams)
{
    const bool isWriteOpen = (dwDesiredAccess & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
    const bool isReadOnly  = !isWriteOpen && (dwCreationDisposition == OPEN_EXISTING);
    wchar_t normBuf[kNormBufCap];
    wchar_t cfgBuf[kNormBufCap];
    bool redirected = false;
    if (const wchar_t* cr = tryResolveConfigW(lpFileName, cfgBuf, isWriteOpen)) {
        lpFileName = cr;
        redirected = true;
    }
    if (!redirected && isReadOnly) {
        if (const wchar_t* r = tryResolveReadOnlyW(lpFileName, normBuf)) {
            lpFileName = r;
            redirected = true;
        }
    }
    if (!redirected) {
        if (const wchar_t* r = tryResolveDevPathW(lpFileName, normBuf)) {
            lpFileName = r;
        }
    }
    return g_origCreateFile2(lpFileName, dwDesiredAccess, dwShareMode, dwCreationDisposition, pCreateExParams);
}

DWORD WINAPI detourGetFileAttributesW(LPCWSTR lpFileName)
{
    wchar_t normBuf[kNormBufCap];
    if (const wchar_t* r = tryResolveReadOnlyW(lpFileName, normBuf)) {
        lpFileName = r;
    } else if (const wchar_t* d = tryResolveDevPathW(lpFileName, normBuf)) {
        lpFileName = d;
    }
    return g_origGetFileAttributesW(lpFileName);
}

DWORD WINAPI detourGetFileAttributesA(LPCSTR lpFileName)
{
    if (g_bypassDepth == 0 && mayNeedVfsOrConfigA(lpFileName, false)) {
        wchar_t wideIn[kNormBufCap];
        wchar_t normBuf[kNormBufCap];
        const int wLen = MultiByteToWideChar(CP_ACP, 0, lpFileName, -1, wideIn, static_cast<int>(kNormBufCap));
        if (wLen > 0) {
            if (const wchar_t* r = tryResolveReadOnlyW(wideIn, normBuf)) {
                ScopedBypass bypass;
                return GetFileAttributesW(r);
            }
            if (const wchar_t* d = tryResolveDevPathW(wideIn, normBuf)) {
                ScopedBypass bypass;
                return GetFileAttributesW(d);
            }
        }
    }
    return g_origGetFileAttributesA(lpFileName);
}

BOOL WINAPI detourGetFileAttributesExW(LPCWSTR                lpFileName,
                                       GET_FILEEX_INFO_LEVELS fInfoLevelId,
                                       LPVOID                 lpFileInformation)
{
    wchar_t normBuf[kNormBufCap];
    if (const wchar_t* r = tryResolveReadOnlyW(lpFileName, normBuf)) {
        lpFileName = r;
    } else if (const wchar_t* d = tryResolveDevPathW(lpFileName, normBuf)) {
        lpFileName = d;
    }
    return g_origGetFileAttributesExW(lpFileName, fInfoLevelId, lpFileInformation);
}

BOOL WINAPI detourGetFileAttributesExA(LPCSTR                 lpFileName,
                                       GET_FILEEX_INFO_LEVELS fInfoLevelId,
                                       LPVOID                 lpFileInformation)
{
    if (g_bypassDepth == 0 && mayNeedVfsOrConfigA(lpFileName, false)) {
        wchar_t wideIn[kNormBufCap];
        wchar_t normBuf[kNormBufCap];
        const int wLen = MultiByteToWideChar(CP_ACP, 0, lpFileName, -1, wideIn, static_cast<int>(kNormBufCap));
        if (wLen > 0) {
            if (const wchar_t* r = tryResolveReadOnlyW(wideIn, normBuf)) {
                ScopedBypass bypass;
                return GetFileAttributesExW(r, fInfoLevelId, lpFileInformation);
            }
            if (const wchar_t* d = tryResolveDevPathW(wideIn, normBuf)) {
                ScopedBypass bypass;
                return GetFileAttributesExW(d, fInfoLevelId, lpFileInformation);
            }
        }
    }
    return g_origGetFileAttributesExA(lpFileName, fInfoLevelId, lpFileInformation);
}

BOOL WINAPI detourCreateDirectoryW(LPCWSTR lpPathName, LPSECURITY_ATTRIBUTES lpSecurityAttributes)
{
    wchar_t normBuf[kNormBufCap];
    if (const wchar_t* d = tryResolveDevPathW(lpPathName, normBuf)) {
        lpPathName = d;
    }
    return g_origCreateDirectoryW(lpPathName, lpSecurityAttributes);
}

BOOL WINAPI detourCreateDirectoryA(LPCSTR lpPathName, LPSECURITY_ATTRIBUTES lpSecurityAttributes)
{
    wchar_t wideIn[kNormBufCap];
    wchar_t normBuf[kNormBufCap];
    if (g_devActive.load(std::memory_order_relaxed) && lpPathName) {
        const int wLen = MultiByteToWideChar(CP_ACP, 0, lpPathName, -1, wideIn, static_cast<int>(kNormBufCap));
        if (wLen > 0) {
            if (const wchar_t* d = tryResolveDevPathW(wideIn, normBuf)) {
                ScopedBypass bypass;
                return CreateDirectoryW(d, lpSecurityAttributes);
            }
        }
    }
    return g_origCreateDirectoryA(lpPathName, lpSecurityAttributes);
}

BOOL WINAPI detourDeleteFileW(LPCWSTR lpFileName)
{
    wchar_t normBuf[kNormBufCap];
    if (const wchar_t* d = tryResolveDevPathW(lpFileName, normBuf)) {
        lpFileName = d;
    }
    return g_origDeleteFileW(lpFileName);
}

BOOL WINAPI detourDeleteFileA(LPCSTR lpFileName)
{
    wchar_t wideIn[kNormBufCap];
    wchar_t normBuf[kNormBufCap];
    if (g_devActive.load(std::memory_order_relaxed) && lpFileName) {
        const int wLen = MultiByteToWideChar(CP_ACP, 0, lpFileName, -1, wideIn, static_cast<int>(kNormBufCap));
        if (wLen > 0) {
            if (const wchar_t* d = tryResolveDevPathW(wideIn, normBuf)) {
                ScopedBypass bypass;
                return DeleteFileW(d);
            }
        }
    }
    return g_origDeleteFileA(lpFileName);
}

BOOL WINAPI detourRemoveDirectoryW(LPCWSTR lpPathName)
{
    wchar_t normBuf[kNormBufCap];
    if (const wchar_t* d = tryResolveDevPathW(lpPathName, normBuf)) {
        lpPathName = d;
    }
    return g_origRemoveDirectoryW(lpPathName);
}

BOOL WINAPI detourRemoveDirectoryA(LPCSTR lpPathName)
{
    wchar_t wideIn[kNormBufCap];
    wchar_t normBuf[kNormBufCap];
    if (g_devActive.load(std::memory_order_relaxed) && lpPathName) {
        const int wLen = MultiByteToWideChar(CP_ACP, 0, lpPathName, -1, wideIn, static_cast<int>(kNormBufCap));
        if (wLen > 0) {
            if (const wchar_t* d = tryResolveDevPathW(wideIn, normBuf)) {
                ScopedBypass bypass;
                return RemoveDirectoryW(d);
            }
        }
    }
    return g_origRemoveDirectoryA(lpPathName);
}

BOOL WINAPI detourMoveFileW(LPCWSTR lpExistingFileName, LPCWSTR lpNewFileName)
{
    wchar_t buf1[kNormBufCap];
    wchar_t buf2[kNormBufCap];
    if (const wchar_t* d1 = tryResolveDevPathW(lpExistingFileName, buf1)) lpExistingFileName = d1;
    if (const wchar_t* d2 = tryResolveDevPathW(lpNewFileName, buf2)) lpNewFileName = d2;
    return g_origMoveFileW(lpExistingFileName, lpNewFileName);
}

BOOL WINAPI detourMoveFileExW(LPCWSTR lpExistingFileName, LPCWSTR lpNewFileName, DWORD dwFlags)
{
    wchar_t buf1[kNormBufCap];
    wchar_t buf2[kNormBufCap];
    if (const wchar_t* d1 = tryResolveDevPathW(lpExistingFileName, buf1)) lpExistingFileName = d1;
    if (const wchar_t* d2 = tryResolveDevPathW(lpNewFileName, buf2)) lpNewFileName = d2;
    return g_origMoveFileExW(lpExistingFileName, lpNewFileName, dwFlags);
}

bool hookWin32Api(const wchar_t* dll, const char* fn, void* detour, void** origOut)
{
    void* target = nullptr;
    if (MH_CreateHookApiEx(dll, fn, detour, origOut, &target) != MH_OK || !target) return false;
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        return false;
    }
    g_hookTargets.push_back(target);
    hooks::registerCoreHook(fn, target);
    return true;
}

} // namespace

const wchar_t* tryResolveReadOnlyW(const wchar_t* lpFileName,
                                   wchar_t (&normBuf)[kNormBufCap]) noexcept
{
    const auto& vfs = vfs::VfsIndex::get();
    if (g_bypassDepth > 0 || !vfs.isBuilt() || !vfs.isEnabled() || !lpFileName) {
        return nullptr;
    }
    const auto& vfsMap = vfs.map();
    if (vfsMap.empty()) return nullptr;

    const wchar_t* seg = findMediaSovietSegment(lpFileName);
    if (!seg) return nullptr;

    // Normalize into stack buffer while computing FNV-1a 64-bit hash in one pass.
    size_t   len = 0;
    uint64_t h   = 14695981039346656037ull;
    for (const wchar_t* p = seg; *p != L'\0'; ++p) {
        wchar_t ch = (*p == L'/') ? L'\\' : toLowerAscii(*p);
        if (ch == L'\\' && len > 0 && normBuf[len - 1] == L'\\') continue;
        if (len + 1 >= kNormBufCap) return nullptr;
        normBuf[len++] = ch;
        h ^= static_cast<uint64_t>(ch);
        h *= 1099511628211ull;
    }
    if (len == 0) return nullptr;
    normBuf[len] = L'\0';

    // Lock-free, zero-alloc per-thread direct-mapped cache (VfsIndex is immutable
    // between builds/toggles, keyed by vfs.generation()).
    constexpr size_t kTlsCacheSlots = 64;
    constexpr size_t kTlsKeyCap     = 260;
    struct VfsTlsSlot {
        uint64_t       hash{0};
        uint32_t       gen{0};
        uint16_t       len{0};
        const wchar_t* target{nullptr};
        wchar_t        key[kTlsKeyCap]{};
    };
    static thread_local VfsTlsSlot t_cache[kTlsCacheSlots];

    const uint32_t gen = vfs.generation();
    if (len < kTlsKeyCap) {
        VfsTlsSlot& slot = t_cache[h & (kTlsCacheSlots - 1)];
        if (slot.gen == gen && slot.hash == h && slot.len == len &&
            std::wmemcmp(slot.key, normBuf, len) == 0) {
            if (slot.target) {
                g_redirectHits.fetch_add(1, std::memory_order_relaxed);
            }
            return slot.target;
        }

        const auto it = vfsMap.find(std::wstring_view(normBuf, len));
        const wchar_t* resolved = (it != vfsMap.end()) ? it->second.c_str() : nullptr;

        slot.gen    = gen;
        slot.hash   = h;
        slot.len    = static_cast<uint16_t>(len);
        slot.target = resolved;
        std::wmemcpy(slot.key, normBuf, len);

        if (resolved) {
            g_redirectHits.fetch_add(1, std::memory_order_relaxed);
        }
        return resolved;
    }

    const auto it = vfsMap.find(std::wstring_view(normBuf, len));
    if (it == vfsMap.end()) return nullptr;

    g_redirectHits.fetch_add(1, std::memory_order_relaxed);
    return it->second.c_str();
}

const wchar_t* tryResolveDevPathW(const wchar_t* lpFileName,
                                  wchar_t (&outBuf)[kNormBufCap],
                                  bool* outIsSavePath) noexcept
{
    if (g_bypassDepth > 0 || !g_devActive.load(std::memory_order_relaxed) || !lpFileName || !*lpFileName) {
        return nullptr;
    }
    for (const auto& rule : g_devRules) {
        if (!rule.active) continue;
        if (startsWithPathPrefix(lpFileName, rule.targetW, rule.targetLenW)) {
            return nullptr;
        }
        const wchar_t* seg = findSegmentBoundary(lpFileName, rule.segment, rule.segmentLen);
        if (!seg) continue;

        const wchar_t* tail = seg + rule.segmentLen;
        if (rule.targetLenW + 1 >= kNormBufCap) return nullptr;
        std::wmemcpy(outBuf, rule.targetW, rule.targetLenW);
        size_t pos = rule.targetLenW;
        for (const wchar_t* p = tail; *p != L'\0'; ++p) {
            const wchar_t ch = (*p == L'/') ? L'\\' : *p;
            if (ch == L'\\' && pos > 0 && outBuf[pos - 1] == L'\\') continue;
            if (pos + 1 >= kNormBufCap) return nullptr;
            outBuf[pos++] = ch;
        }
        outBuf[pos] = L'\0';
        if (outIsSavePath) *outIsSavePath = rule.isSave;
        g_devRedirectHits.fetch_add(1, std::memory_order_relaxed);
        return outBuf;
    }
    return nullptr;
}

static void traceConfig(const wchar_t* in, const wchar_t* out, bool isWrite) noexcept
{
    if (!g_trace.load(std::memory_order_relaxed)) return;
    logger::logMessage(GRML_LOG_INFO, "ConfigTrace",
                       "%s  '%s' -> '%s'",
                       isWrite ? "WRITE" : "READ ",
                       wideToUtf8(in).c_str(), wideToUtf8(out).c_str());
}

const wchar_t* tryResolveConfigW(const wchar_t* lpFileName,
                                 wchar_t (&outBuf)[kNormBufCap],
                                 bool isWriteOpen) noexcept
{
    if (g_bypassDepth > 0 || !lpFileName || !*lpFileName) return nullptr;

    const auto& reg = grml::ConfigRegistry::get();
    if (reg.empty()) return nullptr;

    // Cheap gate: only .ini files are ever eligible.
    const size_t len0 = std::wcslen(lpFileName);
    if (len0 < 4) return nullptr;
    const wchar_t c3 = toLowerAscii(lpFileName[len0 - 3]);
    const wchar_t c2 = toLowerAscii(lpFileName[len0 - 2]);
    const wchar_t c1 = toLowerAscii(lpFileName[len0 - 1]);
    if (lpFileName[len0 - 4] != L'.' || c3 != L'i' || c2 != L'n' || c1 != L'i') return nullptr;

    // Normalize (absolute) on the stack for the registry key (zero heap alloc).
    wchar_t absBuf[kNormBufCap]{};
    const DWORD n = GetFullPathNameW(lpFileName, kNormBufCap, absBuf, nullptr);
    if (n == 0 || n >= kNormBufCap) return nullptr;
    wchar_t keyBuf[kNormBufCap]{};
    const size_t keyLen = grml::normalizeConfigKeyInto(std::wstring_view(absBuf, n), keyBuf, kNormBufCap);
    if (keyLen == 0) return nullptr;
    const std::wstring_view keyView(keyBuf, keyLen);

    // Never touch game config / save paths.
    if (grml::isGameOrSavePath(keyView)) return nullptr;

    const grml::ConfigRedirectEntry* e = reg.lookup(keyView);
    if (!e) return nullptr;

    // Already the canonical file -> pass through.
    if (keyView == e->canonicalKey) return nullptr;

    if (isWriteOpen) {
        // First write creates the canonical (seeded from the mod default).
        if (!e->seeded.exchange(true, std::memory_order_acq_rel)) {
            grml::ensurePluginConfigSeeded(e->canonicalPath, e->defaultPath);
        }
        e->canonicalExists.store(true, std::memory_order_release);
    } else {
        // Read: only redirect once a user config exists (updated atomically on
        // writes / F9 saves; zero disk stat on the hot path).
        if (!e->canonicalExists.load(std::memory_order_acquire)) return nullptr;
    }

    const std::wstring& w = e->canonicalPath.wstring();
    if (w.size() + 1 > kNormBufCap) return nullptr;
    std::wmemcpy(outBuf, w.c_str(), w.size() + 1);
    traceConfig(keyBuf, outBuf, isWriteOpen);
    return outBuf;
}

void setTrace(bool on) noexcept { g_trace.store(on, std::memory_order_relaxed); }

// ── Merged directory enumeration (override-only children) ─────────────────────

struct MergedFind {
    std::vector<WIN32_FIND_DATAW> entries;
    size_t index{1};
    bool ansi{false};
};

std::mutex                              g_mergedMutex;
std::unordered_map<HANDLE, MergedFind*> g_merged;

MergedFind* takeMerged(HANDLE h) noexcept
{
    std::lock_guard lock(g_mergedMutex);
    const auto it = g_merged.find(h);
    if (it == g_merged.end()) return nullptr;
    MergedFind* m = it->second;
    g_merged.erase(it);
    return m;
}

bool ieqW(const wchar_t* a, const wchar_t* b) noexcept
{
    while (*a && *b) {
        if (toLowerAscii(*a) != toLowerAscii(*b)) return false;
        ++a; ++b;
    }
    return *a == *b;
}

bool wildMatchW(std::wstring_view name, std::wstring_view pat) noexcept
{
    size_t ni = 0, pi = 0, star = std::wstring_view::npos, mark = 0;
    while (ni < name.size()) {
        if (pi < pat.size() && (pat[pi] == L'?' || toLowerAscii(pat[pi]) == toLowerAscii(name[ni]))) {
            ++ni; ++pi;
        } else if (pi < pat.size() && pat[pi] == L'*') {
            star = pi++; mark = ni;
        } else if (star != std::wstring_view::npos) {
            pi = star + 1; ni = ++mark;
        } else {
            return false;
        }
    }
    while (pi < pat.size() && pat[pi] == L'*') ++pi;
    return pi == pat.size();
}

// Splits a search path into the override dirKey (media_soviet\...) and the
// trailing wildcard pattern without heap allocations. Returns false when the
// path is not under media_soviet.
bool splitFindPathW(const wchar_t* path,
                    wchar_t (&normBuf)[kNormBufCap],
                    std::wstring_view& dirKey,
                    std::wstring_view& pattern) noexcept
{
    wchar_t abs[kNormBufCap]{};
    const DWORD n = GetFullPathNameW(path, kNormBufCap, abs, nullptr);
    if (n == 0 || n >= kNormBufCap) return false;
    const wchar_t* seg = findMediaSovietSegment(abs);
    if (!seg) return false;

    size_t len = 0;
    size_t lastSep = std::wstring_view::npos;
    for (const wchar_t* p = seg; *p != L'\0'; ++p) {
        const wchar_t c = (*p == L'/') ? L'\\' : toLowerAscii(*p);
        if (c == L'\\' && len > 0 && normBuf[len - 1] == L'\\') continue;
        if (len + 1 >= kNormBufCap) return false;
        if (c == L'\\') lastSep = len;
        normBuf[len++] = c;
    }
    normBuf[len] = L'\0';
    if (lastSep == std::wstring_view::npos) {
        dirKey  = L"media_soviet";
        pattern = std::wstring_view(normBuf, len);
    } else {
        dirKey  = std::wstring_view(normBuf, lastSep);
        pattern = std::wstring_view(normBuf + lastSep + 1, len - lastSep - 1);
    }
    return true;
}

void fillOverrideEntry(const vfs::DirChild& child, WIN32_FIND_DATAW& d) noexcept
{
    d = WIN32_FIND_DATAW{};
    d.dwFileAttributes              = child.fileAttributes;
    d.nFileSizeHigh                 = child.fileSizeHigh;
    d.nFileSizeLow                  = child.fileSizeLow;
    d.ftCreationTime.dwLowDateTime    = child.creationTimeLow;
    d.ftCreationTime.dwHighDateTime   = child.creationTimeHigh;
    d.ftLastAccessTime.dwLowDateTime  = child.lastAccessTimeLow;
    d.ftLastAccessTime.dwHighDateTime = child.lastAccessTimeHigh;
    d.ftLastWriteTime.dwLowDateTime   = child.lastWriteTimeLow;
    d.ftLastWriteTime.dwHighDateTime  = child.lastWriteTimeHigh;
    wcsncpy_s(d.cFileName, child.name.c_str(), _TRUNCATE);
}

void toFindDataA(const WIN32_FIND_DATAW& w, LPWIN32_FIND_DATAA a) noexcept
{
    if (!a) return;
    std::memset(a, 0, sizeof(*a));
    a->dwFileAttributes = w.dwFileAttributes;
    a->ftCreationTime   = w.ftCreationTime;
    a->ftLastAccessTime = w.ftLastAccessTime;
    a->ftLastWriteTime  = w.ftLastWriteTime;
    a->nFileSizeHigh    = w.nFileSizeHigh;
    a->nFileSizeLow     = w.nFileSizeLow;
    WideCharToMultiByte(CP_ACP, 0, w.cFileName, -1, a->cFileName,
                        static_cast<int>(sizeof(a->cFileName)), nullptr, nullptr);
}

// Enumerates the base directory fully (via original APIs) and appends override-only
// children. Returns true when a merged handle was produced (shared by W, A, and ExW).
bool buildMerged(const wchar_t* searchPath,
                 bool limitToDirs,
                 bool ansi,
                 LPWIN32_FIND_DATAW firstOutW,
                 LPWIN32_FIND_DATAA firstOutA,
                 HANDLE& outHandle) noexcept
{
    wchar_t normBuf[kNormBufCap];
    std::wstring_view dirKey, pattern;
    if (!splitFindPathW(searchPath, normBuf, dirKey, pattern)) return false;

    const auto& di = vfs::VfsIndex::get().dirIndex();
    const auto it = di.find(dirKey);
    if (it == di.end()) return false;

    bool anyMatch = false;
    for (const auto& child : it->second) {
        if (limitToDirs && !child.isDirectory) continue;
        if (wildMatchW(child.name, pattern)) {
            anyMatch = true;
            break;
        }
    }
    if (!anyMatch) return false;

    std::vector<WIN32_FIND_DATAW> entries;
    WIN32_FIND_DATAW first{};
    const HANDLE base = g_origFindFirstFileW(searchPath, &first);
    if (base != INVALID_HANDLE_VALUE) {
        if (!limitToDirs || (first.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            entries.push_back(first);
        }
        WIN32_FIND_DATAW d{};
        while (g_origFindNextFileW(base, &d)) {
            if (!limitToDirs || (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                entries.push_back(d);
            }
        }
        g_origFindClose(base);
    }
    for (const auto& child : it->second) {
        if (limitToDirs && !child.isDirectory) continue;
        if (!wildMatchW(child.name, pattern)) continue;
        bool exists = false;
        for (const auto& e : entries) {
            if (ieqW(e.cFileName, child.name.c_str())) { exists = true; break; }
        }
        if (exists) continue;
        WIN32_FIND_DATAW d{};
        fillOverrideEntry(child, d);
        entries.push_back(d);
    }
    if (entries.empty()) return false;

    MergedFind* m = new MergedFind{std::move(entries), 1, ansi};
    std::sort(m->entries.begin(), m->entries.end(), [](const WIN32_FIND_DATAW& a, const WIN32_FIND_DATAW& b) {
        return _wcsicmp(a.cFileName, b.cFileName) < 0;
    });
    if (firstOutW) *firstOutW = m->entries[0];
    if (firstOutA) toFindDataA(m->entries[0], firstOutA);
    outHandle = reinterpret_cast<HANDLE>(m);
    std::lock_guard lock(g_mergedMutex);
    g_merged[outHandle] = m;
    return true;
}

HANDLE WINAPI detourFindFirstFileW(LPCWSTR lpFileName, LPWIN32_FIND_DATAW lpFindFileData)
{
    wchar_t normBuf[kNormBufCap];
    if (const wchar_t* d = tryResolveDevPathW(lpFileName, normBuf)) lpFileName = d;

    if (g_bypassDepth == 0 && g_active.load(std::memory_order_relaxed) && lpFileName && lpFindFileData) {
        HANDLE merged = nullptr;
        if (buildMerged(lpFileName, false, false, lpFindFileData, nullptr, merged)) return merged;
    }
    return g_origFindFirstFileW(lpFileName, lpFindFileData);
}

HANDLE WINAPI detourFindFirstFileA(LPCSTR lpFileName, LPWIN32_FIND_DATAA lpFindFileData)
{
    wchar_t wideIn[kNormBufCap];
    wchar_t normBuf[kNormBufCap];
    char    outA[kNormBufCap];
    bool    hasWide = false;
    if (tryResolveDevA(lpFileName, wideIn, normBuf, outA, &hasWide)) {
        lpFileName = outA;
        hasWide    = false; // re-convert resolved outA if g_active needs wideIn
    }

    if (g_bypassDepth == 0 && g_active.load(std::memory_order_relaxed) && lpFileName && lpFindFileData) {
        if (!hasWide) {
            const int wLen = MultiByteToWideChar(CP_ACP, 0, lpFileName, -1, wideIn, static_cast<int>(kNormBufCap));
            hasWide = (wLen > 0);
        }
        if (hasWide) {
            HANDLE merged = nullptr;
            if (buildMerged(wideIn, false, true, nullptr, lpFindFileData, merged)) return merged;
        }
    }
    return g_origFindFirstFileA(lpFileName, lpFindFileData);
}

HANDLE WINAPI detourFindFirstFileExW(LPCWSTR            lpFileName,
                                     FINDEX_INFO_LEVELS fInfoLevelId,
                                     LPVOID             lpFindFileData,
                                     FINDEX_SEARCH_OPS  fSearchOp,
                                     LPVOID             lpSearchFilter,
                                     DWORD              dwAdditionalFlags)
{
    wchar_t normBuf[kNormBufCap];
    if (const wchar_t* d = tryResolveDevPathW(lpFileName, normBuf)) lpFileName = d;

    if (g_bypassDepth == 0 && g_active.load(std::memory_order_relaxed) && lpFileName && lpFindFileData &&
        fInfoLevelId != FindExInfoMaxInfoLevel) {
        HANDLE merged = nullptr;
        const bool limitToDirs = (fSearchOp == FindExSearchLimitToDirectories);
        if (buildMerged(lpFileName, limitToDirs, false, static_cast<LPWIN32_FIND_DATAW>(lpFindFileData), nullptr, merged)) {
            return merged;
        }
    }
    return g_origFindFirstFileExW(lpFileName, fInfoLevelId, lpFindFileData,
                                  fSearchOp, lpSearchFilter, dwAdditionalFlags);
}

BOOL WINAPI detourFindNextFileW(HANDLE hFindFile, LPWIN32_FIND_DATAW lpFindFileData)
{
    {
        std::lock_guard lock(g_mergedMutex);
        const auto it = g_merged.find(hFindFile);
        if (it != g_merged.end()) {
            MergedFind* m = it->second;
            if (m->index >= m->entries.size()) {
                SetLastError(ERROR_NO_MORE_FILES);
                return FALSE;
            }
            *lpFindFileData = m->entries[m->index++];
            return TRUE;
        }
    }
    return g_origFindNextFileW(hFindFile, lpFindFileData);
}

BOOL WINAPI detourFindNextFileA(HANDLE hFindFile, LPWIN32_FIND_DATAA lpFindFileData)
{
    {
        std::lock_guard lock(g_mergedMutex);
        const auto it = g_merged.find(hFindFile);
        if (it != g_merged.end()) {
            MergedFind* m = it->second;
            if (m->index >= m->entries.size()) {
                SetLastError(ERROR_NO_MORE_FILES);
                return FALSE;
            }
            toFindDataA(m->entries[m->index++], lpFindFileData);
            return TRUE;
        }
    }
    return g_origFindNextFileA(hFindFile, lpFindFileData);
}

BOOL WINAPI detourFindClose(HANDLE hFindFile)
{
    if (MergedFind* m = takeMerged(hFindFile)) { delete m; return TRUE; }
    return g_origFindClose(hFindFile);
}

bool install(const std::filesystem::path& loaderDir,
             const std::filesystem::path& gameDir,
             const DevPathOverrides& devOverrides)
{
    if (g_installed.exchange(true)) return true;

    // Opt-in VFS/config redirect tracing.
    {
        grml::IniFile cfg;
        if (cfg.loadFromFile(loaderDir / L"grml.ini"))
            g_trace.store(cfg.getBool("general", "vfs_trace", false), std::memory_order_relaxed);
    }

    auto& vfs = vfs::VfsIndex::get();
    vfs.build(loaderDir, gameDir, true, devOverrides.workshopRoot, devOverrides.overridesRoot);

    logger::logMessage(GRML_LOG_INFO, "MediaVFS",
                       "Asset Overrides indexed: packs=%zu enabled_files=%zu conflicts=%zu active=%s",
                       vfs.packs().size(), vfs.indexedFileCount(), vfs.conflictCount(),
                       vfs.isEnabled() ? "true" : "false");

    bool anyDevRule = false;
    if (devOverrides.enabled) {
        auto initRule = [&](size_t idx, const wchar_t* seg, size_t segLen,
                            const std::filesystem::path& target, bool isSave) {
            if (target.empty()) return;
            std::wstring norm = target.lexically_normal().wstring();
            while (!norm.empty() && (norm.back() == L'\\' || norm.back() == L'/')) norm.pop_back();
            if (norm.empty() || norm.size() + 2 >= kNormBufCap) return;
            g_devRules[idx].active     = true;
            g_devRules[idx].isSave     = isSave;
            g_devRules[idx].segment    = seg;
            g_devRules[idx].segmentLen = segLen;
            g_devRules[idx].targetLenW = norm.size();
            std::wmemcpy(g_devRules[idx].targetW, norm.c_str(), norm.size() + 1);
            anyDevRule = true;
        };
        initRule(0, L"media_soviet\\save",         17, devOverrides.saveRoot,        true);
        initRule(1, L"media_soviet\\workshop_wip", 25, devOverrides.workshopWipRoot, false);
        initRule(2, L"workshop\\content\\784150",  23, devOverrides.workshopRoot,    false);
    }

    if (vfs.indexedFileCount() == 0 && !anyDevRule) {
        // Zero overhead when no override packs or dev path overrides are enabled
        return true;
    }

    const MH_STATUS initStatus = MH_Initialize();
    if (initStatus != MH_OK && initStatus != MH_ERROR_ALREADY_INITIALIZED) {
        return false;
    }

    const wchar_t* kMod = GetModuleHandleW(L"kernelbase.dll") ? L"kernelbase.dll" : L"kernel32.dll";
    hookWin32Api(kMod, "CreateFileA", reinterpret_cast<void*>(detourCreateFileA),
                 reinterpret_cast<void**>(&g_origCreateFileA));
    hookWin32Api(kMod, "CreateFile2", reinterpret_cast<void*>(detourCreateFile2),
                 reinterpret_cast<void**>(&g_origCreateFile2));
    hookWin32Api(kMod, "GetFileAttributesW", reinterpret_cast<void*>(detourGetFileAttributesW),
                 reinterpret_cast<void**>(&g_origGetFileAttributesW));
    hookWin32Api(kMod, "GetFileAttributesA", reinterpret_cast<void*>(detourGetFileAttributesA),
                 reinterpret_cast<void**>(&g_origGetFileAttributesA));
    hookWin32Api(kMod, "GetFileAttributesExW", reinterpret_cast<void*>(detourGetFileAttributesExW),
                 reinterpret_cast<void**>(&g_origGetFileAttributesExW));
    hookWin32Api(kMod, "GetFileAttributesExA", reinterpret_cast<void*>(detourGetFileAttributesExA),
                 reinterpret_cast<void**>(&g_origGetFileAttributesExA));
    hookWin32Api(kMod, "FindFirstFileW", reinterpret_cast<void*>(detourFindFirstFileW),
                 reinterpret_cast<void**>(&g_origFindFirstFileW));
    hookWin32Api(kMod, "FindFirstFileA", reinterpret_cast<void*>(detourFindFirstFileA),
                 reinterpret_cast<void**>(&g_origFindFirstFileA));
    hookWin32Api(kMod, "FindFirstFileExW", reinterpret_cast<void*>(detourFindFirstFileExW),
                 reinterpret_cast<void**>(&g_origFindFirstFileExW));
    hookWin32Api(kMod, "FindNextFileW", reinterpret_cast<void*>(detourFindNextFileW),
                 reinterpret_cast<void**>(&g_origFindNextFileW));
    hookWin32Api(kMod, "FindNextFileA", reinterpret_cast<void*>(detourFindNextFileA),
                 reinterpret_cast<void**>(&g_origFindNextFileA));
    hookWin32Api(kMod, "FindClose", reinterpret_cast<void*>(detourFindClose),
                 reinterpret_cast<void**>(&g_origFindClose));

    if (anyDevRule) {
        hookWin32Api(kMod, "CreateDirectoryW", reinterpret_cast<void*>(detourCreateDirectoryW),
                     reinterpret_cast<void**>(&g_origCreateDirectoryW));
        hookWin32Api(kMod, "CreateDirectoryA", reinterpret_cast<void*>(detourCreateDirectoryA),
                     reinterpret_cast<void**>(&g_origCreateDirectoryA));
        hookWin32Api(kMod, "DeleteFileW", reinterpret_cast<void*>(detourDeleteFileW),
                     reinterpret_cast<void**>(&g_origDeleteFileW));
        hookWin32Api(kMod, "DeleteFileA", reinterpret_cast<void*>(detourDeleteFileA),
                     reinterpret_cast<void**>(&g_origDeleteFileA));
        hookWin32Api(kMod, "RemoveDirectoryW", reinterpret_cast<void*>(detourRemoveDirectoryW),
                     reinterpret_cast<void**>(&g_origRemoveDirectoryW));
        hookWin32Api(kMod, "RemoveDirectoryA", reinterpret_cast<void*>(detourRemoveDirectoryA),
                     reinterpret_cast<void**>(&g_origRemoveDirectoryA));
        hookWin32Api(kMod, "MoveFileW", reinterpret_cast<void*>(detourMoveFileW),
                     reinterpret_cast<void**>(&g_origMoveFileW));
        hookWin32Api(kMod, "MoveFileExW", reinterpret_cast<void*>(detourMoveFileExW),
                     reinterpret_cast<void**>(&g_origMoveFileExW));
        g_devActive.store(true, std::memory_order_release);
    }

    if (vfs.indexedFileCount() > 0) {
        g_active.store(true, std::memory_order_relaxed);
    }
    return true;
}

void shutdown()
{
    if (!g_installed.exchange(false)) return;
    g_active.store(false, std::memory_order_relaxed);
    g_devActive.store(false, std::memory_order_relaxed);
    for (void* target : g_hookTargets) {
        MH_DisableHook(target);
        MH_RemoveHook(target);
    }
    g_hookTargets.clear();
}

uint64_t redirectHits() noexcept
{
    return g_redirectHits.load(std::memory_order_relaxed);
}

uint64_t devRedirectHits() noexcept
{
    return g_devRedirectHits.load(std::memory_order_relaxed);
}

bool isHookActive() noexcept
{
    return g_active.load(std::memory_order_relaxed);
}

bool isDevRedirectActive() noexcept
{
    return g_devActive.load(std::memory_order_relaxed);
}

} // namespace grml::vfs_redirect
