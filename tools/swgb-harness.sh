#!/usr/bin/env bash
# Headless test harness: run Star Wars Galactic Battlegrounds: Expanding Fronts
# (Steam, Proton) on a virtual X display, drive it with xdotool and take
# screenshots, so cnc-ddraw changes can be tested without a human at the screen.
#
#   tools/swgb-harness.sh sandbox         create or update the copy of the game in $SANDBOX
#   tools/swgb-harness.sh up              start the display + the game, wait for its window
#   tools/swgb-harness.sh shot NAME       screenshot -> $OUT/NAME.png
#   tools/swgb-harness.sh move X Y        move the mouse (screen pixels)
#   tools/swgb-harness.sh glide X1 Y1 X2 Y2 [STEPS]   move in small steps
#   tools/swgb-harness.sh click X Y [BTN] move + click (BTN 1=left, 3=right)
#   tools/swgb-harness.sh key KEYS...     xdotool key names, eg. Escape F10
#   tools/swgb-harness.sh type TEXT       type text
#   tools/swgb-harness.sh record NAME SECS   60 fps video -> $OUT/NAME.mkv (HARNESS_SCREEN=sway)
#   tools/swgb-harness.sh brightness NAME    average brightness of each frame of a recording
#   tools/swgb-harness.sh hold KEY [SECS]  hold a key down, eg. Up 2 to scroll the map
#   tools/swgb-harness.sh log [N]         last N lines of hud_debug.log
#   tools/swgb-harness.sh install         copy ./ddraw.dll into the game folder
#   tools/swgb-harness.sh match           main menu -> start a standard game, wait for it
#   tools/swgb-harness.sh restart [match] down + install + up (+ match)
#   tools/swgb-harness.sh down            stop the game and the display
#
# Env: OUT (screenshot dir), HARNESS_DISPLAY (default :99),
#      HARNESS_VK (vulkan driver glob for VK_LOADER_DRIVERS_SELECT, default *radeon*)
#      SANDBOX (folder for a private copy of the game and its Proton prefix: the installed
#          game is then never touched and may be running. Recommended, needs about 4 GB)
#      SIZE (default 3840x2160; other sizes need SANDBOX, which sets the game to it)
#      HARNESS_SCREEN (xvfb, or sway: headless sway with Xwayland, for drivers that cannot
#          present to Xvfb, eg. nvidia, and for recordings)
#      STEAMAPPS (Steam library, default ~/.local/share/Steam/steamapps)
#      HARNESS_PROTON (default "Proton - Experimental")
set -euo pipefail

APPID=356500
STEAMAPPS="${STEAMAPPS:-$HOME/.local/share/Steam/steamapps}"
INSTALLED_GAME="$STEAMAPPS/common/STAR WARS - Galactic Battlegrounds Saga/Game"
INSTALLED_COMPAT="$STEAMAPPS/compatdata/$APPID"
SANDBOX="${SANDBOX:+$(realpath -m "$SANDBOX")}"
GAME_DIR="${SANDBOX:+$SANDBOX/Game}"
GAME_DIR="${GAME_DIR:-$INSTALLED_GAME}"
COMPAT="${SANDBOX:+$SANDBOX/compat}"
COMPAT="${COMPAT:-$INSTALLED_COMPAT}"
EXE=battlegrounds_x2.exe
DISP="${HARNESS_DISPLAY:-:99}"
SIZE="${SIZE:-3840x2160}"
WIDTH="${SIZE%x*}"
HEIGHT="${SIZE#*x}"
HARNESS_SCREEN="${HARNESS_SCREEN:-xvfb}"
OUT="${OUT:-/tmp/swgb-harness}"
STATE="$OUT/.state"
REPO="$(cd "$(dirname "$0")/.." && pwd)"
NIXPKGS_TOOLS=(nixpkgs#xorg.xvfb nixpkgs#xdotool nixpkgs#xorg.xwininfo
    nixpkgs#grim nixpkgs#wf-recorder nixpkgs#ffmpeg)

mkdir -p "$OUT" "$STATE"

if [ -z "$SANDBOX" ] && [ "$SIZE" != 3840x2160 ]; then
    echo "SIZE needs SANDBOX" >&2
    exit 1
fi

# sway picks a free display number
if [ "$HARNESS_SCREEN" = sway ]; then
    DISP="$(cat "$STATE/display" 2>/dev/null || echo :none)"
fi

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

game_pids() {
    ps -eo pid=,stat=,comm= | awk '$2 !~ /^Z/ && $3 ~ /^battlegrounds/ {print $1}'
}

any_game_pid() {
    # any running copy of the game that shares our files, including the user's own Steam session
    if [ -n "$SANDBOX" ]; then game_pid; else game_pids | head -n 1; fi
}

game_pid() {
    # only our copy: the one of the sandbox, or else the one on our virtual display
    local pid
    for pid in $(game_pids); do
        if [ -n "$SANDBOX" ]; then
            { tr '\0\\' '\n/' <"/proc/$pid/cmdline"; } 2>/dev/null | grep -qF "$GAME_DIR/"
        else
            { tr '\0' '\n' <"/proc/$pid/environ"; } 2>/dev/null | grep -qx "DISPLAY=$DISP"
        fi && { echo "$pid"; return; }
    done
    return 0
}

in_sway() {
    XDG_RUNTIME_DIR="$STATE/run" WAYLAND_DISPLAY="$(cd "$STATE/run" && ls -d wayland-? | head -n 1)" tools "$@"
}

display_up() {
    DISPLAY="$DISP" tools xwininfo -root >/dev/null 2>&1 && return 0

    if [ "$HARNESS_SCREEN" = sway ]; then
        rm -f "$STATE/display"
        mkdir -p -m 700 "$STATE/run"
        cat >"$STATE/sway.conf" <<EOF
output HEADLESS-1 resolution $SIZE
xwayland force
default_border none
exec sh -c 'echo \$DISPLAY >"$STATE/display"'
EOF
        env -u WAYLAND_DISPLAY -u DISPLAY -u SWAYSOCK -u I3SOCK XDG_RUNTIME_DIR="$STATE/run" \
            WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
            sway --unsupported-gpu -c "$STATE/sway.conf" >"$STATE/display.log" 2>&1 &
    else
        tools Xvfb "$DISP" -screen 0 "${SIZE}x24" -nolisten tcp +extension GLX >"$STATE/display.log" 2>&1 &
    fi
    echo $! >"$STATE/display.pid"

    for _ in $(seq 100); do
        [ "$HARNESS_SCREEN" = sway ] && DISP="$(cat "$STATE/display" 2>/dev/null || echo :none)"
        DISPLAY="$DISP" tools xwininfo -root >/dev/null 2>&1 && return 0
        sleep 0.2
    done

    echo "no display, see $STATE/display.log" >&2
    return 1
}

cmd_sandbox() {
    local reg="$COMPAT/pfx/user.reg" ini="$GAME_DIR/ddraw.ini"

    [ -n "$SANDBOX" ] || { echo "set SANDBOX to a folder" >&2; exit 1; }
    [ -z "$(game_pid)" ] || { echo "the sandbox is in use, stop it first" >&2; exit 1; }

    mkdir -p "$SANDBOX"
    [ -d "$GAME_DIR" ] || cp -a --reflink=auto "$INSTALLED_GAME" "$GAME_DIR"
    [ -d "$COMPAT" ] || cp -a --reflink=auto "$INSTALLED_COMPAT" "$COMPAT"

    grep -q '^"Screen Size X"=' "$reg" || { echo "start the installed game once and pick a resolution first" >&2; exit 1; }

    # resolution, and no "which version?" dialog at startup
    sed -i -E \
        -e "/Expanding Fronts[^]]*1\.0\]/,/^\s*$/ s/^(\"Screen Size\"=dword:)[0-9a-f]+/\1$(printf %08x "$WIDTH")/" \
        -e "s/^(\"Screen Size X\"=dword:)[0-9a-f]+/\1$(printf %08x "$WIDTH")/" \
        -e "s/^(\"Screen Size Y\"=dword:)[0-9a-f]+/\1$(printf %08x "$HEIGHT")/" \
        -e 's/^("Ask At Startup"=dword:)[0-9a-f]+/\100000000/' "$reg"

    # the section of the preset instead of the installed one
    awk '/^\[/ {skip = /^\[battlegrounds_x2\]/} !skip' "$ini" >"$ini.new"
    printf '\r\n' >>"$ini.new"
    sed -n '/^\[battlegrounds_x2\]/,$ s/$/\r/p' "$REPO/presets/swgb-expanding-fronts.ini" >>"$ini.new"
    mv "$ini.new" "$ini"
}

cmd_up() {
    if [ -n "$(any_game_pid)" ]; then
        # the harness shares the Steam Proton prefix (and its wineserver) with the real game
        echo "the game is already running (pid $(any_game_pid)); close it first" >&2
        exit 1
    fi

    display_up

    if [ -z "$SANDBOX" ]; then
        # no "which version?" dialog at startup
        protontricks -c "wine reg add 'HKCU\\Software\\LucasArts Entertainment Company LLC\\Star Wars Galactic Battlegrounds: Expanding Fronts\\Configurator' /v 'Ask At Startup' /t REG_DWORD /d 0 /f" $APPID >/dev/null 2>&1 || true
    fi

    rm -f "$GAME_DIR/hud_debug.log"

    (
        cd "$GAME_DIR"
        export DISPLAY="$DISP"
        export WINEDLLOVERRIDES="ddraw=n,b"
        export HUD_DEBUG=1
        export VK_LOADER_DRIVERS_SELECT="${HARNESS_VK:-*radeon*}"
        [ -n "${HUD_TEST_UNHOOK:-}" ] && export HUD_TEST_UNHOOK

        if [ -n "$SANDBOX" ] || [ "${HARNESS_LAUNCH:-protontricks}" = steam ]; then
            # same chain Steam uses: runtime entry point -> proton waitforexitandrun
            local steam="$HOME/.local/share/Steam"
            export STEAM_COMPAT_DATA_PATH="$COMPAT"
            export STEAM_COMPAT_CLIENT_INSTALL_PATH="$steam"
            export SteamAppId=$APPID SteamGameId=$APPID
            export PULSE_SERVER=unix:/nonexistent PIPEWIRE_REMOTE=nonexistent # no sound
            env -u WAYLAND_DISPLAY steam-run "$STEAMAPPS/common/SteamLinuxRuntime_4/_v2-entry-point" --verb=waitforexitandrun -- \
                "$STEAMAPPS/common/${HARNESS_PROTON:-Proton - Experimental}/proton" waitforexitandrun "$GAME_DIR/$EXE"
        else
            protontricks-launch --appid $APPID --cwd-app "$GAME_DIR/$EXE"
        fi
    ) >"$STATE/game.log" 2>&1 &
    echo $! >"$STATE/launcher.pid"

    for _ in $(seq 240); do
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
        if [ -z "$SANDBOX" ] && [ "$(any_game_pid)" = "$(game_pid)" ] && [ "$(game_pids | wc -l)" -eq 1 ]; then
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

    if [ -n "$SANDBOX" ]; then
        # the rest of Wine and the launcher may stay behind without the game
        local pid
        for pid in $(pgrep -u "$(id -u)" .); do
            if { tr '\0' '\n' <"/proc/$pid/environ"; } 2>/dev/null | grep -qx "STEAM_COMPAT_DATA_PATH=$COMPAT"; then
                kill "$pid" 2>/dev/null || true
            fi
        done
    fi

    if [ -f "$STATE/display.pid" ]; then
        kill "$(cat "$STATE/display.pid")" 2>/dev/null || true
        rm -f "$STATE/display.pid" "$STATE/display"
    fi

    echo "down"
}

cmd_shot() {
    local name="${1:?name}"
    if [ "$HARNESS_SCREEN" = sway ]; then
        in_sway grim "$OUT/$name.png"
    else
        DISPLAY="$DISP" import -window root "$OUT/$name.png"
    fi
    echo "$OUT/$name.png"
}

cmd_record() {
    [ "$HARNESS_SCREEN" = sway ] || { echo "recording needs HARNESS_SCREEN=sway" >&2; exit 1; }
    in_sway timeout --signal=INT "$2" wf-recorder -y -D -r 60 -c libx264 -p preset=ultrafast -f "$OUT/$1.mkv" \
        >"$STATE/record.log" 2>&1 || true
    [ -s "$OUT/$1.mkv" ] && echo "$OUT/$1.mkv"
}

cmd_brightness() {
    tools ffmpeg -hide_banner -nostdin -i "$OUT/$1.mkv" \
        -vf 'scale=320:-1,signalstats,metadata=print:key=lavfi.signalstats.YAVG:file=-' -f null - 2>/dev/null |
        sed -n 's/.*YAVG=//p'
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
    # the game polls the button, so hold it for a moment
    xdo mousemove --sync "$1" "$2" sleep 0.15 mousedown "${3:-1}" sleep 0.08 mouseup "${3:-1}"
}

cmd_key() {
    xdo key --delay 80 "$@"
}

cmd_type() {
    xdo type --delay 80 "$1"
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
    [ -z "$SANDBOX" ] || cmd_sandbox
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

menu_click() {
    # position in the main menu: an 800x600 image as high as the screen
    cmd_click $(( (WIDTH - HEIGHT * 4 / 3) / 2 + $1 * HEIGHT / 600 )) $(( $2 * HEIGHT / 600 ))
}

cmd_match() {
    # main menu -> Single Player -> Standard Game -> Start Game
    wait_log 'layout 800x600' 120
    sleep 10
    menu_click 346 242
    sleep 4
    menu_click 602 227
    sleep 6

    local try
    for try in 1 2 3; do
        menu_click 118 567
        if wait_log "layout $SIZE" 30; then
            sleep 7
            echo "in match"
            return 0
        fi
        cmd_shot "match-failed-$try"
        # a message box may be in the way
        menu_click 400 333
        sleep 3
    done

    return 1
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
    sandbox|up|down|shot|record|brightness|move|glide|click|key|type|hold|log|install|match|restart) "cmd_$cmd" "$@" ;;
    *) sed -n '2,/^set /{/^set /!p}' "$0"; exit 1 ;;
esac
