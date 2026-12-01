#pragma once
// ============================================================================
// overlay_hub.hpp — GRML F9 Mod Settings Dialog, Telemetry & Sandboxed Tabs
// ============================================================================
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "grml_api.h"
#include "common/ui_schema.hpp"
#include "runtime/loading_screen.hpp"

namespace grml::overlay {

struct LoadedModSummary {
    std::string id;
    std::string name;
    std::string version;
    std::string author;
    std::string loaderApi;
    std::filesystem::path dllPath;
    uint32_t    loadOrder{0};
    bool        loaded{false};
    bool        failed{false};
    std::string status;
};

struct DirectSaveLoadTargets {
    const volatile uint8_t* menuActivePtr{nullptr};
    uint8_t*                mainMenuObj{nullptr};
    uint32_t                uiStateOff{0x5074};
    void*                   loadSaveHeaderFn{nullptr};
    volatile uint8_t*       loadRequestedPtr{nullptr};
    volatile uint8_t*       newGameFlagPtr{nullptr};
};

void setInGameFlagPtr(const volatile uint8_t* ptr) noexcept;
void setDirectSaveLoadTargets(const DirectSaveLoadTargets& targets,
                              const std::filesystem::path& gameDir,
                              const std::filesystem::path& saveRootOverride = {});
bool isSaveLoadActive() noexcept;

// The built-in pre-menu loading screen lives in runtime/loading_screen.cpp and
// is declared in runtime/loading_screen.hpp.

// The plugin worker blocks here until the first core-ready Present frame.
void notifyPreMenuStage() noexcept;
void waitForPreMenuStage();
void signalLoadingShutdown() noexcept;
void setPluginsDirectory(const std::filesystem::path& pluginsDir);
void setDataRoot(const std::filesystem::path& dataRoot);
void publishLoadedMods(std::vector<LoadedModSummary> mods);
bool hasRegisteredTabForPlugin(const std::string& pluginId);
int32_t registerExternalUiSchemaTab(const std::string& pluginId,
                                    const std::string& fallbackTitle,
                                    const std::filesystem::path& dllPath,
                                    const std::filesystem::path& manifestPath,
                                    const UiSchema& schema);

bool install(uint16_t toggleVk = 0x78 /* VK_F9 */);
void shutdown();

const GrmlUiApi* uiApi() noexcept;

} // namespace grml::overlay
