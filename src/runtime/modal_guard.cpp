#include "runtime/modal_guard.hpp"
#include "runtime/ring_logger.hpp"
#include "common/ini_util.hpp"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <string>
#include <vector>

namespace grml::modal_guard {

namespace {

std::atomic<bool> g_active{false};
std::atomic<int>  g_suppressed{0};

// ── Original entry points ────────────────────────────────────────────────────
using FnMessageBoxW             = int     (WINAPI*)(HWND, LPCWSTR, LPCWSTR, UINT);
using FnMessageBoxA             = int     (WINAPI*)(HWND, LPCSTR,  LPCSTR,  UINT);
using FnMessageBoxExW           = int     (WINAPI*)(HWND, LPCWSTR, LPCWSTR, UINT, WORD);
using FnMessageBoxExA           = int     (WINAPI*)(HWND, LPCSTR,  LPCSTR,  UINT, WORD);
using FnDialogBoxParamW         = INT_PTR (WINAPI*)(HINSTANCE, LPCWSTR, HWND, DLGPROC, LPARAM);
using FnDialogBoxParamA         = INT_PTR (WINAPI*)(HINSTANCE, LPCSTR,  HWND, DLGPROC, LPARAM);
using FnDialogBoxIndirectParamW = INT_PTR (WINAPI*)(HINSTANCE, LPCDLGTEMPLATEW, HWND, DLGPROC, LPARAM);
using FnDialogBoxIndirectParamA = INT_PTR (WINAPI*)(HINSTANCE, LPCDLGTEMPLATEA, HWND, DLGPROC, LPARAM);

FnMessageBoxW             g_msgW             = nullptr;
FnMessageBoxA             g_msgA             = nullptr;
FnMessageBoxExW           g_msgExW           = nullptr;
FnMessageBoxExA           g_msgExA           = nullptr;
FnDialogBoxParamW         g_dlgW             = nullptr;
FnDialogBoxParamA         g_dsgA             = nullptr;
FnDialogBoxIndirectParamW g_dlgIndW           = nullptr;
FnDialogBoxIndirectParamA g_dlgIndA           = nullptr;

std::vector<void*> g_targets;

void logWide(const char* api, LPCWSTR text, LPCWSTR cap)
{
    const std::string t = text ? wideToUtf8(text) : std::string{};
    const std::string c = cap  ? wideToUtf8(cap)  : std::string{};
    logger::logMessage(GRML_LOG_WARN, "ModalGuard",
                       "%s suppressed (caption=\"%s\" text=\"%s\") - auto-dismissed",
                       api, c.c_str(), t.c_str());
    g_suppressed.fetch_add(1, std::memory_order_relaxed);
}

void logAnsi(const char* api, LPCSTR text, LPCSTR cap)
{
    logger::logMessage(GRML_LOG_WARN, "ModalGuard",
                       "%s suppressed (caption=\"%s\" text=\"%s\") - auto-dismissed",
                       api, cap ? cap : "", text ? text : "");
    g_suppressed.fetch_add(1, std::memory_order_relaxed);
}

// ── Detours: log and return a benign default so the caller keeps going ───────
int WINAPI hkMessageBoxW(HWND, LPCWSTR t, LPCWSTR c, UINT)
{
    logWide("MessageBoxW", t, c);
    return IDOK;
}
int WINAPI hkMessageBoxA(HWND, LPCSTR t, LPCSTR c, UINT)
{
    logAnsi("MessageBoxA", t, c);
    return IDOK;
}
int WINAPI hkMessageBoxExW(HWND, LPCWSTR t, LPCWSTR c, UINT, WORD)
{
    logWide("MessageBoxExW", t, c);
    return IDOK;
}
int WINAPI hkMessageBoxExA(HWND, LPCSTR t, LPCSTR c, UINT, WORD)
{
    logAnsi("MessageBoxExA", t, c);
    return IDOK;
}
INT_PTR WINAPI hkDialogBoxParamW(HINSTANCE, LPCWSTR t, HWND, DLGPROC, LPARAM)
{
    logWide("DialogBoxParamW", t, nullptr);
    return IDOK;
}
INT_PTR WINAPI hkDialogBoxParamA(HINSTANCE, LPCSTR t, HWND, DLGPROC, LPARAM)
{
    logAnsi("DialogBoxParamA", t, nullptr);
    return IDOK;
}
INT_PTR WINAPI hkDialogBoxIndirectParamW(HINSTANCE, LPCDLGTEMPLATEW, HWND, DLGPROC, LPARAM)
{
    logger::logMessage(GRML_LOG_WARN, "ModalGuard",
                       "DialogBoxIndirectParamW suppressed - auto-dismissed");
    g_suppressed.fetch_add(1, std::memory_order_relaxed);
    return IDOK;
}
INT_PTR WINAPI hkDialogBoxIndirectParamA(HINSTANCE, LPCDLGTEMPLATEA, HWND, DLGPROC, LPARAM)
{
    logger::logMessage(GRML_LOG_WARN, "ModalGuard",
                       "DialogBoxIndirectParamA suppressed - auto-dismissed");
    g_suppressed.fetch_add(1, std::memory_order_relaxed);
    return IDOK;
}

} // namespace

bool install()
{
    if (g_active.load(std::memory_order_acquire)) return true;

    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        logger::logMessage(GRML_LOG_ERROR, "ModalGuard",
                           "MH_Initialize failed (%d) - popup suppression unavailable",
                           static_cast<int>(init));
        return false;
    }

    g_suppressed.store(0, std::memory_order_relaxed);
    g_targets.clear();

    auto hook = [&](const char* name, void* detour, void** orig) {
        void*  target = nullptr;
        const MH_STATUS st =
            MH_CreateHookApiEx(L"user32.dll", name, detour, orig, &target);
        if (st != MH_OK || !target) {
            logger::logMessage(GRML_LOG_WARN, "ModalGuard",
                               "MH_CreateHookApiEx(%s) failed (%d)", name,
                               static_cast<int>(st));
            return;
        }
        if (MH_EnableHook(target) != MH_OK) {
            logger::logMessage(GRML_LOG_WARN, "ModalGuard",
                               "MH_EnableHook(%s) failed", name);
            MH_RemoveHook(target);
            return;
        }
        g_targets.push_back(target);
    };

    hook("MessageBoxW",             reinterpret_cast<void*>(&hkMessageBoxW),             reinterpret_cast<void**>(&g_msgW));
    hook("MessageBoxA",             reinterpret_cast<void*>(&hkMessageBoxA),             reinterpret_cast<void**>(&g_msgA));
    hook("MessageBoxExW",           reinterpret_cast<void*>(&hkMessageBoxExW),           reinterpret_cast<void**>(&g_msgExW));
    hook("MessageBoxExA",           reinterpret_cast<void*>(&hkMessageBoxExA),           reinterpret_cast<void**>(&g_msgExA));
    hook("DialogBoxParamW",         reinterpret_cast<void*>(&hkDialogBoxParamW),         reinterpret_cast<void**>(&g_dlgW));
    hook("DialogBoxParamA",         reinterpret_cast<void*>(&hkDialogBoxParamA),         reinterpret_cast<void**>(&g_dsgA));
    hook("DialogBoxIndirectParamW", reinterpret_cast<void*>(&hkDialogBoxIndirectParamW), reinterpret_cast<void**>(&g_dlgIndW));
    hook("DialogBoxIndirectParamA", reinterpret_cast<void*>(&hkDialogBoxIndirectParamA), reinterpret_cast<void**>(&g_dlgIndA));

    g_active.store(!g_targets.empty(), std::memory_order_release);
    if (g_active.load(std::memory_order_acquire)) {
        logger::logMessage(GRML_LOG_INFO, "ModalGuard",
                           "Popup suppression installed (%zu modal hooks)", g_targets.size());
    } else {
        logger::logMessage(GRML_LOG_ERROR, "ModalGuard",
                           "Popup suppression unavailable (no hooks installed)");
    }
    return g_active.load(std::memory_order_acquire);
}

void remove()
{
    if (!g_active.exchange(false, std::memory_order_acq_rel)) return;

    for (void* t : g_targets) {
        MH_DisableHook(t);
        MH_RemoveHook(t);
    }
    g_targets.clear();

    // Keep originals for a potential re-install, but make sure a fresh install
    // re-resolves them (MH_CreateHookApiEx overwrites these anyway).
    logger::logMessage(GRML_LOG_INFO, "ModalGuard",
                       "Popup suppression removed (%d popup(s) suppressed)",
                       g_suppressed.load(std::memory_order_relaxed));
}

bool active()
{
    return g_active.load(std::memory_order_acquire);
}

} // namespace grml::modal_guard