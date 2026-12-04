# GRML Plugin SDK (`include/grml_api.h`, ABI v2)

Mods integrate with GRML by exporting one optional pure-C entrypoint:

```c
#include "grml_api.h"

GRML_EXPORT void GRML_CALL GrmlPluginInit(const GrmlHostApi* host)
{
    if (!host || host->struct_size < sizeof(GrmlHostApi)) return;
    /* Register AOB scans, hooks, save events, hotkeys, or Mod Settings tabs */
}
```

Mods compiled with `/MT` can continue exporting `RmlPluginQuery` / `RmlPluginLoad` or `TsmPluginInit` alongside `GrmlPluginInit` for full backwards compatibility with legacy loaders.

---

## Host Capabilities (`GrmlHostApi`)

- **`RegisterPatternScan(pattern, &out_addr)`:** Enqueues a wildcarded `.text` signature (`"48 8B 05 ?? ?? ?? ?? 84 C0"`) into GRML's single-pass startup scanner.
- **`RegisterPostScanCallback(cb, user_data)`:** Invoked after the plugin-phase `.text` scan completes so mods can install hooks using resolved addresses.
- **Pre-menu plugin stage:** GRML installs its own hooks, direct-save targets, and intro patch before loading any plugin. `GrmlPluginInit` runs on the first core-ready `Present` frame, before the main menu is used.
- **`RegisterSaveEvents(on_load, on_unload, user_data)` / `RegisterSaveWriteEvent(on_write, user_data)`:** Subscribes to GRML's centralized `CreateFileW` save tracker without installing duplicate OS file hooks.
- **`Log(level, plugin_id, fmt, ...)`:** Writes to GRML's unified `grml.log` and in-game log viewer.
- **`GetGameInfo(&info)`:** Returns `SOVIET64.exe` image base/size, PE `TimeDateStamp`, version string, SHA-256, and GRML version.
- **`GetPluginConfigPath(plugin_id, default_ini_path, out_buf, cap)` *(v2)*:** Resolves `%LOCALAPPDATA%\GRML\configs\<plugin_id>.ini` (update-safe across Workshop updates) and seeds it from `default_ini_path` if missing. This is the canonical, user-editable config location; GRML also transparently redirects a mod's own settings INI (read + write) to this path at the file-API layer, so RML/Tesmio/raw-DLL mods that open `plugins\<name>.ini` or their own `<name>.ini` are redirected without code changes. Game config and save files (`media_soviet\...`) are never redirected. Every write to `configs\<id>.ini` first snapshots the previous version to `configs\backups\<id>\<YYYY-MM-DD_HH-MM-SS>.ini`, rotating to `max_save_backups` (default 3) per config.
- **`RegisterService(name, version, ptr)` / `GetService(name, version)` *(v2)*:** Inter-mod service registry.
- **`ResolveNamedOffset(section_name, &out_value)` *(v2)*:** Resolves a declarative section from `grml_offsets.ini` (e.g. `"in_game_flag"`, `"evaluate_dist_task"`), returning `1` on `OK`/`CACHED` and `0` on `MISSING`. Guaranteed ready inside `GrmlPostScanFn`.
- **`hooks` (`GrmlHookApi*`) *(v2)*:** Centralized `MinHook` engine (`CreateHook`, `CreateApiHook`, `EnableHook`, `DisableHook`, `RemoveHook`) with per-plugin rollback on failure or shutdown. `CreateHook` and `CreateApiHook` auto-enable the hook immediately (on both pristine targets and chained hooks); `EnableHook` is only needed after `DisableHook` (and is a safe no-op if already enabled).
- **`wrsr` (`GrmlWrsrApi*`) *(v2)*:** Shared WRSR helpers (`IsInGame`, `ResolveRipTarget`, `GetSymbol`, `GetOffsets` -> `GrmlWrsrOffsets`, `GetTextSection`) backed by `grml_offsets.ini`.

---

## UI, Windows & Hotkeys (`GrmlUiApi`)

- **`RegisterTab(plugin_id, title, render_cb, user_data)`:** Registers an SEH-sandboxed tab in the in-game Mod Settings dialog (`F9` or rebound key) using GRML's internal ImGui context (`Checkbox`, `SliderFloat`, `SliderInt`, `InputFloat`, `InputInt`, `InputText`, `Combo`, `BeginTable`/`EndTable`/`TableNextRow`/`TableNextColumn`/`TableSetupColumn`/`TableHeadersRow`, `PushItemWidth`/`PopItemWidth`, `Indent`/`Unindent`, `Button`, `Text`, `TextColored`, `Separator`, `SameLine`, `BeginDisabled`/`EndDisabled`, `SetItemTooltip`).
- **`RegisterDeclarativeIniTab(&desc)`:** Zero-ImGui-code declarative `.ini` tab bound directly to live POD pointers and a UTF-8 `.ini` file.
- **`RegisterWindow(plugin_id, window_id, title, default_vk, render_cb, user_data)` *(v2)*:** Registers an SEH-sandboxed standalone hotkeyed ImGui window (with `SetWindowVisible` / `IsWindowVisible`) inside GRML's single DX11 `Present` loop.
- **`RegisterHotkey(plugin_id, action_id, label, default_vk, on_trigger, user_data)` *(v2)*:** Centralized hotkey registration with automatic conflict detection against GRML and other mods.
- **`ReportHookTiming(plugin_id, hook_name, calls, elapsed_ms)`:** Publishes per-frame hook cost to the in-game telemetry table.

---

## Manifest Format (`<Mod>.grml.json` or `<Mod>.rml.json`)

```json
{
  "id": "author.my_mod",
  "name": "My Mod",
  "version": "1.0.0",
  "author": "Author",
  "description": "Short summary shown in the GRML Launcher.",
  "dll": "MyMod.dll",
  "previewImage": "preview.png",
  "defaultPriority": 1000,
  "supportedGameVersions": ["1.2.0.9"],
  "dependencies": [],
  "loadAfter": [],
  "loadBefore": [],
  "conflictsWith": [],
  "required_offsets": ["border_customs_tick"],
  "optional_offsets": ["calendar_clock"]
}
```

### Pre-Init Offset Gate & Compatibility Checks
- **`required_offsets`:** Named sections in `grml_offsets.ini` that the mod strictly requires. Both the UI Launcher (pre-flight on-disk PE scan) and `grml_runtime.dll` (Pre-Init Offset Gate before `LoadLibraryW` / `DllMain` / `GrmlPluginInit`) check these entries. If any required offset is `MISSING`, the runtime skips loading the mod cleanly and emits an `AOB_MISSING` error to `grml_session.json`.
- **`optional_offsets`:** Named sections used for secondary features that degrade gracefully if missing (`Degraded` badge in the UI Launcher; the mod still loads).
- Legacy `*.rml.json` manifests (and `*.grml.json` manifests omitting both fields) remain 100% supported.

### Load Order (`defaultPriority`, dependencies & user order)
- **`defaultPriority` (manifest):** Baseline load priority (default `1000`, lower loads first). Used as the topological-sort tie-break when the user has not chosen a custom order.
- **User load order (`grml.ini [load_order]`):** The launcher writes `plugin.id = <rank>` (0 = loads first) when you reorder the **Plugins** list. Both the launcher and `grml_runtime.dll` read this via `resolveLoadOrder(..., userRank)`, so the in-game load order matches the launcher. A mod absent from `[load_order]` falls back to `defaultPriority`.
- **Constraints always win:** `dependencies`, `loadAfter`, `loadBefore`, and `conflictsWith` are hard edges that override user ranks, so a custom order can never break dependency resolution or enable conflicting plugins. Use **Reset Order** in the launcher to clear the section.
