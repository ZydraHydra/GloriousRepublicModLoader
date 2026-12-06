# Save Inspector

The **Save Inspector** (sidebar → *Save Inspector*) scans the game's
`media_soviet\save` folder (both folder saves and zipped saves) and shows how
complete each save is, plus a rich statistics breakdown parsed from the save's
`stats.ini`.

---

## Save list

- Search by name, and a **Missing Mods Only** filter.
- Each row shows a status dot (green = ready, amber = issues), the save name,
  last-played time and referenced Workshop item count.
- **↻ Refresh Saves** re-scans the folder.

## Inspector header

The selected save shows a hero card with title, status badge and a **▶ Launch
Save** button, plus a metadata strip: in-game date, last played, installed /
total Workshop mods, save size + file count, map size, map template and header
format. **Path** copies the folder path; **Open Folder** opens it in Explorer.

If the save references Workshop items that are **not installed**, a red
*Missing Workshop Items* card appears (see below). Integrity problems (e.g. a
missing `buildings.bin`) are shown as a warning banner.

Workshop references are collected from `header.bin` (`<id>/<asset>` paths) **and**
from `workshop_subscribed/<id>` / `workshop/<id>` references in `script.ini`,
`stats.ini` and `header.bin`. This means a save played on a **Workshop map**
(e.g. `$OriginalMapName workshop_subscribed/3794995185`) includes the map itself
in the list, tagged with a **Map** badge, so it is counted and downloaded like any
other missing item.

## Tabs

### Overview
Headline metric cards — **Population, Loan Balance, Happiness, Higher
Education, Unemployed, Tourists** — each with a sparkline trend, plus a
population-over-time chart.

### Economy
Loan balance & interest over time, tourism spending over time, and the top
imported / exported resources (RUB/USD).

### Population
Education and electronics donuts, age breakdown, births / deaths / immigration,
and the nine citizen-status indices (happiness, food, health, government
loyalty, alcohol addiction, culture, sports, religion, clothing).

### Workshop Items
A searchable, grouped list of the Workshop items installed for this save.
- **Search** by title or ID.
- **Sort**: group by type / by name / by assets.
- Collapsible type groups with counts and an **Expand / Collapse all** toggle.

---

## Missing Workshop items

When a save references items that aren't installed, the missing-items card
offers:

- **Copy IDs** — copies the missing Workshop IDs to the clipboard.
- **Open all pages** — opens each item's Workshop page (in the Steam client when
  Steam is running, otherwise the default browser) so you can subscribe.
- **Download with SteamCMD** — *only shown when SteamCMD is detected* — batch
  downloads every missing item and installs it into the game's Workshop folder.
  See below.

For large batches (more than 15 items) the action asks for confirmation first.

### SteamCMD batch download

SteamCMD is the reliable, scriptable way to download Workshop items (the
`steam://install` protocol cannot resolve which game an item belongs to and
fails with *"game configuration unavailable"*).

Requirements:
- `steamcmd.exe` must be installed. GRML auto-detects it on `PATH` and in
  common locations (e.g. `C:\steamcmd\steamcmd.exe`), or you can point to it in
  **Settings → SteamCMD**.
- **Login is yours to manage.** If you have signed in to SteamCMD yourself, GRML
  reuses that cached account (read from
  `<steamcmd>\config\loginusers.vdf`) — no username/password is ever handled by
  the launcher. If no cached login exists it falls back to `+login anonymous`.
  Anonymous works for most items; a few may require an owning account.

What it does:
1. Runs `steamcmd +login <user|anonymous> +workshop_download_item 784150 <id>
   +quit` for each missing ID in a background job (with progress and per-ID
   results). If a cached-account download fails it is retried anonymously.
2. Copies each successfully downloaded item into the **download destination**
   (default: `media_soviet\workshop_wip`, loaded natively by the game; override
   in **Settings → SteamCMD → Download destination** /
   `steamcmd_dest_enabled` + `steamcmd_dest_path`). It does **not** touch Steam's
   own workshop folder, and anonymous downloads do not appear in your Steam
   subscription list.
3. When the destination is `media_overrides`, auto-enables the downloaded packs
   in `grml_vfs.ini` and rebuilds the Media VFS. For `workshop_wip` (loaded
   natively) no VFS step is needed.

Failed items are listed with their error and can be opened manually via
**Open all pages**.

### Removing downloaded items
**Settings → SteamCMD → Remove downloaded items** parses `grml_launcher.log`
for successful `steamcmd: id=<id> ok` entries, lists the ones still present in
the download destination, and (after confirmation) deletes those
`<dest>\<id>` folders and prunes the packs from `grml_vfs.ini` + rebuilds the
Media VFS. Only successful downloads are ever targeted.

### Troubleshooting with the launcher log
The launcher writes its own log to `<dataDir>\grml_launcher.log`
(`%LOCALAPPDATA%\GRML\grml_launcher.log`), viewable in
**Diagnostics → Runtime Log** (choose `grml_launcher.log`) even before the game
is ever started. It records the launcher start, save scans, config saves, and
every SteamCMD step — the resolved `steamcmd.exe`, the login used, the download
source path, exit code, the last line of SteamCMD's output, and whether the copy
into the Workshop folder succeeded. If a download fails, the per-item error in
the missing-items panel and the matching `grml_launcher.log` line show the real
SteamCMD reason (e.g. anonymous not permitted, no subscription, update failed).

> App ID `784150` is *Workers & Resources: Soviet Republic*.

---

## Settings → SteamCMD

**Settings → SteamCMD** lets you optionally override the `steamcmd.exe` path
(`steamcmd_enabled` / `steamcmd_path`) and the **download destination**
(`steamcmd_dest_enabled` / `steamcmd_dest_path`). Both are **off by default**:
the fields are disabled and show the auto-resolved value as a placeholder (the
destination defaults to `media_soviet\workshop_wip`). Turn a toggle on to use a
specific path; each has a **Browse** button, a Found/Not-found badge, and the
cached login account (if any) is displayed.