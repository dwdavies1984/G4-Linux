#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# At rest, and stuck (in the forge VM). With nothing changing on the screen the compositor
# and its watchdog don't wake at all; a frame that never ends (G4_TEST_HANG: as if the
# graphics chip stopped) still has the watchdog end it within seconds, and X draws the
# desktop again.
#   scripts/tests/compositor-rest.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
. scripts/tests/own-procs.sh   # (processes stopped only by what was saved: no pattern kills)
SRC=${1:-shell/g4-compositor.c}
T=$(mktemp -d /tmp/compositor-rest.XXXXXX); mkdir -p $T/home/.config/g4linux; chmod 700 $T/home
stop() { comp_stop; }
cleanup() { stop; kill $CW 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
gcc -O2 -o $T/xclicks scripts/tests/xclicks.c -lX11 || exit 2
export HOME=$T/home
D=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
[ -z "$D" ] && { echo "no free display"; exit 2; }
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
for k in 1 2 3 4 5 6 7 8 9 10; do [ -e /tmp/.X11-unix/X$D ] && break; sleep 0.3; done
export DISPLAY=:$D
$T/xclicks window RestTest 300 200 300 200 >/dev/null & CW=$!; sleep 1
fail=0
echo "1. at rest"
setsid $T/g4-compositor 2>$T/comp.log & COMP=$!; sleep 3
pids=$(pgrep -g "$COMP" | tr '\n' ' ')     # (its group: the compositor and its watchdog)
[ $(echo $pids | wc -w) = 2 ] || { echo "   the compositor didn't start as two processes: $pids $(tail -1 $T/comp.log)"; exit 2; }
sw() { local n=0; for p in $pids; do n=$((n + $(awk '/^voluntary_ctxt_switches/ {print $2}' /proc/$p/status))); done; echo $n; }
a=$(sw); sleep 6; b=$(sw)
[ $((b - a)) -le 2 ] && echo "   ok: in 6 s at rest the compositor and its watchdog woke $((b - a)) times" ||
	{ echo "   WRONG: in 6 s at rest the compositor and its watchdog woke $((b - a)) times (want none)"; fail=1; }
echo "2. a frame that never ends"
stop
# (Again if the one before hadn't let go of the screen yet: a busy VM.)
for k in 1 2 3; do
	G4_TEST_HANG=3 setsid $T/g4-compositor 2>$T/comp.log & COMP=$!; sleep 2
	grep -q "another compositor" $T/comp.log || break
	sleep 1
done
# (Frames: the window moved about, so there's drawing.)
for k in 1 2 3 4; do xdotool search --class RestTest windowmove 300 $((200 + 10 * k)) >/dev/null 2>&1; sleep 0.3; done
for k in $(seq 1 30); do kill -0 -- -"$COMP" 2>/dev/null || break; sleep 0.5; done
if kill -0 -- -"$COMP" 2>/dev/null; then echo "   WRONG: still there 15 s after its frame stopped"; fail=1
elif grep -q "the screen stopped being drawn" $T/comp.log; then echo "   ok: the watchdog ended it: $(grep 'stopped being drawn' $T/comp.log | sed 's/^g4-compositor: //')"
else echo "   WRONG: it ended, but not by the watchdog: $(tail -1 $T/comp.log)"; fail=1; fi
import -window root $T/after.png
g=$(convert $T/after.png -crop 200x100+350+300 -fuzz 6% -fill black +opaque '#e0e0e0' -fill white -opaque '#e0e0e0' -format '%[fx:int(mean*100)]' info:)
[ "$g" -ge 90 ] && echo "   ok: X draws the desktop again (the test window: $g%)" || { echo "   WRONG: after it ended, the window shows $g%"; fail=1; }
exit $fail
