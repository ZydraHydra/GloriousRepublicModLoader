#!/usr/bin/env bash
# ============================================================================
# grml-proton.sh — Steam/Proton launch wrapper for Glorious Republic Mod Loader
# ============================================================================
# Usage (Steam → game → Properties → General → Launch Options, paste once):
#
#   "<path-to-grml>/grml-proton.sh" %command%
#
# What it does:
#   1. Reads [Proton] settings from grml.ini (script dir → parent dir →
#      Proton prefix %LOCALAPPDATA%\GRML), defaulting to everything off.
#   2. Exports KEY=VALUE pairs from proton_env_vars on the Linux host.
#   3. Prepends grml_runtime=n,b to WINEDLLOVERRIDES (existing user/GOverlay
#      overrides are preserved, never overwritten).
#   4. Rewrites the game argument (matched via grml.ini game_path) to
#      GloriousRepublicModLoader.exe (next to this script) — SOVIET64.exe is
#      only ever started by the launcher, which injects grml_runtime.dll.
#   5. Prepends gamemoderun / mangohud / custom_wrapper when enabled, then
#      exec's the resulting command so every other argument carries through.
#
# Only standard POSIX/bash utilities are used (awk, sed, command -v).
# ============================================================================
set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
loader_exe="$script_dir/GloriousRepublicModLoader.exe"

if [[ $# -eq 0 ]]; then
    echo "grml-proton.sh: no launch arguments received (is %command% missing?)" >&2
    exit 1
fi

# ----------------------------------------------------------------------------
# grml.ini discovery:
#   1. Next to grml-proton.sh or its parent directory (portable layout)
#   2. Steam Proton prefix ($STEAM_COMPAT_DATA_PATH)
#   3. Custom Wine prefix ($WINEPREFIX) or default ~/.wine (Lutris / standalone)
#   4. Default Steam client install locations (compatdata/784150)
# ----------------------------------------------------------------------------
grml_ini=""
win_user="${USER:-steamuser}"
candidates=(
    "$script_dir/grml.ini"
    "$(dirname -- "$script_dir")/grml.ini"
)

if [[ -n "${STEAM_COMPAT_DATA_PATH:-}" ]]; then
    candidates+=(
        "$STEAM_COMPAT_DATA_PATH/pfx/drive_c/users/steamuser/AppData/Local/GRML/grml.ini"
        "$STEAM_COMPAT_DATA_PATH/pfx/drive_c/users/steamuser/Local Settings/Application Data/GRML/grml.ini"
    )
fi

for pfx in "${WINEPREFIX:-}" "$HOME/.wine"; do
    [[ -n "$pfx" ]] || continue
    for u in "$win_user" "steamuser"; do
        candidates+=(
            "$pfx/drive_c/users/$u/AppData/Local/GRML/grml.ini"
            "$pfx/drive_c/users/$u/Local Settings/Application Data/GRML/grml.ini"
        )
    done
done

for root in "$HOME/.steam/steam" "$HOME/.local/share/Steam" "$HOME/.steam/steamapps"; do
    candidates+=(
        "$root/steamapps/compatdata/784150/pfx/drive_c/users/steamuser/AppData/Local/GRML/grml.ini"
        "$root/steamapps/compatdata/784150/pfx/drive_c/users/steamuser/Local Settings/Application Data/GRML/grml.ini"
    )
done

for candidate in "${candidates[@]}"; do
    if [[ -n "$candidate" && -f "$candidate" ]]; then
        grml_ini="$candidate"
        break
    fi
done

# ----------------------------------------------------------------------------
# ini_get <file> <section> <key> [list]
#   - case-insensitive section/key match (the loader appends [proton] lowercase
#     while the template ships [Proton])
#   - tolerates CRLF files, comments and surrounding whitespace
#   - "list" splits the value on ';' and prints one entry per line
# ----------------------------------------------------------------------------
ini_get() {
    local file="$1" section="$2" key="$3" mode="${4:-}"
    if [[ ! -f "$file" ]]; then
        return 0
    fi
    awk -v want_sec="$section" -v want_key="$key" -v mode="$mode" '
    {
        line = $0
        sub(/\r$/, "", line)
        gsub(/^[ \t]+/, "", line)
        gsub(/[ \t]+$/, "", line)
        if (line == "" || substr(line, 1, 1) == ";" || substr(line, 1, 1) == "#") next
        if (substr(line, 1, 1) == "[") {
            sec = line
            sub(/^\[/, "", sec)
            sub(/\][ \t]*$/, "", sec)
            sec = tolower(sec)
            next
        }
        eq = index(line, "=")
        if (eq == 0) next
        k = substr(line, 1, eq - 1)
        gsub(/^[ \t]+/, "", k)
        gsub(/[ \t]+$/, "", k)
        if (sec == tolower(want_sec) && tolower(k) == tolower(want_key)) {
            v = substr(line, eq + 1)
            gsub(/^[ \t]+/, "", v)
            gsub(/[ \t]+$/, "", v)
            if (mode == "list") {
                n = split(v, parts, ";")
                for (i = 1; i <= n; i++) {
                    entry = parts[i]
                    gsub(/^[ \t]+/, "", entry)
                    gsub(/[ \t]+$/, "", entry)
                    if (entry != "") print entry
                }
            } else if (v != "") {
                print v
            }
            exit
        }
    }' "$file"
    return 0
}

use_gamemode="0"
use_mangohud="0"
custom_wrapper=""
proton_env_vars=""
game_path=""

if [[ -n "$grml_ini" ]]; then
    v="$(ini_get "$grml_ini" "Proton" "use_gamemode")"
    if [[ -n "$v" ]]; then use_gamemode="$v"; fi
    v="$(ini_get "$grml_ini" "Proton" "use_mangohud")"
    if [[ -n "$v" ]]; then use_mangohud="$v"; fi
    v="$(ini_get "$grml_ini" "Proton" "custom_wrapper")"
    if [[ -n "$v" ]]; then custom_wrapper="$v"; fi
    proton_env_vars="$(ini_get "$grml_ini" "Proton" "proton_env_vars" "list")"
    v="$(ini_get "$grml_ini" "General" "game_path")"
    if [[ -n "$v" ]]; then game_path="$v"; fi
fi

# ----------------------------------------------------------------------------
# Export [Proton] proton_env_vars on the Linux host (no eval, validated names)
# ----------------------------------------------------------------------------
if [[ -n "$proton_env_vars" ]]; then
    while IFS= read -r kv; do
        # trim surrounding whitespace
        kv="${kv#"${kv%%[![:space:]]*}"}"
        kv="${kv%"${kv##*[![:space:]]}"}"
        [[ -z "$kv" || "$kv" == \#* ]] && continue
        [[ "$kv" == *=* ]] || continue
        name="${kv%%=*}"
        if [[ "$name" =~ ^[A-Za-z_][A-Za-z0-9_]*$ ]]; then
            export "$kv"
        fi
    done <<< "$proton_env_vars"
fi

# ----------------------------------------------------------------------------
# DLL overrides: keep every user/GOverlay/OptiScaler entry, only add ours when
# the user has not already defined grml_runtime themselves.
# ----------------------------------------------------------------------------
if [[ "${WINEDLLOVERRIDES:-}" != *grml_runtime* ]]; then
    export WINEDLLOVERRIDES="grml_runtime=n,b${WINEDLLOVERRIDES:+;$WINEDLLOVERRIDES}"
fi

# ----------------------------------------------------------------------------
# Hand off to the GRML loader: SOVIET64.exe is only ever started by
# GloriousRepublicModLoader.exe (it must inject grml_runtime.dll), so the game
# argument in "$@" is replaced by the loader that ships next to this script.
# The game is identified by [general] game_path from grml.ini (basename match
# — the ini holds a Windows path while Steam passes a Linux path), with the
# SOVIET64.exe / SovietRepublic patterns as fallbacks when game_path is unset.
# A missing loader or an unmatched argument is fatal: the game never runs
# without the launcher.
# ----------------------------------------------------------------------------
if [[ ! -f "$loader_exe" ]]; then
    echo "grml-proton.sh: $loader_exe not found — refusing to start SOVIET64.exe without the launcher" >&2
    exit 1
fi

game_base=""
if [[ -n "$game_path" ]]; then
    gp="${game_path//\\//}"
    game_base="${gp##*/}"
    game_base="${game_base,,}"
fi

args=()
rewrote=0
for a in "$@"; do
    lower="${a,,}"
    base="${lower##*/}"
    match=0
    if [[ -n "$game_base" && "$base" == "$game_base" ]]; then
        match=1
    elif [[ "$base" == "soviet64.exe" ]]; then
        match=1
    elif [[ "$lower" == */"sovietrepublic/"*.exe ]]; then
        match=1
    fi
    if [[ "$match" -eq 1 ]]; then
        a="$loader_exe"
        rewrote=1
    fi
    args+=("$a")
done

if [[ "$rewrote" -eq 0 ]]; then
    echo "grml-proton.sh: game executable not found in command line (game_path='${game_path:-<unset>}') — refusing to start the game without the launcher" >&2
    exit 1
fi

# ----------------------------------------------------------------------------
# Wrapper prefix (in order): gamemoderun → mangohud → custom_wrapper → command
# ----------------------------------------------------------------------------
cmd=()

if [[ "$use_gamemode" == "1" ]] && command -v gamemoderun >/dev/null 2>&1; then
    cmd+=(gamemoderun)
fi

if [[ "$use_mangohud" == "1" ]] && command -v mangohud >/dev/null 2>&1; then
    cmd+=(mangohud)
fi

if [[ -n "$custom_wrapper" ]]; then
    if [[ -f "$custom_wrapper" ]]; then
        # A direct path — may contain spaces (e.g. GOverlay's
        # ".../Workers & Resources Soviet Republic/bgmod"). Pass it verbatim.
        cmd+=("$custom_wrapper")
    else
        # Multi-token command (e.g. "gamescope -W 2560 -H 1440 -f --").
        # xargs honours user quotes; single invocation so a parse error yields
        # empty output instead of duplicated tokens.
        cw=()
        while IFS= read -r tok; do
            cw+=("$tok")
        done < <(printf '%s' "$custom_wrapper" | xargs printf '%s\n' 2>/dev/null)
        if [[ ${#cw[@]} -eq 0 ]]; then
            # Unparseable quotes → best-effort whitespace split rather than
            # silently dropping the wrapper.
            echo "grml-proton.sh: could not parse custom_wrapper quotes; splitting on whitespace" >&2
            read -r -a cw <<< "$custom_wrapper" || true
        fi
        if [[ ${#cw[@]} -gt 0 ]]; then
            cmd+=("${cw[@]}")
        fi
    fi
fi

cmd+=("${args[@]}")

exec "${cmd[@]}"
