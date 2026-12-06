# GRML Alpha Release & Marketing Kit

Ready-to-use announcements, release notes, and publishing checklists for **Glorious Republic Mod Loader (GRML)**.

---

## 1. Steam Workshop Publishing Checklist

1. **Test staging locally (dry-run):**
   ```powershell
   .\scripts\publish_workshop.ps1 -DryRun
   ```
2. **First-time Workshop creation (creates a new Workshop ID and saves it to `steamcmd/workshop.json`):**
   - Copy `.env.example` to `.env.local` and set `STEAMCMD_EXE` and `STEAM_USERNAME`.
   - Run:
     ```powershell
     .\scripts\publish_workshop.ps1 -Visibility 2
     ```
   - Commit the updated `steamcmd/workshop.json` (`publishedFileId`) to `main`.
3. **Automated CI Releases (GitHub Actions):**
   - Add repository secrets in **Settings → Secrets and variables → Actions**:
     - `STEAM_USERNAME`
     - `STEAM_CONFIG_VDF` (base64-encoded SteamCMD `config/config.vdf` with cached Steam Guard token) **or** `STEAM_PASSWORD`
   - Push a tag like `git tag v2.1.0-alpha.1 && git push origin v2.1.0-alpha.1` (or trigger **Build, Release & Steam Workshop Publish** via `workflow_dispatch`).
   - Once verified on Steam Workshop, switch visibility from `2` (Hidden) to `0` (Public) and upload gallery screenshots from `docs/screenshots/` (including `01_mods.png`, `04_save_inspector_overview.png`, `07_settings_launcher.png`, `08_offsets.png`, and `09_ingame_overlay.jpg`) on the Workshop item page.

---

## 2. GitHub Release Notes (`v2.2.0`)

```markdown
## Glorious Republic Mod Loader (GRML) v2.2.0

> **Alpha Release Notice:** GRML is in public Alpha. Back up your saves in `media_soviet\save\` before testing and report any bugs or broken signatures via [GitHub Issues](https://github.com/ZydraHydra/GloriousRepublicModLoader/issues).

### Highlights
- **Save Inspector Statistics & SteamCMD:** Four inspector tabs (**Overview**, **Economy**, **Population**, **Workshop**) with headline cards, population/loan/tourism line charts, import/export bars, and education/electricity/household donuts parsed from each save's `stats.ini` — plus one-click batch **open/subscribe** and optional **SteamCMD batch download** of missing Workshop items with live progress.
- **Game Assets (Media VFS) Overhaul:** Background indexing, streamed ZIP extraction for large Workshop archives, nested and bare-root pack discovery, per-origin file enablement, deduplication, and case-insensitive allowlist matching.
- **Playlists & Load Order:** Per-playlist mod load order with reordering, snapshot updates, an **Order Active** badge, and deterministic recompute from the active playlists.
- **Hook Telemetry & Profiling:** QPC/TSC-based per-hook and frame timing (`Calls/Frame` + `ms/Frame`), spike-triggered auto-capture, optional always-on profiling, and a throttled, freezable telemetry display.
- **Grouped Navigation & Dev Settings:** Collapsible **Library** / **System** sidebar groups, activity indicators, Plugins/Game Assets renaming, and an always-visible developer section with a safety disclaimer.
- **Offsets:** Verified `1.2.0.9` crime & justice signatures and a C3D WAV parse guard.
- **100% Backwards Compatible:** `*.grml.json`, legacy `*.rml.json`, manifestless DLLs, RML API v1, TesmioLoader API v3/v4, and `Local\WRSR_ModOverlay_<PID>` docking.

### Quick Start
1. Download `GRML-v2.2.0-win64.zip` below and extract all 3 files (`GloriousRepublicModLoader.exe`, `grml_runtime.dll`, `grml_offsets.ini`).
2. Run `GloriousRepublicModLoader.exe`.
3. Enable plugins and click **▶ Launch WRSR** (press `F9` in-game for Mod Settings).
```

---

## 3. Mod Author Pitch (GitHub & Steam Workshop)

```markdown
Building native C++ DLL mods for WRSR? **GRML** gives you a single-header pure-C ABI (`include/grml_api.h`) while keeping your mod compatible with legacy loaders:
- **Zero ImGui/MinHook boilerplate:** Register settings tabs, tables, and hotkeys directly via `GrmlUiApi` and `GrmlHookApi` (with automatic SEH sandboxing and hook rollback on fault).
- **Declarative UI (`*.ui.yaml` / `*.ui.json`):** Define sliders, toggles, dropdowns, and tooltips once — rendered identically in both the launcher and in-game `F9`.
- **Shared Multi-Version Offsets (`grml_offsets.ini`):** Declare `required_offsets` / `optional_offsets` in your manifest instead of shipping duplicate AOB scanners in every DLL. *(This "declare once, no per-patch edits" benefit applies to GRML-API mods; RML v1 / Tesmio v3/v4 mods ship their own addresses and stay loadable but not patch-proof.)*
```
