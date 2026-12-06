# Changelog

## Glorious Republic Mod Loader (GRML) v2.2.0

### Save Inspector, Statistics & SteamCMD
- **Save statistics dashboards & charts (`src/launcher/ui/lib/views/SaveInspectorView.svelte`, `src/launcher/ui/lib/components/charts/*`, `src/launcher/http_server.cpp`):** Saves now parse bounded `stats.ini` data into historical, current, and per-city samples and expose them through four inspector tabs — **Overview**, **Economy**, **Population**, and **Workshop**. Overview shows headline cards (population, loan balance, happiness, higher education, unemployment, tourism); Economy adds loan-balance/interest and tourism-spend line charts plus top import/export bar charts; Population adds a population trend, education/electricity/household donuts, and births/deaths/immigration bars. Added reusable `LineChart`, `BarChart`, `DonutChart`, `Sparkline`, and a virtualized, searchable Workshop list.
- **SteamCMD batch downloads (`src/launcher/http_server.cpp`, `src/launcher/main.cpp`, `src/launcher/ui/lib/stores/app.svelte.ts`, `SettingsView.svelte`, `config/grml.ini`):** Detect and configure SteamCMD, then batch-download missing Workshop items with a live progress bar, per-item results, byte/elapsed counters, and optional "enable in Media VFS" toggle. Added save-map Workshop reference detection, downloaded-item cleanup, launcher logging, and localized inspector/settings UI.
- **Batch Workshop open/subscribe (`src/launcher/ui/lib/views/SaveInspectorView.svelte`):** One-click **open or subscribe to all missing Workshop items** with staggered launches and confirmation for large batches; `steam://install/` URLs are now allowed through the launcher.
- **Zipped saves outside gameplay (`src/launcher/main.cpp`):** Zipped-save events now proceed regardless of in-game state, and the game is no longer marked previously-active when invoking load callbacks.

### Game Assets / Media VFS
- **Background asset scanning (`src/launcher/http_server.cpp`, `OverridesView.svelte`):** Media VFS indexing moved off the launcher state request; cached scan status is exposed via `/api/vfs` and the Game Assets view polls until the index is ready, preserving populated results during rebuilds and tolerating transient state-fetch failures.
- **Nested & bare-root pack discovery (`src/common/vfs*`, `src/launcher/*`):** Media/override directories and ZIP archives are discovered at any depth in local and Workshop packs, including bare-root packs that mirror `media_soviet` without a wrapper (guarded by known media folders + strong game-specific signals to avoid misclassifying generic content).
- **Streamed ZIP extraction (`src/common/vfs*`):** ZIP media is read from the central directory and extracted entry-by-entry on demand instead of loading whole archives into memory, so large Workshop ZIPs extract reliably.
- **Deduplication & origin tracking (`src/common/vfs*`, `OverridesView.svelte`):** Duplicate relative paths within a pack keep the first occurrence; each file's original path is preserved so duplicate VFS keys are managed independently, with first-wins effective mapping and per-origin enablement persisted (legacy key-based allowlists still honored).
- **Case-insensitive allowlist matching (`src/common/vfs*`):** Original file paths are lowercased before per-file allowlist checks so entries match regardless of filename casing.
- **Documented asset override layouts (`docs/ASSET_OVERRIDES.md`):** New guide to every recognized Media VFS pack layout, setup, priority, and troubleshooting, linked from the README and the modder docs site.

### Playlists & Load Order
- **Per-playlist mod load order (`grml_playlists.json`, `PlaylistsView.svelte`, `http_server.cpp`, `mcp_server.cpp`):** Playlists persist their own `loadOrder`, restore it on apply (Solo and MCP `apply_playlist`), and merge active playlist orders by priority. Added playlist reordering (`▲`/`▼`), snapshot updates, stale load-order cleanup, and an **Order Active** badge.
- **Deterministic recompute (`src/launcher/main.cpp`, `PlaylistsView.svelte`):** Load order is rebuilt from the surviving active playlists after reorder, toggle, bulk apply, or delete; uncovered mods stay unranked, the current order is preserved when none are active, and Solo order filters to enabled mods.

### Hook Telemetry & Profiling
- **Tiered hook telemetry & profiling controls (`src/runtime/hook_manager.cpp`, `SettingsView.svelte`, in-game overlay, `include/grml_api.h`):** Added QPC/TSC-based hook and frame telemetry with spike-triggered auto-capture, optional always-on profiling, and detour call counting. Profiling controls are exposed in launcher Settings and the in-game overlay; legacy timing reports are preserved.
- **Throttled telemetry UI (`src/launcher/ui/lib/views/*`, `config/grml.ini`):** Formatted telemetry rows are cached and the display refreshes every 500 ms by default (`[telemetry] ui_refresh_ms`), with a **Freeze** toggle while collection continues each frame.
- **Thread suspension during runtime patches (`src/runtime/*`):** An RAII thread-suspension guard wraps live code and IAT patches to prevent concurrent execution during writes; a loading overlay is shown until plugins are ready when the full loading screen is disabled.

### Offsets & Signatures
- **Crime & justice offsets (`config/grml_offsets.ini`):** Added verified `1.2.0.9` signatures for the game operator, notification vector insertion, and the world notification vector offset.
- **C3D WAV parse guard (`src/runtime/*`, `config/grml_offsets.ini`):** Installed an optional `C3DDLL64` `ReadMMIO` guard for 16-byte non-PCM format chunks, added `1.2.0.9` crime and vehicle offset signatures, and registered the unhandled-exception filter earlier during bootstrap.

### Launcher Navigation, Dev Settings & Session Refresh
- **Grouped navigation & always-visible dev settings (`src/launcher/ui/routes/+page.svelte`, `app.css`, `app.svelte.ts`, `SettingsView.svelte`):** Sidebar organized into collapsible **Library** (Plugins, Playlists, Game Assets, Save Inspector) and **System** (Offsets & Signatures, Diagnostics & Logs, External Mod UI Guide) groups with activity indicators and game-detection status; **Mods → Plugins** and **Asset Overrides → Game Assets** renamed; the developer section is always shown with a safety disclaimer.
- **Session-change refresh (`src/launcher/http_server.cpp`, `DiagnosticsView.svelte`, `ModInspector.svelte`):** The session timestamp is surfaced in Diagnostics and process/session transitions refresh mod configuration, logs, and saves; reloading mod data updates the inspector without resetting its selected tab.

### Documentation & Tooling
- **Development screenshots (`scripts/capture_screenshots.ts`, `docs/screenshots/`):** Refreshed launcher screenshots for the grouped navigation and new Save Inspector / Settings sections.
- **Save Inspector docs (`docs/SAVE_INSPECTOR.md`):** Expanded for statistics dashboards, SteamCMD batch downloads, and zipped-save detection.

## Glorious Republic Mod Loader (GRML) v2.1.2.1

### Developer Settings
- **`show_dev_settings` removed (`grml.ini`, `main.cpp`, `plugin_supervisor.cpp`, `app.svelte.ts`, `SettingsView.svelte`):** the developer section in Settings is now always visible — too few users could find the options behind the flag. The `GRML_DEV=1` environment hint is still accepted but no longer needed. `dev_mode` and the per-path `dev_*_enabled` switches are unchanged.
- **Developer-area disclaimer:** the Settings developer section now opens with an amber warning that these options bypass the normal launch path, can stop the game from starting, can make existing saves appear to be gone, and that hook profiling costs frame time.

### Launcher Navigation
- **Grouped, collapsible sidebar (`src/launcher/ui/routes/+page.svelte`, `app.css`, `app.svelte.ts`):** The flat nav is now two groups — **Library** (Plugins, Playlists, Game Assets, Save Inspector) and **System** (Offsets & Signatures, Diagnostics & Logs, External Mod UI Guide) — with persisted collapse state (`localStorage` `grml.nav.collapsed`). Switching to a view always expands its group; Settings stays pinned in the footer. Plugins is the only nav item that still carries a live counter (`8/28`); the offsets health pill was dropped because the Offsets page already reports per-category status.
- **Naming pass for game assets:** "Mods" → **Plugins** and "Asset Overrides" → **Game Assets** across the launcher, docs and screenshot tooling, so DLL plugins and `media_soviet\` content no longer share the word "mods".
- **Sidebar activity dots:** **Playlists** and **Game Assets** carry a small gold dot when something is actually in effect — a playlist whose mods are all enabled (same rule as the row's `N/N active` badge), and at least one enabled asset pack while VFS redirection is on. The dot's tooltip carries the count, so the sidebar keeps exactly one numeric badge (`8/28`).
- **Topbar status pill:** the WRSR version pill now carries a status dot (green when the game is detected, pulsing amber while detecting) and the update badge sits next to it, ahead of Continue/Launch.

### Playlists & Load Order
- **Per-playlist mod load order (`grml_playlists.json`, `PlaylistsView.svelte`, `http_server.cpp`, `mcp_server.cpp`):** Snapshotting or updating a playlist now captures the current enabled mod load order (`loadOrder`), displays `#1`, `#2`, ... order numbers in the expanded mod list, and restores `[load_order]` in `grml.ini` on **Solo** and MCP `apply_playlist`.
- **Deterministic playlist priority & `Order Active` badge:** Playlists can be reordered with `▲` / `▼` controls (`action: "reorder"` in `POST /api/playlists`); toggling, bulk-applying, reordering or deleting playlists recomputes `[load_order]` from the playlists that remain active, top-to-bottom (`#1` wins on overlapping mods). Mods not covered by an active playlist keep their manifest default order, and when no playlist is active the existing order is left untouched. An **Order Active** badge marks the playlists whose order is currently in effect.
- **Playlist delete is metadata-only (`src/launcher/ui/lib/views/PlaylistsView.svelte`):** deleting a playlist only removes its record from `grml_playlists.json`. It never edits `[plugins]` or another playlist's `enabledIds` / `loadOrder`, so mods shared with lists you keep stay enabled; the load order is then recomputed from the surviving active playlists.
- **Clean `[load_order]` replacement (`src/launcher/main.cpp`):** `saveConfigFromJson()` now clears `[load_order]` before writing a new `loadOrder` array so stale ranks from previous playlists or removed mods do not linger.

### Documentation & Steam Workshop
- **Linux / Steam (Proton) launch instructions (`README.md`, `website/`, `steamcmd/workshop_item.vdf`):** Documented the Steam Launch Options command (`WINEDLLOVERRIDES="grml_runtime=n,b" ...`) for running GRML under Proton on Linux, with credit to [Chimera](https://steamcommunity.com/profiles/76561198081622776).

## Glorious Republic Mod Loader (GRML) v2.1.2

### Plugin Hook API & Runtime Defaults
- **Auto-enabling `CreateHook` / `CreateApiHook` (`src/runtime/hook_manager.cpp`, `include/grml_api.h`, `docs/PLUGIN_SDK.md`):** Both `GrmlHookApi::CreateHook` and `GrmlHookApi::CreateApiHook` now immediately enable hooks on the non-chained `MH_CreateHook` path (matching chained hooks via `tryChainHook`), with `EnableHook` remaining idempotent (`MH_ERROR_ENABLED` returns `1`).
- **Pre-menu loading screen enabled by default (`src/runtime/plugin_supervisor.cpp`, `src/launcher/ui/lib/stores/app.svelte.ts`):** `loading_screen` now defaults to enabled (`1`) unless explicitly disabled in `grml.ini`.

### Offsets, Docs & Workshop Automation
- **Building & field offsets (`config/grml_offsets.ini`):** Added `bld_max_workers_off` and `field_building_type` offsets for `1.2.0.9`.
- **VitePress documentation site & Workshop mod scanner (`website/`, `.github/workflows/`):** Added the VitePress docs site (with `dev-build.json` metadata on Pages) and Workshop GRML mod review/tiering automation.

## Glorious Republic Mod Loader (GRML) v2.1.1.1

### Offsets & Workshop Metadata
- **Tourism USD ledger offset (`config/grml_offsets.ini`):** Added an optional `1.2.0.9` Economy signature for the spending-by-western-tourists USD ledger, resolved via RIP-relative addressing.
- **GitHub offset harvesting tooling (`scripts/harvest_github_offsets.py`, `config/grml_offsets.ini`, `docs/OFFSET_CATALOG.md`):** Added tooling to discover and scan public WRSR mod repositories for offset/AOB candidates, verify findings against local game binaries, and catalog newly discovered offsets.
- **Workshop category (`steamcmd/workshop_item.vdf`):** Added the `Script` tag to the Steam Workshop item metadata.

## Glorious Republic Mod Loader (GRML) v2.1.1

### Inline Hook Chaining
- **Retarget chaining (`src/common/jump_decode.hpp`, `hook_manager.cpp`, `tesmio_bridge.cpp`):** Multiple plugins hooking the same engine function (`E9 rel32`, `FF 25 disp32`, `EB rel8` + `E9`, `mov rax/r11 + jmp/push+ret`) now chain cleanly by retargeting the existing jump destination without clobbering stolen prologues, with full rollback and relay/slot cleanup on disable or removal.

### Runtime VFS, Config Registry & Launcher Fixes
- **Zero-alloc VFS & config redirection:** Added lock-free/zero-allocation config key normalization (`normalizeConfigKeyInto`), transparent `ConfigRegistry::lookup`, manifest-aware INI path resolution, and VFS directory index tracking (`isDirectory`).
- **Launch guard `fetch` binding fix:** Fixed `runGuardedLaunch` invoking `fetch` with `deps` as `this` (preventing `Illegal invocation` errors in WebView2) and added regression coverage in `tests/launch_lock.test.mjs`.

### Workshop Titles in the UI
- **Steam Workshop item names as mod titles:** The launcher Mods list, Mod Inspector, load-order tooltips and playlist chips, plus the in-game F9 *Loaded Mods* table and auto-generated settings tab labels, now display the Workshop item title (`$ITEM_NAME` from the item's `workshopconfig.ini`) instead of the DLL filename. Multi-DLL Workshop items read `Title · mod name` (the mod's own manifest name, or the DLL stem for manifestless mods) so rows stay distinguishable, and non-Workshop plugins keep their current labels. Display-only: mod ids, DLL/INI paths, `grml.ini` keys, INI resolution and the legacy RML/Tesmio init arguments are unchanged.
- **Long mod titles scroll on hover:** In the launcher Mods list, a title that does not fit now slides at a constant speed while its row is hovered or selected, then returns to the plain ellipsis. Labels that fit never move, and `prefers-reduced-motion: reduce` turns the animation off (the full text stays available via the tooltip).

## Glorious Republic Mod Loader (GRML) v2.1.0

### Custom Mod Load Order (Launcher)
- **User-defined load order:** Reorder plugins directly in the launcher's **Mods** list with per-row ↑/↓ controls; the order persists to `grml.ini` `[load_order]` (plugin id → integer rank) and is honored by both the launcher and `grml_runtime.dll` at load time.
- **Constraint-aware resolution:** User order is a soft priority. Topological constraints (`dependencies` / `loadAfter` / `loadBefore`) and `conflictsWith` always take precedence, so reordering can never break dependency resolution. Rows whose resolved position differs from the chosen one are flagged with a ⚠ tooltip.
- **Reset & safety:** A **Reset Order** action clears `[load_order]` and restores manifest `defaultPriority` ordering. Reordering is paused while a search/filter is active to avoid ambiguity. New mods without a rank sort after ranked ones.

### Offsets & Signatures Page
- **Dedicated "Offsets & Signatures" launcher page (`OffsetsView.svelte`):** Displays all 6 offset categories (`core`, `simulation`, `rendering`, `input`, `audio`, `ui`) with per-row `OK` / `CACHED` / `MISSING` status badges, aligned fixed-width columns, latest verified game build badge, and a `+N` hover popover listing all older verified builds.
- **Multi-version AOB patterns in `config/grml_offsets.ini`:** Each offset entry now carries separate `pattern_1_1_1_7`, `pattern_1_2_0_8`, and `pattern_1_2_0_9` variants so the runtime can resolve the correct byte sequence without manual edits on game updates.
- **`scripts/harvest_anchors.py`:** New tool that scrapes a live `SOVIET64.exe` binary for unique anchor byte-sequences to seed new AOB pattern entries.
- **`scripts/gen_sig.py` extensions:** `--category` flag to target a specific offset group, `--required` / `--strict` flags to gate launch on offset availability, automatic `grml_offsets.ini` write-back.
- **Pre-flight mod compatibility gate:** Launcher cross-checks each mod's `required_offsets` / `optional_offsets` manifest keys before launch and classifies the mod as `Ready`, `Degraded`, `Needs Offset Update`, or `Legacy`; offers one-click temporary disable for affected mods.
- **`docs/OFFSET_CATALOG.md`:** New full catalog doc listing all 31 declared offsets across the 6 categories with descriptions, ABI fields, and version coverage.
- **21 locale files updated** with `nav.offsets` translation key for the new nav tab.

### Automatic Savegame Backups
- **Pre-launch savegame backup & rotation:** Automatically copies `media_soviet\save` (or `dev_save_path` when enabled) before launching WRSR into per-game-version folders (`<backupRoot>\<gameVersion>\save_backup_YYYY-MM-DD_HH-MM-SS\`) so switching WRSR versions never overwrites backups.
- **Progress modal (`/api/backup-progress`):** Displays a live progress bar, file/byte counters, and current file status while backing up saves prior to launch.
- **Configurable retention & destination:** Added `auto_backup_saves = 1`, `max_save_backups = 3`, and `save_backup_path` (defaults to `%LOCALAPPDATA%\GRML\save_backups`) to `grml.ini` and **Loader Settings**.

### Launcher Fixes
- **Full reload on game executable change:** Changing `SOVIET64.exe` in Settings now reloads mods, VFS overrides, offsets, playlists, and Save Inspector entries together (`reloadForGameExe()`).
- **Mod Inspector tab switching:** Fixed switching back from **Raw INI** to **Settings** in `ModInspector.svelte` by replacing `$bindable` mutations on uninitialized `fieldValues` keys with explicit value/event bindings, wrapping the Raw INI view in a single root container, and keying `Select` options by index + value.

## Glorious Republic Mod Loader (GRML) v2.0.0

### Highlights & Architecture
- **Modernized CMake + C++20 (`/MT`) Build:** Standardized native targets (`grml_common`, `grml_injector.exe`, `grml_runtime.dll`) with GitHub Actions Windows x64 release packaging ([.github/workflows/ci-release.yml](.github/workflows/ci-release.yml)).
- **Native Win32 + WebView2 Launcher (`src/launcher/` + `src/launcher/ui/`):** Replaced the legacy Go/Win32 UI with a self-contained `SUBSYSTEM:WINDOWS` Microsoft Edge WebView2 host embedding the SvelteKit 5 SPA and an in-process HTTP API, plus GitHub Release update checking.
- **Canonical Pure-C SDK v2 (`include/grml_api.h`):** Introduced `GrmlPluginInit`, `GrmlHostApi` (single-pass `.text` AOB scanner, centralized `CreateFileW` save events, unified ring-buffer logging, `%LOCALAPPDATA%\GRML\configs\` path helper, `RegisterService`/`GetService`), `GrmlHookApi` (centralized `MinHook` engine with per-plugin rollback), `GrmlWrsrApi` + `GrmlWrsrOffsets` (shared `IsInGame`, RIP-relative helpers, symbols, and profile-resolved offsets), and `GrmlUiApi` (ImGui widgets/tables, `RegisterDeclarativeIniTab`, standalone `RegisterWindow`, centralized `RegisterHotkey` conflict detection, and `ReportHookTiming` telemetry).
- **100% Backwards Compatibility:** Discovers `*.grml.json`, legacy `*.rml.json`, and manifestless DLLs while preserving v1 `struct_size` compatibility, RML API v1, TesmioLoader API v3/v4, and `Local\WRSR_ModOverlay_<PID>` docking.

### Asset Overrides, UI & Reliability
- **Integrated Asset Overrides (Media VFS):** Built-in `media_soviet\` / `override\` folder and `.zip` VFS redirection (`grml_vfs.ini`), pre-launch **Asset Overrides** priority/conflict manager in the launcher, and read-only active override stats in-game.
- **Universal Declarative UI & Auto INI Scanner:** Added `<Mod>.ui.yaml`, `<Mod>.ui.json`, and `"settingsUi"` support plus an automatic `.ini` scanner & UI builder that infers controls, Title Case labels, ranges, and comment tooltips while preserving existing `.ini` comments on save.
- **Safety & Diagnostics:** Added opt-in default (`enabled=0`) for newly discovered mods/packs, SEH-guarded plugin loading with per-plugin hook rollback and unload on startup failure, SEH-sandboxed in-game tabs/windows, `CrashGuard` unhandled-exception blame logging, main-menu `GRML <ver> [<hotkey>]` status tag, and launch-driven Crash Attribution in the launcher.

---

## Republic Mod Loader v1.0.1 (Upstream)

### Workshop and playlists
- Raised the enabled Workshop-item capacity from **4,096 to 40,000** across playlist/configuration handling and runtime-plan generation.

### Launcher
- `RepublicModLoader.exe` can be copied outside the RML Workshop folder and locate its runtime files from Workshop item `3787969749` across Steam's configured library folders.
- Preserves Steam client session environment while preventing non-Steam shortcut App/Game/Overlay IDs from leaking into WRSR.

### Build
- Clang/clang-cl native-runtime builds disable builtin CRT substitution.

## Republic Mod Loader v1.0.0 (Upstream)

- Initial public release: standalone Windows x64 launcher and native runtime for *Workers & Resources: Soviet Republic*, RML API 1, and Tesmio API 3/4 compatibility host.
