#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Activity Monitor through what's done to a window, the screen checked after each (in
# the forge VM): opened; its tabs (CPU, Memory, Energy, Disk, Network: much of it drawn
# again); made larger and smaller; minimised and back; away to another desktop and
# back. After each, screentruth compares the screen with its own picture for 2 s.
# On 17 December Activity Monitor came out black on the 12-inch PowerBook under
# g4-compositor-5, which attached a window's picture again only after drawing in it.
#   scripts/tests/compositor-activity.sh [COMPOSITOR.c] [VAR=value...]
# Exits 0 if the screen was right after each, 1 if not, 2 if the scene didn't start.
cd "$(dirname "$0")/../.."
. scripts/tests/own-procs.sh   # (processes stopped only by what was saved: no pattern kills)
SRC=${1:-shell/g4-compositor.c}; [ $# -gt 0 ] && shift
T=$(mktemp -d /tmp/compositor-activity.XXXXXX); mkdir -p $T/act $T/wm $T/home/.config/g4linux; chmod 700 $T/home
stop() { comp_stop; }
cleanup() { stop; group_stop "$ACT"; kill $WM 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
gcc -O2 -o $T/screentruth scripts/tests/screentruth.c -lX11 || exit 2
cp -r apps/wm/. $T/wm/; (cd $T/wm && make g4-wm >/dev/null 2>&1) || { echo "g4-wm didn't build"; exit 2; }
cp -r apps/activity/. $T/act/; (cd $T/act && make >/dev/null 2>&1) || { echo "Activity Monitor didn't build"; exit 2; }
export HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_RUNTIME_DIR=$T/home NO_AT_BRIDGE=1 LANG=C.UTF-8
unset DBUS_SESSION_BUS_ADDRESS
D=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
[ -z "$D" ] && { echo "no free display"; exit 2; }
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
for k in 1 2 3 4 5 6 7 8 9 10; do [ -e /tmp/.X11-unix/X$D ] && break; sleep 0.3; done
export DISPLAY=:$D
xsetroot -solid '#3a5a80'
$T/wm/g4-wm >$T/wm.log 2>&1 & WM=$!; sleep 1
wmctrl -n 2
env "$@" setsid $T/g4-compositor --debug 2>$T/comp.log & COMP=$!; C=$!; sleep 1.5
grep -q "renderer" $T/comp.log || { echo "the compositor didn't start: $(tail -1 $T/comp.log)"; exit 2; }
setsid $T/act/g4-activity >$T/act.log 2>&1 & ACT=$!
for k in $(seq 1 30); do aw=$(xdotool search --onlyvisible --classname g4-activity 2>/dev/null | head -1); [ -n "$aw" ] && break; sleep 0.5; done
[ -z "$aw" ] && { echo "Activity Monitor didn't open: $(head -2 $T/act.log)"; exit 2; }
sleep 2
fail=0
check() {   # after: what was done
	sleep 0.6
	out=$(SCREENTRUTH_WAIT_MS=300 SCREENTRUTH_MIN_CHANGES=0 $T/screentruth 2 g4-activity 2>&1); e=$?
	if [ $e = 0 ]; then echo "   ok: $1"; else echo "   WRONG: $1: $(echo "$out" | tail -1)"; echo "$out" | head -3 | sed 's/^/      /'; fail=1
		import -window root /tmp/compositor-activity-wrong.png 2>/dev/null; fi
}
check "opened"
for tab in 2 3 4 5 1; do xdotool windowactivate --sync $aw key ctrl+$tab 2>/dev/null; check "tab $tab"; done
xdotool windowsize --sync $aw 900 620 2>/dev/null; check "made larger"
xdotool windowsize --sync $aw 640 460 2>/dev/null; check "made smaller"
xdotool windowminimize --sync $aw 2>/dev/null; sleep 1; xdotool windowactivate --sync $aw 2>/dev/null; sleep 0.8; check "minimised and back"
wmctrl -s 1; sleep 1; wmctrl -s 0; sleep 1.5; check "to another desktop and back"
for tab in 3 1; do xdotool windowactivate --sync $aw key ctrl+$tab 2>/dev/null; check "tab $tab, after all that"; done
exit $fail
