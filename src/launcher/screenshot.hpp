#pragma once
// ============================================================================
// screenshot.hpp — Capture the running game window to a PNG (OBS-style)
// ============================================================================
// Used by the agent-testing MCP tools so an agent can visually verify what the
// game (and GRML's ImGui overlays) is showing. The launcher captures the game's
// top-level window externally — no cooperation from the game/runtime is needed —
// so it can be called as often as required.
#include <filesystem>
#include <string>
#include <windows.h>

namespace grml::launcher {

struct ScreenshotResult {
    bool                     ok{false};
    std::string              message;
    std::filesystem::path    path;
    int                      width{0};
    int                      height{0};
    bool                     lookedBlack{false};
};

// Capture the largest visible top-level window owned by `pid` into
// `screenshotsDir` as a timestamped PNG. Returns ok=false with a message on
// failure (e.g. the game is not running / no window found).
ScreenshotResult captureGameWindow(DWORD pid, const std::filesystem::path& screenshotsDir);

// Post the GRML overlay toggle hotkey to the game window (best-effort). Used so
// an agent can open the F9 hub before taking a screenshot. Returns true when a
// window was found and the key was posted.
bool toggleGameOverlay(DWORD pid);

} // namespace grml::launcher