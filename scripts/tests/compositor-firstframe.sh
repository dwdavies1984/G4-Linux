#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# A window opening never shows the wallpaper inside its frame (in the forge VM): G4 Linux's
# own apps opened cold, GTK programs as slow to draw as on a G4, xterm (no GTK), and a
# program that never draws, each recorded
# picture by picture as it opens (firstframes.c) over a one-colour wallpaper. With the
# compositor: shown once its program has drawn (or a moment later at most), and then
# never with the wallpaper inside. Without it (NOCOMP=1, the Radeons' and Safe graphics'
# way): an undrawn window is the window's colour, not the wallpaper.
#   scripts/tests/compositor-firstframe.sh [COMPOSITOR.c] [NOCOMP=1] [APPS="terminal text ..."] [WMDIR=apps/wm]
#     [BEHIND=1: judged against the screen as it was before, as on a real desktop]
cd "$(dirname "$0")/../.."
. scripts/tests/own-procs.sh   # (processes stopped only by what was saved: no pattern kills)
SRC=${1:-shell/g4-compositor.c}; shift 2>/dev/null
for kv in "$@"; do export "$kv"; done
APPS=${APPS:-"terminal text calculator notes stickies settings files activity contacts calendar reminders dictionary fontbook passwords archive"}
T=$(mktemp -d /tmp/compositor-firstframe.XXXXXX); mkdir -p $T/home/.config/g4linux $T/wm $T/apps; chmod 700 $T/home
cleanup() { comp_stop; [ -n "$APP" ] && group_stop "$APP"; sleep 0.3; kill $WM $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
if [ -z "$NOCOMP" ]; then
	# (Its trace on, to say when and why each window was shown.)
	sed -e 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' \
	    -e "s|/var/tmp/dock-test/trace|$T/trace|" "$SRC" > $T/c.c
	touch $T/trace
	gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
fi
gcc -O2 -o $T/firstframes scripts/tests/firstframes.c -lX11 || exit 2
gcc -O2 -o $T/xnodraw scripts/tests/xnodraw.c -lX11 || exit 2
gcc -O2 -o $T/gtkslow scripts/tests/gtkslow.c $(pkg-config --cflags --libs gtk+-3.0) || exit 2
cp -r ${WMDIR:-apps/wm}/. $T/wm/; (cd $T/wm && make g4-wm >/dev/null 2>&1) || { echo "g4-wm didn't build"; exit 2; }
# Our apps, built here (those that build in this VM).
built=""
for a in $APPS; do
	mkdir -p $T/apps/$a; cp -r apps/$a/. $T/apps/$a/
	bin=$(grep -m1 "^all:" apps/$a/Makefile | awk '{print $2}')
	(cd $T/apps/$a && make $bin >/dev/null 2>&1) && [ -x $T/apps/$a/$bin ] && built="$built $a:$bin"
done
export HOME=$T/home LANG=C.UTF-8 NO_AT_BRIDGE=1 GTK_A11Y=none
unset DBUS_SESSION_BUS_ADDRESS
D=; for n in $(seq 140 189); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!; sleep 1; export DISPLAY=:$D
$T/firstframes --wallpaper ff00ff
$T/wm/g4-wm >$T/wm.log 2>&1 & WM=$!; sleep 1.5
if [ -z "$NOCOMP" ]; then
	setsid $T/g4-compositor --debug 2>$T/comp.log & COMP=$!; sleep 2
	grep -q renderer $T/comp.log || { echo "the compositor didn't start: $(tail -1 $T/comp.log)"; exit 2; }
fi
echo "${NOCOMP:+(no compositor) }apps built here:$built"
fail=0
try() {    # name, command... (NODRAW=1: it must show, the wallpaper in it only said)
	local name=$1; shift
	$T/firstframes 12 ${BEHIND:+behind} > $T/ff.txt & local F=$!
	sleep 0.2
	setsid dbus-run-session -- "$@" > $T/app.log 2>&1 & local A=$!; APP=$A     # (its own group: it and all it starts)
	wait $F; local e=$?
	local last=$(tail -1 $T/ff.txt)
	if [ $e = 0 ] || { [ -n "$NODRAW" ] && [ $e = 1 ]; }; then echo "   ok: $name: $last"
	else echo "   FAILED: $name: $last"; grep "wallpaper inside" $T/ff.txt | head -3; fail=1; fi
	group_stop $A; APP=
	sleep 1.2
}
for ab in $built; do
	a=${ab%%:*}; b=${ab#*:}
	try "$a" $T/apps/$a/$b
done
# As slow as a G4: its first frame drawn in 0.6 s; and slower than the wait (1.5 s).
try "a GTK program whose first frame takes 0.6 s" $T/gtkslow 600
try "a GTK program whose first frame takes 1.5 s" $T/gtkslow 1500
# 32-bit (an app with a glass sidebar: g4-wm gives it no colour of its own), as slow.
try "a 32-bit GTK program whose first frame takes 0.6 s" $T/gtkslow 600 rgba
try "a 32-bit GTK program whose first frame takes 1.5 s" $T/gtkslow 1500 rgba
command -v xterm >/dev/null && try "xterm (no GTK)" xterm -geometry 70x20+150+120
NODRAW=1 try "a program that never draws (it must show)" $T/xnodraw 6
[ -z "$NOCOMP" ] && grep -E "trace [0-9.]+ shown " $T/comp.log | sed 's/^g4-compositor: trace [0-9.]* /   compositor: /' | tail -20
exit $fail
