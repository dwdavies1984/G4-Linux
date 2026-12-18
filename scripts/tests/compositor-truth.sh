#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# What g4-compositor puts on the screen, checked against each window's own picture.
# Under g4-wm: a big terminal running top (most of it redrawn every 0.6 s), a clock
# ticking in one corner and a terminal scrolling in another, so frames change several
# places at once; with G4_PACE the frames are paced as the GeForce FX's are (30 a second
# and slower), so those changes come together in one frame. screentruth (beside this)
# reads the screen as composited and each window's own picture, again and again, and
# counts the readings where they differ.
#
#   scripts/tests/compositor-truth.sh [COMPOSITOR.c] [VAR=value...]      (in the forge VM)
#   e.g. scripts/tests/compositor-truth.sh shell/g4-compositor.c G4_BOXES=1 G4_PACE=150
#   TARGET=activity: Activity Monitor too (in the VM it hardly changes).  SHADOWS=0: off.
#   EFFECTS=1: a small window opening and closing all the while.
#   OVERLAP=1: a terminal scrolling partly under the big one: what's drawn under a window's
#   edge, and the big one's own drawing, drawn alone where it covers all that's beneath.
#
# Exits 0 if the screen was right every time, 1 if not, 2 if the scene didn't start, 3 if
# hardly anything changed (nothing tested). With the separate-boxes change of 17 December
# (g4-compositor-4), Activity Monitor came out black, then grey, on the 12-inch
# PowerBook: this is the test for that kind of fault. It checks that it is testing a
# compositor of its own (a fresh X server, the compositor alive and drawing): an earlier
# version measured an X server left from a run before, and passed everything.
cd "$(dirname "$0")/../.."
SRC=${1:-shell/g4-compositor.c}; [ $# -gt 0 ] && shift
T=$(mktemp -d /tmp/compositor-truth.XXXXXX); mkdir -p $T/act $T/wm $T/home; chmod 700 $T/home
PIDS=()
cleanup() { kill "${PIDS[@]}" 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T 2>/dev/null; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
gcc -O2 -o $T/screentruth scripts/tests/screentruth.c -lX11 || exit 2
cp -r apps/wm/. $T/wm/; (cd $T/wm && make g4-wm >/dev/null 2>&1) || { echo "g4-wm didn't build"; exit 2; }
if [ "$TARGET" = activity ]; then cp -r apps/activity/. $T/act/; (cd $T/act && make >/dev/null 2>&1) || exit 2; fi
export HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_RUNTIME_DIR=$T/home NO_AT_BRIDGE=1 LANG=C.UTF-8
unset DBUS_SESSION_BUS_ADDRESS
mkdir -p $T/home/.config/g4linux
printf 'shadows=%s\n' "${SHADOWS:-1}" > $T/home/.config/g4linux/effects     # (on, as on the PowerBook then)
# A display no one is using.
D=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
[ -z "$D" ] && { echo "no free display"; exit 2; }
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
for k in 1 2 3 4 5 6 7 8 9 10; do [ -e /tmp/.X11-unix/X$D ] && break; sleep 0.3; done
kill -0 $X 2>/dev/null || { echo "Xvfb :$D didn't start"; exit 2; }
export DISPLAY=:$D
xsetroot -solid '#3a5a80'
$T/wm/g4-wm >$T/wm.log 2>&1 & PIDS+=($!); sleep 1
env "$@" $T/g4-compositor --debug 2>$T/comp.log & C=$!; PIDS+=($C); sleep 1.5
if ! kill -0 $C 2>/dev/null || ! grep -q "renderer" $T/comp.log; then echo "the compositor didn't start:"; tail -3 $T/comp.log; exit 2; fi
grep "damage:" $T/comp.log
[ "$TARGET" = activity ] && { $T/act/g4-activity >$T/act.log 2>&1 & PIDS+=($!); }
xclock -update 1 -geometry 120x120+890+620 & PIDS+=($!)
xterm -geometry 30x6+20+600 -e sh -c 'i=0; while :; do i=$((i+1)); echo line $i; sleep 0.4; done' & PIDS+=($!)
for a in "$@"; do [ "$a" = OVERLAP=1 ] || continue
	xterm -geometry 40x14+60+30 -e sh -c 'i=0; while :; do i=$((i+1)); echo under $i; sleep 0.15; done' & PIDS+=($!)
	sleep 0.5      # (mapped first: the big one opens over it)
done
xterm -class TruthTop -geometry 92x30+140+80 -e top -d 0.6 & PIDS+=($!)
for k in $(seq 1 20); do xwininfo -root -tree | grep -qi '"TruthTop"' && break; sleep 0.5; done
sleep 3
kill -0 $C 2>/dev/null || { echo "the compositor stopped:"; tail -3 $T/comp.log; exit 2; }
# (Reading the screen a frame's pacing and more after the window: G4_PACE + 200 ms.)
wait=150; effects=0
for a in "$@"; do case $a in G4_PACE=*) wait=$(( ${a#G4_PACE=} + 200 ));; EFFECTS=1) effects=1;; esac; done
# EFFECTS=1: a small window opening and closing all the while (its effects playing, when
# others' drawing waits: it must still come).
if [ $effects = 1 ]; then
	( while :; do xterm -class TruthFx -geometry 20x4+700+300 -e sleep 0.5; sleep 0.2; done ) & PIDS+=($!)
	wait=$((wait + 150)); SECONDS_=${SECONDS_:-24}      # (a frame's pacing, an effect's length and more)
fi
SCREENTRUTH_WAIT_MS=$wait $T/screentruth ${SECONDS_:-14} all; ok=$?
kill -0 $C 2>/dev/null || { echo "the compositor stopped while it was read:"; tail -3 $T/comp.log; exit 2; }
[ $ok = 2 ] && echo "no windows to read"
[ $ok = 3 ] && echo "(the pictures hardly changed: nothing was tested)"
exit $ok
