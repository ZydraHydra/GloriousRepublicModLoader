#include "runtime/tesmio_bridge.hpp"
#include "runtime/ring_logger.hpp"
#include "common/ini_util.hpp"
#include "common/pe_scanner.hpp"

#include <MinHook.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace grml::compat {

namespace {

struct ServiceKey {
    std::string name;
    uint32_t    version{0};
    bool operator==(const ServiceKey& o) const noexcept { return version == o.version && name == o.name; }
};

struct ServiceEntry {
    std::string providerId;
    void*       ptr{nullptr};
};

struct OwnedInlineHook {
    std::string pluginId;
    void*       target{nullptr};
};

// A manually-chained inline hook (target was already hooked). The original bytes
// are saved so rollback can restore the previous link instead of the pristine
// prologue. `original` holds up to 64 bytes (the largest stolen prologue in use).
struct OwnedManualHook {
    std::string   pluginId;
    void*         target{nullptr};
    size_t        length{0};
    unsigned char original[64]{};
};

struct OwnedIatHook {
    std::string pluginId;
    void**      slot{nullptr};
    void*       original{nullptr};
    void*       detour{nullptr};
};

std::mutex                       g_compatMutex;
std::string                      g_activePluginId;
std::string                      g_gameVersion;
std::string                      g_gameSha256;
std::filesystem::path            g_gameBaseDir;
std::filesystem::path            g_pluginsDir;
std::filesystem::path            g_dataRoot;
std::unordered_map<std::string, std::filesystem::path> g_pluginDllDirs; // id -> dll dir
std::string                      g_baseDirUtf8;
std::string                      g_pluginDirUtf8;
std::string                      g_vfsRootUtf8;
uintptr_t                        g_resourceGetAddr{0};
std::vector<ServiceKey>          g_serviceKeys;
std::vector<ServiceEntry>        g_serviceVals;
std::vector<OwnedInlineHook>     g_inlineHookTargets;
std::vector<OwnedManualHook>     g_manualInlineHooks;
std::vector<OwnedIatHook>        g_iatHooks;
// Observed symbol ids (e.g. "wrsr.observed.rva_005f3290") -> absolute address,
// learned from Tesmio inline-hook requests and manifest hookIntents. Mirrors
// canonical RML's symbol_registry_observe_target().
std::unordered_map<std::string, uintptr_t> g_observedSymbols;

using RmlQueryFn   = int(__cdecl*)(uint32_t, RmlPluginDescriptor*);
using RmlLoadFn    = int(__cdecl*)(const RmlHostApi*);
using TsmApiVerFn  = unsigned(__cdecl*)(void);
using TsmInitFn    = int(__cdecl*)(const TsmHost*, TsmPluginInfo*);
using TsmStartFn   = int(__cdecl*)(void);

struct RmlPluginCtx {
    char pluginId[128]{};
};

// ── RML API v1 Callbacks ─────────────────────────────────────────────────────
void __cdecl rmlHostLog(void* ctx, RmlLogLevel level, const char* message)
{
    const auto* c = static_cast<const RmlPluginCtx*>(ctx);
    const char* id = (c && c->pluginId[0]) ? c->pluginId : "RMLPlugin";
    logger::logMessage(static_cast<int32_t>(level), id, "%s", message ? message : "");
}

int __cdecl rmlHostGetGameInfo(void*, RmlGameInfo* outInfo)
{
    if (!outInfo || outInfo->struct_size < sizeof(RmlGameInfo)) return 0;
    outInfo->version        = g_gameVersion.c_str();
    outInfo->sha256         = g_gameSha256.c_str();
    outInfo->image_base     = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    outInfo->loader_api     = 1u;
    outInfo->loader_version = GRML_BUILD_VERSION;
    return 1;
}

int __cdecl rmlHostGetSymbol(void*, const char* symbolId, RmlSymbolInfo* outInfo)
{
    if (!symbolId || !outInfo || outInfo->struct_size < sizeof(RmlSymbolInfo)) return 0;
    if (std::strcmp(symbolId, "wrsr.resource_get") == 0 && g_resourceGetAddr != 0) {
        outInfo->id         = "wrsr.resource_get";
        outInfo->address    = g_resourceGetAddr;
        outInfo->confidence = RML_SYMBOL_CONFIRMED;
        outInfo->resolver   = "GRML single-pass anchor + .pdata resolver";
        return 1;
    }
    {
        std::lock_guard lock(g_compatMutex);
        auto it = g_observedSymbols.find(symbolId);
        if (it != g_observedSymbols.end()) {
            outInfo->id         = it->first.c_str();
            outInfo->address    = it->second;
            outInfo->confidence = RML_SYMBOL_OBSERVED;
            outInfo->resolver   = "runtime-observation";
            return 1;
        }
    }
    return 0;
}

uint32_t __cdecl rmlHostGetSymbolCount(void*)
{
    std::lock_guard lock(g_compatMutex);
    return static_cast<uint32_t>((g_resourceGetAddr != 0 ? 1u : 0u) + g_observedSymbols.size());
}

int __cdecl rmlHostGetSymbolByIndex(void* ctx, uint32_t index, RmlSymbolInfo* outInfo)
{
    if (index == 0 && g_resourceGetAddr != 0) {
        return rmlHostGetSymbol(ctx, "wrsr.resource_get", outInfo);
    }
    const uint32_t observedBase = (g_resourceGetAddr != 0) ? 1u : 0u;
    if (index < observedBase) return 0;
    std::string id;
    {
        std::lock_guard lock(g_compatMutex);
        auto it = g_observedSymbols.begin();
        for (uint32_t i = observedBase; i < index && it != g_observedSymbols.end(); ++i) ++it;
        if (it == g_observedSymbols.end()) return 0;
        id = it->first;
    }
    return rmlHostGetSymbol(ctx, id.c_str(), outInfo);
}

int __cdecl rmlHostProvideService(void* ctx, const char* name, uint32_t version, void* service)
{
    if (!name || !*name || !service) return 0;
    const auto* c = static_cast<const RmlPluginCtx*>(ctx);
    const std::string owner = (c && c->pluginId[0]) ? c->pluginId : "grml";
    std::lock_guard lock(g_compatMutex);
    for (size_t i = 0; i < g_serviceKeys.size(); ++i) {
        if (g_serviceKeys[i].name == name && g_serviceKeys[i].version == version) {
            g_serviceVals[i] = {owner, service};
            return 1;
        }
    }
    g_serviceKeys.push_back({name, version});
    g_serviceVals.push_back({owner, service});
    return 1;
}

void* __cdecl rmlHostConsumeService(void*, const char* name, uint32_t version, RmlServiceInfo* outInfo)
{
    if (!name || !*name) return nullptr;
    std::lock_guard lock(g_compatMutex);
    for (size_t i = 0; i < g_serviceKeys.size(); ++i) {
        if (g_serviceKeys[i].name == name && g_serviceKeys[i].version == version) {
            if (outInfo && outInfo->struct_size >= sizeof(RmlServiceInfo)) {
                outInfo->name        = g_serviceKeys[i].name.c_str();
                outInfo->version     = g_serviceKeys[i].version;
                outInfo->provider_id = g_serviceVals[i].providerId.c_str();
            }
            return g_serviceVals[i].ptr;
        }
    }
    return nullptr;
}

// ── Tesmio API v4 Callbacks ──────────────────────────────────────────────────
void tsmLog(const char* fmt, ...)
{
    if (!fmt) return;

    char msg[2048]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    std::string activeId;
    {
        std::lock_guard lock(g_compatMutex);
        activeId = g_activePluginId;
    }

    if (!activeId.empty()) {
        logger::logMessage(GRML_LOG_INFO, "TesmioCompat", "[%s] %s", activeId.c_str(), msg);
    } else {
        logger::logMessage(GRML_LOG_INFO, "TesmioCompat", "%s", msg);
    }
}

int tsmReadablePtr(const void* p, size_t n)
{
    if (!p) return 0;
    if (n == 0) return 1;
    const auto* cur = static_cast<const uint8_t*>(p);
    const auto* end = cur + n;
    if (end < cur) return 0;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(cur, &mbi, sizeof(mbi))) return 0;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
        const auto* next = static_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= cur) return 0;
        cur = next;
    }
    return 1;
}

void** tsmFindIatSlot(void* module, const char* dll, const char* fn)
{
    if (!module || !dll || !fn) return nullptr;
    auto* base = static_cast<uint8_t*>(module);
    auto* dos  = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress || !dir.Size) return nullptr;

    for (auto* imp = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp) {
        const char* modName = reinterpret_cast<const char*>(base + imp->Name);
        if (_stricmp(modName, dll) != 0) continue;
        const DWORD oft = imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk;
        auto* orig = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + oft);
        auto* iat  = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + imp->FirstThunk);
        for (; orig->u1.AddressOfData; ++orig, ++iat) {
            if (IMAGE_SNAP_BY_ORDINAL64(orig->u1.Ordinal)) continue;
            const auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + orig->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(byName->Name), fn) == 0) {
                return reinterpret_cast<void**>(&iat->u1.Function);
            }
        }
    }
    return nullptr;
}

int tsmPatchIat(void* module, const char* dll, const char* fn, void* detour, void** original, const char* label)
{
    void** slot = tsmFindIatSlot(module, dll, fn);
    if (!slot || !detour) return 0;
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return 0;
    void* prev = *slot;
    *slot      = detour;
    VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
    if (original) *original = prev;
    {
        std::lock_guard lock(g_compatMutex);
        g_iatHooks.push_back({g_activePluginId, slot, prev, detour});
    }
    logger::logMessage(GRML_LOG_INFO, "TesmioCompat", "IAT hook installed: %s (%s!%s)",
                       label ? label : fn, dll, fn);
    return 1;
}

// True if p points at committed executable memory (a valid detour destination).
static int executablePtr(const void* p)
{
    if (!p) return 0;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof mbi)) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    const DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ |
                       PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & exec) != 0;
}

// Decodes a hook jump a previous inline hook left at the target entry. Returns 1
// and stores the previous detour in *prevDetour for every realistic x64 form:
//   E9 <rel32>                 5   jmp rel32                 (MinHook)
//   EB <rel8>                  2   jmp rel8                  (short / MinHook patchAbove)
//   FF 25 <disp32> <abs64>     6+  jmp qword ptr [rip+disp32] (disp 0 = Tesmio/manual)
//   48 B8 <imm64> FF E0        12  mov rax, imm64 ; jmp rax
//   49 BB <imm64> 41 FF E3     13  mov r11, imm64 ; jmp r11
//   68 <imm32> C3              6   push imm32 ; ret
//   48 B8 <imm64> 50 C3        13  mov rax, imm64 ; push rax ; ret
static int decodeHookJump(const unsigned char* t, size_t available, void** prevDetour)
{
    if (!t || available < 5) return 0;

    // FF 25: jmp qword ptr [rip+disp32]; the 8-byte target is at +6+disp32.
    if (t[0] == 0xFF && t[1] == 0x25 && available >= 6) {
        int32_t disp = 0;
        std::memcpy(&disp, t + 2, sizeof disp);
        const unsigned char* slot = t + 6 + disp;
        if (!tsmReadablePtr(slot, sizeof(void*))) return 0;
        std::memcpy(prevDetour, slot, sizeof(void*));
        return *prevDetour != nullptr;
    }
    // E9 rel32.
    if (t[0] == 0xE9) {
        int32_t rel = 0;
        std::memcpy(&rel, t + 1, sizeof rel);
        *prevDetour = const_cast<unsigned char*>(t + 5 + rel);
        return *prevDetour != nullptr;
    }
    // EB rel8 (short jump; also MinHook's patchAbove entry).
    if (t[0] == 0xEB) {
        const int8_t rel = static_cast<int8_t>(t[1]);
        *prevDetour = const_cast<unsigned char*>(t + 2 + rel);
        return *prevDetour != nullptr;
    }
    // 48 B8 <imm64> FF E0 : mov rax, imm64 ; jmp rax
    if (available >= 12 && t[0] == 0x48 && t[1] == 0xB8 && t[10] == 0xFF && t[11] == 0xE0) {
        std::memcpy(prevDetour, t + 2, sizeof(void*));
        return *prevDetour != nullptr;
    }
    // 49 BB <imm64> 41 FF E3 : mov r11, imm64 ; jmp r11
    if (available >= 13 && t[0] == 0x49 && t[1] == 0xBB && t[10] == 0x41 && t[11] == 0xFF && t[12] == 0xE3) {
        std::memcpy(prevDetour, t + 3, sizeof(void*));
        return *prevDetour != nullptr;
    }
    // 68 <imm32> C3 : push imm32 ; ret
    if (available >= 6 && t[0] == 0x68 && t[5] == 0xC3) {
        uint32_t addr = 0;
        std::memcpy(&addr, t + 1, sizeof addr);
        *prevDetour = reinterpret_cast<void*>(static_cast<uintptr_t>(addr));
        return *prevDetour != nullptr;
    }
    // 48 B8 <imm64> 50 C3 : mov rax, imm64 ; push rax ; ret
    if (available >= 13 && t[0] == 0x48 && t[1] == 0xB8 && t[10] == 0x50 && t[11] == 0xC3) {
        std::memcpy(prevDetour, t + 2, sizeof(void*));
        return *prevDetour != nullptr;
    }
    return 0;
}

// Builds a 14-byte absolute-jump hook by hand and chains onto an already-installed
// hook. MinHook writes a 5-byte E9 relative jump at the target, which MinHook itself
// cannot hook a second time; this extends the chain instead. The trampoline is an
// absolute jump to the previous detour (so calling it runs the previous plugin, then
// the real function), and the target gets a 14-byte absolute jump to the new detour.
// Applies to every plugin that shares a hook site, not just one mod.
static bool installChainedInlineHook(void* target, void* detour, void* prevDetour,
                                     void** trampoline, size_t stolen, const char* label)
{
    if (stolen > 64) return false; // saved-bytes bound; not reached in practice
    if (!tsmReadablePtr(target, stolen)) return false;

    auto* tramp = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) return false;

    // Trampoline: absolute jump to the previous detour, then (dead) jump back past
    // the stolen prologue. The first jump always transfers, so the tail is never
    // executed; it keeps the layout identical to a normal continuation.
    auto* j = tramp;
    j[0] = 0xFF; j[1] = 0x25;
    *reinterpret_cast<DWORD*>(j + 2) = 0;
    *reinterpret_cast<void**>(j + 6) = prevDetour;
    auto* back = tramp + 14;
    back[0] = 0xFF; back[1] = 0x25;
    *reinterpret_cast<DWORD*>(back + 2) = 0;
    *reinterpret_cast<void**>(back + 6) = static_cast<unsigned char*>(target) + stolen;

    DWORD prot = 0;
    if (!VirtualProtect(target, stolen, PAGE_EXECUTE_READWRITE, &prot)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }
    auto* p = static_cast<unsigned char*>(target);
    p[0] = 0xFF; p[1] = 0x25;
    *reinterpret_cast<DWORD*>(p + 2) = 0;
    *reinterpret_cast<void**>(p + 6) = detour;
    for (size_t i = 14; i < stolen; ++i) p[i] = 0x90;     // pad, keeps disassembly sane
    VirtualProtect(target, stolen, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), target, stolen);

    *trampoline = tramp;
    logger::logMessage(GRML_LOG_INFO, "TesmioCompat",
                       "Inline hook '%s' chained onto an existing hook", label ? label : "unnamed");
    return true;
}

// Records a symbol id -> address so RML plugins can resolve it via get_symbol.
// Locked internally; safe to call before the per-hook bookkeeping locks.
void registerObservedSymbolImpl(const std::string& symbolId, uintptr_t address)
{
    if (symbolId.empty() || address == 0) return;
    std::lock_guard lock(g_compatMutex);
    g_observedSymbols[symbolId] = address;
}

int tsmInstallInlineHook(void* target, void* detour, void** trampoline,
                         const unsigned char* expect, size_t stolen, const char* label)
{
    if (!target || !detour || !trampoline || stolen < 14) return 0;

    // Learn the target as an observed symbol (wrsr.observed.rva_XXXXXXXX) so an
    // RML-native plugin can resolve the same address by id.
    {
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const uintptr_t addr = reinterpret_cast<uintptr_t>(target);
        if (base && addr >= base) {
            char id[64];
            std::snprintf(id, sizeof id, "wrsr.observed.rva_%08x",
                          static_cast<unsigned>(addr - base));
            registerObservedSymbolImpl(id, addr);
        }
    }

    // Chaining: if the target already begins with a hook jump a previous inline
    // hook installed (MinHook writes E9 rel32; others use FF25/mov+jmp), extend the
    // chain by hand. Done before the expect check so it works whether the caller
    // passed pristine bytes (e.g. resources) or the live jump bytes (e.g. spacerace).
    if (tsmReadablePtr(target, stolen)) {
        void* prevDetour = nullptr;
        if (decodeHookJump(static_cast<unsigned char*>(target), stolen, &prevDetour) &&
            executablePtr(prevDetour)) {
            if (stolen > 64) return 0;
            unsigned char original[64];
            std::memcpy(original, target, stolen);
            void* tramp = nullptr;
            if (!installChainedInlineHook(target, detour, prevDetour, &tramp, stolen, label))
                return 0;
            std::lock_guard lock(g_compatMutex);
            OwnedManualHook h;
            h.pluginId = g_activePluginId;
            h.target   = target;
            h.length   = stolen;
            std::memcpy(h.original, original, stolen);
            g_manualInlineHooks.push_back(std::move(h));
            return 1;
        }
    }

    if (expect && !tsmReadablePtr(target, stolen)) return 0;
    if (expect && std::memcmp(target, expect, stolen) != 0) {
        logger::logMessage(GRML_LOG_ERROR, "TesmioCompat",
                           "Inline hook '%s' refused: expected bytes mismatch", label ? label : "unnamed");
        return 0;
    }

    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) return 0;

    if (MH_CreateHook(target, detour, trampoline) != MH_OK) {
        logger::logMessage(GRML_LOG_ERROR, "TesmioCompat",
                           "MH_CreateHook failed for '%s'", label ? label : "unnamed");
        return 0;
    }
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        return 0;
    }

    {
        std::lock_guard lock(g_compatMutex);
        g_inlineHookTargets.push_back({g_activePluginId, target});
    }
    logger::logMessage(GRML_LOG_INFO, "TesmioCompat", "Inline hook installed: %s", label ? label : "unnamed");
    return 1;
}

unsigned char* tsmAllocNear(unsigned char* anchor, size_t size)
{
    if (!anchor || !size || size > 16u * 1024u * 1024u) return nullptr;
    const uintptr_t rip   = reinterpret_cast<uintptr_t>(anchor);
    const uintptr_t reach = 0x70000000ull;
    uintptr_t low         = (rip > reach) ? (rip - reach) : 0x10000ull;
    const uintptr_t high  = (rip + reach > rip) ? (rip + reach) : ~uintptr_t(0);
    low                   = (low + 0xFFFFull) & ~0xFFFFull;

    for (uintptr_t p = low; p < high;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(p), &mbi, sizeof(mbi))) break;
        const uintptr_t region = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t next   = region + mbi.RegionSize;
        if (next <= p) break;
        if (mbi.State == MEM_FREE) {
            const uintptr_t cand = (region + 0xFFFFull) & ~0xFFFFull;
            if (cand >= low && cand + size > cand && cand + size <= next && cand + size <= high) {
                auto* mem = static_cast<unsigned char*>(
                    VirtualAlloc(reinterpret_cast<LPVOID>(cand), size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
                if (mem) return mem;
            }
        }
        p = next;
    }
    return nullptr;
}

long tsmFaultFilter(const char* what, void* ep)
{
    const auto* pointers = static_cast<EXCEPTION_POINTERS*>(ep);
    const DWORD code = (pointers && pointers->ExceptionRecord) ? pointers->ExceptionRecord->ExceptionCode : 0;
    void* addr = (pointers && pointers->ExceptionRecord) ? pointers->ExceptionRecord->ExceptionAddress : nullptr;

    // Resolve the faulting address to module+rva (like Tesmio's own filter) so a
    // plugin's fault points at the exact module and offset that faulted.
    char loc[200];
    loc[0] = 0;
    if (addr) {
        HMODULE hMod = nullptr;
        const bool haveMod = GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(addr), &hMod) != 0;
        if (haveMod && hMod) {
            wchar_t modPath[MAX_PATH]{};
            const DWORD got = GetModuleFileNameW(hMod, modPath, MAX_PATH);
            std::string mod = (got > 0) ? wideToUtf8(modPath) : std::string("<module>");
            const size_t slash = mod.find_last_of("\\/");
            const char* shortName = (slash == std::string::npos) ? mod.c_str() : mod.c_str() + slash + 1;
            std::snprintf(loc, sizeof(loc), " at %s+0x%llX (0x%p)", shortName,
                          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(addr) -
                                                          reinterpret_cast<uintptr_t>(hMod)),
                          addr);
        } else {
            std::snprintf(loc, sizeof(loc), " at 0x%p", addr);
        }
    }

    logger::logMessage(GRML_LOG_ERROR, "TesmioCompat",
                       "SEH fault inside '%s'%s (code=0x%08lX)",
                       what ? what : "unknown", loc, code);
    return EXCEPTION_EXECUTE_HANDLER;
}

// Resolves a Tesmio/RML iniName to a real file path.
// Resolution order:
//   1. Absolute iniName -> as-is.
//   2. Canonical per-plugin config `%LOCALAPPDATA%\GRML\configs\<id>.ini` when it
//      already exists (user-modified settings live here).
//   3. The mod's own default INI next to its DLL (seed source / read-only default).
//   4. Legacy base-dir / plugins-dir fallbacks (shared configs).
std::filesystem::path resolveIniPath(const char* iniName)
{
    if (!iniName || !*iniName) return {};
    std::filesystem::path p = utf8ToWide(iniName);
    if (p.is_absolute()) return p;

    // Strip a virtual `plugins\` prefix (other loaders' convention).
    std::wstring rel = p.wstring();
    if (rel.size() > 8 &&
        (rel[0] == L'p' || rel[0] == L'P') &&
        (rel[1] == L'l' || rel[1] == L'L') &&
        (rel[2] == L'u' || rel[2] == L'U') &&
        (rel[3] == L'g' || rel[3] == L'G') &&
        (rel[4] == L'i' || rel[4] == L'I') &&
        (rel[5] == L'n' || rel[5] == L'N') &&
        (rel[6] == L's' || rel[6] == L'S') &&
        (rel[7] == L'\\' || rel[7] == L'/')) {
        rel = rel.substr(8);
    }
    p = std::filesystem::path(rel);

    std::string activeId;
    std::filesystem::path dllDir;
    {
        std::lock_guard lock(g_compatMutex);
        activeId = g_activePluginId;
        const auto it = g_pluginDllDirs.find(activeId);
        if (it != g_pluginDllDirs.end()) dllDir = it->second;
    }

    // 2. Canonical user config (only when it exists).
    if (!activeId.empty() && !g_dataRoot.empty()) {
        const auto canonical = resolvePluginConfigPath(g_dataRoot, activeId);
        if (!canonical.empty() && std::filesystem::exists(canonical)) return canonical;
    }

    // 3. Mod's own default INI next to its DLL.
    if (!dllDir.empty()) {
        const auto cand = dllDir / p;
        if (std::filesystem::exists(cand)) return cand;
    }

    // 4. Legacy fallbacks.
    if (std::filesystem::exists(g_gameBaseDir / p)) return g_gameBaseDir / p;
    if (std::filesystem::exists(g_pluginsDir / p)) return g_pluginsDir / p;
    if (!dllDir.empty()) return dllDir / p;
    return g_pluginsDir / p.filename();
}

int tsmConfigInt(const char* iniName, const char* section, const char* key, int fallback)
{
    IniFile ini;
    if (!ini.loadFromFile(resolveIniPath(iniName))) return fallback;
    return ini.getInt(section ? section : "", key ? key : "", fallback);
}

int tsmConfigString(const char* iniName, const char* section, const char* key,
                    char* out, int outSize, const char* fallback)
{
    if (!out || outSize <= 0) return 0;
    IniFile ini;
    std::string val = fallback ? fallback : "";
    if (ini.loadFromFile(resolveIniPath(iniName))) {
        val = ini.getString(section ? section : "", key ? key : "", val);
    }
    std::snprintf(out, static_cast<size_t>(outSize), "%s", val.c_str());
    return static_cast<int>(std::strlen(out));
}

int tsmProvide(const char* service, unsigned version, const void* iface)
{
    if (!service || !iface) return 0;
    return rmlHostProvideService(nullptr, service, version, const_cast<void*>(iface));
}

const void* tsmConsume(const char* service, unsigned version)
{
    return rmlHostConsumeService(nullptr, service, version, nullptr);
}

TsmHost g_tsmHost{};

// Pure-SEH wrappers (no local C++ objects with destructors)
int sehRmlQuery(RmlQueryFn fn, RmlPluginDescriptor* desc, DWORD* outCode) noexcept
{
    __try {
        return fn(1u, desc);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return -1;
    }
}

int sehRmlLoad(RmlLoadFn fn, const RmlHostApi* host, DWORD* outCode) noexcept
{
    __try {
        return fn(host);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return -1;
    }
}

int sehTsmApiVer(TsmApiVerFn fn, DWORD* outCode) noexcept
{
    __try {
        return static_cast<int>(fn());
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return -1;
    }
}

int sehTsmInit(TsmInitFn fn, const TsmHost* host, TsmPluginInfo* info, DWORD* outCode) noexcept
{
    __try {
        return fn(host, info);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return -1;
    }
}

int sehTsmStart(TsmStartFn fn, DWORD* outCode) noexcept
{
    __try {
        return fn();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCode) *outCode = GetExceptionCode();
        return -1;
    }
}

} // namespace

void initialize(const std::filesystem::path& gameBaseDir,
                const std::filesystem::path& pluginsDir,
                const std::string& gameVersion,
                const std::string& gameSha256,
                uintptr_t resourceGetAddr,
                const std::filesystem::path& dataRoot)
{
    g_gameBaseDir     = gameBaseDir;
    g_pluginsDir      = pluginsDir;
    g_dataRoot        = dataRoot;
    g_gameVersion     = gameVersion;
    g_gameSha256      = gameSha256;
    g_resourceGetAddr = resourceGetAddr;
    g_baseDirUtf8     = wideToUtf8(gameBaseDir.wstring());
    g_pluginDirUtf8   = wideToUtf8(pluginsDir.wstring());
    // Tesmio's vfsRoot is the folder that *contains* `media_soviet` (baseDir\vfs),
    // and plugins write paths like `media_soviet\tesmio\...` relative to it. Report
    // the game directory (parent of `media_soviet`) so those writes land in the
    // real game folder instead of a doubled `media_soviet\media_soviet\...`.
    g_vfsRootUtf8     = wideToUtf8(gameBaseDir.wstring());

    const auto exeRange = []() {
        PeModuleInfo pe{};
        inspectLoadedPe(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)), pe);
        return pe;
    }();

    g_tsmHost                   = {};
    g_tsmHost.apiVersion        = 4u;
    g_tsmHost.structSize        = sizeof(TsmHost);
    g_tsmHost.exeModule         = GetModuleHandleW(nullptr);
    g_tsmHost.exeBase           = exeRange.base;
    g_tsmHost.exeSize           = exeRange.imageSize;
    g_tsmHost.engineModule      = GetModuleHandleW(L"C3DDLL64.dll");
    g_tsmHost.baseDir           = g_baseDirUtf8.c_str();
    g_tsmHost.pluginDir         = g_pluginDirUtf8.c_str();
    g_tsmHost.log               = &tsmLog;
    g_tsmHost.findIatSlot       = &tsmFindIatSlot;
    g_tsmHost.patchIat          = &tsmPatchIat;
    g_tsmHost.installInlineHook = &tsmInstallInlineHook;
    g_tsmHost.allocNear         = &tsmAllocNear;
    g_tsmHost.readablePtr       = &tsmReadablePtr;
    g_tsmHost.faultFilter       = &tsmFaultFilter;
    g_tsmHost.configInt         = &tsmConfigInt;
    g_tsmHost.configString      = &tsmConfigString;
    g_tsmHost.provide           = &tsmProvide;
    g_tsmHost.consume           = &tsmConsume;
    g_tsmHost.vfsRoot           = g_vfsRootUtf8.c_str();
}

void registerObservedSymbol(const std::string& symbolId, uintptr_t address)
{
    registerObservedSymbolImpl(symbolId, address);
}

void setPluginDllDir(const std::string& pluginId, const std::filesystem::path& dllDir)
{
    if (pluginId.empty()) return;
    std::lock_guard lock(g_compatMutex);
    g_pluginDllDirs[pluginId] = dllDir;
}

void rollbackPluginHooks(const std::string& pluginId)
{
    if (pluginId.empty()) return;
    std::lock_guard lock(g_compatMutex);

    // Manually-chained hooks first (they are the outer layers): restore the bytes
    // the previous hook wrote, so the chain stays intact for the plugins below.
    size_t rolledManual = 0;
    for (auto it = g_manualInlineHooks.begin(); it != g_manualInlineHooks.end();) {
        if (it->pluginId == pluginId) {
            DWORD oldProt = 0;
            if (VirtualProtect(it->target, it->length, PAGE_EXECUTE_READWRITE, &oldProt)) {
                std::memcpy(it->target, it->original, it->length);
                VirtualProtect(it->target, it->length, oldProt, &oldProt);
                FlushInstructionCache(GetCurrentProcess(), it->target, it->length);
            }
            it = g_manualInlineHooks.erase(it);
            ++rolledManual;
        } else {
            ++it;
        }
    }

    size_t rolledInline = 0;
    for (auto it = g_inlineHookTargets.begin(); it != g_inlineHookTargets.end();) {
        if (it->pluginId == pluginId) {
            MH_DisableHook(it->target);
            MH_RemoveHook(it->target);
            it = g_inlineHookTargets.erase(it);
            ++rolledInline;
        } else {
            ++it;
        }
    }

    size_t rolledIat = 0;
    for (auto it = g_iatHooks.begin(); it != g_iatHooks.end();) {
        if (it->pluginId == pluginId) {
            if (it->slot && *it->slot == it->detour) {
                DWORD oldProt = 0;
                if (VirtualProtect(it->slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                    *it->slot = it->original;
                    VirtualProtect(it->slot, sizeof(void*), oldProt, &oldProt);
                }
            }
            it = g_iatHooks.erase(it);
            ++rolledIat;
        } else {
            ++it;
        }
    }

    if (rolledManual > 0 || rolledInline > 0 || rolledIat > 0) {
        logger::logMessage(GRML_LOG_WARN, "TesmioCompat",
                           "Rolled back %zu chained + %zu inline + %zu IAT hook(s) for failed plugin '%s'",
                           rolledManual, rolledInline, rolledIat, pluginId.c_str());
    }
}

void shutdown()
{
    std::lock_guard lock(g_compatMutex);
    // Manually-chained hooks are the outer layers: restore them before the MinHook
    // hooks they wrap.
    for (auto it = g_manualInlineHooks.rbegin(); it != g_manualInlineHooks.rend(); ++it) {
        DWORD oldProt = 0;
        if (VirtualProtect(it->target, it->length, PAGE_EXECUTE_READWRITE, &oldProt)) {
            std::memcpy(it->target, it->original, it->length);
            VirtualProtect(it->target, it->length, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), it->target, it->length);
        }
    }
    g_manualInlineHooks.clear();
    for (auto it = g_inlineHookTargets.rbegin(); it != g_inlineHookTargets.rend(); ++it) {
        MH_DisableHook(it->target);
        MH_RemoveHook(it->target);
    }
    g_inlineHookTargets.clear();
    for (auto it = g_iatHooks.rbegin(); it != g_iatHooks.rend(); ++it) {
        if (it->slot && *it->slot == it->detour) {
            DWORD oldProt = 0;
            if (VirtualProtect(it->slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                *it->slot = it->original;
                VirtualProtect(it->slot, sizeof(void*), oldProt, &oldProt);
            }
        }
    }
    g_iatHooks.clear();
}

bool invokeRmlPlugin(HMODULE mod,
                     const std::string& pluginId,
                     std::string& ioName,
                     std::string& ioVersion,
                     std::string& ioAuthor,
                     std::string& outStatus)
{
    auto queryFn = reinterpret_cast<RmlQueryFn>(GetProcAddress(mod, "RmlPluginQuery"));
    auto loadFn  = reinterpret_cast<RmlLoadFn>(GetProcAddress(mod, "RmlPluginLoad"));
    if (!queryFn || !loadFn) {
        return false;
    }

    RmlPluginDescriptor desc{};
    desc.struct_size = sizeof(desc);
    DWORD exc = 0;
    const int qRes = sehRmlQuery(queryFn, &desc, &exc);
    if (qRes <= 0) {
        outStatus = (qRes < 0) ? "RmlPluginQuery exception" : "RmlPluginQuery declined";
        return false;
    }
    if (desc.name && *desc.name) ioName = desc.name;
    if (desc.version && *desc.version) ioVersion = desc.version;
    if (desc.author && *desc.author) ioAuthor = desc.author;

    static std::vector<std::unique_ptr<RmlPluginCtx>> s_contexts;
    auto ctx = std::make_unique<RmlPluginCtx>();
    std::snprintf(ctx->pluginId, sizeof(ctx->pluginId), "%s", pluginId.c_str());

    RmlHostApi host{};
    host.struct_size         = sizeof(RmlHostApi);
    host.api_version         = 1u;
    host.plugin_context      = ctx.get();
    host.log                 = &rmlHostLog;
    host.get_game_info       = &rmlHostGetGameInfo;
    host.get_symbol          = &rmlHostGetSymbol;
    host.get_symbol_count    = &rmlHostGetSymbolCount;
    host.get_symbol_by_index = &rmlHostGetSymbolByIndex;
    host.provide_service     = &rmlHostProvideService;
    host.consume_service     = &rmlHostConsumeService;
    s_contexts.push_back(std::move(ctx));

    exc = 0;
    const int lRes = sehRmlLoad(loadFn, &host, &exc);
    if (lRes <= 0) {
        outStatus = (lRes < 0) ? "RmlPluginLoad SEH exception" : "RmlPluginLoad failed";
        return false;
    }
    outStatus = "Loaded (RML v1)";
    return true;
}

bool invokeTesmioInit(HMODULE mod,
                      const std::string& pluginId,
                      std::string& ioName,
                      std::string& ioVersion,
                      std::string& outStatus)
{
    auto apiVerFn = reinterpret_cast<TsmApiVerFn>(GetProcAddress(mod, "TsmPluginApiVersion"));
    auto initFn   = reinterpret_cast<TsmInitFn>(GetProcAddress(mod, "TsmPluginInit"));
    if (!initFn) return false;

    if (apiVerFn) {
        DWORD exc = 0;
        const int ver = sehTsmApiVer(apiVerFn, &exc);
        if (ver < 3 || ver > 4) {
            outStatus = "Unsupported Tesmio API version";
            return false;
        }
    }

    TsmPluginInfo info{};
    DWORD exc = 0;
    {
        std::lock_guard lock(g_compatMutex);
        g_activePluginId = pluginId;
    }
    const int rc = sehTsmInit(initFn, &g_tsmHost, &info, &exc);
    {
        std::lock_guard lock(g_compatMutex);
        g_activePluginId.clear();
    }
    if (rc != 0) {
        outStatus = "TsmPluginInit failed";
        logger::logMessage(GRML_LOG_WARN, "TesmioCompat", "%s TsmPluginInit returned %d (exc=0x%08lX)",
                           pluginId.c_str(), rc, exc);
        return false;
    }
    if (info.name && *info.name) ioName = info.name;
    if (info.version && *info.version) ioVersion = info.version;
    outStatus = "Loaded (Tesmio v4)";
    return true;
}

bool invokeTesmioStart(HMODULE mod,
                       const std::string& pluginId,
                       std::string& outStatus)
{
    auto startFn = reinterpret_cast<TsmStartFn>(GetProcAddress(mod, "TsmPluginStart"));
    if (!startFn) return true;
    DWORD exc = 0;
    {
        std::lock_guard lock(g_compatMutex);
        g_activePluginId = pluginId;
    }
    const int rc = sehTsmStart(startFn, &exc);
    {
        std::lock_guard lock(g_compatMutex);
        g_activePluginId.clear();
    }
    if (rc != 0) {
        outStatus = "TsmPluginStart failed";
        logger::logMessage(GRML_LOG_WARN, "TesmioCompat", "%s TsmPluginStart returned %d (exc=0x%08lX)",
                           pluginId.c_str(), rc, exc);
        return false;
    }
    return true;
}

} // namespace grml::compat
