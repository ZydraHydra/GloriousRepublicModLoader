#pragma once
// ============================================================================
// loading_screen.hpp — Built-in pre-menu loading screen (core GRML UI)
// ============================================================================
// This is intentionally separate from the F9 Mod Settings hub: it is rendered
// by the DX11 Present hook while the game is still booting, before the main
// menu exists, and it is not a plugin tab.
#include <cstddef>
#include <string>

namespace grml::overlay {

enum class LoadingPhase {
    Booting = 0,
    CoreReady = 1,
    LoadingPlugins = 2,
    Ready = 3
};

struct LoadingModEntry {
    std::string name;
    std::string version;
    std::string author;
    std::string loaderApi;
    std::string status;
    bool        failed{false};
};

// ── Configuration & progress feed ────────────────────────────────────────────
void setLoadingScreenConfig(bool enabled,
                            int minDisplayMs,
                            bool showDetails,
                            bool holdMenu);
void setLoadingScreenGameVersion(const std::string& gameVersion);
void setLoadingScreenSaveTarget(const std::wstring& saveName);
void setCoreReady(bool ready) noexcept;
void setPluginsReady(bool ready) noexcept;
bool isCoreReady() noexcept;
bool isPluginsReady() noexcept;
void setLoadingPhase(LoadingPhase phase) noexcept;
void setLoadingProgress(std::size_t current,
                        std::size_t total,
                        const std::string& currentName);
void beginLoadingMods(std::size_t total);
void finishLoadingMod(const std::string& name,
                      const std::string& version,
                      const std::string& author,
                      const std::string& loaderApi,
                      const std::string& status,
                      bool failed);

// ── Rendering & input ────────────────────────────────────────────────────────
// Called by the Present hook whenever the F9 hub itself is not drawing.
void renderLoadingScreen();
bool isLoadingScreenActive() noexcept;
// Hands the screen over to the game (direct-save load started). Latches the
// loading screen closed for the rest of the session unless hold-open is active.
void dismissLoadingScreenForSaveLoad() noexcept;
// Returns true when the click was consumed (close button or outside the panel).
// Only consumes clicks while the screen is held open in the main menu.
bool handleLoadingScreenClick(int clientX, int clientY) noexcept;

} // namespace grml::overlay
