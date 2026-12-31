#!/usr/bin/env bash
# Headless test harness: run Star Wars Galactic Battlegrounds: Expanding Fronts
# (Steam, Proton) on a virtual X display, drive it with xdotool and take
# screenshots, so cnc-ddraw changes can be tested without a human at the screen.
#
#   tools/swgb-harness.sh up              start Xvfb + the game, wait for its window
#   tools/swgb-harness.sh shot NAME       screenshot -> $OUT/NAME.png
#   tools/swgb-harness.sh move X Y        move the mouse (screen pixels)
#   tools/swgb-harness.sh glide X1 Y1 X2 Y2 [STEPS]   move in small steps
#   tools/swgb-harness.sh click X Y [BTN] move + click (BTN 1=left, 3=right)
#   tools/swgb-harness.sh key KEYS...     xdotool key names, eg. Escape F10
#   tools/swgb-harness.sh hold KEY [SECS]  hold a key down, eg. Up 2 to scroll the map
#   tools/swgb-harness.sh log [N]         last N lines of hud_debug.log
#   tools/swgb-harness.sh install         copy ./ddraw.dll into the game folder
#   tools/swgb-harness.sh match           main menu -> start a standard game, wait for it
#   tools/swgb-harness.sh restart [match] down + install + up (+ match)
#   tools/swgb-harness.sh down            stop the game and Xvfb
#
# Env: OUT (screenshot dir), HARNESS_DISPLAY (default :99),
#      HARNESS_VK (vulkan driver glob for VK_LOADER_DRIVERS_SELECT, default *radeon*)
set -euo pipefail

APPID=356500
GAME_DIR="$HOME/.local/share/Steam/steamapps/common/STAR WARS - Galactic Battlegrounds Saga/Game"
EXE=battlegrounds_x2.exe
DISP="${HARNESS_DISPLAY:-:99}"
SIZE=3840x2160
OUT="${OUT:-/tmp/swgb-harness}"
STATE="$OUT/.state"
REPO="$(cd "$(dirname "$0")/.." && pwd)"
NIXPKGS_TOOLS=(nixpkgs#xorg.xvfb nixpkgs#xdotool nixpkgs#xorg.xwininfo)

mkdir -p "$OUT" "$STATE"

tools() {
    # run a command with Xvfb/xdotool/xwininfo on PATH (store paths cached after first use)
    if [ ! -s "$STATE/toolpath" ]; then
        nix shell "${NIXPKGS_TOOLS[@]}" -c sh -c 'echo "$PATH"' >"$STATE/toolpath"
    fi
    PATH="$(cat "$STATE/toolpath")" "$@"
}

xdo() {
    DISPLAY="$DISP" tools xdotool "$@"
}

any_game_pid() {
    # any running copy of the game, including the user's own Steam session
    ps -eo pid=,comm= | awk '$2 ~ /^battlegrounds/ {print $1; exit}'
}

game_pid() {
    # only the copy running on our virtual display
    local pid
    for pid in $(ps -eo pid=,comm= | awk '$2 ~ /^battlegrounds/ {print $1}'); do
        if { tr '\0' '\n' <"/proc/$pid/environ"; } 2>/dev/null | grep -qx "DISPLAY=$DISP"; then
            echo "$pid"
            return
        fi
    done
}

cmd_up() {
    if [ -n "$(any_game_pid)" ]; then
        # the harness shares the Steam Proton prefix (and its wineserver) with the real game
        echo "the game is already running (pid $(any_game_pid)); close it first" >&2
        exit 1
    fi

    if ! DISPLAY="$DISP" tools xwininfo -root >/dev/null 2>&1; then
        tools Xvfb "$DISP" -screen 0 "${SIZE}x24" -nolisten tcp +extension GLX >"$STATE/xvfb.log" 2>&1 &
        echo $! >"$STATE/xvfb.pid"
        for _ in $(seq 50); do
            DISPLAY="$DISP" tools xwininfo -root >/dev/null 2>&1 && break
            sleep 0.2
        done
    fi

    # no "which version?" dialog at startup
    protontricks -c "wine reg add 'HKCU\\Software\\LucasArts Entertainment Company LLC\\Star Wars Galactic Battlegrounds: Expanding Fronts\\Configurator' /v 'Ask At Startup' /t REG_DWORD /d 0 /f" $APPID >/dev/null 2>&1 || true

    rm -f "$GAME_DIR/hud_debug.log"

    (
        cd "$GAME_DIR"
        export DISPLAY="$DISP"
        export WINEDLLOVERRIDES="ddraw=n,b"
        export HUD_DEBUG=1
        export VK_LOADER_DRIVERS_SELECT="${HARNESS_VK:-*radeon*}"
        [ -n "${HUD_TEST_UNHOOK:-}" ] && export HUD_TEST_UNHOOK

        if [ "${HARNESS_LAUNCH:-protontricks}" = steam ]; then
            # same chain Steam uses: runtime entry point -> proton waitforexitandrun
            local steam="$HOME/.local/share/Steam"
            export STEAM_COMPAT_DATA_PATH="$steam/steamapps/compatdata/$APPID"
            export STEAM_COMPAT_CLIENT_INSTALL_PATH="$steam"
            export SteamAppId=$APPID SteamGameId=$APPID
            steam-run "$steam/steamapps/common/SteamLinuxRuntime_4/_v2-entry-point" --verb=waitforexitandrun -- \
                "$steam/steamapps/common/Proton - Experimental/proton" waitforexitandrun "$GAME_DIR/$EXE"
        else
            protontricks-launch --appid $APPID --cwd-app "$GAME_DIR/$EXE"
        fi
    ) >"$STATE/game.log" 2>&1 &
    echo $! >"$STATE/launcher.pid"

    for _ in $(seq 120); do
        if xdo search --onlyvisible --name . >/dev/null 2>&1 && [ -n "$(game_pid)" ]; then
            echo "game up (pid $(game_pid)) on $DISP"
            return 0
        fi
        sleep 0.5
    done

    echo "game window did not appear, see $STATE/game.log" >&2
    exit 1
}

cmd_down() {
    if [ -n "$(game_pid)" ]; then
        # only stop the whole prefix if no other copy of the game (the user's) is running
        if [ "$(any_game_pid)" = "$(game_pid)" ] && [ $(ps -eo comm= | grep -c '^battlegrounds') -eq 1 ]; then
            protontricks -c "wineserver -k" $APPID >/dev/null 2>&1 || true
        else
            kill "$(game_pid)" 2>/dev/null || true
        fi

        for _ in $(seq 40); do
            [ -z "$(game_pid)" ] && break
            sleep 0.25
        done

        if [ -n "$(game_pid)" ]; then
            kill -9 "$(game_pid)" 2>/dev/null || true
        fi
    fi

    if [ -f "$STATE/xvfb.pid" ]; then
        kill "$(cat "$STATE/xvfb.pid")" 2>/dev/null || true
        rm -f "$STATE/xvfb.pid"
    fi

    echo "down"
}

cmd_shot() {
    local name="${1:?name}"
    DISPLAY="$DISP" import -window root "$OUT/$name.png"
    echo "$OUT/$name.png"
}

cmd_move() {
    xdo mousemove --sync "$1" "$2"
}

cmd_glide() {
    local x1=$1 y1=$2 x2=$3 y2=$4 steps=${5:-20}
    local script=""
    for i in $(seq 0 "$steps"); do
        script+="mousemove $(( x1 + (x2 - x1) * i / steps )) $(( y1 + (y2 - y1) * i / steps )) sleep 0.03 "
    done
    # shellcheck disable=SC2086
    xdo $script
}

cmd_click() {
    xdo mousemove --sync "$1" "$2" sleep 0.1 click "${3:-1}"
}

cmd_key() {
    xdo key --delay 80 "$@"
}

cmd_hold() {
    # hold key(s) for N seconds, eg. "Up" or "Up+Right" to scroll the map diagonally
    local keys
    IFS=+ read -r -a keys <<<"$1"
    xdo keydown "${keys[@]}" sleep "${2:-1}" keyup "${keys[@]}"
}

cmd_log() {
    tail -n "${1:-40}" "$GAME_DIR/hud_debug.log" 2>/dev/null || echo "(no hud_debug.log)"
}

cmd_install() {
    if [ -n "$(any_game_pid)" ]; then
        echo "game running, stop it first" >&2
        exit 1
    fi
    cp "$REPO/ddraw.dll" "$GAME_DIR/ddraw.dll"
    md5sum "$GAME_DIR/ddraw.dll"
}

wait_log() {
    # wait until hud_debug.log contains a line matching $1 (up to $2 seconds)
    local pattern="$1" secs="${2:-60}"
    for _ in $(seq $(( secs * 4 ))); do
        grep -q -E "$pattern" "$GAME_DIR/hud_debug.log" 2>/dev/null && return 0
        sleep 0.25
    done
    echo "timed out waiting for /$pattern/ in hud_debug.log" >&2
    return 1
}

cmd_match() {
    # main menu -> Single Player -> Standard Game -> Start Game (positions at 3840x2160,
    # menu is 800x600 pillarboxed to 2880x2160)
    wait_log 'layout 800x600' 60
    sleep 1
    cmd_click 1725 870
    sleep 2
    cmd_click 2649 819
    sleep 3
    cmd_click 906 2043
    wait_log 'layout 3840x2160' 120
    sleep 2
    echo "in match"
}

cmd_restart() {
    # down + install + up (+ match)
    cmd_down >/dev/null
    for _ in $(seq 60); do [ -z "$(any_game_pid)" ] && break; sleep 0.25; done
    cmd_install >/dev/null
    cmd_up
    [ "${1:-}" = match ] && cmd_match
    return 0
}

cmd="${1:-}"
shift || true

case "$cmd" in
    up|down|shot|move|glide|click|key|hold|log|install|match|restart) "cmd_$cmd" "$@" ;;
    *) sed -n '2,20p' "$0"; exit 1 ;;
esac
