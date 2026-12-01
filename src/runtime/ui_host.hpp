#pragma once
// ============================================================================
// ui_host.hpp — Internal ImGui/DX11 services shared by core GRML UI modules
// ============================================================================
// Implemented by overlay_hub.cpp. This keeps the loading screen independent of
// the F9 hub's internal state while still sharing the same fonts, card styling
// and DX11 render target.
struct ImFont;

namespace grml::overlay::ui {

ImFont* fontBody() noexcept;
ImFont* fontBold() noexcept;
ImFont* fontMono() noexcept;

// Launcher-matched card container (same look as the F9 Mod Settings hub).
// height <= 0 auto-resizes to content; a positive height fixes the card size and
// lets its contents scroll inside it.
bool beginPanelCard(const char* id, const char* title = nullptr, float height = 0.f);
void endPanelCard();

// Submits the current ImGui frame through the host's DX11 render target.
void submitFrame();

// Client-space cursor position inside the game window.
bool cursorClientPos(int& x, int& y) noexcept;

// Main-menu / in-game state derived from the direct-save scan targets.
bool mainMenuReady() noexcept;
bool inGameActive() noexcept;

} // namespace grml::overlay::ui
