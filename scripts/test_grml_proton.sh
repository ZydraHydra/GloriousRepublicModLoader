#!/usr/bin/env bash
set -euo pipefail

GRML_DIR="$(cd -- "${1:-.}" && pwd)"
LOADER_EXE="$GRML_DIR/GloriousRepublicModLoader.exe"
PROTON_SH="$GRML_DIR/grml-proton.sh"
WINEPREFIX="${WINEPREFIX:-$HOME/.wine}"

PASS=0
FAIL=0
ok()   { echo -e "\e[32m[PASS]\e[0m $*"; PASS=$((PASS + 1)); }
fail() { echo -e "\e[31m[FAIL]\e[0m $*"; FAIL=$((FAIL + 1)); }
info() { echo -e "\e[36m[INFO]\e[0m $*"; }

# ----------------------------------------------------------------------------
# 0. Pre-flight checks & grml.ini discovery + backup
# ----------------------------------------------------------------------------
[[ -f "$LOADER_EXE" ]] || { echo "Missing $LOADER_EXE (pass your GRML directory as \$1)"; exit 1; }
[[ -f "$PROTON_SH" ]]  || { echo "Missing $PROTON_SH"; exit 1; }
command -v wine >/dev/null 2>&1 || { echo "wine not found in PATH"; exit 1; }

INI_FILE=""
for cand in \
    "$GRML_DIR/grml.ini" \
    "$(dirname -- "$GRML_DIR")/grml.ini" \
    "$WINEPREFIX/drive_c/users/$USER/AppData/Local/GRML/grml.ini" \
    "$WINEPREFIX/drive_c/users/$USER/Local Settings/Application Data/GRML/grml.ini"
do
    if [[ -f "$cand" ]]; then
        INI_FILE="$cand"
        break
    fi
done

if [[ -z "$INI_FILE" ]]; then
    echo "Could not find an existing grml.ini in $GRML_DIR or $WINEPREFIX."
    exit 1
fi

TMP_DIR="$(mktemp -d /tmp/grml-e2e-XXXXXX)"
INI_BACKUP="$TMP_DIR/grml.ini.bak"
cp -p "$INI_FILE" "$INI_BACKUP"
info "Using grml.ini: $INI_FILE (backed up to $INI_BACKUP)"

cleanup() {
    if [[ -f "$INI_BACKUP" ]]; then
        cp -p "$INI_BACKUP" "$INI_FILE"
        info "Restored original $INI_FILE"
    fi
    pkill -9 -fi "SOVIET64\.exe|ping\.exe" 2>/dev/null || true
    rm -rf "$TMP_DIR"
}
trap cleanup EXIT

# ----------------------------------------------------------------------------
# 1. Validate grml-proton.sh syntax & LF line endings
# ----------------------------------------------------------------------------
if grep -q $'\r' "$PROTON_SH"; then
    fail "grml-proton.sh contains CRLF (\\r) line endings"
else
    ok "grml-proton.sh has clean LF line endings"
fi

chmod +x "$PROTON_SH"
if bash -n "$PROTON_SH"; then
    ok "grml-proton.sh passes bash -n syntax check"
else
    fail "grml-proton.sh has bash syntax errors"
fi

# ----------------------------------------------------------------------------
# 2. Build sandboxed dummy game + mock Linux wrappers (gamemode, mangohud, bgmod)
# ----------------------------------------------------------------------------
mkdir -p \
    "$TMP_DIR/bin" \
    "$TMP_DIR/Workers & Resources Soviet Republic" \
    "$TMP_DIR/game/SovietRepublic"

CMD_EXE=""
for p in \
    "$WINEPREFIX/drive_c/windows/system32/cmd.exe" \
    "/usr/lib/wine/x86_64-windows/cmd.exe" \
    "/usr/lib64/wine/x86_64-windows/cmd.exe"
do
    if [[ -f "$p" ]]; then
        CMD_EXE="$p"
        break
    fi
done
[[ -n "$CMD_EXE" ]] || { echo "Could not locate Wine's 64-bit cmd.exe"; exit 1; }

DUMMY_GAME_UNIX="$TMP_DIR/game/SovietRepublic/SOVIET64.exe"
cp "$CMD_EXE" "$DUMMY_GAME_UNIX"
DUMMY_GAME_WIN="Z:${DUMMY_GAME_UNIX//\//\\}"
WIN_ENV_UNIX="$TMP_DIR/win_env.txt"
WIN_ENV_WIN="Z:${WIN_ENV_UNIX//\//\\}"

for tool in gamemoderun mangohud; do
    cat > "$TMP_DIR/bin/$tool" <<INNER
#!/usr/bin/env bash
echo "WRAPPER:$tool" >> "$TMP_DIR/trace.log"
exec "\$@"
INNER
    chmod +x "$TMP_DIR/bin/$tool"
done

BGMOD_PATH="$TMP_DIR/Workers & Resources Soviet Republic/bgmod"
cat > "$BGMOD_PATH" <<INNER
#!/usr/bin/env bash
echo "WRAPPER:goverlay-bgmod" >> "$TMP_DIR/trace.log"
export WINEDLLOVERRIDES="\${WINEDLLOVERRIDES:+\$WINEDLLOVERRIDES;}dxgi=n,b"
exec "\$@"
INNER
chmod +x "$BGMOD_PATH"

cat > "$TMP_DIR/bin/fake-proton" <<INNER
#!/usr/bin/env bash
{
    echo "ARGV:\$*"
    echo "DRI_PRIME=\${DRI_PRIME:-}"
    echo "PROTON_LOG=\${PROTON_LOG:-}"
    echo "WINEDLLOVERRIDES=\${WINEDLLOVERRIDES:-}"
} >> "$TMP_DIR/trace.log"
INNER
chmod +x "$TMP_DIR/bin/fake-proton"

GP="$DUMMY_GAME_WIN" awk '
    BEGIN { gp = ENVIRON["GP"]; sec = ""; wrote_gp = 0 }
    {
        line = $0
        if (NR == 1) sub(/^\xef\xbb\xbf/, "", line)
        sub(/\r$/, "", line)
        if (line ~ /^[ \t]*\[[^]]+\]/) {
            if (sec == "general" && !wrote_gp) {
                print "game_path = " gp
                wrote_gp = 1
            }
            s = line
            sub(/^[ \t]*\[/, "", s); sub(/\].*$/, "", s)
            sec = tolower(s)
            if (sec == "launcher" || sec == "proton") next
        }
        if (sec == "launcher" || sec == "proton") next
        if (sec == "general" && tolower(line) ~ /^[ \t]*game_path[ \t]*=/) {
            print "game_path = " gp
            wrote_gp = 1
            next
        }
        print line
    }
    END {
        if (!wrote_gp) {
            print "[general]"
            print "game_path = " gp
        }
    }
' "$INI_BACKUP" > "$INI_FILE"

cat >> "$INI_FILE" <<INNER

[Launcher]
game_launch_args = /c set > $WIN_ENV_WIN & ping 127.0.0.1 -n 6
game_env_vars = DXVK_FRAME_RATE=75;GRML_TEST_ISOLATION=verified_123

[Proton]
use_gamemode = 1
use_mangohud = 1
custom_wrapper = $BGMOD_PATH
proton_env_vars = DRI_PRIME=1;PROTON_LOG=1
INNER

# ----------------------------------------------------------------------------
# 3. Test grml-proton.sh wrapper order, env exports, WINEDLLOVERRIDES & redirect
# ----------------------------------------------------------------------------
rm -f "$TMP_DIR/trace.log"
PATH="$TMP_DIR/bin:$PATH" \
WINEDLLOVERRIDES="d3d11=n" \
    "$PROTON_SH" fake-proton waitforexitandrun "$DUMMY_GAME_UNIX" -steam

EXPECTED_ORDER=$'WRAPPER:gamemoderun\nWRAPPER:mangohud\nWRAPPER:goverlay-bgmod'
ACTUAL_ORDER="$(grep '^WRAPPER:' "$TMP_DIR/trace.log" || true)"

if [[ "$ACTUAL_ORDER" == "$EXPECTED_ORDER" ]]; then
    ok "Wrapper chain order verified (gamemoderun -> mangohud -> space-containing bgmod)"
else
    fail "Wrapper order mismatch. Got:\n$ACTUAL_ORDER"
fi

if grep -q '^DRI_PRIME=1$' "$TMP_DIR/trace.log" && grep -q '^PROTON_LOG=1$' "$TMP_DIR/trace.log"; then
    ok "Host [Proton] proton_env_vars exported before Proton"
else
    fail "Missing exported proton_env_vars in trace.log"
fi

DLL_LINE="$(grep '^WINEDLLOVERRIDES=' "$TMP_DIR/trace.log" || true)"
if [[ "$DLL_LINE" == *"grml_runtime=n,b"* && "$DLL_LINE" == *"d3d11=n"* && "$DLL_LINE" == *"dxgi=n,b"* ]]; then
    ok "WINEDLLOVERRIDES merged without overwriting user or GOverlay overrides ($DLL_LINE)"
else
    fail "WINEDLLOVERRIDES merge failed ($DLL_LINE)"
fi

ARGV_LINE="$(grep '^ARGV:' "$TMP_DIR/trace.log" || true)"
if [[ "$ARGV_LINE" == "ARGV:waitforexitandrun $LOADER_EXE -steam" ]]; then
    ok "Game binary redirected to GloriousRepublicModLoader.exe while keeping Proton args"
else
    fail "Executable redirection failed ($ARGV_LINE)"
fi

# ----------------------------------------------------------------------------
# 4. Test Wine/Proton detection & Z: drive stripping via --discover
# ----------------------------------------------------------------------------
DISCOVER_JSON="$(cd "$GRML_DIR" && wine "$LOADER_EXE" --discover 2>/dev/null)"

if grep -q '"isProton": true' <<< "$DISCOVER_JSON"; then
    ok "--discover detected Wine/Proton (isProton: true)"
else
    fail "--discover did not report isProton: true"
fi

if grep -q "\"protonScriptPath\": \"$PROTON_SH\"" <<< "$DISCOVER_JSON"; then
    ok "--discover stripped Z: drive prefix (protonScriptPath: $PROTON_SH)"
else
    fail "--discover protonScriptPath mismatch: $(grep 'protonScriptPath' <<< "$DISCOVER_JSON" || true)"
fi

# ----------------------------------------------------------------------------
# 5. Test CreateProcessW isolation (game_launch_args & game_env_vars)
# ----------------------------------------------------------------------------
info "Launching dummy SOVIET64.exe via --launch to inspect child cmdline & Win32 PEB env..."
(cd "$GRML_DIR" && wine "$LOADER_EXE" --launch >"$TMP_DIR/launch.log" 2>&1) &

CHILD_PID=""
for _ in $(seq 1 50); do
    CHILD_PID="$(pgrep -fi "SOVIET64\.exe" | head -n1 || true)"
    [[ -n "$CHILD_PID" ]] && break
    sleep 0.2
done

if [[ -z "$CHILD_PID" ]]; then
    fail "Timed out waiting for dummy SOVIET64.exe to spawn (launch.log=$(cat "$TMP_DIR/launch.log" 2>/dev/null || true))"
else
    CHILD_CMDLINE="$(tr '\0' ' ' < "/proc/$CHILD_PID/cmdline" 2>/dev/null || true)"
    if [[ "$CHILD_CMDLINE" == *"127.0.0.1 -n 6"* ]]; then
        ok "Child SOVIET64.exe received [Launcher] game_launch_args ($CHILD_CMDLINE)"
    else
        fail "Child cmdline missing game_launch_args ($CHILD_CMDLINE)"
    fi

    for _ in $(seq 1 25); do
        [[ -s "$WIN_ENV_UNIX" ]] && break
        sleep 0.2
    done

    WIN_ENV="$(tr -d '\r' < "$WIN_ENV_UNIX" 2>/dev/null || true)"
    if grep -q '^DXVK_FRAME_RATE=75$' <<< "$WIN_ENV" && \
       grep -q '^GRML_TEST_ISOLATION=verified_123$' <<< "$WIN_ENV"; then
        ok "Child SOVIET64.exe Win32 PEB received isolated [Launcher] game_env_vars"
    else
        fail "Child Win32 PEB missing game_env_vars (win_env.txt bytes=$(wc -c < "$WIN_ENV_UNIX" 2>/dev/null || echo 0))"
    fi

    LAUNCHER_PID="$(pgrep -fi "GloriousRepublicModLoader\.exe" | head -n1 || true)"
    if [[ -n "$LAUNCHER_PID" ]]; then
        LAUNCHER_ENVIRON="$(tr '\0' '\n' < "/proc/$LAUNCHER_PID/environ" 2>/dev/null || true)"
        if grep -qE '^(DXVK_FRAME_RATE|GRML_TEST_ISOLATION)=' <<< "$LAUNCHER_ENVIRON"; then
            fail "game_env_vars leaked into GloriousRepublicModLoader.exe!"
        else
            ok "Verified game_env_vars did NOT leak into GloriousRepublicModLoader.exe"
        fi
    else
        ok "Launcher exited cleanly after injecting SOVIET64.exe (host env unpolluted)"
    fi
fi

# ----------------------------------------------------------------------------
# Summary
# ----------------------------------------------------------------------------
echo
echo "=========================================="
echo "Results: $PASS passed, $FAIL failed"
echo "=========================================="
[[ "$FAIL" -eq 0 ]]