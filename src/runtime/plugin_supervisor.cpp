#include "runtime/plugin_supervisor.hpp"
#include "runtime/hook_manager.hpp"
#include "runtime/hook_telemetry.hpp"
#include "runtime/overlay_hub.hpp"
#include "runtime/ring_logger.hpp"
#include "runtime/modal_guard.hpp"
#include "runtime/save_events.hpp"
#include "runtime/tesmio_bridge.hpp"
#include "runtime/vfs_redirect.hpp"
#include "runtime/config_registry.hpp"
#include "common/ini_util.hpp"
#include "common/jump_decode.hpp"
#include "common/manifest.hpp"
#include "common/offset_resolver.hpp"
#include "common/pe_scanner.hpp"
#include "common/thread_suspend.hpp"
#include "common/ui_schema.hpp"
#include "embedded_grml_offsets.hpp"
#include "grml_api.h"

#include <windows.h>

#include <atomic>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace grml::supervisor {

namespace {

struct LoadedPluginRecord {
    DiscoveredPlugin meta;
    HMODULE          module{nullptr};
    uint32_t         loadOrder{0};
    bool             loaded{false};
    bool             failed{false};
    std::string      status;
};

struct PostScanEntry {
    GrmlPostScanFn cb{nullptr};
    void*          userData{nullptr};
};

struct CrashModuleInfo {
    HMODULE     module{nullptr};
    std::string id;
    std::string name;
    std::string dllPathUtf8;
};

std::atomic<bool>                g_bootstrapped{false};
std::mutex                       g_supMutex;
std::vector<LoadedPluginRecord>  g_loadedPlugins;
std::mutex                       g_crashModulesMutex;
std::vector<CrashModuleInfo>     g_crashModules;
std::atomic<bool>                g_inCrashFilter{false};
LPTOP_LEVEL_EXCEPTION_FILTER     g_prevExceptionFilter{nullptr};
std::vector<AobPatternRequest>   g_pendingScans;
std::vector<PostScanEntry>       g_postScanCallbacks;
bool                             g_scanExecuted{false};
std::filesystem::path            g_loaderRoot;
std::filesystem::path            g_dataRoot;
std::filesystem::path            g_gameExePath;
PeModuleInfo                     g_gamePe{};
std::string                      g_gameSha256;
std::string                      g_gameVersion{"unknown"};
const volatile uint8_t*          g_inGameFlagPtr{nullptr};
void*                            g_resourceVectorAddr{nullptr};
void*                            g_evalDistTaskAddr{nullptr};
void*                            g_resourceGetAddr{nullptr};
GrmlWrsrOffsets                  g_wrsrOffsets{};
std::vector<offsets::ResolvedOffsetEntry> g_resolvedOffsets;

struct RegisteredServiceEntry {
    std::string name;
    uint32_t    version{0};
    void*       ptr{nullptr};
};
std::mutex                          g_serviceMutex;
std::vector<RegisteredServiceEntry> g_services;

std::string                                        g_activeLanguage{"en"};
std::mutex                                         g_i18nMutex;
std::unordered_map<std::string, std::filesystem::path> g_pluginDirs;
std::unordered_map<std::string, TranslationMap>    g_pluginTranslations;
std::deque<std::string>                            g_translationStringPool;

bool isFatalCrashCode(DWORD code) noexcept
{
    return code == EXCEPTION_ACCESS_VIOLATION ||
           code == EXCEPTION_IN_PAGE_ERROR ||
           code == EXCEPTION_ILLEGAL_INSTRUCTION ||
           code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
           code == EXCEPTION_PRIV_INSTRUCTION ||
           code == EXCEPTION_STACK_OVERFLOW;
}

LONG WINAPI grmlUnhandledExceptionFilter(EXCEPTION_POINTERS* ep)
{
    if (!ep || !ep->ExceptionRecord || !isFatalCrashCode(ep->ExceptionRecord->ExceptionCode)) {
        return g_prevExceptionFilter ? g_prevExceptionFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
    }
    if (g_inCrashFilter.exchange(true)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);

    HMODULE faultMod = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(addr), &faultMod);

    wchar_t modPathW[MAX_PATH * 4]{};
    std::string modPathUtf8 = "(unknown)";
    std::string modFileUtf8 = "(unknown)";
    if (faultMod && GetModuleFileNameW(faultMod, modPathW, _countof(modPathW)) > 0) {
        std::filesystem::path mp(modPathW);
        modPathUtf8 = wideToUtf8(mp.wstring());
        modFileUtf8 = wideToUtf8(mp.filename().wstring());
    }
    const size_t rva = faultMod ? static_cast<size_t>(addr - reinterpret_cast<uintptr_t>(faultMod)) : 0;

    std::string suspectId;
    std::string suspectName;
    {
        std::unique_lock lock(g_crashModulesMutex, std::try_to_lock);
        if (lock.owns_lock() && faultMod) {
            for (const auto& m : g_crashModules) {
                if (m.module == faultMod) {
                    suspectId   = m.id;
                    suspectName = m.name;
                    break;
                }
            }
        }
    }

    if (!suspectId.empty()) {
        logger::logMessage(GRML_LOG_ERROR, "CrashGuard",
                           "FATAL 0x%08lX in %s (+0x%zX) -> Suspect mod: %s (%s) [%s]",
                           code, modFileUtf8.c_str(), rva,
                           suspectId.c_str(), suspectName.c_str(), modPathUtf8.c_str());
    } else {
        logger::logMessage(GRML_LOG_ERROR, "CrashGuard",
                           "FATAL 0x%08lX in module '%s' (+0x%zX) [%s]",
                           code, modFileUtf8.c_str(), rva, modPathUtf8.c_str());
    }
    logger::flush();

    return g_prevExceptionFilter ? g_prevExceptionFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

// Pure-SEH wrappers (no C++ destructors inside __try)
HMODULE sehLoadLibraryW(const wchar_t* path, DWORD* outLastErr, DWORD* outExc) noexcept
{
    __try {
        HMODULE h = LoadLibraryW(path);
        if (!h && outLastErr) *outLastErr = GetLastError();
        return h;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outExc) *outExc = GetExceptionCode();
        return nullptr;
    }
}

bool sehCallGrmlInit(GrmlPluginInitFn fn, const GrmlHostApi* host, DWORD* outExc) noexcept
{
    __try {
        fn(host);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outExc) *outExc = GetExceptionCode();
        return false;
    }
}

bool sehCallPostScan(GrmlPostScanFn fn, void* userData, DWORD* outExc) noexcept
{
    __try {
        fn(userData);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outExc) *outExc = GetExceptionCode();
        return false;
    }
}

bool sehFreeLibrary(HMODULE mod, DWORD* outExc) noexcept
{
    __try {
        return FreeLibrary(mod) != FALSE;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outExc) *outExc = GetExceptionCode();
        return false;
    }
}

// ── GrmlHostApi Implementation ───────────────────────────────────────────────
int32_t GRML_CALL hostRegisterPatternScan(const char* pattern, void** outAddr)
{
    if (!pattern || !*pattern || !outAddr) return 0;
    *outAddr = nullptr;

    std::lock_guard lock(g_supMutex);
    if (g_scanExecuted && g_gamePe.textBase && g_gamePe.textSize > 0) {
        // Late registration fallback (single-pattern pass)
        std::vector<AobPatternRequest> single;
        single.push_back({"plugin_late_aob", pattern, outAddr, false});
        runSinglePassAobScan(g_gamePe.textBase, g_gamePe.textSize, single);
        return (*outAddr != nullptr) ? 1 : 0;
    }

    char nameBuf[48]{};
    std::snprintf(nameBuf, sizeof(nameBuf), "plugin_aob_%zu", g_pendingScans.size());
    g_pendingScans.push_back({nameBuf, pattern, outAddr, false});
    return 1;
}

int32_t GRML_CALL hostRegisterPostScanCallback(GrmlPostScanFn cb, void* userData)
{
    if (!cb) return 0;
    std::lock_guard lock(g_supMutex);
    if (g_scanExecuted) {
        DWORD exc = 0;
        return sehCallPostScan(cb, userData, &exc) ? 1 : 0;
    }
    g_postScanCallbacks.push_back({cb, userData});
    return 1;
}

int32_t GRML_CALL hostRegisterSaveEvents(GrmlSaveEventFn onLoad, GrmlSaveEventFn onUnload, void* userData)
{
    save_events::registerLoadUnload(onLoad, onUnload, userData);
    return 1;
}

int32_t GRML_CALL hostRegisterSaveWriteEvent(GrmlSaveEventFn onWrite, void* userData)
{
    save_events::registerWrite(onWrite, userData);
    return 1;
}

void GRML_CALL hostLog(int32_t level, const char* pluginId, const char* fmt, ...)
{
    if (!fmt) return;
    va_list args;
    va_start(args, fmt);
    logger::logMessageV(level, pluginId ? pluginId : "Plugin", fmt, args);
    va_end(args);
}

int32_t GRML_CALL hostGetGameInfo(GrmlGameInfo* outInfo)
{
    if (!outInfo || outInfo->struct_size < sizeof(GrmlGameInfo)) return 0;
    outInfo->abi_version    = GRML_API_VERSION;
    outInfo->image_base     = reinterpret_cast<uintptr_t>(g_gamePe.base);
    outInfo->image_size     = static_cast<uint32_t>(g_gamePe.imageSize);
    outInfo->pe_timestamp   = g_gamePe.timeDateStamp;
    outInfo->game_version   = g_gameVersion.c_str();
    outInfo->sha256         = g_gameSha256.c_str();
    outInfo->loader_version = GRML_BUILD_VERSION;
    return 1;
}

int32_t GRML_CALL hostGetPluginConfigPath(
    const char*    pluginId,
    const wchar_t* defaultIniPath,
    wchar_t*       outBuf,
    uint32_t       capWchars)
{
    if (!pluginId || !*pluginId || !outBuf || capWchars == 0 || g_dataRoot.empty()) return 0;

    const std::filesystem::path defPath =
        (defaultIniPath && *defaultIniPath) ? std::filesystem::path(defaultIniPath)
                                            : std::filesystem::path{};
    const std::filesystem::path targetPath =
        grml::resolvePluginConfigPath(g_dataRoot, pluginId);
    if (targetPath.empty()) return 0;

    // Seed the canonical config from the mod's default INI on first use.
    if (!defPath.empty()) grml::ensurePluginConfigSeeded(targetPath, defPath);

    const std::wstring& w = targetPath.wstring();
    if (w.size() + 1 > capWchars) return 0;
    std::wmemcpy(outBuf, w.c_str(), w.size() + 1);
    return 1;
}

int32_t GRML_CALL hostRegisterService(const char* name, uint32_t version, void* servicePtr)
{
    if (!name || !*name || !servicePtr) return 0;
    std::lock_guard lock(g_serviceMutex);
    for (auto& s : g_services) {
        if (s.name == name && s.version == version) {
            s.ptr = servicePtr;
            return 1;
        }
    }
    g_services.push_back({name, version, servicePtr});
    return 1;
}

void* GRML_CALL hostGetService(const char* name, uint32_t version)
{
    if (!name || !*name) return nullptr;
    std::lock_guard lock(g_serviceMutex);
    for (const auto& s : g_services) {
        if (s.name == name && s.version == version) return s.ptr;
    }
    return nullptr;
}

int32_t GRML_CALL hostResolveNamedOffset(const char* sectionName, uintptr_t* outValue)
{
    if (!sectionName || !*sectionName || !outValue) return 0;
    *outValue = 0;
    std::string want = sectionName;
    for (char& c : want) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    std::lock_guard lock(g_supMutex);
    for (const auto& e : g_resolvedOffsets) {
        if (e.def.name == want &&
            (e.status == offsets::OffsetStatus::Ok || e.status == offsets::OffsetStatus::Cached)) {
            *outValue = e.resolvedValue;
            return 1;
        }
    }
    return 0;
}

const char* GRML_CALL hostGetLanguage(void)
{
    return g_activeLanguage.empty() ? "en" : g_activeLanguage.c_str();
}

int32_t GRML_CALL hostLoadTranslations(const char* pluginId, const wchar_t* localesDir)
{
    if (!pluginId || !*pluginId) return 0;
    std::filesystem::path dir;
    if (localesDir && *localesDir) {
        dir = std::filesystem::path(localesDir);
    } else {
        std::lock_guard lock(g_i18nMutex);
        if (const auto it = g_pluginDirs.find(pluginId); it != g_pluginDirs.end()) {
            dir = it->second / L"locales";
        }
    }
    if (dir.empty()) return 0;

    TranslationMap dict;
    if (!loadModLocaleDictionary(dir, g_activeLanguage, dict)) {
        return 0;
    }

    std::lock_guard lock(g_i18nMutex);
    g_pluginTranslations[pluginId] = std::move(dict);
    return 1;
}

const char* GRML_CALL hostTranslate(const char* pluginId, const char* key)
{
    if (!key) return "";
    if (!pluginId || !*pluginId) return key;

    std::lock_guard lock(g_i18nMutex);
    const auto pit = g_pluginTranslations.find(pluginId);
    if (pit == g_pluginTranslations.end()) return key;
    const auto kit = pit->second.find(key);
    if (kit == pit->second.end()) return key;

    // Return a stable pointer from g_translationStringPool (std::deque never
    // invalidates references on push_back) so plugins can pass it directly to ImGui.
    g_translationStringPool.push_back(kit->second);
    return g_translationStringPool.back().c_str();
}

int32_t GRML_CALL wrsrIsInGame(void)
{
    return (g_inGameFlagPtr && *g_inGameFlagPtr != 0) ? 1 : 0;
}

void* GRML_CALL wrsrResolveRipTarget(const void* instr, uint32_t dispOff, uint32_t nextIpOff)
{
    return resolveRipRelativeDisp32(const_cast<void*>(instr), dispOff, nextIpOff);
}

int32_t GRML_CALL wrsrGetSymbol(const char* symbolId, void** outAddr)
{
    if (!symbolId || !outAddr) return 0;
    *outAddr = nullptr;
    if (std::strcmp(symbolId, "wrsr.resource_vector") == 0) *outAddr = g_resourceVectorAddr;
    else if (std::strcmp(symbolId, "wrsr.evaluate_dist_task") == 0) *outAddr = g_evalDistTaskAddr;
    else if (std::strcmp(symbolId, "wrsr.resource_get") == 0) *outAddr = g_resourceGetAddr;
    else if (std::strcmp(symbolId, "wrsr.in_game_flag") == 0) *outAddr = const_cast<uint8_t*>(g_inGameFlagPtr);
    return (*outAddr != nullptr) ? 1 : 0;
}

int32_t GRML_CALL wrsrGetOffsets(GrmlWrsrOffsets* outOffsets)
{
    if (!outOffsets || outOffsets->struct_size < sizeof(GrmlWrsrOffsets)) return 0;
    *outOffsets = g_wrsrOffsets;
    return 1;
}

int32_t GRML_CALL wrsrGetTextSection(const void** outBase, uint32_t* outSize)
{
    if (!g_gamePe.textBase || g_gamePe.textSize == 0) return 0;
    if (outBase) *outBase = g_gamePe.textBase;
    if (outSize) *outSize = static_cast<uint32_t>(g_gamePe.textSize);
    return 1;
}

const GrmlWrsrApi g_wrsrApi = {
    GRML_API_VERSION,
    sizeof(GrmlWrsrApi),
    &wrsrIsInGame,
    &wrsrResolveRipTarget,
    &wrsrGetSymbol,
    &wrsrGetOffsets,
    &wrsrGetTextSection,
};

GrmlHostApi g_hostApi = {
    GRML_API_VERSION,
    sizeof(GrmlHostApi),
    nullptr, // filled with overlay::uiApi() during bootstrap
    &hostRegisterPatternScan,
    &hostRegisterPostScanCallback,
    &hostRegisterSaveEvents,
    &hostRegisterSaveWriteEvent,
    &hostLog,
    &hostGetGameInfo,
    nullptr, // filled with hooks::hookApi() during bootstrap
    &g_wrsrApi,
    &hostGetPluginConfigPath,
    &hostRegisterService,
    &hostGetService,
    &hostResolveNamedOffset,
    &hostGetLanguage,
    &hostLoadTranslations,
    &hostTranslate,
};

std::wstring formatHotkeyLabelW(uint16_t vk)
{
    if (vk >= VK_F1 && vk <= VK_F12) {
        return L"F" + std::to_wstring(vk - VK_F1 + 1);
    }
    if (vk == VK_INSERT) return L"Insert";
    if (vk == VK_HOME) return L"Home";
    if (vk == VK_END) return L"End";
    if (vk == VK_PRIOR) return L"PageUp";
    if (vk == VK_NEXT) return L"PageDown";
    if (vk == VK_PAUSE) return L"Pause";
    if (vk == VK_SCROLL) return L"ScrollLock";
    if (vk == VK_OEM_3) return L"~";
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        return std::wstring(1, static_cast<wchar_t>(vk));
    }
    return L"F9";
}

// ── Safe Menu Version Line Tagging (RVA-free, disp32 repoint) ────────────────
void installMenuStatusTag(const std::string& wideFmtUtf8, uint16_t overlayVk)
{
    if (wideFmtUtf8.empty() || !g_gamePe.base || !g_gamePe.textBase || g_gamePe.textSize < 8) return;

    const std::wstring targetFmt = utf8ToWide(wideFmtUtf8);
    if (targetFmt.empty()) return;

    // Locate UTF-16LE format string in readable PE sections
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_gamePe.base);
    const auto* nt  = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_gamePe.base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    const size_t needleBytes = (targetFmt.size() + 1) * sizeof(wchar_t);
    const uint8_t* needlePtr = reinterpret_cast<const uint8_t*>(targetFmt.c_str());

    uintptr_t anchorAddr = 0;
    size_t anchorCount   = 0;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_READ)) continue;
        const size_t span = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
        if (span < needleBytes || sec[i].VirtualAddress >= g_gamePe.imageSize) continue;
        const uint8_t* begin = g_gamePe.base + sec[i].VirtualAddress;
        const uint8_t* end   = begin + span - needleBytes;
        for (const uint8_t* p = begin; p <= end; p += sizeof(wchar_t)) {
            if (std::memcmp(p, needlePtr, needleBytes) == 0) {
                anchorAddr = reinterpret_cast<uintptr_t>(p);
                ++anchorCount;
            }
        }
    }
    if (anchorCount != 1 || anchorAddr == 0) {
        logger::logMessage(GRML_LOG_WARN, "MenuStatus",
                           "[AOB MISS] menu_version_fmt_wide matches=%zu — disabling menu status tag", anchorCount);
        return;
    }

    // Find unique RIP-relative LEA referencing anchorAddr in .text
    uint8_t* dispPtr    = nullptr;
    uint8_t* insnEndPtr = nullptr;
    size_t   leaCount   = 0;
    const uint8_t* tEnd = g_gamePe.textBase + g_gamePe.textSize;
    for (const uint8_t* p = g_gamePe.textBase; p + 7 <= tEnd; ++p) {
        const uint8_t* q = p;
        if (*q >= 0x40 && *q <= 0x4F) ++q;
        if (q + 6 > tEnd || q[0] != 0x8D || (q[1] & 0xC7u) != 0x05u) continue;
        int32_t disp = 0;
        std::memcpy(&disp, q + 2, 4);
        const uintptr_t target = reinterpret_cast<uintptr_t>(q + 6) + static_cast<intptr_t>(disp);
        if (target == anchorAddr) {
            dispPtr    = const_cast<uint8_t*>(q + 2);
            insnEndPtr = const_cast<uint8_t*>(q + 6);
            ++leaCount;
            p = q + 5;
        }
    }
    if (leaCount != 1 || !dispPtr) {
        logger::logMessage(GRML_LOG_WARN, "MenuStatus",
                           "menu_version_fmt_wide LEA xref count=%zu — disabling menu status tag", leaCount);
        return;
    }

    const std::wstring tagged = targetFmt + L" | GRML " + utf8ToWide(GRML_BUILD_VERSION) +
                                L" [" + formatHotkeyLabelW(overlayVk) + L"]";
    const size_t allocBytes   = (tagged.size() + 1) * sizeof(wchar_t);

    // Allocate within +-2 GiB of insnEndPtr
    const uintptr_t rip   = reinterpret_cast<uintptr_t>(insnEndPtr);
    const uintptr_t reach = 0x70000000ull;
    uintptr_t low         = (rip > reach) ? (rip - reach) : 0x10000ull;
    const uintptr_t high  = (rip + reach > rip) ? (rip + reach) : ~uintptr_t(0);
    low                   = (low + 0xFFFFull) & ~0xFFFFull;

    void* storage = nullptr;
    for (uintptr_t cur = low; cur < high && !storage;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi))) break;
        const uintptr_t reg  = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t next = reg + mbi.RegionSize;
        if (next <= cur) break;
        if (mbi.State == MEM_FREE) {
            const uintptr_t cand = (reg + 0xFFFFull) & ~0xFFFFull;
            if (cand >= low && cand + allocBytes <= next && cand + allocBytes < high) {
                storage = VirtualAlloc(reinterpret_cast<LPVOID>(cand), allocBytes,
                                       MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            }
        }
        cur = next;
    }
    if (!storage) return;

    std::memcpy(storage, tagged.c_str(), allocBytes);
    DWORD oldProt = 0;
    VirtualProtect(storage, allocBytes, PAGE_READONLY, &oldProt);

    const intptr_t newDelta = reinterpret_cast<intptr_t>(storage) - reinterpret_cast<intptr_t>(insnEndPtr);
    if (newDelta < INT32_MIN || newDelta > INT32_MAX) {
        VirtualFree(storage, 0, MEM_RELEASE);
        return;
    }

    bool patched = false;
    {
        // Freeze other threads so the main thread cannot execute the version-tag
        // LEA while its 32-bit displacement is rewritten.
        grml::SuspendOtherThreads frozen;
        DWORD codeProt = 0;
        if (VirtualProtect(dispPtr, 4, PAGE_EXECUTE_READWRITE, &codeProt)) {
            const int32_t d32 = static_cast<int32_t>(newDelta);
            std::memcpy(dispPtr, &d32, 4);
            FlushInstructionCache(GetCurrentProcess(), dispPtr, 4);
            VirtualProtect(dispPtr, 4, codeProt, &codeProt);
            patched = true;
        }
    }
    if (patched) {
        logger::logMessage(GRML_LOG_INFO, "MenuStatus", "Patched main-menu version tag safely (| GRML %s)",
                           GRML_BUILD_VERSION);
    }
}

uintptr_t resolveResourceGet(const std::string& anchorStr)
{
    if (anchorStr.empty() || !g_gamePe.base || !g_gamePe.textBase) return 0;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_gamePe.base);
    const auto* nt  = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_gamePe.base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    const size_t nBytes = anchorStr.size() + 1;

    uintptr_t anchorAddr = 0;
    size_t count = 0;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_READ)) continue;
        const size_t span = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
        if (span < nBytes || sec[i].VirtualAddress >= g_gamePe.imageSize) continue;
        const uint8_t* begin = g_gamePe.base + sec[i].VirtualAddress;
        const uint8_t* end   = begin + span - nBytes;
        for (const uint8_t* p = begin; p <= end; ++p) {
            if (std::memcmp(p, anchorStr.c_str(), nBytes) == 0) {
                anchorAddr = reinterpret_cast<uintptr_t>(p);
                ++count;
            }
        }
    }
    if (count != 1 || !anchorAddr) {
        logger::logMessage(GRML_LOG_WARN, "Resolver", "[AOB MISS] resource_get_anchor count=%zu", count);
        return 0;
    }

    uint32_t funcBegin = 0, funcEnd = 0;
    size_t xrefFuncs = 0;
    const uint8_t* tEnd = g_gamePe.textBase + g_gamePe.textSize;
    for (const uint8_t* p = g_gamePe.textBase; p + 7 <= tEnd; ++p) {
        const uint8_t* q = p;
        if (*q >= 0x40 && *q <= 0x4F) ++q;
        if (q + 6 > tEnd || (q[0] != 0x8D && q[0] != 0x8B) || (q[1] & 0xC7u) != 0x05u) continue;
        int32_t disp = 0;
        std::memcpy(&disp, q + 2, 4);
        if (reinterpret_cast<uintptr_t>(q + 6) + static_cast<intptr_t>(disp) != anchorAddr) continue;
        const uint32_t rva = static_cast<uint32_t>(p - g_gamePe.base);
        uint32_t b = 0, e = 0;
        if (lookupRuntimeFunctionRva(g_gamePe, rva, b, e)) {
            if (xrefFuncs == 0) {
                funcBegin = b;
                funcEnd   = e;
                xrefFuncs = 1;
            } else if (b != funcBegin) {
                xrefFuncs = 2;
                break;
            }
        }
    }
    if (xrefFuncs == 1 && funcBegin != 0) {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(g_gamePe.base + funcBegin);
        logger::logMessage(GRML_LOG_INFO, "Resolver", "Resolved wrsr.resource_get @ RVA 0x%X (size 0x%X)",
                           funcBegin, funcEnd - funcBegin);
        return addr;
    }
    return 0;
}

uint16_t parseHotkeyVk(const std::string& rawName)
{
    std::string up;
    up.reserve(rawName.size());
    for (char c : rawName) {
        if (c == ' ' || c == '\t' || c == '_') continue;
        up.push_back((c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c);
    }
    if (up.size() >= 2 && up[0] == 'F') {
        const int n = std::atoi(up.c_str() + 1);
        if (n >= 1 && n <= 12) return static_cast<uint16_t>(VK_F1 + (n - 1));
    }
    if (up == "INSERT" || up == "INS") return VK_INSERT;
    if (up == "HOME") return VK_HOME;
    if (up == "END") return VK_END;
    if (up == "PAGEUP" || up == "PGUP") return VK_PRIOR;
    if (up == "PAGEDOWN" || up == "PGDN") return VK_NEXT;
    if (up == "PAUSE") return VK_PAUSE;
    if (up == "SCROLLLOCK") return VK_SCROLL;
    if (up == "TILDE" || up == "`" || up == "~") return VK_OEM_3;
    if (up.size() == 1 && ((up[0] >= 'A' && up[0] <= 'Z') || (up[0] >= '0' && up[0] <= '9'))) {
        return static_cast<uint16_t>(up[0]);
    }
    return VK_F9;
}

// Guards C3DDLL64.dll's CWaveFile::ReadMMIO against 16-byte non-PCM fmt chunks
// (e.g. WAVE_FORMAT_IEEE_FLOAT / wFormatTag=3 with cksize=16). Without this,
// ReadMMIO reads 2 bytes past the fmt chunk into the 'data' header ('da'=0x6164)
// as cbSize, and xaudio2_9.dll -> msvcrt!memcpy later reads past the sound
// table vector and faults with 0xC0000005.
void installC3dReadMmioGuard(const IniFile& offsetsIni)
{
    const std::string pat = offsetsIni.getString("signatures", "c3d_read_mmio_aob", "");
    if (pat.empty()) return;

    HMODULE hC3d = GetModuleHandleW(L"C3DDLL64.dll");
    PeModuleInfo c3dPe{};
    if (!hC3d || !inspectLoadedPe(reinterpret_cast<uint8_t*>(hC3d), c3dPe) ||
        !c3dPe.textBase || c3dPe.textSize == 0) {
        return;
    }

    void* sitePtr = nullptr;
    std::vector<AobPatternRequest> reqs = {{"c3d_read_mmio_aob", pat, &sitePtr, false}};
    const AobScanSummary sum = runSinglePassAobScan(c3dPe.textBase, c3dPe.textSize, reqs);
    if (sum.uniqueMatches != 1 || !sitePtr) {
        logger::logMessage(GRML_LOG_WARN, "AudioGuard",
                           "Optional pattern 'c3d_read_mmio_aob' matched %zu time(s) in C3DDLL64.dll (expected 1) — skipped",
                           reqs[0].matchCount);
        return;
    }

    auto* const site = static_cast<uint8_t*>(sitePtr);
    if (site[0] != 0x83 || site[1] != 0x7C || site[2] != 0x24 || site[4] != 0x10 ||
        site[39] != 0x66 || site[40] != 0x83 || site[41] != 0x7C || site[42] != 0x24 ||
        site[44] != 0x01 || site[45] != 0x75) {
        logger::logMessage(GRML_LOG_WARN, "AudioGuard",
                           "Unexpected instruction bytes at c3d_read_mmio_aob @ 0x%p — skipped", site);
        return;
    }

    const uint8_t ckOff   = site[3];
    const uint8_t tagOff  = site[43];
    const int8_t  jneDisp = static_cast<int8_t>(site[46]);
    uint8_t* const patchAt     = site + 39;
    uint8_t* const pcmTarget   = site + 47;
    uint8_t* const extraTarget = site + 47 + jneDisp;

    constexpr size_t kStubSize = 25;
    uint8_t* stub = grml::jump::allocNear(patchAt, 64);
    if (!stub) {
        logger::logMessage(GRML_LOG_WARN, "AudioGuard",
                           "Failed to allocate near-RIP stub for C3DDLL64 ReadMMIO guard");
        return;
    }

    const int64_t toStub  = reinterpret_cast<intptr_t>(stub) - reinterpret_cast<intptr_t>(patchAt + 5);
    const int64_t toPcm   = reinterpret_cast<intptr_t>(pcmTarget) - reinterpret_cast<intptr_t>(stub + 20);
    const int64_t toExtra = reinterpret_cast<intptr_t>(extraTarget) - reinterpret_cast<intptr_t>(stub + 25);
    auto inRel32 = [](int64_t d) { return d >= INT32_MIN && d <= INT32_MAX; };
    if (!inRel32(toStub) || !inRel32(toPcm) || !inRel32(toExtra)) {
        VirtualFree(stub, 0, MEM_RELEASE);
        logger::logMessage(GRML_LOG_WARN, "AudioGuard",
                           "Near-RIP stub out of rel32 range for C3DDLL64 ReadMMIO guard");
        return;
    }

    // [0..4]   83 7C 24 ckOff 10     cmp dword ptr [rsp+ckOff], 10h
    stub[0] = 0x83; stub[1] = 0x7C; stub[2] = 0x24; stub[3] = ckOff; stub[4] = 0x10;
    // [5..6]   76 08                 jbe pcm_path (+8 -> offset 15)
    stub[5] = 0x76; stub[6] = 0x08;
    // [7..12]  66 83 7C 24 tagOff 01 cmp word ptr [rsp+tagOff], 1
    stub[7] = 0x66; stub[8] = 0x83; stub[9] = 0x7C; stub[10] = 0x24; stub[11] = tagOff; stub[12] = 0x01;
    // [13..14] 75 05                 jne extra_path (+5 -> offset 20)
    stub[13] = 0x75; stub[14] = 0x05;
    // [15..19] E9 <toPcm>            jmp pcmTarget
    const int32_t dPcm = static_cast<int32_t>(toPcm);
    stub[15] = 0xE9;
    std::memcpy(stub + 16, &dPcm, sizeof(dPcm));
    // [20..24] E9 <toExtra>          jmp extraTarget
    const int32_t dExtra = static_cast<int32_t>(toExtra);
    stub[20] = 0xE9;
    std::memcpy(stub + 21, &dExtra, sizeof(dExtra));

    DWORD oldStubProt = 0;
    VirtualProtect(stub, 64, PAGE_EXECUTE_READ, &oldStubProt);
    FlushInstructionCache(GetCurrentProcess(), stub, kStubSize);

    DWORD oldProt = 0;
    const int32_t dStub = static_cast<int32_t>(toStub);
    bool patched = false;
    {
        // Freeze the game's other threads so no audio thread can execute the
        // ReadMMIO prologue while we overwrite it with the guard jump.
        grml::SuspendOtherThreads frozen;
        if (VirtualProtect(patchAt, 8, PAGE_EXECUTE_READWRITE, &oldProt)) {
            patchAt[0] = 0xE9;
            std::memcpy(patchAt + 1, &dStub, sizeof(dStub));
            patchAt[5] = 0x90;
            patchAt[6] = 0x90;
            patchAt[7] = 0x90;
            VirtualProtect(patchAt, 8, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), patchAt, 8);
            patched = true;
        }
    }
    if (!patched) {
        VirtualFree(stub, 0, MEM_RELEASE);
        logger::logMessage(GRML_LOG_WARN, "AudioGuard",
                           "VirtualProtect failed for C3DDLL64 ReadMMIO guard @ 0x%p", patchAt);
        return;
    }

    logger::logMessage(GRML_LOG_INFO, "AudioGuard",
                       "Installed C3DDLL64 ReadMMIO cbSize guard @ 0x%p (stub 0x%p)", patchAt, stub);
}

} // namespace

bool bootstrap(const std::filesystem::path& loaderRootDir)
{
    if (g_bootstrapped.exchange(true)) return true;

    g_loaderRoot = loaderRootDir;
    const std::filesystem::path dataRoot = getAppDataDir(g_loaderRoot);
    g_dataRoot = dataRoot;
    // One-time migration of legacy configs\backup\*.ini into configs\backups\<id>\.
    grml::migrateConfigBackups(dataRoot);
    // Rotate grml.log into <dataRoot>\logs on each start, keeping 10x the
    // configured "Maximum Backups to Keep" (max_save_backups).
    grml::IniFile logCfg;
    logCfg.loadFromFile(dataRoot / L"grml.ini");
    const int maxBackups = std::max(1, logCfg.getInt("general", "max_save_backups", 3));
    logger::init(dataRoot / L"grml.log", static_cast<size_t>(maxBackups) * 10);
    g_prevExceptionFilter = SetUnhandledExceptionFilter(&grmlUnhandledExceptionFilter);
    logger::logMessage(GRML_LOG_INFO, "Core", "Glorious Republic Mod Loader (GRML v%s) starting...",
                       GRML_BUILD_VERSION);

    if (grml::telemetry::TelemetryClock::Calibrate(50)) {
        logger::logMessage(GRML_LOG_INFO, "Telemetry",
                           "TSC calibrated: %.3f MHz (invariant_tsc=%s)",
                           grml::telemetry::TelemetryClock::GetTscFrequencyHz() / 1'000'000.0,
                           grml::telemetry::TelemetryClock::HasInvariantTsc() ? "yes" : "no");
    } else {
        logger::logMessage(GRML_LOG_WARN, "Telemetry", "TSC calibration failed; using fallback clock factor");
    }

    // Inspect SOVIET64.exe
    wchar_t exePathBuf[MAX_PATH * 4]{};
    const DWORD exeLen = GetModuleFileNameW(nullptr, exePathBuf, _countof(exePathBuf));
    if (exeLen > 0 && exeLen < _countof(exePathBuf)) {
        g_gameExePath = std::filesystem::path(exePathBuf, exePathBuf + exeLen);
        g_gameSha256  = computeFileSha256(g_gameExePath);
    }
    inspectLoadedPe(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)), g_gamePe);

    // Load grml_offsets.ini (embedded baseline + external/OTA override)
    IniFile offsetsIni;
    uint64_t offsetsIniHash = 0;
    offsets::loadMergedOffsetsIni(g_loaderRoot, dataRoot, generated::kEmbeddedGrmlOffsetsIni,
                                  offsetsIni, offsetsIniHash);
    installC3dReadMmioGuard(offsetsIni);

    if (!g_gameSha256.empty()) {
        g_gameVersion = offsetsIni.getString("builds", g_gameSha256, "unknown");
    }
    if (g_gameVersion == "unknown" && !g_gameExePath.empty()) {
        const std::string peVer = readPeFileVersion(g_gameExePath);
        if (!peVer.empty()) g_gameVersion = peVer;
    }
    logger::logMessage(GRML_LOG_INFO, "Game",
                       "SOVIET64.exe version=%s TimeDateStamp=0x%08X SizeOfImage=0x%zX EntryPoint=0x%X SHA256=%s",
                       g_gameVersion.c_str(), g_gamePe.timeDateStamp, g_gamePe.imageSize,
                       g_gamePe.addressOfEntryPoint,
                       g_gameSha256.empty() ? "(unavailable)" : g_gameSha256.c_str());

    // Load grml.ini from AppData\Local\GRML
    IniFile grmlIni;
    const auto grmlIniPath = dataRoot / L"grml.ini";
    if (!grmlIni.loadFromFile(grmlIniPath)) {
        logger::logMessage(GRML_LOG_INFO, "Config", "No grml.ini found; using defaults");
    }
    {
        std::string lang = grmlIni.getString("general", "language", "auto");
        if (lang.empty() || _stricmp(lang.c_str(), "auto") == 0) {
            lang = detectWrsrGameLanguage(g_gameExePath.parent_path());
            if (lang.empty()) lang = "en";
        }
        g_activeLanguage = std::move(lang);
        logger::logMessage(GRML_LOG_INFO, "Config", "Active UI language: %s", g_activeLanguage.c_str());
    }
    {
        bool forceProfile = grmlIni.getBool("general", "profile_hooks", false);
        if (!forceProfile) {
            if (const wchar_t* cmd = GetCommandLineW()) {
                if (wcsstr(cmd, L"--profile-hooks") != nullptr) {
                    forceProfile = true;
                }
            }
        }
        if (!forceProfile) {
            wchar_t envBuf[16]{};
            const DWORD n = GetEnvironmentVariableW(L"GRML_PROFILE_HOOKS", envBuf, _countof(envBuf));
            if (n > 0 && n < _countof(envBuf) && wcscmp(envBuf, L"1") == 0) {
                forceProfile = true;
            }
        }
        if (forceProfile) {
            grml::telemetry::HookTelemetryRegistry::SetForceEnabled(true);
            logger::logMessage(GRML_LOG_INFO, "Telemetry",
                               "Per-hook profiling forced ON (profile_hooks / --profile-hooks / GRML_PROFILE_HOOKS)");
        }
    }

    const std::filesystem::path pluginsDir =
        (_wcsicmp(g_loaderRoot.filename().c_str(), L"core") == 0 && g_loaderRoot.has_parent_path())
            ? g_loaderRoot.parent_path() / L"plugins"
            : g_loaderRoot / L"plugins";
    overlay::setPluginsDirectory(pluginsDir);
    overlay::setDataRoot(g_dataRoot);

    // Writable per-user plugins dir (mirrors configs\ under %LOCALAPPDATA%\GRML).
    // Tesmio plugins that extract bundled DLLs (e.g. UltimatePack) write to
    // <pluginDir>\_ultimate_pack\... and need an existing, writable target;
    // the loader-relative plugins dir may not exist or be read-only.
    const std::filesystem::path appDataPluginsDir = dataRoot / L"plugins";
    {
        std::error_code ec;
        std::filesystem::create_directories(appDataPluginsDir, ec);
    }

    {
        // The developer section is always available: show_dev_settings was
        // removed because too few users could find it. loading_screen_hold_menu
        // is a developer aid, so it is no longer gated behind a config flag.
        overlay::setLoadingScreenConfig(
            grmlIni.getBool("general", "loading_screen", true),
            grmlIni.getInt("general", "loading_screen_min_ms", 1500),
            grmlIni.getBool("general", "loading_screen_show_details", true),
            grmlIni.getBool("general", "loading_screen_hold_menu", false));
    }

    // Resolve dev-mode / shared path overrides (saves, workshop, workshop_wip, media_overrides)
    const EffectiveGamePaths effPaths = resolveEffectiveGamePaths(g_gameExePath, grmlIni);

    // Log every Steam library candidate probed (accepted + skipped) so weird
    // setups — split game/workshop libraries, Proton drive maps — are verifiable
    // from grml.log.
    {
        std::vector<SteamLibraryProbe> probes;
        discoverSteamLibraries(&probes);
        size_t foundCount = 0;
        for (const auto& pr : probes) foundCount += pr.found ? 1u : 0u;
        logger::logMessage(GRML_LOG_INFO, "Discovery",
                           "Steam libraries: %zu/%zu candidates found", foundCount, probes.size());
        for (const auto& pr : probes) {
            logger::logMessage(pr.found ? GRML_LOG_INFO : GRML_LOG_WARN, "Discovery",
                               "  [%s] %s  (%s)",
                               pr.found ? "FOUND" : "skip ",
                               wideToUtf8(pr.path.wstring()).c_str(), pr.source.c_str());
        }
        logger::logMessage(GRML_LOG_INFO, "Discovery", "Resolved paths:");
        logger::logMessage(GRML_LOG_INFO, "Discovery", "  gameDir  ='%s'",
                           wideToUtf8(g_gameExePath.parent_path().wstring()).c_str());
        logger::logMessage(GRML_LOG_INFO, "Discovery", "  workshop ='%s'",
                           wideToUtf8(effPaths.workshopRoot.wstring()).c_str());
        logger::logMessage(GRML_LOG_INFO, "Discovery", "  wip      ='%s'",
                           wideToUtf8(effPaths.workshopWipRoot.wstring()).c_str());
        logger::logMessage(GRML_LOG_INFO, "Discovery", "  save     ='%s'",
                           wideToUtf8(effPaths.saveRoot.wstring()).c_str());
        logger::logMessage(GRML_LOG_INFO, "Discovery", "  overrides='%s'",
                           wideToUtf8(effPaths.overridesRoot.wstring()).c_str());
    }

    vfs_redirect::DevPathOverrides devOverrides;
    if (effPaths.devMode) {
        devOverrides.enabled = true;
        if (grmlIni.getBool("general", "dev_save_enabled", false) &&
            !grmlIni.getString("general", "dev_save_path", "").empty()) {
            devOverrides.saveRoot = effPaths.saveRoot;
        }
        if (grmlIni.getBool("general", "dev_workshop_enabled", false) &&
            !grmlIni.getString("general", "dev_workshop_path", "").empty()) {
            devOverrides.workshopRoot = effPaths.workshopRoot;
        }
        if (grmlIni.getBool("general", "dev_workshop_wip_enabled", false) &&
            !grmlIni.getString("general", "dev_workshop_wip_path", "").empty()) {
            devOverrides.workshopWipRoot = effPaths.workshopWipRoot;
        }
        if (grmlIni.getBool("general", "dev_overrides_enabled", false) &&
            !grmlIni.getString("general", "dev_overrides_path", "").empty()) {
            devOverrides.overridesRoot = effPaths.overridesRoot;
        }
        logger::logMessage(GRML_LOG_INFO, "DevMode",
                           "Dev path overrides active (save='%s', workshop='%s', wip='%s', overrides='%s')",
                           wideToUtf8(devOverrides.saveRoot.wstring()).c_str(),
                           wideToUtf8(devOverrides.workshopRoot.wstring()).c_str(),
                           wideToUtf8(devOverrides.workshopWipRoot.wstring()).c_str(),
                           wideToUtf8(devOverrides.overridesRoot.wstring()).c_str());
    }

    // Install centralized hooks, Media VFS & DX11 F9 hub
    g_hostApi.ui    = overlay::uiApi();
    g_hostApi.hooks = hooks::hookApi();
    vfs_redirect::install(dataRoot, g_gameExePath.parent_path(), devOverrides);
    save_events::install(dataRoot);
    const uint16_t overlayVk = parseHotkeyVk(grmlIni.getString("general", "overlay_hotkey", "F9"));
    const bool overlayInstalled = overlay::install(overlayVk);

    // Resolve wrsr.resource_get & prepare Tesmio/RML compatibility host
    const uintptr_t resGetAddr = resolveResourceGet(offsetsIni.getString("signatures", "resource_get_anchor", ""));
    g_resourceGetAddr = reinterpret_cast<void*>(resGetAddr);
    compat::initialize(g_gameExePath.parent_path(), appDataPluginsDir, g_gameVersion, g_gameSha256, resGetAddr, dataRoot);
    logger::logMessage(GRML_LOG_INFO, "Supervisor", "Tesmio pluginDir = '%s'",
                       wideToUtf8(appDataPluginsDir.wstring()).c_str());

    // Resolve [profile.<ver>] WRSR struct offsets from grml_offsets.ini (with recursive base= inheritance)
    offsets::resolveWrsrProfileOffsets(offsetsIni, g_gamePe, g_wrsrOffsets);

    // Prepare declarative grml_offsets.ini entries + PE-hash RVA cache check
    const std::filesystem::path offsetCachePath = dataRoot / L"grml_offset_cache.ini";
    const std::vector<offsets::OffsetDefinition> offsetDefs = offsets::collectOffsetDefinitions(
        offsetsIni, g_gameVersion == "unknown" ? std::string_view{} : g_gameVersion);
    bool allOffsetsCached = false;
    std::vector<void*> declMatchSites(offsetDefs.size(), nullptr);
    std::vector<AobPatternRequest> declScans;
    {
        std::lock_guard lock(g_supMutex);
        allOffsetsCached = offsets::tryResolveFromCache(offsetCachePath, g_gamePe, offsetsIniHash,
                                                        offsetDefs, g_resolvedOffsets);
        for (size_t i = 0; i < g_resolvedOffsets.size(); ++i) {
            if (g_resolvedOffsets[i].status == offsets::OffsetStatus::Unscanned) {
                declScans.push_back({g_resolvedOffsets[i].def.name,
                                     g_resolvedOffsets[i].def.pattern,
                                     &declMatchSites[i],
                                     g_resolvedOffsets[i].def.required});
            }
        }
    }
    if (allOffsetsCached && !offsetDefs.empty()) {
        logger::logMessage(GRML_LOG_INFO, "Offsets",
                           "PE-hash RVA cache hit (%zu entries verified in O(1))", offsetDefs.size());
    } else if (!declScans.empty() && g_gamePe.textBase && g_gamePe.textSize > 0) {
        const AobScanSummary declSum = runSinglePassAobScan(g_gamePe.textBase, g_gamePe.textSize, declScans);
        logger::logMessage(GRML_LOG_INFO, "Offsets",
                           "Pre-init declarative .text scan: total=%zu unique=%zu missing=%zu ambiguous=%zu",
                           declSum.totalPatterns, declSum.uniqueMatches, declSum.missingCount, declSum.ambiguousCount);
        std::lock_guard lock(g_supMutex);
        for (size_t i = 0; i < g_resolvedOffsets.size(); ++i) {
            auto& entry = g_resolvedOffsets[i];
            if (entry.status != offsets::OffsetStatus::Unscanned) continue;

            size_t foundCount = 0;
            for (const auto& s : declScans) {
                if (s.outAddr == &declMatchSites[i]) {
                    foundCount = s.matchCount;
                    break;
                }
            }
            entry.matchCount = foundCount;
            const auto* site = static_cast<const uint8_t*>(declMatchSites[i]);
            uintptr_t resolvedVal = 0;
            if (foundCount == 1 && site &&
                offsets::applyOffsetResolveRule(g_gamePe, site, entry.def, resolvedVal)) {
                entry.status        = offsets::OffsetStatus::Ok;
                entry.matchedRva    = static_cast<uint32_t>(site - g_gamePe.base);
                entry.resolvedValue = resolvedVal;
            } else {
                entry.status        = offsets::OffsetStatus::Missing;
                entry.matchedRva    = 0;
                entry.resolvedValue = 0;
                if (entry.def.required) {
                    logger::logMessage(GRML_LOG_ERROR, "Offsets",
                                       "[AOB_MISSING] Required offset '%s' matched %zu time(s) (expected 1)",
                                       entry.def.name.c_str(), entry.matchCount);
                } else {
                    logger::logMessage(GRML_LOG_INFO, "Offsets",
                                       "Optional offset '%s' marked MISSING (matches=%zu)",
                                       entry.def.name.c_str(), entry.matchCount);
                }
            }
        }
        if (offsets::writeOffsetCache(offsetCachePath, g_gamePe, offsetsIniHash, g_resolvedOffsets)) {
            logger::logMessage(GRML_LOG_INFO, "Offsets", "Updated PE-hash RVA cache (grml_offset_cache.ini)");
        }
    }

    std::vector<save_events::AobMissingError> aobMissingErrors;
    {
        std::lock_guard lock(g_supMutex);
        std::vector<std::string> coreMissing;
        for (const auto& e : g_resolvedOffsets) {
            if (e.def.required && e.status == offsets::OffsetStatus::Missing) {
                coreMissing.push_back(e.def.name);
            }
        }
        if (!coreMissing.empty()) {
            aobMissingErrors.push_back({"grml.core", "GRML Core", std::move(coreMissing)});
        }
    }

    auto hasDeclSection = [&](const char* name) {
        for (const auto& d : offsetDefs) {
            if (d.name == name) return true;
        }
        return false;
    };

    // Register GRML's own internal AOB requests into the single-pass scanner
    void* inGameFlagSite    = nullptr;
    void* priceTableSite    = nullptr;
    void* evalDistSite      = nullptr;
    void* menuLoopSite      = nullptr;
    void* menuUiStateSite   = nullptr;
    void* loadSaveHdrSite   = nullptr;
    void* loadSaveTrigSite  = nullptr;
    void* introSkipSite     = nullptr;
    const std::string inGamePat       = hasDeclSection("in_game_flag") ? std::string{} : offsetsIni.getString("signatures", "in_game_flag_aob", "");
    const std::string priceTablePat   = hasDeclSection("resource_vector") ? std::string{} : offsetsIni.getString("signatures", "price_table_aob", "");
    const std::string evalDistPat     = hasDeclSection("evaluate_dist_task") ? std::string{} : offsetsIni.getString("signatures", "dispatch_check_aob", "");
    const std::string menuLoopPat     = offsetsIni.getString("signatures", "main_menu_loop_aob", "");
    const std::string menuUiStatePat  = offsetsIni.getString("signatures", "main_menu_uistate_aob", "");
    const std::string loadSaveHdrPat  = offsetsIni.getString("signatures", "load_save_header_aob", "");
    const std::string loadSaveTrigPat = offsetsIni.getString("signatures", "load_save_trigger_aob", "");
    const bool wantIntroSkip          = grmlIni.getBool("general", "skip_intro_logos", true);
    const std::string introSkipPat    = wantIntroSkip ? offsetsIni.getString("signatures", "intro_skip_aob", "") : std::string{};
    {
        std::lock_guard lock(g_supMutex);
        if (!inGamePat.empty()) {
            g_pendingScans.push_back({"in_game_flag_aob", inGamePat, &inGameFlagSite, false});
        }
        if (!priceTablePat.empty()) {
            g_pendingScans.push_back({"price_table_aob", priceTablePat, &priceTableSite, false});
        }
        if (!evalDistPat.empty()) {
            g_pendingScans.push_back({"dispatch_check_aob", evalDistPat, &evalDistSite, false});
        }
        if (!menuLoopPat.empty()) {
            g_pendingScans.push_back({"main_menu_loop_aob", menuLoopPat, &menuLoopSite, false});
        }
        if (!menuUiStatePat.empty()) {
            g_pendingScans.push_back({"main_menu_uistate_aob", menuUiStatePat, &menuUiStateSite, false});
        }
        if (!loadSaveHdrPat.empty()) {
            g_pendingScans.push_back({"load_save_header_aob", loadSaveHdrPat, &loadSaveHdrSite, false});
        }
        if (!loadSaveTrigPat.empty()) {
            g_pendingScans.push_back({"load_save_trigger_aob", loadSaveTrigPat, &loadSaveTrigSite, false});
        }
        if (!introSkipPat.empty()) {
            g_pendingScans.push_back({"intro_skip_aob", introSkipPat, &introSkipSite, false});
        }
    }

    // Core-only single-pass scan. Plugin AOB requests are queued later and are
    // scanned after the plugin phase, so GRML's own targets are installed first.
    {
        std::vector<AobPatternRequest> scans;
        {
            std::lock_guard lock(g_supMutex);
            scans = g_pendingScans;
            g_pendingScans.clear();
        }
        if (!scans.empty() && g_gamePe.textBase && g_gamePe.textSize > 0) {
            const AobScanSummary sum = runSinglePassAobScan(g_gamePe.textBase, g_gamePe.textSize, scans);
            logger::logMessage(GRML_LOG_INFO, "AOBScanner",
                               "Core .text scan complete: total=%zu unique=%zu missing=%zu ambiguous=%zu",
                               sum.totalPatterns, sum.uniqueMatches, sum.missingCount, sum.ambiguousCount);
            for (const auto& s : scans) {
                if (s.matchCount != 1) {
                    logger::logMessage(GRML_LOG_WARN, "AOBScanner",
                                       "[AOB MISS] Core pattern '%s' matched %zu time(s) (expected 1)",
                                       s.name.c_str(), s.matchCount);
                }
            }
        }

        {
            std::lock_guard lock(g_supMutex);
            save_events::SessionDiagnosticsSnapshot snap;
            snap.gameVersion      = g_gameVersion;
            snap.peTimestamp      = g_gamePe.timeDateStamp;
            snap.peSizeOfImage    = static_cast<uint32_t>(g_gamePe.imageSize);
            snap.peEntryPoint     = g_gamePe.addressOfEntryPoint;
            snap.offsetsFnv1a64   = offsetsIniHash;
            snap.offsets          = g_resolvedOffsets;
            snap.aobMissingErrors = aobMissingErrors;
            save_events::publishOffsetDiagnostics(std::move(snap));
        }
    }

    // Apply GRML internal targets from the core scan before any plugin loads.
    uintptr_t namedVal = 0;
    if (hostResolveNamedOffset("in_game_flag", &namedVal) && namedVal != 0) {
        g_inGameFlagPtr = reinterpret_cast<const volatile uint8_t*>(namedVal);
        overlay::setInGameFlagPtr(g_inGameFlagPtr);
        logger::logMessage(GRML_LOG_INFO, "Offsets", "in_game_flag resolved -> 0x%p", g_inGameFlagPtr);
    } else if (inGameFlagSite) {
        const uint32_t dispOff   = static_cast<uint32_t>(offsetsIni.getInt("signatures", "in_game_flag_disp_off", 15));
        const uint32_t nextIpOff = static_cast<uint32_t>(offsetsIni.getInt("signatures", "in_game_flag_next_ip_off", 19));
        void* flagPtr = resolveRipRelativeDisp32(inGameFlagSite, dispOff, nextIpOff);
        g_inGameFlagPtr = static_cast<const volatile uint8_t*>(flagPtr);
        overlay::setInGameFlagPtr(g_inGameFlagPtr);
        logger::logMessage(GRML_LOG_INFO, "AOBScanner", "in_game_flag_aob resolved -> 0x%p", flagPtr);
    }

    if (hostResolveNamedOffset("resource_vector", &namedVal) && namedVal != 0) {
        g_resourceVectorAddr = reinterpret_cast<void*>(namedVal);
        if (hostResolveNamedOffset("resource_stride", &namedVal) && namedVal >= 0x200 && namedVal <= 0x1000) {
            g_wrsrOffsets.res_stride = static_cast<uint32_t>(namedVal);
        }
        logger::logMessage(GRML_LOG_INFO, "Offsets", "resource_vector resolved -> 0x%p (stride=0x%X)",
                           g_resourceVectorAddr, g_wrsrOffsets.res_stride);
    } else if (priceTableSite) {
        const uint32_t vecDisp   = static_cast<uint32_t>(offsetsIni.getInt("signatures", "price_table_vec_disp_off", 14));
        const uint32_t vecNextIp = static_cast<uint32_t>(offsetsIni.getInt("signatures", "price_table_vec_next_ip_off", 18));
        const uint32_t strideOff = static_cast<uint32_t>(offsetsIni.getInt("signatures", "price_table_stride_imm_off", 45));
        g_resourceVectorAddr = resolveRipRelativeDisp32(priceTableSite, vecDisp, vecNextIp);
        uint32_t immStride = 0;
        std::memcpy(&immStride, static_cast<const uint8_t*>(priceTableSite) + strideOff, sizeof(immStride));
        if (immStride >= 0x200 && immStride <= 0x1000) {
            g_wrsrOffsets.res_stride = immStride;
        }
        logger::logMessage(GRML_LOG_INFO, "AOBScanner", "price_table_aob resolved -> 0x%p (stride=0x%X)",
                           g_resourceVectorAddr, g_wrsrOffsets.res_stride);
    }

    if (hostResolveNamedOffset("evaluate_dist_task", &namedVal) && namedVal != 0) {
        g_evalDistTaskAddr = reinterpret_cast<void*>(namedVal);
        logger::logMessage(GRML_LOG_INFO, "Offsets", "evaluate_dist_task resolved -> 0x%p", g_evalDistTaskAddr);
    } else if (evalDistSite) {
        g_evalDistTaskAddr = evalDistSite;
        logger::logMessage(GRML_LOG_INFO, "AOBScanner", "dispatch_check_aob resolved -> 0x%p", g_evalDistTaskAddr);
    }

    if (menuLoopSite && menuUiStateSite && loadSaveHdrSite && loadSaveTrigSite) {
        overlay::DirectSaveLoadTargets dsl{};
        const uint32_t actDisp = static_cast<uint32_t>(offsetsIni.getInt("signatures", "main_menu_active_disp_off", 3));
        const uint32_t actNext = static_cast<uint32_t>(offsetsIni.getInt("signatures", "main_menu_active_next_ip_off", 7));
        const uint32_t objDisp = static_cast<uint32_t>(offsetsIni.getInt("signatures", "main_menu_obj_disp_off", 52));
        const uint32_t objNext = static_cast<uint32_t>(offsetsIni.getInt("signatures", "main_menu_obj_next_ip_off", 56));
        const uint32_t uiImm   = static_cast<uint32_t>(offsetsIni.getInt("signatures", "main_menu_uistate_imm_off", 2));
        const uint32_t reqDisp = static_cast<uint32_t>(offsetsIni.getInt("signatures", "load_save_req_disp_off", 11));
        const uint32_t reqNext = static_cast<uint32_t>(offsetsIni.getInt("signatures", "load_save_req_next_ip_off", 16));
        const uint32_t ngDisp  = static_cast<uint32_t>(offsetsIni.getInt("signatures", "load_save_newgame_disp_off", 23));
        const uint32_t ngNext  = static_cast<uint32_t>(offsetsIni.getInt("signatures", "load_save_newgame_next_ip_off", 28));

        dsl.menuActivePtr    = static_cast<const volatile uint8_t*>(resolveRipRelativeDisp32(menuLoopSite, actDisp, actNext));
        dsl.mainMenuObj      = static_cast<uint8_t*>(resolveRipRelativeDisp32(menuLoopSite, objDisp, objNext));
        std::memcpy(&dsl.uiStateOff, static_cast<const uint8_t*>(menuUiStateSite) + uiImm, sizeof(dsl.uiStateOff));
        dsl.loadSaveHeaderFn = loadSaveHdrSite;
        dsl.loadRequestedPtr = static_cast<volatile uint8_t*>(resolveRipRelativeDisp32(loadSaveTrigSite, reqDisp, reqNext));
        dsl.newGameFlagPtr   = static_cast<volatile uint8_t*>(resolveRipRelativeDisp32(loadSaveTrigSite, ngDisp, ngNext));

        overlay::setDirectSaveLoadTargets(dsl, g_gameExePath.parent_path(), effPaths.saveRoot);
        logger::logMessage(GRML_LOG_INFO, "AOBScanner",
                           "Direct-to-Save targets resolved (menuObj=0x%p loadFn=0x%p uiStateOff=0x%X)",
                           dsl.mainMenuObj, dsl.loadSaveHeaderFn, dsl.uiStateOff);
    } else {
        overlay::setDirectSaveLoadTargets({}, g_gameExePath.parent_path(), effPaths.saveRoot);
        logger::logMessage(GRML_LOG_WARN, "DirectLoad",
                           "One or more Direct-to-Save signatures missed (menuLoop=%d uiState=%d loadHdr=%d loadTrig=%d) — auto-load disabled",
                           menuLoopSite != nullptr, menuUiStateSite != nullptr,
                           loadSaveHdrSite != nullptr, loadSaveTrigSite != nullptr);
    }

    if (introSkipSite) {
        const uint32_t jeOff = static_cast<uint32_t>(offsetsIni.getInt("signatures", "intro_skip_je_off", 24));
        auto* patchAddr = static_cast<uint8_t*>(introSkipSite) + jeOff;
        if (patchAddr[0] == 0x74 && patchAddr[1] == 0x38) {
            bool patched = false;
            {
                // Freeze other threads so the main thread cannot execute the
                // intro-gate branch while its first two bytes are rewritten.
                grml::SuspendOtherThreads frozen;
                DWORD oldProt = 0;
                if (VirtualProtect(patchAddr, 2, PAGE_EXECUTE_READWRITE, &oldProt)) {
                    patchAddr[0] = 0x90;
                    patchAddr[1] = 0x90;
                    VirtualProtect(patchAddr, 2, oldProt, &oldProt);
                    FlushInstructionCache(GetCurrentProcess(), patchAddr, 2);
                    patched = true;
                }
            }
            if (patched) {
                logger::logMessage(GRML_LOG_INFO, "IntroSkip",
                                   "Patched intro logo timer gate @ 0x%p (devlogo/publogo skipped)", patchAddr);
            }
        }
    }

    if (grmlIni.getBool("general", "show_menu_status", true)) {
        installMenuStatusTag(offsetsIni.getString("signatures", "menu_version_fmt_wide", ""), overlayVk);
    }

    overlay::setLoadingScreenGameVersion(g_gameVersion);
    overlay::setLoadingScreenSaveTarget(save_events::peekPendingAutoLoad());
    overlay::setLoadingPhase(overlay::LoadingPhase::CoreReady);
    overlay::setCoreReady(true);

    // Do not load plugins until the first core-ready Present frame. This keeps
    // GRML's hooks/patches ahead of plugin hooks while still using the game's
    // own loading screen as the pre-menu stage. If DX11 hooks failed, there is
    // no Present callback to wait for, so continue immediately.
    if (overlayInstalled) {
        overlay::waitForPreMenuStage();
    }
    if (!g_bootstrapped.load(std::memory_order_acquire)) return false;

    // Discover & topologically sort plugins
    DiscoveryResult disc = discoverAllPlugins(g_loaderRoot, g_gameExePath, grmlIni);
    for (const auto& w : disc.warnings) {
        logger::logMessage(GRML_LOG_WARN, "Discovery", "%s", w.c_str());
    }
    std::vector<std::string> orderWarnings;
    const std::unordered_map<std::string, int> userRank = readUserLoadOrder(grmlIni);
    std::vector<DiscoveredPlugin> ordered = resolveLoadOrder(disc.plugins, orderWarnings, userRank);
    for (const auto& w : orderWarnings) {
        logger::logMessage(GRML_LOG_WARN, "TopoSort", "%s", w.c_str());
    }

    logger::logMessage(GRML_LOG_INFO, "Supervisor", "Discovered %zu plugin(s); %zu enabled for load",
                       disc.plugins.size(), ordered.size());

    // Build the path-based config registry (mod settings INI -> configs/<id>.ini)
    // and register each plugin's DLL dir for Tesmio/RML config callbacks.
    {
        std::vector<grml::ConfigPluginSource> regPlugins;
        regPlugins.reserve(ordered.size());
        for (const auto& p : ordered) {
            regPlugins.push_back({p.id, p.dllPath, p.manifestPath});
        }
        grml::ConfigRegistry::get().rebuild(regPlugins, dataRoot);
        for (const auto& p : ordered) {
            compat::setPluginDllDir(p.id, p.dllPath.parent_path());
        }
        logger::logMessage(GRML_LOG_INFO, "Config",
                           "Config registry ready: %zu mod settings INI(s) mapped to configs dir",
                           grml::ConfigRegistry::get().size());
    }

    // Read optional one-shot GRML_TEMP_DISABLED_MODS passed by the Launcher
    std::vector<std::string> tempDisabledIds;
    {
        wchar_t envBuf[4096]{};
        const DWORD n = GetEnvironmentVariableW(L"GRML_TEMP_DISABLED_MODS", envBuf, _countof(envBuf));
        if (n > 0 && n < _countof(envBuf)) {
            const std::string raw = wideToUtf8(std::wstring_view(envBuf, n));
            size_t pos = 0;
            while (pos < raw.size()) {
                const size_t comma = raw.find(',', pos);
                std::string tok = (comma == std::string::npos) ? raw.substr(pos) : raw.substr(pos, comma - pos);
                for (char& c : tok) {
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
                }
                if (!tok.empty()) tempDisabledIds.push_back(std::move(tok));
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
        }
    }

    auto isTempDisabled = [&](const std::string& id) -> bool {
        std::string lo = id;
        for (char& c : lo) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        }
        for (const auto& t : tempDisabledIds) {
            if (t == lo) return true;
        }
        return false;
    };

    auto isOffsetReady = [&](const std::string& name) -> bool {
        std::string want = name;
        for (char& c : want) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        }
        std::lock_guard lock(g_supMutex);
        for (const auto& e : g_resolvedOffsets) {
            if (e.def.name == want) {
                return e.status == offsets::OffsetStatus::Ok || e.status == offsets::OffsetStatus::Cached;
            }
        }
        return false;
    };

    // Phase 1: SEH-protected LoadLibraryW + RmlPluginLoad / TsmPluginInit / GrmlPluginInit
    uint32_t orderIdx = 1;
    std::vector<LoadedPluginRecord> records;
    records.reserve(ordered.size());

    struct LoadingModGuard {
        size_t&             idx;
        size_t              total;
        std::string         name;
        LoadedPluginRecord* rec;
        ~LoadingModGuard() {
            overlay::finishLoadingMod(name,
                                      rec->meta.version,
                                      rec->meta.author,
                                      loaderKindDisplayName(rec->meta),
                                      rec->status,
                                      rec->failed);
            ++idx;
            overlay::setLoadingProgress(idx, total, std::string{});
        }
    };

    overlay::beginLoadingMods(ordered.size());

    // Suppress modal popups (MessageBox/DialogBox) for the duration of the load
    // phase so a misbehaving mod cannot block the bootstrap thread with an alert.
    modal_guard::install();
    size_t loadingIdx = 0;
    for (const auto& p : ordered) {
        LoadedPluginRecord rec;
        rec.meta      = p;
        rec.loadOrder = orderIdx++;
        LoadingModGuard loadingGuard{loadingIdx, ordered.size(), p.name, &rec};
        overlay::setLoadingProgress(loadingIdx, ordered.size(), p.name);

        if (isTempDisabled(p.id)) {
            rec.failed = false;
            rec.status = "Temporarily disabled for launch";
            logger::logMessage(GRML_LOG_INFO, "Supervisor", "Skipping '%s' (temporarily disabled for launch)", p.id.c_str());
            records.push_back(rec);
            continue;
        }

        if (!p.requiredOffsets.empty()) {
            std::vector<std::string> missingReqs;
            for (const auto& reqName : p.requiredOffsets) {
                if (!isOffsetReady(reqName)) {
                    missingReqs.push_back(reqName);
                }
            }
            if (!missingReqs.empty()) {
                std::string joined;
                for (size_t i = 0; i < missingReqs.size(); ++i) {
                    if (i > 0) joined += ", ";
                    joined += missingReqs[i];
                }
                rec.failed = true;
                rec.status = "AOB_MISSING (" + joined + ")";
                logger::logMessage(GRML_LOG_ERROR, "OffsetGate",
                                   "[AOB_MISSING] Skipped loading '%s' (%s): missing required offset(s): %s",
                                   p.name.c_str(), p.id.c_str(), joined.c_str());
                aobMissingErrors.push_back({p.id, p.name, std::move(missingReqs)});
                records.push_back(rec);
                continue;
            }
        }

        if (p.blockedByDependencyOrConflict) {
            rec.failed = true;
            rec.status = p.warning.empty() ? "Blocked by dependency/conflict" : p.warning;
            records.push_back(rec);
            continue;
        }

        DWORD lastErr = 0, excCode = 0;
        HMODULE mod = sehLoadLibraryW(p.dllPath.c_str(), &lastErr, &excCode);
        if (!mod) {
            rec.failed = true;
            char buf[128]{};
            if (excCode != 0) {
                std::snprintf(buf, sizeof(buf), "LoadLibraryW exception 0x%08lX", excCode);
            } else {
                std::snprintf(buf, sizeof(buf), "LoadLibraryW failed (GetLastError=%lu)", lastErr);
            }
            rec.status = buf;
            logger::logMessage(GRML_LOG_ERROR, "Supervisor", "%s: %s (%s)",
                               p.id.c_str(), rec.status.c_str(), wideToUtf8(p.dllPath.wstring()).c_str());
            records.push_back(rec);
            continue;
        }
        rec.module = mod;

        // Pre-register manifest hookIntents (wrsr.observed.rva_XXXXXXXX) as
        // observed symbols so RML plugins can resolve them via get_symbol.
        if (!p.hookIntentSymbols.empty()) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            for (const auto& sym : p.hookIntentSymbols) {
                const auto pos = sym.find("rva_");
                if (pos == std::string::npos) continue;
                uintptr_t rva = 0;
                bool valid = true;
                for (const char* hex = sym.c_str() + pos + 4; *hex; ++hex) {
                    const char c = *hex;
                    uintptr_t d;
                    if (c >= '0' && c <= '9')       d = static_cast<uintptr_t>(c - '0');
                    else if (c >= 'a' && c <= 'f')  d = static_cast<uintptr_t>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F')  d = static_cast<uintptr_t>(c - 'A' + 10);
                    else { valid = false; break; }
                    rva = (rva << 4) | d;
                }
                if (valid && rva != 0 && (g_gamePe.imageSize == 0 || rva < g_gamePe.imageSize)) {
                    compat::registerObservedSymbol(sym, base + rva);
                }
            }
        }

        bool ok = true;
        // Exactly one init path runs, chosen by loader precedence
        // (GRML -> RML -> Tesmio -> Raw). A mod may export several entry points
        // purely for cross-loader compatibility, but only the active loader's
        // path is invoked — never more than one.
        switch (p.loaderKind) {
            case PluginLoaderKind::GrmlNative: {
                auto grmlInitFn = reinterpret_cast<GrmlPluginInitFn>(GetProcAddress(mod, "GrmlPluginInit"));
                if (grmlInitFn) {
                    {
                        std::lock_guard lock(g_i18nMutex);
                        g_pluginDirs[rec.meta.id] = rec.meta.dllPath.parent_path();
                    }
                    DWORD initExc = 0;
                    if (!sehCallGrmlInit(grmlInitFn, &g_hostApi, &initExc)) {
                        ok = false;
                        char buf[96]{};
                        std::snprintf(buf, sizeof(buf), "GrmlPluginInit exception 0x%08lX", initExc);
                        rec.status = buf;
                        logger::logMessage(GRML_LOG_ERROR, "Supervisor", "%s: %s", rec.meta.id.c_str(), buf);
                    } else {
                        rec.status = "Loaded (GRML)";
                    }
                } else {
                    rec.status = "Loaded (Raw DLL)";
                }
                break;
            }
            case PluginLoaderKind::TesmioLegacy: {
                // Tesmio plugins built with TSM_RELEASE_VERSION_TEXT export a
                // `TsmPluginTargetVersion[]` data string naming the game build
                // they were compiled against. Surface a mismatch (e.g. a plugin
                // built for 1.2.0.8 running on 1.2.0.9) — GRML keeps it loadable,
                // but its own hard-coded RVAs may refuse to hook on a new build.
                const std::string target = readDiskPeExportString(p.dllPath, "TsmPluginTargetVersion");
                if (!target.empty()) {
                    rec.meta.tesmioTargetVersion = target;
                    if (g_gameVersion != "unknown" && target != g_gameVersion) {
                        logger::logMessage(GRML_LOG_WARN, "Supervisor",
                                           "%s targets Tesmio build %s but running game is %s — "
                                           "loadable, but its built-in offsets may not match",
                                           p.id.c_str(), target.c_str(), g_gameVersion.c_str());
                    } else {
                        logger::logMessage(GRML_LOG_INFO, "Supervisor",
                                           "%s declares Tesmio target %s", p.id.c_str(), target.c_str());
                    }
                }
                ok = compat::invokeTesmioInit(mod, rec.meta.id, rec.meta.name, rec.meta.version, rec.status);
                break;
            }
            case PluginLoaderKind::RmlNative:
                ok = compat::invokeRmlPlugin(mod, rec.meta.id, rec.meta.name, rec.meta.version, rec.meta.author, rec.status);
                break;
            case PluginLoaderKind::RawNative:
            default:
                rec.status = "Loaded (Raw DLL)";
                break;
        }

        rec.loaded = ok;
        rec.failed = !ok;
        if (!ok) {
            hooks::rollbackPluginHooks(rec.meta.id);
            compat::rollbackPluginHooks(rec.meta.id);
            DWORD freeExc = 0;
            sehFreeLibrary(mod, &freeExc);
            rec.module = nullptr;
        } else {
            logger::logMessage(GRML_LOG_INFO, "Supervisor", "[#%u] Loaded %s v%s (%s)",
                               rec.loadOrder, rec.meta.name.c_str(), rec.meta.version.c_str(),
                               rec.status.c_str());
            {
                std::lock_guard lock(g_crashModulesMutex);
                g_crashModules.push_back({mod, rec.meta.id, rec.meta.name, wideToUtf8(rec.meta.dllPath.wstring())});
            }
        }
        records.push_back(rec);
    }

    // Phase 2: Single-pass .text AOB scan across uncached grml_offsets.ini + plugin requests
    {
        std::vector<AobPatternRequest> scans;
        {
            std::lock_guard lock(g_supMutex);
            scans = g_pendingScans;
            g_scanExecuted = true;
        }
        if (!scans.empty() && g_gamePe.textBase && g_gamePe.textSize > 0) {
            const AobScanSummary sum = runSinglePassAobScan(g_gamePe.textBase, g_gamePe.textSize, scans);
            logger::logMessage(GRML_LOG_INFO, "AOBScanner",
                               "Single-pass .text scan complete: total=%zu unique=%zu missing=%zu ambiguous=%zu",
                               sum.totalPatterns, sum.uniqueMatches, sum.missingCount, sum.ambiguousCount);
            for (const auto& s : scans) {
                if (s.matchCount != 1) {
                    logger::logMessage(GRML_LOG_WARN, "AOBScanner",
                                       "[AOB MISS] Pattern '%s' matched %zu time(s) (expected 1) — dependent feature disabled",
                                       s.name.c_str(), s.matchCount);
                }
            }
        }

        // Publish offset resolution & AOB_MISSING diagnostics to grml_session.json
        {
            std::lock_guard lock(g_supMutex);
            save_events::SessionDiagnosticsSnapshot snap;
            snap.gameVersion      = g_gameVersion;
            snap.peTimestamp      = g_gamePe.timeDateStamp;
            snap.peSizeOfImage    = static_cast<uint32_t>(g_gamePe.imageSize);
            snap.peEntryPoint     = g_gamePe.addressOfEntryPoint;
            snap.offsetsFnv1a64   = offsetsIniHash;
            snap.offsets          = g_resolvedOffsets;
            snap.aobMissingErrors = aobMissingErrors;
            save_events::publishOffsetDiagnostics(std::move(snap));
        }
    }

    // Phase 3: Post-scan callbacks & Tesmio TsmPluginStart
    {
        std::vector<PostScanEntry> cbs;
        {
            std::lock_guard lock(g_supMutex);
            cbs = g_postScanCallbacks;
        }
        for (const auto& entry : cbs) {
            DWORD exc = 0;
            if (!sehCallPostScan(entry.cb, entry.userData, &exc)) {
                logger::logMessage(GRML_LOG_ERROR, "Supervisor",
                                   "Post-scan callback faulted (0x%08lX)", exc);
            }
        }
    }
    for (auto& rec : records) {
        // TsmPluginStart only applies to mods initialized through the Tesmio path.
        // GRML/RML/Raw mods never receive a Tesmio start (no matching init ran).
        if (rec.loaded && rec.module && rec.meta.loaderKind == PluginLoaderKind::TesmioLegacy &&
            rec.meta.hasTsmStart) {
            if (!compat::invokeTesmioStart(rec.module, rec.meta.id, rec.status)) {
                // Mark failed unconditionally so the F9 Loaded Mods list colors the
                // row red. The unload below only runs for pure Tesmio mods; a hybrid
                // Tesmio+RML mod stays loaded but must still report failure.
                rec.failed = true;
                hooks::rollbackPluginHooks(rec.meta.id);
                compat::rollbackPluginHooks(rec.meta.id);
                if (!rec.meta.hasGrmlInit && !rec.meta.hasRmlLoad) {
                    {
                        std::lock_guard lock(g_crashModulesMutex);
                        std::erase_if(g_crashModules, [&](const CrashModuleInfo& cm) {
                            return cm.module == rec.module;
                        });
                    }
                    DWORD freeExc = 0;
                    sehFreeLibrary(rec.module, &freeExc);
                    rec.module = nullptr;
                    rec.loaded = false;
                    logger::logMessage(GRML_LOG_WARN, "Supervisor",
                                       "Unloaded failed plugin '%s' (%s)",
                                       rec.meta.id.c_str(), rec.status.c_str());
                } else {
                    logger::logMessage(GRML_LOG_WARN, "Supervisor",
                                       "Plugin '%s' failed at start but kept loaded (%s)",
                                       rec.meta.id.c_str(), rec.status.c_str());
                }
            }
        }
        // Auto-register zero-code declarative UI schema (.ui.json / .ui.yaml / settingsUi)
        // OR auto-built INI settings UI for external/legacy mods without a custom GRML tab.
        if (rec.loaded && !rec.meta.hasGrmlInit && !overlay::hasRegisteredTabForPlugin(rec.meta.id)) {
            // Display-only Workshop title when the mod ships in a Steam item.
            const std::string& displayTitle =
                rec.meta.displayName.empty() ? rec.meta.name : rec.meta.displayName;
            UiSchema schema = discoverModUiSchema(rec.meta.dllPath, rec.meta.manifestPath, displayTitle);
            if (schema.valid) {
                applyModUiTranslations(schema, rec.meta.dllPath, g_activeLanguage);
                const int32_t tid = overlay::registerExternalUiSchemaTab(
                    rec.meta.id, displayTitle, rec.meta.dllPath, rec.meta.manifestPath, schema);
                if (tid >= 0) {
                    logger::logMessage(GRML_LOG_INFO, "OverlayHub",
                                       "%s UI tab for '%s' -> %s (%zu controls)",
                                       schema.autoGenerated ? "Auto-built INI" : "Registered declarative",
                                       rec.meta.id.c_str(), schema.iniFile.c_str(), schema.controls.size());
                }
            }
        }
    }

    // Publish Loaded Mods table to F9 Mod Settings hub
    std::vector<overlay::LoadedModSummary> uiList;
    uiList.reserve(records.size());
    for (const auto& rec : records) {
        overlay::LoadedModSummary s;
        s.id        = rec.meta.id;
        s.name      = rec.meta.displayName.empty() ? rec.meta.name : rec.meta.displayName;
        s.version   = rec.meta.version;
        s.author    = rec.meta.author;
        s.loaderApi = loaderKindDisplayName(rec.meta);
        s.dllPath   = rec.meta.dllPath;
        s.loadOrder = rec.loadOrder;
        s.loaded    = rec.loaded;
        s.failed    = rec.failed;
        s.status    = rec.status;
        uiList.push_back(std::move(s));
    }
    overlay::publishLoadedMods(std::move(uiList));

    {
        std::lock_guard lock(g_supMutex);
        g_loadedPlugins = std::move(records);
    }

    // Loading is done — restore normal modal behaviour before handing control back.
    modal_guard::remove();

    overlay::setPluginsReady(true);
    logger::logMessage(GRML_LOG_INFO, "Core", "GRML plugin phase complete");
    return true;
}

void shutdown()
{
    if (!g_bootstrapped.exchange(false)) return;

    logger::logMessage(GRML_LOG_INFO, "Core", "GRML shutting down — unloading plugins in reverse load order");
    modal_guard::remove();
    overlay::shutdown();
    hooks::shutdown();
    save_events::shutdown();
    vfs_redirect::shutdown();
    compat::shutdown();
    SetUnhandledExceptionFilter(g_prevExceptionFilter);
    g_prevExceptionFilter = nullptr;
    {
        std::lock_guard lock(g_crashModulesMutex);
        g_crashModules.clear();
    }

    std::vector<LoadedPluginRecord> toUnload;
    {
        std::lock_guard lock(g_supMutex);
        toUnload = std::move(g_loadedPlugins);
        g_loadedPlugins.clear();
    }

    // Unload in strict reverse load order inside SEH guards
    for (auto it = toUnload.rbegin(); it != toUnload.rend(); ++it) {
        if (it->module) {
            DWORD exc = 0;
            if (!sehFreeLibrary(it->module, &exc)) {
                logger::logMessage(GRML_LOG_WARN, "Supervisor",
                                   "FreeLibrary faulted for '%s' (exc=0x%08lX)", it->meta.id.c_str(), exc);
            }
            it->module = nullptr;
        }
    }

    logger::shutdown();
}

} // namespace grml::supervisor
