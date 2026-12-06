<div align="center">
  <img src="src/launcher/ui/static/logo.png" width="112" alt="GRML Logo" />
  <h1>Glorious Republic Mod Loader (GRML)</h1>
  <p>
    <strong>Version 2.2.0</strong> — A fast, lightweight mod loader, <code>F9</code> in-game settings hub, non-destructive asset override manager, and Save Inspector for <strong>Workers &amp; Resources: Soviet Republic</strong> (<code>SOVIET64.exe 1.2.0.9+</code>).
  </p>
  <p>
    <a href="https://github.com/ZydraHydra/GloriousRepublicModLoader/actions/workflows/ci-release.yml"><img src="https://github.com/ZydraHydra/GloriousRepublicModLoader/actions/workflows/ci-release.yml/badge.svg" alt="Build &amp; Release" /></a>
    <a href="https://github.com/ZydraHydra/GloriousRepublicModLoader/releases"><img src="https://img.shields.io/github/v/release/ZydraHydra/GloriousRepublicModLoader?include_prereleases&amp;label=release" alt="GitHub Release" /></a>
    <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue.svg" alt="MIT License" /></a>
    <img src="https://img.shields.io/badge/platform-Windows%20x64-0078D6.svg" alt="Windows x64" />
    <img src="https://img.shields.io/badge/WRSR-1.2.0.9%2B-C89A3A.svg" alt="WRSR 1.2.0.9+" />
  </p>
</div>

> **Alpha Release Notice:** GRML is currently in **public Alpha**. Native memory hooks and Media VFS overrides have been tested on WRSR `1.2.0.9`, and wider testing across hardware, mod lists, and large late-game republics is ongoing. Please back up your saves in `media_soviet\save\` before testing and report any issues or new game patch offsets via [GitHub Issues](https://github.com/ZydraHydra/GloriousRepublicModLoader/issues).

GRML lets you manage Steam Workshop (`784150`) and local DLL mods, tweak mod `.ini` settings from a clean UI or **in-game**, layer non-destructive asset packs, and diagnose crashes or missing Workshop items in your saves—while staying **100% compatible** with existing **RML v1**, **TesmioLoader v3/v4**, and standalone DLL mods.

> **Note on the "update once" advantage:** GRML's centralized, version-tolerant offset catalog (`grml_offsets.ini`) means mods built against the **GRML API** (`include/grml_api.h` / `GrmlPluginInit`) keep working across game patches **without per-mod updates**—only GRML itself needs updating. This benefit applies **only to GRML-API mods**. Legacy **RML v1** and **TesmioLoader v3/v4** mods ship their own hard-coded addresses; GRML keeps them **loadable**, but cannot make them patch-proof—that is inherent to those SDKs, not something GRML can (or could) fix.

![GRML Launcher — Mods](docs/screenshots/01_mods.png)

---

## Features for Players

- **Clean, Self-Contained Launcher:** Runs natively via Microsoft Edge WebView2 (`GloriousRepublicModLoader.exe`) with zero extra runtimes to install, and checks GitHub Releases for newer GRML versions automatically or on demand from **Settings**. All your settings, playlists, mod configs, and logs are stored safely in `%LOCALAPPDATA%\GRML` so updates never overwrite your configuration.
- **Playlists & Mod Management:**
  - Automatically discovers subscribed **Steam Workshop (`784150`)** mods, local `plugins/`, and `workshop_wip/` mods.
  - Newly discovered mods start **disabled by default** until you turn them on.
  - Filter by name, Workshop ID, ABI, or supported game version, and save reusable **Playlists** (including mod load order and priority) to switch setups in one click.
  - Automatic dependency & conflict checking with clear version-compatibility badges.
  - Reorder plugins with per-row ↑/↓ controls; the custom load order persists to `grml.ini [load_order]` and is honored in-game, while dependency/conflict constraints still take precedence (flagged with a ⚠ when they override your choice).
- **Visual Mod Settings (Launcher + In-Game Overlay):**
  - Edit mod settings with sliders, toggles, dropdowns, and tooltips—no manual `.ini` editing required.
  - Even legacy mods that only ship an `.ini` file automatically get a structured settings UI.
  - Press **`F9`** in-game (or rebind any key in **Settings**) to open **GRML Mod Settings** right inside WRSR—featuring the same left-sidebar layout, card panels, and toggle switches as the launcher, plus a unified topbar with sidebar-only collapse (auto-expands on item click), maximize/restore, and close controls.
- **Game Assets (Media VFS):**
  - Layer `media_soviet\` / `override\` folders or `.zip` packs (`<GameDir>\media_overrides\` and compatible Workshop items) without modifying game files — see [Supported Asset Override Layouts](docs/ASSET_OVERRIDES.md) for every recognized mod packaging layout, including nested and bare-root packs.
  - Background indexing with streamed ZIP extraction (handles large Workshop archives), pack priority reordering, per-origin file enablement, and file-conflict inspection before launching.
- **Direct-to-Save Launching & Fast Boot:**
  - Click **▶ Continue `<SaveName>`** in the top bar (automatically updated every 5s via `/api/latest-save` from `header.bin` timestamps and `grml_session.json`) or **Launch Save** inside the **Save Inspector** to boot straight into any save.
  - Protected by a one-shot anti-crash-loop guard (`auto_load_save` is cleared in `grml_session.json` before deserialization begins).
  - Automatically skips the 9.5s intro logo timer (`devlogo.dds` / `publogo.dds`) while Workshop & asset indexing runs in the background (toggleable via `skip_intro_logos = 1` in `grml.ini`).
  - Core-first pre-menu plugin loading with a built-in RimWorld/Cities-style loading screen, progress, per-mod status, and live log tail.
- **Save Inspector, Statistics, Auto-Backups & Post-Crash Recovery:**
  - Automatically backs up `media_soviet\save\` before each launch into per-game-version timestamped folders (`<backupRoot>\<gameVersion>\save_backup_YYYY-MM-DD_HH-MM-SS\`) with a live progress modal and configurable retention limit (default: 3 backups per game version).
  - Scan `media_soviet\save\` on demand (sorted newest-first) to see each save's date, size, map template, and referenced Workshop items — including zipped saves outside gameplay.
  - **Statistics dashboards:** four inspector tabs (**Overview**, **Economy**, **Population**, **Workshop**) with headline cards, population/loan/tourism line charts, import/export bar charts, and education/electricity/household donuts parsed from each save's `stats.ini`.
  - Immediately spot **missing Workshop IDs** with **Copy Missing IDs**, batch **open/subscribe** actions, direct Steam Client / Web links, and optional **SteamCMD batch download** with live progress and per-item results.
  - If `SOVIET64.exe` crashes after loading a save, GRML alerts you with a one-click **Inspect Save** banner.
- **Diagnostics, Hook Profiling & CrashGuard:**
  - View live `grml.log` output (with severity highlighting, search, and level filters), Windows crash attribution, the current session timestamp, and a one-click **Disable Mod** button if a plugin faults.
  - **Tiered hook telemetry & profiling:** QPC/TSC-based per-hook and frame timing (`Calls/Frame` + `ms/Frame`), spike-triggered auto-capture, optional always-on profiling, and a throttled, freezable telemetry display — configurable in **Settings** and the in-game overlay.
- **Offsets & Pre-Flight Compatibility:**
  - Inspect all 6 categories of `grml_offsets.ini` signatures on the dedicated **Offsets & Signatures** page with live `OK` / `CACHED` / `MISSING` status, latest verified build + hover history, and one-click OTA updates from GitHub.
  - Pre-flight PE scanning cross-checks each mod's `required_offsets` / `optional_offsets` before launch (`Ready`, `Degraded`, `Needs Offset Update`, `Legacy`) and offers one-click temporary disabling of affected mods.
  - The "declare offsets once, no per-patch mod edits" benefit is for **GRML-API mods** (resolved via the central catalog). **RML v1 / Tesmio v3/v4** mods carry their own addresses and remain loadable but not patch-proof.

---

## Quick Start

1. Download and extract the latest **GRML** release (`GloriousRepublicModLoader.exe`, `grml_runtime.dll`, `grml_offsets.ini`) to any folder.
2. Run **`GloriousRepublicModLoader.exe`**.
3. Check the detected WRSR version in the top bar (if your game is in a custom location, set `SOVIET64.exe` under **Settings**).
4. Enable the plugins you want in **Plugins** (and configure any optional packs in **Game Assets**).
5. Click **▶ Launch WRSR** (or **▶ Continue `<SaveName>`** to load your latest save directly). Press **`F9`** (or your custom hotkey) in-game to open **GRML Mod Settings**.

### Linux / Steam (Proton)
1. Extract `GloriousRepublicModLoader.exe`, `grml_runtime.dll`, and `grml_offsets.ini` into your **Workers & Resources: Soviet Republic** game folder (next to `SOVIET64.exe`).
2. In Steam, right-click **Workers & Resources: Soviet Republic** → **Properties** → **General** → **Launch Options** and set:
   ```bash
   WINEDLLOVERRIDES="grml_runtime=n,b" gamemoderun bash -c 'c=("$@"); c[-1]="$PWD/GloriousRepublicModLoader.exe"; exec "${c[@]}"' _ %command%
   ```
   *(If you don't use GameMode, remove `gamemoderun`. If GRML is in a different folder, replace `$PWD/GloriousRepublicModLoader.exe` with the full path to `GloriousRepublicModLoader.exe`.)*
3. Click **Play** in Steam — GRML will launch automatically (falling back to your default browser if WebView2 isn't installed in the Proton prefix).
   *(Thanks to [Chimera](https://steamcommunity.com/profiles/76561198081622776) for figuring out the Proton launch command!)*

### Where Your Data Is Stored
All user files live in `%LOCALAPPDATA%\GRML`:
- `grml.ini` — enabled mods, game path, discovery options, and overlay hotkey
- `grml_vfs.ini` — Asset Override pack order and toggles
- `configs/<plugin_id>.ini` — update-safe per-mod `.ini` settings for GRML SDK v2 mods
- `configs/backups/<plugin_id>/` — rotating pre-write config snapshots (retention: `max_save_backups`)
- `grml_playlists.json` — saved mod playlists
- `save_backups/<gameVersion>/` — automatic pre-launch savegame backups (configurable in **Settings**)
- `grml.log` & `grml_session.json` — runtime log and last-loaded-save crash breadcrumb

---

## Screenshots

| Save Inspector — Overview | Save Inspector — Economy |
| :---: | :---: |
| ![Save Inspector Overview](docs/screenshots/04_save_inspector_overview.png) | ![Save Inspector Economy](docs/screenshots/04_save_inspector_economy.png) |

| Save Inspector — Population | Save Inspector — Workshop & SteamCMD |
| :---: | :---: |
| ![Save Inspector Population](docs/screenshots/04_save_inspector_population.png) | ![Save Inspector Workshop](docs/screenshots/04_save_inspector_workshop.png) |

| Plugins | Playlists |
| :---: | :---: |
| ![Plugins](docs/screenshots/01_mods.png) | ![Playlists](docs/screenshots/02_playlists.png) |

| Game Assets | Diagnostics & Logs |
| :---: | :---: |
| ![Game Assets](docs/screenshots/03_overrides.png) | ![Diagnostics & Logs](docs/screenshots/05_diagnostics.png) |

### Loader Settings

| Launcher & Discovery | In-Game & Save Backups |
| :---: | :---: |
| ![Settings — Launcher](docs/screenshots/07_settings_launcher.png) | ![Settings — In-Game & Backups](docs/screenshots/07_settings_ingame_backups.png) |

![Settings — SteamCMD & Developer](docs/screenshots/07_settings_steamcmd_dev.png)

### External Mod UI Guide
![External Mod UI Guide](docs/screenshots/06_ui_guide.png)

### Offsets & Signatures
![Offsets & Signatures](docs/screenshots/08_offsets.png)

### In-Game Overlay (`F9`)
![In-Game F9 Overlay](docs/screenshots/09_ingame_overlay.jpg)

---

## For Mod Authors & Developers

GRML provides a pure-C ABI (`include/grml_api.h`), declarative UI schemas (`*.ui.yaml` / `*.ui.json` / `"settingsUi"`), and centralized single-pass AOB / `CreateFileW` hooks while preserving full backwards compatibility with **RML v1** (`RmlPluginQuery` / `RmlPluginLoad`) and **TesmioLoader v3/v4** (`TsmPluginApiVersion` / `TsmPluginInit` / `TsmPluginStart`).

### Developer Documentation
- [Architecture Overview](docs/ARCHITECTURE.md)
- [Plugin SDK (`include/grml_api.h`)](docs/PLUGIN_SDK.md)
- [Supported Asset Override Layouts (Media VFS)](docs/ASSET_OVERRIDES.md)
- [Offsets, PE-Hash Caching & `gen_sig.py`](docs/OFFSETS_AND_SIGNATURES.md)
- [Base Offset Catalog (`config/grml_offsets.ini`)](docs/OFFSET_CATALOG.md)
- [Direct-to-Save Launch & Intro Skip (`SOVIET64.exe` `1.2.0.9`)](docs/DIRECT_SAVE_LOAD.md)
- [Launcher MCP Server (`POST /mcp` for AI Agents & Automated Testing)](docs/MCP_SERVER.md)
- [Declarative & Auto-Built UI Schema](docs/DECLARATIVE_UI_SCHEMA.md)
- [Hooking & Performance Rules](docs/HOOKING_AND_PERFORMANCE_RULES.md)
- [Repository Guidelines (`AGENTS.md`)](AGENTS.md)
- [Contributing Guide](CONTRIBUTING.md)
- [Code of Conduct](CODE_OF_CONDUCT.md)
- [Security Policy](SECURITY.md)
- [Changelog](CHANGELOG.md)
- [Alpha Release & Marketing Kit](docs/MARKETING.md)

### Building from Source

#### Prerequisites
- Windows 10/11 x64
- Visual Studio 2022 (MSVC C++20 toolset) + CMake 3.24+ + Ninja
- [Node.js](https://nodejs.org/) 20+ (with `npm`)

#### One-Command Clean Build
From PowerShell at the repository root:
```powershell
.\build.ps1
```
This builds the SvelteKit static UI (`src/launcher/ui/` -> `build/dist/`), compiles `GloriousRepublicModLoader.exe` (with embedded WebView2 + UI assets) and `grml_runtime.dll` in Release x64 (`/MT`), and outputs the clean 3-file distribution into `build\release\`. Use `.\run.ps1` to run a full rebuild and automatically launch `GloriousRepublicModLoader.exe` once finished (or `.\test.ps1` to launch an existing build).

### Repository Layout
```text
├── assets/                            # Audio/branding source assets
├── cmake/                             # CMake asset & offset embedding helpers
├── config/                            # Default grml.ini & grml_offsets.ini
├── docs/                              # Architecture, SDK, UI Schema & Hooking rules
├── include/grml_api.h                 # Canonical pure-C host/plugin ABI (v2)
├── scripts/                           # Signature/anchor tooling, i18n check, & screenshot capture
├── src/
│   ├── common/                        # PE/AOB scanner, INI, JSON, Manifest, UI Schema, VFS
│   ├── launcher/                      # Native Win32 + WebView2 host, HTTP API, injector
│   │   └── ui/                        # Svelte 5 + SvelteKit UI sources (lib/, routes/, static/)
│   └── runtime/                       # grml_runtime.dll (overlay hub, hook manager, CrashGuard, VFS)
├── build.ps1                          # Full clean build script -> build\release\
├── test.ps1                           # Full clean rebuild + launch GloriousRepublicModLoader.exe
├── package.json                       # SvelteKit / Vite root toolchain config
├── CMakeLists.txt
├── CHANGELOG.md
└── LICENSE                            # MIT License
```

---

## Special Thanks & Acknowledgements

GRML stands on the shoulders of the *Workers & Resources: Soviet Republic* modding pioneers and community authors whose work, plugins, tooling, and documentation shaped this project:

- **Ultimate (`Ultimate-Universe`)** — author of [Republic Mod Loader (WRSR-RepublicModLoader)](https://github.com/Ultimate-Universe/WRSR-RepublicModLoader) ([Steam Workshop](https://steamcommunity.com/sharedfiles/filedetails/?id=3787969749)), for designing RML API v1, safe symbol resolution, and Steam Workshop integration patterns.
- **Tesmio (`MaxLegend`)** — creator of [TesmioLoader](https://github.com/MaxLegend/TesmioLoader), for pioneering native code injection and the Tesmio API v3/v4 plugin ecosystem in *Workers & Resources: Soviet Republic*.
- **SosseTurner** — author of [Railspeed-Plugin-for-Workers-and-Resources](https://github.com/SosseTurner/Railspeed-Plugin-for-Workers-and-Resources), for demonstrating version-tolerant AOB signature scanning with strict single-match verification and safe patching patterns.
- **iosifandreevich81** — author of [wait-time-plugin-wrsr](https://github.com/iosifandreevich81/wait-time-plugin-wrsr), for additional TesmioLoader plugin reference and real-world compatibility testing.
- **burnshall-ui** — author of [SovietRepublic-MCP](https://github.com/burnshall-ui/SovietRepublic-MCP), for documenting `header.bin` / `stats.ini` structures and MCP server patterns for *Workers & Resources: Soviet Republic*.
- **TheRealMeowMeow00** — author of [wrsr-agents](https://github.com/TheRealMeowMeow00/wrsr-agents), for curating WRSR modding knowledge, reverse-engineering notes, and community guidelines.
- **Henning** — creator of [Performance Boost [BETA] [RML]](https://steamcommunity.com/sharedfiles/filedetails/?id=3847778253) (`WRSR-PerfBoost`), for sharing source, instruction-decoded AOB signatures, simulation sub-step hooks, and World/network struct offset mappings.
- **leesun** — creator of [Sun's Time Tweaks — Work, Wait & Ride](https://steamcommunity.com/sharedfiles/filedetails/?id=3848369206), for being the very first modder to jump in with native GRML support and prove it works in the wild!

GRML also relies on [Dear ImGui](https://github.com/ocornut/imgui) (`ocornut`) for the in-game `F9` overlay and [MinHook](https://github.com/TsudaKageyu/minhook) (`TsudaKageyu`) for x64 API hooking.

---

## License

Licensed under the **MIT License** ([LICENSE](LICENSE)).
