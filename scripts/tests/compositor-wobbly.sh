#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# A wobbly window dragged and let go (in the forge VM): each frame of the jelly draws only
# where it was and where it is, so once it has settled nothing of it may be left behind.
# The screen then is compared with the screen drawn whole again (SIGUSR1 rereads the
# settings and redraws all of it): they must be the same.
#   scripts/tests/compositor-wobbly.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
. scripts/tests/own-procs.sh   # (processes stopped only by what was saved: no pattern kills)
SRC=${1:-shell/g4-compositor.c}
T=$(mktemp -d /tmp/compositor-wobbly.XXXXXX); mkdir -p $T/home/.config/g4linux $T/wm; chmod 700 $T/home
stop() { comp_stop; }
cleanup() { stop; kill $CW $WM 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
gcc -O2 -o $T/xclicks scripts/tests/xclicks.c -lX11 || exit 2
cp -r apps/wm/. $T/wm/; (cd $T/wm && make g4-wm >/dev/null 2>&1) || { echo "g4-wm didn't build"; exit 2; }
export HOME=$T/home
printf 'wobbly=1\nshadows=1\n' > $T/home/.config/g4linux/effects
D=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
[ -z "$D" ] && { echo "no free display"; exit 2; }
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
for k in 1 2 3 4 5 6 7 8 9 10; do [ -e /tmp/.X11-unix/X$D ] && break; sleep 0.3; done
export DISPLAY=:$D
$T/wm/g4-wm >$T/wm.log 2>&1 & WM=$!; sleep 1
$T/xclicks window WobblyTest 300 200 300 200 >/dev/null & CW=$!; sleep 1
G4_PACE=33 setsid $T/g4-compositor --debug 2>$T/comp.log & COMP=$!; sleep 2
grep -q "wobbly 1" $T/comp.log || { echo "   the compositor didn't start with wobbly on: $(tail -1 $T/comp.log)"; exit 2; }
fail=0
for run in 1 2; do
	# Option-drag (g4-wm's move) across and down, then let go; the jelly settles.
	x0=450; y0=300; [ $run = 2 ] && { x0=650; y0=420; }
	xdotool mousemove $x0 $y0 keydown alt mousedown 1
	for k in $(seq 1 20); do xdotool mousemove $((x0 + (run == 1 ? 10 : -10) * k)) $((y0 + (run == 1 ? 6 : -6) * k)); sleep 0.03; done
	xdotool mouseup 1 keyup alt; sleep 2.5
	import -window root $T/settled.png
	comp_signal USR1; sleep 1     # (the watchdog ignores it; the compositor reads its effects again)
	import -window root $T/whole.png
	d=$(compare -metric AE -fuzz 2% $T/settled.png $T/whole.png /dev/null 2>&1 | cut -d' ' -f1)
	[ "${d%%.*}" -le 20 ] && echo "   ok: drag $run: settled, nothing left behind ($d pixels differ from the screen drawn whole)" ||
		{ echo "   WRONG: drag $run: $d pixels differ from the screen drawn whole (the jelly left something behind)"; cp $T/settled.png /tmp/compositor-wobbly-settled-$run.png; cp $T/whole.png /tmp/compositor-wobbly-whole-$run.png; fail=1; }
done
grep -c "wob" $T/comp.log >/dev/null
exit $fail
