#include "runtime/hook_manager.hpp"
#include "runtime/ring_logger.hpp"
#include "common/jump_decode.hpp"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>

namespace grml::hooks {

namespace {

struct ManagedHook {
    std::string pluginId;
    std::string hookName;
    void*       target{nullptr};
    bool        core{false};
    // Manually-chained hook (target was already hooked): `original` holds the 14
    // bytes we overwrote so rollback can restore the previous link.
    bool        manual{false};
    unsigned char original[14]{};
};

std::mutex               g_hookMutex;
std::vector<ManagedHook> g_managedHooks;

void ensureMinHookInitialized() noexcept
{
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        logger::logMessage(GRML_LOG_ERROR, "HookMgr", "MH_Initialize failed (%d)", static_cast<int>(st));
    }
}

void recordHook(const char* pluginId, const char* hookName, void* target, bool core = false)
{
    std::lock_guard lock(g_hookMutex);
    g_managedHooks.push_back({
        pluginId ? pluginId : "unknown",
        hookName ? hookName : "unnamed",
        target,
        core
    });
}

bool hasTargetLocked(void* target) noexcept
{
    for (const auto& h : g_managedHooks) {
        if (h.target == target) return true;
    }
    return false;
}

// Attempts to chain a new detour onto an already-hooked target. Returns:
//   1  chained successfully
//   0  target is not a recognised hook (caller should fall through to MinHook)
//  -1  recognised hook but the chain patch failed (caller should fail the request)
int32_t tryChainHook(const char* pluginId, const char* hookName,
                     void* target, void* detour, void** outOriginal)
{
    void* prevDetour = nullptr;
    if (!grml::jump::decodeHookJump(static_cast<const unsigned char*>(target), 14, &prevDetour))
        return 0;
    if (!grml::jump::executablePtr(prevDetour)) return -1;

    void* tramp = grml::jump::buildChainTrampoline(prevDetour);
    if (!tramp) return -1;

    unsigned char original[14];
    std::memcpy(original, target, sizeof original);
    if (!grml::jump::writeAbsJump(target, detour, sizeof original)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return -1;
    }

    *outOriginal = tramp;
    {
        std::lock_guard lock(g_hookMutex);
        ManagedHook h;
        h.pluginId = pluginId ? pluginId : "unknown";
        h.hookName = hookName ? hookName : "unnamed";
        h.target   = target;
        h.manual   = true;
        std::memcpy(h.original, original, sizeof original);
        g_managedHooks.push_back(std::move(h));
    }
    logger::logMessage(GRML_LOG_INFO, "HookMgr",
                       "[%s] Chained hook '%s' @ 0x%p onto an existing hook",
                       pluginId ? pluginId : "?", hookName ? hookName : "?", target);
    return 1;
}

int32_t GRML_CALL apiCreateHook(
    const char* pluginId,
    const char* hookName,
    void*       target,
    void*       detour,
    void**      outOriginal)
{
    if (!target || !detour || !outOriginal) return 0;
    ensureMinHookInitialized();

    const int32_t chained = tryChainHook(pluginId, hookName, target, detour, outOriginal);
    if (chained != 0) return chained > 0 ? 1 : 0;

    {
        std::lock_guard lock(g_hookMutex);
        if (hasTargetLocked(target)) {
            logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                               "[%s] Hook '%s' refused: target 0x%p already owned (unrecognized modification)",
                               pluginId ? pluginId : "?", hookName ? hookName : "?", target);
            return 0;
        }
    }

    const MH_STATUS st = MH_CreateHook(target, detour, outOriginal);
    if (st != MH_OK) {
        logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                           "[%s] MH_CreateHook('%s', 0x%p) failed (%d)",
                           pluginId ? pluginId : "?", hookName ? hookName : "?",
                           target, static_cast<int>(st));
        return 0;
    }

    recordHook(pluginId, hookName, target);
    logger::logMessage(GRML_LOG_INFO, "HookMgr",
                       "[%s] Created hook '%s' @ 0x%p",
                       pluginId ? pluginId : "?", hookName ? hookName : "?", target);
    return 1;
}

int32_t GRML_CALL apiCreateApiHook(
    const char*    pluginId,
    const char*    hookName,
    const wchar_t* moduleName,
    const char*    procName,
    void*          detour,
    void**         outOriginal)
{
    if (!moduleName || !procName || !detour || !outOriginal) return 0;
    ensureMinHookInitialized();

    HMODULE mod = GetModuleHandleW(moduleName);
    if (!mod) mod = LoadLibraryW(moduleName);
    if (!mod) {
        logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                           "[%s] API hook '%s' (%s) failed: module not found",
                           pluginId ? pluginId : "?", hookName ? hookName : "?", procName);
        return 0;
    }
    void* target = reinterpret_cast<void*>(GetProcAddress(mod, procName));
    if (!target) {
        logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                           "[%s] API hook '%s' (%s) failed: procedure not found",
                           pluginId ? pluginId : "?", hookName ? hookName : "?", procName);
        return 0;
    }

    const int32_t chained = tryChainHook(pluginId, hookName, target, detour, outOriginal);
    if (chained != 0) return chained > 0 ? 1 : 0;

    {
        std::lock_guard lock(g_hookMutex);
        if (hasTargetLocked(target)) {
            logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                               "[%s] API hook '%s' (%s) refused: target 0x%p already owned (unrecognized modification)",
                               pluginId ? pluginId : "?", hookName ? hookName : "?",
                               procName, target);
            return 0;
        }
    }

    const MH_STATUS st = MH_CreateHook(target, detour, outOriginal);
    if (st != MH_OK) {
        logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                           "[%s] MH_CreateHook('%s', %s) failed (%d)",
                           pluginId ? pluginId : "?", hookName ? hookName : "?",
                           procName, static_cast<int>(st));
        return 0;
    }

    recordHook(pluginId, hookName, target);
    logger::logMessage(GRML_LOG_INFO, "HookMgr",
                       "[%s] Created API hook '%s' (%s) @ 0x%p",
                       pluginId ? pluginId : "?", hookName ? hookName : "?", procName, target);
    return 1;
}

int32_t GRML_CALL apiEnableHook(void* target)
{
    if (!target) return 0;
    return (MH_EnableHook(target) == MH_OK) ? 1 : 0;
}

int32_t GRML_CALL apiDisableHook(void* target)
{
    if (!target) return 0;
    return (MH_DisableHook(target) == MH_OK) ? 1 : 0;
}

int32_t GRML_CALL apiRemoveHook(void* target)
{
    if (!target) return 0;
    MH_DisableHook(target);
    const MH_STATUS st = MH_RemoveHook(target);
    {
        std::lock_guard lock(g_hookMutex);
        std::erase_if(g_managedHooks, [target](const ManagedHook& h) { return h.target == target; });
    }
    return (st == MH_OK) ? 1 : 0;
}

const GrmlHookApi g_hookApi = {
    GRML_API_VERSION,
    sizeof(GrmlHookApi),
    &apiCreateHook,
    &apiCreateApiHook,
    &apiEnableHook,
    &apiDisableHook,
    &apiRemoveHook,
};

} // namespace

void registerCoreHook(const char* hookName, void* target)
{
    if (!target) return;
    std::lock_guard lock(g_hookMutex);
    if (hasTargetLocked(target)) return;
    g_managedHooks.push_back({"grml.core", hookName ? hookName : "core", target, true});
}

const GrmlHookApi* hookApi() noexcept
{
    return &g_hookApi;
}

void rollbackPluginHooks(const std::string& pluginId)
{
    std::vector<ManagedHook> mine;
    {
        std::lock_guard lock(g_hookMutex);
        for (auto it = g_managedHooks.begin(); it != g_managedHooks.end();) {
            if (it->pluginId == pluginId) {
                mine.push_back(*it);
                it = g_managedHooks.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto it = mine.rbegin(); it != mine.rend(); ++it) {
        if (it->manual) {
            DWORD prot = 0;
            if (VirtualProtect(it->target, 14, PAGE_EXECUTE_READWRITE, &prot)) {
                std::memcpy(it->target, it->original, 14);
                VirtualProtect(it->target, 14, prot, &prot);
                FlushInstructionCache(GetCurrentProcess(), it->target, 14);
            }
        } else {
            MH_DisableHook(it->target);
            MH_RemoveHook(it->target);
        }
        logger::logMessage(GRML_LOG_WARN, "HookMgr",
                           "Rolled back hook '%s' for '%s'",
                           it->hookName.c_str(), pluginId.c_str());
    }
}

void shutdown()
{
    std::vector<ManagedHook> all;
    {
        std::lock_guard lock(g_hookMutex);
        all = std::move(g_managedHooks);
        g_managedHooks.clear();
    }
    for (auto it = all.rbegin(); it != all.rend(); ++it) {
        if (it->manual) {
            DWORD prot = 0;
            if (VirtualProtect(it->target, 14, PAGE_EXECUTE_READWRITE, &prot)) {
                std::memcpy(it->target, it->original, 14);
                VirtualProtect(it->target, 14, prot, &prot);
                FlushInstructionCache(GetCurrentProcess(), it->target, 14);
            }
        } else {
            MH_DisableHook(it->target);
            MH_RemoveHook(it->target);
        }
    }
}

} // namespace grml::hooks
