#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# g4-compositor and a screen larger than the chip can composite (in the forge VM): two
# displays side by side make one wide screen, wider than the 2048 the Radeon 7000 to
# 9200 and the GeForce2 to 4 can texture or draw. G4_CHIP_MAX=2048 plays such a chip on
# llvmpipe. It must not start on a 2560x1024 screen, must start at 1024x768, and when
# the screen grows to 2560x1024 under it, must stop (X then draws the desktop) rather
# than draw garbage; without the limit it keeps going.
#   compositor-screen-limits.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
. scripts/tests/own-procs.sh   # (processes stopped only by what was saved: no pattern kills)
SRC=${1:-shell/g4-compositor.c}
T=$(mktemp -d /tmp/compositor-limits.XXXXXX)
cleanup() { comp_stop; sleep 0.3; kill $XE $XV 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
V=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { V=$n; break; }; done
E=$((V + 1)); while [ -e /tmp/.X11-unix/X$E ] || [ -e /tmp/.X$E-lock ]; do E=$((E + 1)); done
Xvfb :$V -screen 0 2600x1100x24 -nolisten tcp >/dev/null 2>&1 & XV=$!; sleep 1.5
DISPLAY=:$V Xephyr :$E -screen 2560x1024 -resizeable -nolisten tcp >$T/xephyr.log 2>&1 & XE=$!; sleep 2
export DISPLAY=:$E HOME=$T
pass=0; fail=0
ok() { echo "ok   $*"; pass=$((pass + 1)); }
no() { echo "FAIL $*"; fail=$((fail + 1)); }
xlogo -geometry 200x200+100+100 & sleep 1
echo "(the screen: $(xdpyinfo | sed -n 's/.*dimensions: *\([0-9x]*\) pixels.*/\1/p'))"
G4_CHIP_MAX=2048 timeout 20 $T/g4-compositor --debug 2>$T/a.log; rc=$?
grep -q "larger than this chip can composite" $T/a.log && [ $rc = 1 ] &&
	ok "2560x1024 on a 2048 chip: it doesn't start ($(grep -m1 -o 'the screen, .*' $T/a.log))" || no "2560x1024 on a 2048 chip: rc $rc, $(tail -2 $T/a.log)"
xrandr -s 1024x768 2>/dev/null; sleep 1
echo "(the screen: $(xdpyinfo | sed -n 's/.*dimensions: *\([0-9x]*\) pixels.*/\1/p'))"
G4_CHIP_MAX=2048 setsid $T/g4-compositor --debug 2>$T/b.log & COMP=$!; C=$!; sleep 3
kill -0 $C 2>/dev/null && grep -q renderer $T/b.log && ok "1024x768 on a 2048 chip: it runs" || no "1024x768: $(tail -2 $T/b.log)"
xrandr -s 2560x1024 2>/dev/null; sleep 3
if kill -0 $C 2>/dev/null; then no "grown to 2560x1024: still running"; comp_stop
else grep -q "larger than this chip can composite" $T/b.log && ok "grown to 2560x1024: it stops, and says why" || no "grown: stopped, but $(tail -1 $T/b.log)"; fi
xrandr -s 1024x768 2>/dev/null; sleep 1
setsid $T/g4-compositor --debug 2>$T/c.log & COMP=$!; C=$!; sleep 3
xrandr -s 2560x1024 2>/dev/null; sleep 3
kill -0 $C 2>/dev/null && ok "without the limit (llvmpipe's own): it keeps going at 2560x1024" || no "without the limit: stopped: $(tail -2 $T/c.log)"
comp_stop
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
