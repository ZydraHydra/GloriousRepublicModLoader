#include "runtime/hook_manager.hpp"
#include "runtime/hook_telemetry.hpp"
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
    // Chained hook (target was already hooked): only the previous hook's entry
    // jump was retargeted, so `chainPatch` holds exactly what to put back.
    bool               manual{false};
    grml::jump::Patch  chainPatch;
    void*              detour{nullptr};   // needed to re-apply the retarget on re-enable
    bool               disabled{false};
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
    {
        std::lock_guard lock(g_hookMutex);
        void* prevDetour = nullptr;
        if (!grml::jump::decodeHookJump(static_cast<const unsigned char*>(target), 16, &prevDetour))
            return 0;
        if (!grml::jump::executablePtr(prevDetour)) return -1;
        if (prevDetour == detour) return -1;   // already the top of the chain

        // Retarget the existing entry jump instead of overwriting the prologue: the
        // previous hook's trampoline resumes into `target + stolen`, which is often
        // shorter than an absolute jump, so clobbering it would crash.
        grml::jump::Patch patch;
        if (!grml::jump::retargetHookJump(target, detour, &patch, 16)) return -1;

        *outOriginal = prevDetour;   // calling it runs the previous plugin, then the real function
        ManagedHook h;
        h.pluginId   = pluginId ? pluginId : "unknown";
        h.hookName   = hookName ? hookName : "unnamed";
        h.target     = target;
        h.manual     = true;
        h.chainPatch = patch;
        h.detour     = detour;
        g_managedHooks.push_back(std::move(h));
    }
    logger::logMessage(GRML_LOG_INFO, "HookMgr",
                       "[%s] Chained hook '%s' @ 0x%p onto an existing hook",
                       pluginId ? pluginId : "?", hookName ? hookName : "?", target);
    return 1;
}

int32_t createAndEnableHook(
    const char* pluginId,
    const char* hookName,
    const char* procName,
    void*       target,
    void*       detour,
    void**      outOriginal)
{
    const int32_t chained = tryChainHook(pluginId, hookName, target, detour, outOriginal);
    if (chained != 0) return chained > 0 ? 1 : 0;

    const char* const pId   = pluginId ? pluginId : "?";
    const char* const hName = hookName ? hookName : "?";

    {
        std::lock_guard lock(g_hookMutex);
        if (hasTargetLocked(target)) {
            if (procName) {
                logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                                   "[%s] API hook '%s' (%s) refused: target 0x%p already owned (unrecognized modification)",
                                   pId, hName, procName, target);
            } else {
                logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                                   "[%s] Hook '%s' refused: target 0x%p already owned (unrecognized modification)",
                                   pId, hName, target);
            }
            return 0;
        }
    }

    const MH_STATUS createSt = MH_CreateHook(target, detour, outOriginal);
    if (createSt != MH_OK) {
        if (procName) {
            logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                               "[%s] MH_CreateHook('%s', %s) failed (%d)",
                               pId, hName, procName, static_cast<int>(createSt));
        } else {
            logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                               "[%s] MH_CreateHook('%s', 0x%p) failed (%d)",
                               pId, hName, target, static_cast<int>(createSt));
        }
        return 0;
    }

    const MH_STATUS enableSt = MH_EnableHook(target);
    if (enableSt != MH_OK) {
        MH_RemoveHook(target);
        if (procName) {
            logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                               "[%s] MH_EnableHook('%s', %s) failed (%d)",
                               pId, hName, procName, static_cast<int>(enableSt));
        } else {
            logger::logMessage(GRML_LOG_ERROR, "HookMgr",
                               "[%s] MH_EnableHook('%s', 0x%p) failed (%d)",
                               pId, hName, target, static_cast<int>(enableSt));
        }
        return 0;
    }

    recordHook(pluginId, hookName, target);
    if (procName) {
        logger::logMessage(GRML_LOG_INFO, "HookMgr",
                           "[%s] Created and enabled API hook '%s' (%s) @ 0x%p",
                           pId, hName, procName, target);
    } else {
        logger::logMessage(GRML_LOG_INFO, "HookMgr",
                           "[%s] Created and enabled hook '%s' @ 0x%p",
                           pId, hName, target);
    }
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
    if (grml::telemetry::HookTelemetryRegistry::IsForceEnabled()) {
        detour = grml::telemetry::HookTelemetryRegistry::Get().WrapDetourCallCount(pluginId, hookName, detour);
    }
    return createAndEnableHook(pluginId, hookName, nullptr, target, detour, outOriginal);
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

    if (grml::telemetry::HookTelemetryRegistry::IsForceEnabled()) {
        detour = grml::telemetry::HookTelemetryRegistry::Get().WrapDetourCallCount(
            pluginId, hookName ? hookName : procName, detour);
    }
    return createAndEnableHook(pluginId, hookName, procName, target, detour, outOriginal);
}

int32_t GRML_CALL apiEnableHook(void* target)
{
    if (!target) return 0;

    // Chained hook (walk LIFO from top of chain): already active right after
    // create_hook, or re-apply the retarget that DisableHook undid.
    {
        std::lock_guard lock(g_hookMutex);
        for (auto it = g_managedHooks.rbegin(); it != g_managedHooks.rend(); ++it) {
            if (!it->manual || it->target != target) continue;
            if (!it->disabled) return 1;
            grml::jump::Patch patch;
            if (!grml::jump::retargetHookJump(target, it->detour, &patch, 16)) return 0;
            it->chainPatch = patch;
            it->disabled   = false;
            logger::logMessage(GRML_LOG_INFO, "HookMgr",
                               "[%s] Re-enabled chained hook '%s' @ 0x%p",
                               it->pluginId.c_str(), it->hookName.c_str(), target);
            return 1;
        }
    }
    const MH_STATUS st = MH_EnableHook(target);
    return (st == MH_OK || st == MH_ERROR_ENABLED) ? 1 : 0;
}

int32_t GRML_CALL apiDisableHook(void* target)
{
    if (!target) return 0;

    // Chained hook (walk LIFO): put the previous link back so the topmost
    // active chained detour is bypassed.
    {
        std::lock_guard lock(g_hookMutex);
        for (auto it = g_managedHooks.rbegin(); it != g_managedHooks.rend(); ++it) {
            if (!it->manual || it->target != target || it->disabled) continue;
            grml::jump::restorePatch(it->chainPatch);
            it->disabled = true;
            logger::logMessage(GRML_LOG_INFO, "HookMgr",
                               "[%s] Disabled chained hook '%s' @ 0x%p",
                               it->pluginId.c_str(), it->hookName.c_str(), target);
            return 1;
        }
    }
    return (MH_DisableHook(target) == MH_OK) ? 1 : 0;
}

int32_t GRML_CALL apiRemoveHook(void* target)
{
    if (!target) return 0;

    // Chained hook (walk LIFO): undo the topmost retarget, otherwise the entry
    // jump would keep pointing at a detour the plugin is about to tear down.
    {
        std::lock_guard lock(g_hookMutex);
        for (auto rit = g_managedHooks.rbegin(); rit != g_managedHooks.rend(); ++rit) {
            if (!rit->manual || rit->target != target) continue;
            if (!rit->disabled) grml::jump::restorePatch(rit->chainPatch);
            logger::logMessage(GRML_LOG_WARN, "HookMgr",
                               "[%s] Removed chained hook '%s' @ 0x%p",
                               rit->pluginId.c_str(), rit->hookName.c_str(), target);
            g_managedHooks.erase(std::next(rit).base());
            return 1;
        }
    }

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
            if (!it->disabled) grml::jump::restorePatch(it->chainPatch);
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
            if (!it->disabled) grml::jump::restorePatch(it->chainPatch);
        } else {
            MH_DisableHook(it->target);
            MH_RemoveHook(it->target);
        }
    }
}

} // namespace grml::hooks
