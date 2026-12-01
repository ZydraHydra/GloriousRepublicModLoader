#pragma once
// ============================================================================
// save_events.hpp — Centralized CreateFileW save lifecycle hook for GRML
// ============================================================================
// Hooks KERNELBASE!CreateFileW (with KERNEL32 fallback) once on behalf of all
// plugins so individual mods do not install redundant CreateFileW detours.
// Fast-path follows HOOKING_AND_PERFORMANCE_RULES.md: zero heap allocations
// and zero locks for non-save file opens.
// ============================================================================
#include "common/offset_resolver.hpp"
#include "grml_api.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace grml::save_events {

struct AobMissingError {
    std::string              pluginId;
    std::string              pluginName;
    std::vector<std::string> missingOffsets;
};

struct SessionDiagnosticsSnapshot {
    bool     hasData{false};
    std::string gameVersion;
    uint32_t    peTimestamp{0};
    uint32_t    peSizeOfImage{0};
    uint32_t    peEntryPoint{0};
    uint64_t    offsetsFnv1a64{0};
    std::vector<grml::offsets::ResolvedOffsetEntry> offsets;
    std::vector<AobMissingError> aobMissingErrors;
};

bool install(const std::filesystem::path& loaderDir = {});
void shutdown();

void registerLoadUnload(GrmlSaveEventFn onLoad, GrmlSaveEventFn onUnload, void* userData);
void registerWrite(GrmlSaveEventFn onWrite, void* userData);
void publishOffsetDiagnostics(SessionDiagnosticsSnapshot snapshot);

// Called by overlay_hub / runtime when in-game flag transitions 1 -> 0 (Main Menu)
void notifyInGameState(bool inGame);

// One-shot Direct-to-Save auto-load API (lock-free fast-exit check for Present hook)
bool hasPendingAutoLoad() noexcept;
std::wstring consumePendingAutoLoad();
std::wstring peekPendingAutoLoad();

// Set while GRML is executing the direct load sequence. Zip save callbacks are
// gated on this as well as the in-game flag so menu header scans stay quiet.
void setSaveLoadInProgress(bool inProgress) noexcept;
bool isSaveLoadInProgress() noexcept;

} // namespace grml::save_events
