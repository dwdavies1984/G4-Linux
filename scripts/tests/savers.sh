#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# G4 Linux's screen savers (apps/savers), built for this PC and tried under Xvfb with
# Mesa's software OpenGL (llvmpipe). Runs inside the forge VM:
#
#   bin/forge run scripts/tests/savers.sh [NAME...]      default: all of them
#
# For each: a picture of its OpenGL version at a moment that shows it (or after FRAMES
# frames, if given: a frame is a thirtieth of a second), out/savers/NAME.png; of its
# gentle version, out/savers/NAME-soft.png; and a run under saver-host, a stand-in for the lock screen that hands it a window,
# shrinks it, and stops it as g4-lock does. The costs it reports are a PC's, with
# software OpenGL: only the saver's own part says much about a G4 (try --debug there).
# Log: out/savers/savers.log.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT"
OUT=out/savers
B=$OUT/build
mkdir -p "$B"
LOG=$OUT/savers.log
: > "$LOG"
say() { echo "$*" | tee -a "$LOG"; }

# Built out of the source tree, so no programs land in the package's tarball.
rsync -a --delete --exclude=saver-host apps/savers/ "$B/"
warnings=$(make -C "$B" -s CFLAGS="-O2 -pipe" 2>&1 | grep -E 'warning|error')
[ -z "$warnings" ] || { say "FAIL: the build has warnings:"; say "$warnings"; exit 1; }
gcc -O2 -std=gnu11 -Wall -Wextra -o "$B/saver-host" scripts/tests/saver-host.c -lX11 || exit 1
say "built: $(cd "$B" && ls aurora southern-cross glass-g4 photos 2>/dev/null | xargs)"

# Photos' pictures: a folder of a few (the wallpapers, and two made here).
PICS=$OUT/pictures
mkdir -p "$PICS"
cp branding/art/wallpapers/g4/*.jpg "$PICS/" 2>/dev/null
[ -f "$PICS/gradient.png" ] || convert -size 1600x1200 gradient:'#203a70-#e0a060' "$PICS/gradient.png"
[ -f "$PICS/portrait.jpg" ] || convert -size 900x1400 plasma:fractal -blur 0x2 "$PICS/portrait.jpg"
export G4_SAVER_FOLDER="$ROOT/$PICS"
# (Photos keeps screen-sized copies here, not in this account's own cache.)
export XDG_CACHE_HOME="$ROOT/$OUT/cache"

X="xvfb-run -a -s"
fails=0
for s in ${@:-aurora southern-cross glass-g4 photos}; do
  [ -x "$B/$s" ] || { say "FAIL: $s wasn't built"; fails=$((fails + 1)); continue; }
  say "== $s"
  # (Aurora under way; Southern Cross as the Cross arrives; Photos
  # crossfading from its first picture to its second.)
  case $s in
    aurora) n=600 ;; southern-cross) n=2250 ;; glass-g4) n=300 ;; photos) n=330 ;; *) n=240 ;;
  esac
  $X "-screen 0 1024x768x24" "$B/$s" --test --frames "${FRAMES:-$n}" --software-ok --seed 7 --debug \
     --shot "$OUT/$s.png" 2>&1 | tee -a "$LOG" | grep -v '^$' | tail -n 3
  [ -s "$OUT/$s.png" ] || { say "FAIL: no picture from $s"; fails=$((fails + 1)); }
  $X "-screen 0 1024x768x24" "$B/$s" --test --frames "$([ $s = photos ] && echo 30 || echo 6)" --soft --seed 7 --debug \
     --shot "$OUT/$s-soft.png" 2>&1 | tee -a "$LOG" | tail -n 1
  [ -s "$OUT/$s-soft.png" ] || { say "FAIL: no gentle picture from $s"; fails=$((fails + 1)); }
  # Under a stand-in for the lock screen: once stopped as g4-lock stops it, once with
  # its window simply gone; and once with only software OpenGL, where it must fall
  # back to the gentle version by itself.
  $X "-screen 0 1280x1024x24" "$B/saver-host" --seconds 3 "$B/$s" --software-ok 2>&1 | tee -a "$LOG" |
    grep -E 'FAIL|PASS: it stops' || true
  $X "-screen 0 1280x1024x24" "$B/saver-host" --vanish --seconds 2 "$B/$s" --software-ok 2>&1 | tee -a "$LOG" |
    grep -E 'FAIL|PASS: it ends by' || true
  $X "-screen 0 1280x1024x24" "$B/saver-host" --seconds 2 "$B/$s" 2>&1 | tee -a "$LOG" |
    grep -E 'FAIL|instead' || true
done
n=$(grep -c '^FAIL' "$LOG")
say "== $n failures"
[ "$n" -eq 0 ]
