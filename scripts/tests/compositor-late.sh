#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# A list scrolled by copying, as GTK does it (xcopyscroll: the view copied up, X kept busy
# drawing the new strip offscreen, then the strip copied in, all in one flush): the strip's
# damage, reported while the compositor attaches the copy's picture, comes into that same
# frame, so a step is one frame, not two (in the forge VM).
#   scripts/tests/compositor-late.sh [COMPOSITOR.c]
# Exits 0 if the strip's damage came into the copy's frame in at least 15 of 60 steps, and
# the steps took at most 1.5 frames each.
cd "$(dirname "$0")/../.."
. scripts/tests/own-procs.sh   # (processes stopped only by what was saved: no pattern kills)
SRC=${1:-shell/g4-compositor.c}
T=$(mktemp -d /tmp/compositor-late.XXXXXX); mkdir -p $T/home; chmod 700 $T/home
cleanup() { comp_stop; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed -e 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' \
    -e "s|/var/tmp/dock-test/trace|$T/trace|" "$SRC" > $T/c.c; touch $T/trace
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
gcc -O2 -o $T/xcopyscroll scripts/tests/xcopyscroll.c -lX11 || exit 2
export HOME=$T/home
D=; for n in $(seq 190 239); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
[ -z "$D" ] && { echo "no free display"; exit 2; }
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
for k in 1 2 3 4 5 6 7 8 9 10; do [ -e /tmp/.X11-unix/X$D ] && break; sleep 0.3; done
export DISPLAY=:$D
setsid $T/g4-compositor --debug 2>$T/comp.log & COMP=$!; sleep 2
kill -0 -- -"$COMP" 2>/dev/null || { echo "the compositor didn't start:"; tail -3 $T/comp.log; exit 2; }
# (Only the frames while it scrolls: counted from its first step, not its window opening.)
$T/xcopyscroll 60 40 3000 > $T/xcs.out & XCS=$!
for k in $(seq 1 50); do grep -q scrolling $T/xcs.out && break; sleep 0.1; done
f0=$(grep -c "frame: " $T/comp.log); l0=$(grep -c "late damage" $T/comp.log)
wait $XCS
sleep 1; comp_stop
f=$(( $(grep -c "frame: " $T/comp.log) - f0 )); l=$(( $(grep -c "late damage" $T/comp.log) - l0 ))
per=$(echo "scale=2; $f / 60" | bc)
echo "60 steps: $f frames ($per a step), $l taking damage in late"
# (How many steps X finishes in time depends on how busy the VM is: what must hold is that
# the strip's damage does come into the copy's frame, and that steps stay near a frame each.)
[ $l -ge 15 ] && [ $f -le 90 ] && { echo "ok: the strip comes in the copy's frame"; exit 0; }
[ $l -lt 15 ] && echo "FAIL: the strip's damage came into the copy's frame only $l times in 60"
[ $f -gt 90 ] && echo "FAIL: more than 1.5 frames a step"
exit 1
