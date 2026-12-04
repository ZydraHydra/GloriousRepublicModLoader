# Direct-to-Save Launch & Intro Skip (`SOVIET64.exe` `1.2.0.9`)

This document records the reverse-engineered save-loading, Main Menu readiness, and intro-logo timer symbols in `SOVIET64.exe` (`1.2.0.9`, `PE TimeDateStamp = 0x6B05A574`, `SizeOfImage = 0xAE9000`), verified via Cheat Engine, `dumpbin /disasm`, and runtime memory telemetry. All targets are resolved at runtime via single-match (`count == 1`) wildcarded AOB patterns in `[signatures]` inside [grml_offsets.ini](../config/grml_offsets.ini).

---

## 1. Main Menu Readiness & `MainMenuManager` Singleton

In the main frame loop (`RVA 0x11DB42`, `main_menu_loop_aob`), `SOVIET64.exe` gates Main Menu rendering on `g_menuActive` (`RVA 0x9DDC75`) and passes the static `g_mainMenuObj` singleton (`RVA 0xA1EF20`) in `rcx` (`__fastcall`):

```asm
; RVA 0x11DB42 (main_menu_loop_aob)
44 38 35 2C 01 8C 00     cmp  byte ptr [g_menuActive], r14b   ; 0x9DDC75 == 1 when menu active
74 4E                    je   skip_menu
...
48 8D 0D A6 13 90 00     lea  rcx, [g_mainMenuObj]            ; 0xA1EF20
E8 11 E9 15 00           call MainMenu_RenderAndUpdate        ; RVA 0x27C490
```

Inside `MainMenu_RenderAndUpdate` (`RVA 0x27CA1C`, `main_menu_uistate_aob`), `uiState` at `[g_mainMenuObj + 0x5074]` is `1` on the root Main Menu (and `2` inside the Load Game submenu) once initial boot (`media_soviet/` and Steam Workshop `784150` template indexing) has completed and `g_menuActive` becomes `1`:

```asm
; RVA 0x27CA1C (main_menu_uistate_aob)
8B 87 74 50 00 00        mov  eax, [rdi + 5074h]              ; g_mainMenuObj->uiState (1=Main Menu, 2=Load Submenu)
83 F8 02                 cmp  eax, 2                          ; 2 == Load Game submenu
75 0D                    jne  check_in_game
48 8B CF                 mov  rcx, rdi
E8 E1 4E 02 00           call MainMenu_Draw                   ; RVA 0x2A1910
```

**Readiness Condition:** `g_menuActive != 0 && (*((int32_t*)(g_mainMenuObj + 0x5074)) == 1 || == 2) && *g_inGameFlag == 0`.

---

## 2. `LoadSaveHeaderAndCheckItems` & Save Load Trigger (Folder & `.zip`)

Inside `MainMenu_Draw` (`RVA 0x2A4514..0x2A4846`), clicking **Load** on either an uncompressed folder save (`media_soviet/save/<SaveName>/`) or a compressed archive save (`media_soviet/save/<SaveName>.zip`) performs three steps:

1. **Populate active save strings on `g_mainMenuObj` and globals:**
   - `g_mainMenuObj + 0xA20` (`char[260]`): relative save base path (`"save/<SaveName>"`, relative to `media_soviet/` — WRSR prepends `media_soviet/` internally and omits the `.zip` extension even for compressed saves; passing `"media_soviet/save/..."` or `"save/<SaveName>.zip"` causes path resolution to fail and crash at `+0x6A70`).
   - `g_mainMenuObj + 0x720` (`wchar_t[128]`): display name.
   - `g_saveLoadRelPath` (`RVA 0x9DECA0`, `g_loadRequested + 6`, `char[260]`): `"save/<SaveName>"` (also populated by the game's **Continue** handler at `RVA 0x84CCDC` and read by `LoadWorld` at `RVA 0x2A8497`).
2. **Call `LoadSaveHeaderAndCheckItems(MainMenuObj* rcx, const SaveEntry* rdx)` (`RVA 0x45EB00`, `load_save_header_aob`):**
   - x64 `__fastcall` (`rcx = g_mainMenuObj`, `rdx = &entry` where `entry` is `0x20C` bytes: `+0x004` `wchar_t[128]` display name, `+0x104` `char[260]` `"save/<SaveName>"`).
   - Opens `header.bin` (from the folder or `.zip` archive), parses header metadata, and checks Workshop dependencies.
3. **Set archive mode & trigger the main-loop map/save transition (`RVA 0x2A4820`, `load_save_trigger_aob`):**
   ```asm
   41 8B 86 78 50 00 00     mov  eax, [r14 + 5078h]
   FF C8                    dec  eax
   C6 05 6A A4 73 00 01     mov  byte ptr [g_loadRequested], 1   ; RVA 0x9DEC9A (7-byte instr, next IP +16)
   A9 FD FF FF FF           test eax, 0FFFFFFFDh
   C6 05 38 94 73 00 00     mov  byte ptr [g_newGameFlag], 0     ; RVA 0x9DDC74 (7-byte instr, next IP +28)
   0F 94 C0                 sete al
   41 88 86 C0 10 00 00     mov  [r14 + 10C0h], al
   ```
   - Set `g_isZipSaveFlag` (`RVA 0x9DDC77`, `g_newGameFlag + 3`) to `1` when loading a `.zip` save archive, or `0` when loading an uncompressed folder save. Leaving `g_isZipSaveFlag == 0` on a `.zip` save causes `LoadWorld` (`RVA 0x2A83E0`) to look for loose files on disk and dereference a null `minizip` (`unzFile`) handle, faulting with `0xC0000005` at `SOVIET64.exe+0x6A70`.
   - Clear `g_mainMenuObj + 0x10C0` to `0`.
   - On the next main-loop iteration (`RVA 0x11CCAF`), `g_loadRequested != 0` invokes the world-load transition (`RVA 0x11D190`), which tears down the Main Menu, calls `LoadWorld` (`RVA 0x2A83E0`), clears `g_loadRequested = 0`, and sets `g_inGameFlag = 1` (`RVA 0x9DEC98`).

---

## 3. One-Shot Anti-Crash-Loop Contract & Lifecycle Hooks (`grml_session.json`)

1. Launcher writes `"auto_load_save": "<SaveName>"` (folder name or `.zip` stem) when **Continue** or **Launch Save** is clicked, and clears it on standard **Play**.
2. `grml_runtime.dll` reads `"auto_load_save"` once during startup (`save_events::install`), immediately rewrites `grml_session.json` with `"auto_load_save": ""` and `"last_loaded_save": "<SaveName>"` **before** any save deserialization begins, and arms a `std::atomic<bool>` one-shot request.
3. Inside `overlay_hub`'s main-thread `Present` hook (zero overhead once the `std::atomic<bool>` guard is cleared), GRML waits for the Main Menu readiness condition, verifies either `<SaveRoot>\<SaveName>\header.bin` or `<SaveRoot>\<SaveName>.zip` (central-directory check via `grml::vfs::zip::hasSaveHeader`) exists on disk, sets `g_isZipSaveFlag` (`g_newGameFlag + 3`) accordingly, and executes the load sequence once on the main thread.
4. Because WRSR opens `.zip` archives on the Main Menu merely to enumerate `header.bin` entries, `save_events`'s `CreateFileW` hook gates `.zip` read-open triggers on `g_isInGame || overlay::isSaveLoadActive()` so menu header scans do not falsely fire `onLoad` callbacks or overwrite `last_loaded_save`.
5. The launcher UI polls `GET /api/latest-save` every 5 seconds while open, comparing `header.bin` and `.zip` archive modification times against `grml_session.json` (`last_loaded_save`) so the **Continue `<SaveName>`** button stays up to date.

---

## 4. Intro Logo Timer Skip (`menu/devlogo.dds` & `menu/publogo.dds`)

During startup (`RVA 0x11D45E..0x11D49E`):

1. `0x1404D0E70` loads `menu/devlogo.dds` (`RVA 0x4D10F3` -> `0xA9FED0`) and `menu/publogo.dds` (`RVA 0x4D1161` -> `0xA9FED8`) and spawns the loading-screen render thread (`RVA 0x4D23B0` -> `RVA 0x4D2490`).
2. `0x14027AFB0` initializes DLCs, `media_soviet/`, and Steam Workshop (`784150`) items on the main thread.
3. `0x1404D22C0` signals `0xAA05B8 = 1` and waits for the loading-screen thread to finish before setting `g_menuActive = 1` (`RVA 0x11D49E`).

Inside `0x1404D2490` (`RVA 0x4D25CE..0x4D26E9`), when `g_introActive` (`RVA 0x9DC08A`) is `1`, a timer float at `[rdi + 0x184]` holds `0.0f -> 4.5f` (`devlogo.dds`) and `4.5f -> 9.5f` (`publogo.dds`). Pressing a key or mouse button advances `[rdi + 0x184]` to `4.5f` (`0x40900000`) and then `9.5f` (`0x41180000`):

```asm
; RVA 0x4D269B..0x4D26E9 (intro_skip_aob, +24 -> 74 38)
84 C0                    test al, al
74 38                    je   skip_advance          ; Patched to 90 90 (nop; nop) when skip_intro_logos=1
F3 0F 10 87 84 01 00 00  movss xmm0, [rdi + 184h]
...
C7 87 84 01 00 00 00 00 90 40   mov dword ptr [rdi + 184h], 40900000h  ; 4.5f
...
C7 87 84 01 00 00 00 00 18 41   mov dword ptr [rdi + 184h], 41180000h  ; 9.5f
```

Patching the `74 38` (`je +0x38`) at `intro_skip_aob + 24` to `90 90` (`nop; nop`) auto-advances both logo timers in 2 frames while `0x14027AFB0` continues loading Workshop items normally.

---

## 5. Core-First Pre-Menu Plugin Stage & Built-In Loading Screen

GRML now splits bootstrap into two phases:

1. **Core phase:** config, PE inspection, offsets, VFS, save tracker, DX11/F9 overlay, internal direct-save/intro signatures, direct-save targets, and the intro NOP patch. No plugin DLL is loaded in this phase.
2. **Plugin phase:** discovery/toposort, `LoadLibraryW`, `GrmlPluginInit` / Tesmio / RML init, plugin AOB scan, post-scan callbacks, `TsmPluginStart`, and UI registration.

The plugin phase waits for the first core-ready `Present` frame. This is the pre-menu stage: GRML's hooks and patches are already installed, but plugins load before the main menu is used. If DX11 hooks are unavailable, the plugin phase continues immediately instead of waiting for a `Present` callback that will never arrive.

The built-in loading screen is core GRML UI (`src/runtime/loading_screen.cpp`) rendered in `hookedPresent` when the F9 overlay is closed. It shows phase progress, per-mod results, and a throttled live tail of `grml.log`. While the game is still booting the log follows new output automatically; once the main menu (or in-game state) is reached the log is left under manual scroll control. While the screen is up it owns the mouse and keyboard: window mouse/key messages are swallowed, DirectInput `GetDeviceState`/`GetDeviceData` are zeroed, the `C3D_INPUT` accessors return neutral values, and the exe/`C3DDLL64` IAT entries for `GetCursorPos`/`SetCursorPos`/`ClipCursor` are parked so the game's own cursor cannot track or click behind the loader. It is controlled by:

```ini
loading_screen = 1
loading_screen_min_ms = 1500
loading_screen_show_details = 1
```

Developer option (the developer section is always visible now that `show_dev_settings` is gone):

```ini
loading_screen_hold_menu = 0
```

`loading_screen_hold_menu` keeps the screen open after the main menu is ready and adds a close button so it can be inspected during debugging. The panel uses 80% of the screen width and height.

Shared-path overrides still require `dev_mode = 1` plus the matching `dev_*_enabled` switch. Pointing any of them at the wrong folder can prevent the game from starting or make existing saves appear to be missing.

Direct-to-save auto-load waits for `pluginsReady` before consuming the one-shot `auto_load_save` request, so mods are initialized before save deserialization begins.