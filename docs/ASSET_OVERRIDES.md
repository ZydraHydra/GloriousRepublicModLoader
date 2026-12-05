# Game Asset Overrides (Media VFS) — Supported Mod Layouts

GRML's **Media VFS** non-destructively redirects read-only access to `media_soviet\...`
to override packs on disk, so players can stack local and Steam Workshop asset-replacement
mods with priority ordering and conflict inspection — **without ever overwriting game files**.

This page is the authoritative list of **mod packaging layouts GRML recognizes automatically**.
If your asset pack does not show up, compare it against this list first — in almost every case
it is a packaging issue (an unrecognized wrapper name or folder), not a loader bug.

> Packs are **opt-in**: a newly discovered pack starts **disabled**. Enable it in the launcher
> **Game Assets** tab (or the in-game **F9 → Media VFS** tab), then relaunch.

---

## 1. Where files go

Place your replacement files using the **exact relative paths they have inside the game's
`media_soviet\` directory**. GRML scans two locations:

- **Local packs:** `<GameDir>\media_overrides\<PackName>\`  (a folder)
  or `<GameDir>\media_overrides\<PackName>.zip`  (a single archive)
- **Steam Workshop:** subscribed items under
  `steamapps\workshop\content\784150\<WorkshopID>\` (all configured Steam libraries)

The file's path *after* the wrapper must match the game layout, e.g.
`buildings_types/incinerator_big.ini`, `shaders_d3d11/default_hdr.inix`,
`cwc/buildings/75-011-2_1b9s/building.ini`.

---

## 2. Supported directory layouts

GRML recognizes **any** of the following automatically (no config needed). Matching is
**case-insensitive** (`Media_Soviet`, `OVERRIDE`, `.ZIP` all work).

### Layout A — Standard `media_soviet\` folder *(recommended)*
```text
<YourModRoot>/
├── workshopconfig.ini          # Optional; $ITEM_NAME "..." is shown in the UI
└── media_soviet/
    ├── buildings_types/
    │   └── incinerator_big.ini
    └── shaders_d3d11/
        └── default_hdr.inix
```

### Layout B — `override\` folder
```text
<YourModRoot>/
└── override/                   # Mapped directly to media_soviet\...
    └── buildings_types/
        └── incinerator_big.ini
```

### Layout C — `.zip` archive (Workshop or Local)
A `.zip` whose contents are `media_soviet/...` or `override/...`. The wrapper may sit at the
archive root **or nested at any depth** (e.g. `MyMod/media_soviet/...`,
`patches/override/...`). GRML reads the archive's Central Directory and extracts **only when the
user enables the pack**.
```text
media_soviet.zip
└── media_soviet/
    └── buildings_types/
        └── incinerator_big.ini
```

### Layout D — Nested wrapper folders
`media_soviet\` or `override\` at **any depth** inside the pack root:
```text
<YourModRoot>/
└── MyMod/
    └── media_soviet/
        └── buildings_types/
            └── incinerator_big.ini
```

### Layout E — Bare-root folder *(no wrapper)*
A folder whose subfolders are **all real `media_soviet` folders** (see §3). No `media_soviet\`
or `override\` wrapper is required — the folder itself is treated as `media_soviet\`:
```text
<YourModRoot>/UIReskin/
├── cwc/
│   └── buildings/
│       └── 75-011-2_1b9s/
│           └── building.ini
└── menu/
    └── ...
```

### Layout F — Bare-root `.zip` *(no wrapper)*
A `.zip` whose root mirrors `media_soviet\` (top-level entries are known media folders such as
`cwc/`, `dlc1/`, `editor/`, `menu/`, `notification/`, `resources/`). This is common for UI/visual
overhauls. It is recognized especially when the archive is named `media_soviet*.zip`, or when it
contains a game-specific folder (`cwc`, `dlc1/dlc2`, `buildings_types`, `shaders_d3d11`, …):
```text
media_soviet.zip
├── cwc/
│   └── buildings/...
├── dlc1/
│   └── ...
├── editor/
│   └── ...
├── menu/
│   └── ...
├── notification/
│   └── ...
└── resources/
    └── ...
```

### Layout G — Multiple wrappers in one mod
A mod may ship **several** `media_soviet\` / `override\` folders — even with the **same relative
file name**. Each file is kept and identified by its **original source path**, so you can enable
or disable each copy independently in the per-file list:
```text
<YourModRoot>/
├── media_soviet/
│   └── buildings_types/
│       └── incinerator_big.ini      # origin: media_soviet\buildings_types\incinerator_big.ini
└── override/
    └── buildings_types/
        └── incinerator_big.ini      # origin: override\buildings_types\incinerator_big.ini
```

### Layout H — Multiple `.zip`s / zips in subfolders
A mod may include more than one `.zip`, and zips may live in subfolders — all are merged into the
same pack:
```text
<YourModRoot>/
├── media_soviet.zip
└── patches/
    └── extra.zip
```

---

## 3. Known `media_soviet\` top-level folders

Bare-root layouts (E / F) are recognized only when the top-level folders are real game folders.
The current set includes (prefix families `terrain*`, `elc*`, `dlc*`, `tutorial_map*` are also accepted):

```text
airplanes  buildings  buildings_types  cabins  campaign1  campaign2  clouds
containers  controlimages  cwc  dlc1  dlc2  editor  elc2  elc3  elc4  elc5
fences  fontsbitmap  grass  gui  gui_editor  helicopters  media  menu  movies
music  notification  particleeffect  paths  phystest  research  resources
save  save_cloud  save_terraineditor  scenarios  screenshots  scripts
shaders_d3d11  ships  signs  sounds  sounds_gui  terrain_editor  terrain_heightmaps
terrain_reload  terrain_svk  terrain3  terrain4  terrain5  terrain6  terrainblank
texts  tiles_normal  trains  trees  tutorials  vehicles  waterriver  weathers
worker  workers2  workshop_subscribed  workshop_wip  buildingeditor
buildingeditoringame
```

> A "strong" subset (`cwc`, `dlc1/dlc2`, `elc2..elc5`, `buildings_types`, `shaders_d3d11`,
> `tiles_normal`, `worker(s)2`, `terrain*`, `buildingeditor*`) is used to confirm a bare-root
> layout, so a generic folder that merely happens to contain `resources/` or `menu/` is **not**
> misclassified.

---

## 4. Best practices for modders

- **Include only modified files.** Never bundle unmodified vanilla files from `media_soviet\` —
  only the files you actually changed. This keeps downloads small and avoids needless collisions in
  the Conflict Inspector.
- **Set `$ITEM_NAME` in `workshopconfig.ini`.** GRML reads `$ITEM_NAME "Your Mod Title"` so players
  see a friendly title instead of a raw Workshop ID.
- **No destructive `.bat` installers needed.** Keep manual instructions for non-loader users, while
  GRML players enable your mod non-destructively with one checkbox.
- **Do not bundle the loader.** List **Glorious Republic Mod Loader** as a recommended/required
  companion on your Workshop page so players always get the latest version.

---

## 5. Priority, per-file enable & conflicts

- Packs are ordered by priority (**#1 = highest**). On a file collision, the higher pack wins.
- Each pack (and, in per-file mode, each file) can be enabled/disabled independently.
- The **Conflict Inspector** lists every `media_soviet\...` path touched by more than one enabled
  pack, with the winning pack and the overridden packs.

---

## 6. Troubleshooting — "my pack doesn't show up / files don't apply"

Work through this list; it resolves the large majority of reports:

1. **No wrapper and unrecognized top folders.** If you rely on a bare-root layout (E/F), the
   top-level folders must be real `media_soviet` folders (see §3). Otherwise add a
   `media_soviet\` (or `override\`) wrapper.
2. **Misspelled wrapper.** `media_soviet2`, `media-soviet`, `media_soviet ` (trailing space),
   `Overrides`, etc. are not recognized. Use exactly `media_soviet` or `override`.
3. **Buried under a non-media folder with no wrapper.** e.g.
   `<Root>/data/files/...` — rename the wrapper or restructure per §2.
4. **Pack not enabled.** Packs are opt-in — tick it in **Game Assets** (or **F9 → Media VFS**).
5. **File not enabled (per-file mode).** Expand the pack and tick the specific file(s).
6. **Very large archives.** 500 MB+ `.zip` packs are supported (streamed, no whole-file memory
   load), but the first enable extracts them once into `media_overrides\.vfs_cache\` and can take a
   moment. Subsequent launches reuse the cache.
7. **Trace redirects.** Set `general/vfs_trace = 1` in `grml.ini` to log every VFS/config redirect
   decision to `grml.log`.
8. **The VFS is a redirection layer, not a sandbox.** A few low-level file APIs (transacted
   `*TransactedW/A`, `OpenFileW/A`, direct `NtCreateFile`/`NtOpenFile`, raw syscalls) are
   intentionally not hooked and bypass overrides — see
   [HOOKING_AND_PERFORMANCE_RULES.md](HOOKING_AND_PERFORMANCE_RULES.md).

---

## 7. Not supported (packaging issues)

- Wrapper-less layouts whose top-level folders are **not** real `media_soviet` folders.
- **Zip-inside-a-zip** (nested archives) — extract the inner archive first.
- Wrapping a full `media_soviet` tree under an **arbitrary non-media folder name** with no wrapper
  (e.g. `<Root>/MyData/...` where `MyData` is not a known folder) — add a `media_soviet\`/`override\`
  wrapper or rename to a known folder.

If your layout matches one of §2 and it still fails, please open a GitHub issue with your pack's
folder tree and, if possible, `grml.log` with `vfs_trace = 1`.