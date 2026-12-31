#!/usr/bin/env bash
# Scripted HUD-scaling regression run on top of tools/swgb-harness.sh.
# Builds nothing: run `nix-shell --run make` first. Writes images + summary to $OUT.
#
#   OUT=/tmp/hudtest SANDBOX=~/swgb-sandbox HARNESS_VK='*lvp*' tools/swgb-hudtest.sh
#
# Only at 3840x2160. See swgb-harness.sh for the other settings.
set -uo pipefail

H="$(dirname "$0")/swgb-harness.sh"
OUT="${OUT:-/tmp/swgb-harness}"
export OUT
STEAMAPPS="${STEAMAPPS:-$HOME/.local/share/Steam/steamapps}"
LOG="${SANDBOX:-$STEAMAPPS/common/STAR WARS - Galactic Battlegrounds Saga}/Game/hud_debug.log"
FAIL=0

pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; FAIL=1; }

# white blobs above the enlarged bar whose surroundings are only black and white:
# specks floating over unexplored map (eg. stray pixels copied by an overlay)
# only blobs with even width and height: overlay specks are 2x enlarged, while the
# game itself leaves odd-sized single pixels over unexplored map
floating_specks() {
    local f=$1 n=0 g x y
    for g in $(magick "$f" -alpha off -crop 2640x500+0+1160 +repage -fill black +opaque '#FFFFFF' -fill white -opaque '#FFFFFF' \
            -define connected-components:verbose=true -connected-components 8 null: |
            awk 'NR>1 && $NF ~ /255,255,255/ {split($2,g,/[x+]/); if (g[1]%2==0 && g[2]%2==0) print $2}'); do
        x=$(echo "$g" | cut -d+ -f2); y=$(echo "$g" | cut -d+ -f3)
        if magick "$f" -alpha off -crop "24x24+$((x - 10))+$((y + 1160 - 10))" +repage -depth 8 -format %c histogram:info:- |
                awk '$3 != "#000000" && $3 != "#FFFFFF" {found = 1} END {exit !found}'; then
            continue
        fi
        n=$((n + 1))
    done
    echo $n
}

# count pure white pixels (the game's cursor) in a WxH+X+Y crop of a screenshot
white_px() {
    magick "$1" -crop "$2" +repage -fill black +opaque '#FFFFFF' -fill white -opaque '#FFFFFF' \
        -format '%[fx:int(mean*w*h+0.5)]' info:
}

echo "== start (forced import unhook to exercise the safety net)"
HUD_TEST_UNHOOK=1 "$H" restart match >/dev/null || { fail "could not start a match"; exit 1; }
sleep 4

if grep -q 'hook_verify: .* re-hooking' "$LOG"; then
    pass "unhooked imports were restored"
else
    fail "no re-hook after forced unhook"
fi

echo "== cursor follows the pointer from the world into the enlarged bar"
X=1000
"$H" move $X 1400
for Y in 1500 1640 1655 1670 1700 1800 1950 2100; do
    "$H" glide $X $((Y - 20)) $X $Y 4 >/dev/null
    sleep 0.6
    "$H" shot "cursor-$Y" >/dev/null
    # the cursor hangs down-right from its hotspot; 2x larger over the bar
    n=$(white_px "$OUT/cursor-$Y.png" "70x45+$((X - 4))+$((Y - 4))")
    if [ "${n:-0}" -gt 20 ]; then pass "cursor at y=$Y ($n px)"; else fail "cursor missing at y=$Y ($n px)"; fi
    magick "$OUT/cursor-$Y.png" -crop "200x200+$((X - 60))+$((Y - 60))" +repage \
        -fill none -stroke red -draw "line 50,60 70,60" -draw "line 60,50 60,70" "$OUT/cursor-$Y-crop.png"
done
magick montage "$OUT"/cursor-*-crop.png -tile x1 -geometry +4+4 -background gray30 "$OUT/cursor-strip.png"

echo "== scores stay clean while scrolling over unexplored areas"
"$H" move 1920 1000
"$H" shot scores-before >/dev/null
"$H" hold Up 1.5; "$H" hold Left 1.5; "$H" hold Down 1
sleep 1
"$H" shot scores-after >/dev/null
for s in before after; do
    magick "$OUT/scores-$s.png" -crop 1100x700+2740+1100 +repage "$OUT/scores-$s-crop.png"
done
magick montage "$OUT/scores-before-crop.png" "$OUT/scores-after-crop.png" -tile 2x1 -geometry +4+4 \
    -background gray30 -resize 50% "$OUT/scores.png"

echo "== no floating white specks while scrolling diagonally with the mouse over the HUD"
"$H" move 1990 1900
floating_max=0
for i in $(seq 1 12); do
    "$H" hold Up+Right 0.15
    sleep 0.4
    "$H" shot "speck-$i" >/dev/null
    n=$(floating_specks "$OUT/speck-$i.png")
    [ "$n" -gt "$floating_max" ] && floating_max=$n
done
if [ "$floating_max" -eq 0 ]; then pass "no floating specks"; else fail "floating specks (max $floating_max per frame)"; fi

echo "== help text above the enlarged bar while hovering a command button"
"$H" move 1920 600
"$H" key h
sleep 1
"$H" glide 600 1500 92 1760 8 >/dev/null
sleep 1.5
"$H" shot help >/dev/null
n=$(white_px "$OUT/help.png" "1400x300+0+1350")
if [ "${n:-0}" -gt 500 ]; then pass "help text shown ($n px)"; else fail "help text missing ($n px)"; fi
magick "$OUT/help.png" -resize 1280x720 "$OUT/help-small.png"

"$H" down >/dev/null

echo
echo "images: $OUT/cursor-strip.png $OUT/scores.png $OUT/help-small.png $OUT/speck-*.png"
[ $FAIL = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
exit $FAIL
