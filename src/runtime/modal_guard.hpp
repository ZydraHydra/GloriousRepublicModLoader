#pragma once
// ============================================================================
// modal_guard.hpp — Suppress modal popups during plugin loading
// ============================================================================
// A misbehaving mod can pop a modal MessageBox/DialogBox from its init/start
// callback, which blocks the loader's bootstrap thread forever (the game window
// shows an alert and nothing progresses). This guard temporarily hooks the
// user32 modal-dialog entry points for the duration of the plugin load phase,
// logs the suppressed text, and returns a default result so the mod's callback
// continues instead of hanging. Hooks are removed again once loading finishes.
namespace grml::modal_guard {

// Install the suppression hooks. Idempotent; returns true when at least the core
// MessageBox hooks are active. Safe to call when already installed.
bool install();

// Remove the suppression hooks and restore the original behaviour. Idempotent.
void remove();

// Whether the suppression is currently active.
bool active();

} // namespace grml::modal_guard