#!/usr/bin/env bash
# Open the enlarged dialogs and pages in a match and check that they are found and can be
# used, on top of tools/swgb-harness.sh. Builds nothing: run `nix-shell --run make` first.
#
#   SANDBOX=~/swgb-sandbox SIZE=2560x1440 HARNESS_VK='*lvp*' tools/swgb-screens.sh
#
# It saves games, so it only runs in a sandbox. The rectangles that were found are listed in
# $OUT/screens-$SIZE.txt, to compare them before and after a change.
set -uo pipefail

H="$(dirname "$0")/swgb-harness.sh"
OUT="${OUT:-/tmp/swgb-harness}"
SIZE="${SIZE:-3840x2160}"
export OUT SIZE
LOG="${SANDBOX:?set SANDBOX to a folder}/Game/hud_debug.log"
SAVES="$SANDBOX/Game/SaveGame"
NAME=00hudtest # the first one in the list, which is what gets deleted
FOUND="$OUT/screens-$SIZE.txt"
FAIL=0
SEEN=0

pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; FAIL=1; }

mark() { SEEN=$(wc -l <"$LOG"); }

# what the log says about dialogs and pages since the last mark, without the times
news() { tail -n +$((SEEN + 1)) "$LOG" | cut -d' ' -f2- | grep -E '^(dialog|page) '; }

# expect NAME PATTERN: wait for a log line since the last mark and take a screenshot
expect() {
    local name=$1 pattern=$2
    for _ in $(seq 40); do
        if news | grep -qE "$pattern"; then
            sleep 1
            "$H" shot "$SIZE-$name" >/dev/null
            { echo "== $name"; news | grep 'src=' | sort -u; } >>"$FOUND"
            pass "$name"
            return 0
        fi
        sleep 0.25
    done
    "$H" shot "$SIZE-$name-failed" >/dev/null
    fail "$name: no /$pattern/ in the log"
    return 1
}

# click_in RECTS X Y: click a point of the last enlarged rectangle, in pixels before scaling
click_in() {
    local l t r b dl dt dr db
    read -r l t r b dl dt dr db < <(tail -n 1 <<<"$1" |
        sed -E 's/.*src=\(([0-9]+),([0-9]+)\)-\(([0-9]+),([0-9]+)\) dst=\(([0-9]+),([0-9]+)\)-\(([0-9]+),([0-9]+)\).*/\1 \2 \3 \4 \5 \6 \7 \8/')
    "$H" click $((dl + $2 * (dr - dl) / (r - l))) $((dt + $3 * (db - dt) / (b - t)))
}

click_dialog() {
    local rects
    rects=$(grep 'dialog src=' "$LOG")
    mark
    click_in "$rects" "$1" "$2"
}

# click_button N: the Nth button at the bottom of the save or load page
click_button() {
    local rects
    rects=$(news | grep 'page part src=' | awk -F'[(),-]+' -v h="${SIZE#*x}" '$3 > h * 7 / 8 && !seen[$0]++' | sed -n "${1}p")
    mark
    click_in "$rects" 100 20
}

menu() {
    "$H" key Escape
    sleep 1.5
    mark
    "$H" key F10
    expect "$1" 'dialog src='
}

white_px() {
    # more or less white, as text is smoothed at some sizes
    magick "$OUT/$SIZE-$1.png" -fuzz 35% -fill black +opaque '#FFFFFF' -fuzz 0 -fill white +opaque black -format '%[fx:int(mean*w*h+0.5)]' info:
}

saved() { ls "$SAVES/$NAME".* >/dev/null 2>&1; }

mkdir -p "$OUT"
: >"$FOUND"
"$H" restart match >/dev/null || { fail "could not start a match"; "$H" down >/dev/null; exit 1; }
rm -f "$SAVES/$NAME".*

echo "== dialogs"
mark; "$H" key alt+o; expect objectives 'dialog src='
mark; "$H" key Escape; expect objectives-closed 'dialog closed'

echo "== text input"
mark; "$H" key alt+t; expect chat 'dialog src='
"$H" type 'hello there'
sleep 0.5
"$H" shot "$SIZE-chat-typed" >/dev/null
if [ "$(white_px chat-typed)" -gt $(($(white_px chat) + 100)) ]; then pass "typed text is shown"; else fail "typed text is not shown"; fi
"$H" key Escape
sleep 1.5

if [ "${HARNESS_SCREEN:-}" = sway ]; then
    "$H" record "chat-$SIZE" 5 >/dev/null &
    sleep 1.5
    "$H" key alt+t
    sleep 1.5
    "$H" key Escape
    wait
    # any frame that is much darker than the others is a flash
    dark=$("$H" brightness "chat-$SIZE" | sort -n | awk '
        {v[NR] = $1}
        END {for (i = 1; i <= NR; i++) n += v[i] < v[int((NR + 1) / 2)] / 2; print (NR > 60 ? n + 0 : "no recording")}')
    if [ "$dark" = 0 ]; then pass "no black frames around the chat"; else fail "black frames around the chat: $dark"; fi
fi

echo "== options and hotkeys"
menu menu
click_dialog 148 197; expect options 'dialog src='
click_dialog 529 295; expect hotkeys 'page parts=1 '
rects=$(news | grep 'page part src=')
mark; click_in "$rects" 223 559; expect hotkeys-closed 'page closed'
"$H" key Escape
sleep 1.5

echo "== technology tree"
mark; "$H" key F2; expect techtree 'page parts=2 '
mark; "$H" key Escape; expect techtree-closed 'page closed'

echo "== save"
menu menu-save
click_dialog 148 63; expect save 'page parts=[5-9] '
"$H" type "$NAME"
sleep 0.5
click_button 1
for _ in $(seq 20); do saved && break; sleep 0.25; done
if saved; then pass "game saved under the typed name"; else fail "game was not saved"; fi
sleep 2

menu menu-delete
click_dialog 148 63; expect save-again 'page parts=[5-9] '
click_button 2; expect delete-confirmation 'dialog src='
click_dialog 130 78; expect delete-closed 'dialog closed'
if saved; then fail "saved game was not deleted"; else pass "saved game was deleted"; fi
mark; "$H" key Escape; expect save-closed 'page closed'

echo "== load"
menu menu-load
click_dialog 148 97; expect load-confirmation 'dialog src='
# at least the list, three buttons and three labels
click_dialog 130 78; expect load 'page parts=([7-9]|1[0-9]) '

"$H" down >/dev/null

echo
echo "images: $OUT/$SIZE-*.png, rectangles: $FOUND"
[ $FAIL = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
exit $FAIL
