# GRML Automated Agent Testing

This document describes the repeatable, agent-driven test harness for GRML. It is
built on the launcher's built-in **MCP server** (JSON‑RPC over HTTP) plus a set of
PowerShell helpers under `scripts/agent-test/`. An agent can launch the game,
drive a scenario (boot, quick‑load, etc.), assert on state/logs/crash data, and
**capture screenshots of the game window** to visually verify UI.

> Safety: never modify or deploy Steam Workshop content (`steamapps\workshop\content\784150`).
> Keep all test builds and deployments inside `build\release\`.

---

## 1. Architecture

```
┌────────────────────────────┐        HTTP JSON‑RPC        ┌───────────────────────────┐
│  Agent / scripts           │  ─────────────────────────▶ │  GloriousRepublicModLoader │
│  (LLM tool calls, pwsh)    │   http://127.0.0.1:38420/mcp│  --serve-only --mcp       │
│                            │  ◀───────────────────────── │  (MCP server + injector)  │
└────────────────────────────┘        results (JSON)       └─────────────┬─────────────┘
                                                                          │ CreateProcess + inject
                                                                          ▼
                                                              ┌───────────────────────────┐
                                                              │  SOVIET64.exe + grml_      │
                                                              │  runtime.dll (hooks/ImGui) │
                                                              └───────────────────────────┘
```

- The **launcher** hosts the MCP server and the injector. It starts the game and
  injects `grml_runtime.dll`.
- The **runtime** (inside the game) installs hooks, loads mods, draws the F9 hub
  and the pre‑menu loading screen, and writes `%LOCALAPPDATA%\GRML\grml.log`.
- **Screenshots** are captured by the launcher from the game's top‑level window
  (PrintWindow `PW_RENDERFULLCONTENT`, BitBlt fallback) — no cooperation from the
  game is required, so captures can be taken any number of times.

---

## 2. Starting the headless launcher

```powershell
# From the repo root, after .\build.ps1 has produced build\release\:
$exe = ".\build\release\GloriousRepublicModLoader.exe"
Start-Process -FilePath $exe -ArgumentList "--serve-only","--mcp","--port","38420"
```

- `--serve-only` keeps the launcher alive without opening the WebView UI.
- `--mcp` forces the MCP server on (overrides `mcp_enabled` in `grml.ini`).
- When enabled, the launcher writes `%LOCALAPPDATA%\GRML\grml_mcp.json` with the
  live `mcpUrl`/`port`/`pid`.

The MCP endpoint speaks **JSON‑RPC 2.0** at `http://127.0.0.1:38420/mcp`.

### Handshake

1. `initialize` (protocolVersion `2025-03-26`).
2. `tools/list` to enumerate tools.
3. `tools/call` with `{ name, arguments }` for each action.

A single `tools/call` looks like:

```json
{"jsonrpc":"2.0","id":1,"method":"tools/call",
 "params":{"name":"launch_game","arguments":{"saveName":"autosave1"}}}
```

Results come back as `result.content[0].text` (a JSON string, or plain text on
error with `isError: true`).

---

## 3. Tool catalog

| Tool | Purpose |
|------|---------|
| `list_mods` | Discovered mods, enabled state, ABI, paths, UI schema, offset readiness. |
| `set_mods_enabled` | Enable/disable mods in `grml.ini [plugins]` (comment‑preserving). |
| `list_playlists` / `apply_playlist` | Saved mod playlists. |
| `get_mod_ini` / `set_mod_ini` | Read/update a mod `.ini`. |
| `get_vfs_overrides` / `set_vfs_overrides` | Media VFS packs/priority. |
| `list_saves` | Scan save folders with timestamps + missing Workshop IDs. |
| `launch_game` | Launch + inject. Optional `saveName` (quick‑load) and `tempDisabledIds`. |
| `stop_game` | Terminate `SOVIET64.exe` (optionally a specific `pid`). |
| `get_game_status` | Running PIDs + `grml_session.json` state. |
| `wait_for_game_state` | Block until `save_loaded` / `process_running` / `process_exited`. |
| `get_logs` | Tail `grml.log` with `severity`/`query` filters. |
| `get_diagnostics` | CrashGuard hits + WER EventID 1000 attribution. |
| `get_offsets_status` | `grml_offsets.ini` resolution (OK/CACHED/MISSING). |
| `capture_screenshot` | Capture the game window to a PNG; returns the file path. |
| `toggle_overlay` | Post the F9 overlay hotkey to open/close the in‑game hub. |

---

## 4. Screenshots (visual verification)

`capture_screenshot` grabs the **whole game window** (exactly what is on screen,
including GRML's ImGui overlays) and writes a PNG to
`%LOCALAPPDATA%\GRML\screenshots\<timestamp>.png`. It returns:

```json
{"ok":true,"pid":3496,"path":"...\\screenshots\\20260101_120000.png",
 "width":1920,"height":1080,"lookedBlack":false,"message":"Captured 1920x1080"}
```

- Call it **as often as needed** — it is stateless.
- `lookedBlack:true` warns the capture came back (near) empty (rare with
  PrintWindow; can happen for some protected/GPU windows).
- **Wine/Proton caveat:** `PW_RENDERFULLCONTENT` is only partially implemented in
  Wine, and D3D11→DXVK→Vulkan swapchains often capture black. Under Proton expect
  `lookedBlack:true`; use native Windows for reliable visual checks (or a future
  runtime-backbuffer capture path).
- To capture the F9 hub, call `toggle_overlay` first, then `capture_screenshot`.
- Open the returned `path` with a vision‑capable file reader to actually *see* it.

Typical visual checks:
- **Loading screen**: set `loading_screen = 1`, launch, capture during boot.
- **Quick‑launch cover**: set `loading_screen = 0`, `launch_game(saveName=…)`, capture early.
- **F9 hub**: `toggle_overlay`, then capture.

---

## 5. Test recipes

### 5a. Boot smoke test
1. `launch_game` (no save).
2. `wait_for_game_state{targetState:"process_running"}`.
3. `get_diagnostics` → expect `crashGuardHits:[]`, `werCrash.found:false`.
4. `capture_screenshot` for a visual of the menu.
5. `stop_game`.

### 5b. Direct‑save quick‑load
1. `launch_game{saveName:"autosave1"}`.
2. `wait_for_game_state{targetState:"save_loaded", expectedSave:"autosave1"}`.
3. `get_logs{query:"DirectLoad"}` → expect “Triggered direct save load”.
4. `get_diagnostics` → no crash.
5. `stop_game`.

### 5c. Modal‑popup guard
1. Launch a mod set known to pop a dialog.
2. `get_logs{query:"ModalGuard"}` → expect “suppressed … auto‑dismissed”.
3. Confirm the plugin phase completes (`get_logs{query:"plugin phase complete"}`).

### 5d. Play/Load gate
1. With mods still loading, attempt Play/Load.
2. `get_logs{query:"LoadGate"}` → expect “Blocked Play/Load while mods are still loading”.

---

## 6. Helper scripts (`scripts/agent-test/`)

| Script | Purpose |
|--------|---------|
| `Start-AgentLauncher.ps1` | Start the serve‑only + MCP launcher; wait for the port. |
| `Invoke-GrmlMcp.ps1` | JSON‑RPC helper (initialize + `tools/call`), returns parsed JSON. |
| `Capture-GrmlScreenshot.ps1` | Request a screenshot and print the PNG path. |
| `Test-GrmlBoot.ps1` | Boot smoke test (PASS/FAIL). |
| `Test-GrmlQuickLoad.ps1` | Quick‑load test (PASS/FAIL) + screenshot. |
| `Run-AgentTests.ps1` | Run all tests, print a summary, exit non‑zero on failure. |

Example:

```powershell
pwsh scripts/agent-test/Run-AgentTests.ps1
```

---

## 7. Interpreting results

- **State**: `save_loaded` (with matching `expectedSave`) is success for quick‑load;
  `process_running` for boot.
- **Crashes**: `get_diagnostics` must show no `crashGuardHits` and `werCrash.found:false`.
- **Logs**: filter by component (`DirectLoad`, `ModalGuard`, `LoadGate`, `Supervisor`,
  `AOBScanner`) to confirm the expected path ran.
- **Visual**: open the screenshot path; `lookedBlack:false` and a sensible image
  means the UI rendered as expected.