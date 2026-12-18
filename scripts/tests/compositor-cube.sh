#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The cube by hand (in the forge VM). Control-drag on the desktop's empty space turns it;
# a Control-click on a desktop icon goes to the desktop (Files adds it to the selection);
# Control-Option-drag turns it anywhere, over a window or an icon, and nothing under it sees
# the click. And what was there before still works: a Control-click on a window reaches it,
# and Option-drag still moves a window (g4-wm's).
#   scripts/tests/compositor-cube.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
SRC=${1:-shell/g4-compositor.c}
T=$(mktemp -d /tmp/compositor-cube.XXXXXX); mkdir -p $T/home/.config/g4linux $T/wm; chmod 700 $T/home
# (The compositor runs as a watchdog and its child: both go, by their path.)
stop() { pkill -f "$T/g4-compositor" 2>/dev/null; for k in 1 2 3 4 5 6 7 8 9 10; do pgrep -f "$T/g4-compositor" >/dev/null || break; sleep 0.2; done; }
cleanup() { stop; kill $DK $WN $WM 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
gcc -O2 -o $T/xclicks scripts/tests/xclicks.c -lX11 || exit 2
cp -r apps/wm/. $T/wm/; (cd $T/wm && make g4-wm >/dev/null 2>&1) || { echo "g4-wm didn't build"; exit 2; }
export HOME=$T/home
D=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
[ -z "$D" ] && { echo "no free display"; exit 2; }
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
for k in 1 2 3 4 5 6 7 8 9 10; do [ -e /tmp/.X11-unix/X$D ] && break; sleep 0.3; done
export DISPLAY=:$D
$T/wm/g4-wm >$T/wm.log 2>&1 & WM=$!; sleep 1
xdotool set_num_desktops 4; sleep 0.5
echo "   (workspaces: $(xprop -root _NET_NUMBER_OF_DESKTOPS | awk '{print $3}'))"
# The desktop, its one icon at 100,100 64x80; a window at 500,300.
$T/xclicks desktop 100 100 64 80 > $T/desk.txt & DK=$!
$T/xclicks window CubeTestWin 500 300 300 200 > $T/win.txt & WN=$!
sleep 1.5
$T/g4-compositor --debug 2>$T/comp.log & sleep 2
grep -q "renderer" $T/comp.log || { echo "   the compositor didn't start: $(tail -1 $T/comp.log)"; exit 2; }
grep "shortcuts" $T/comp.log | tail -1 | sed 's/^g4-compositor: /   /'
fail=0
turns() { grep -c "cube by hand" $T/comp.log; }
lines() { wc -l < $1; }
# A drag or click (xdotool steps), and whether the cube turned and which window had the click.
try() {   # what, want the cube (yes|no), want the click (desk|win|none), xdotool steps...
	local what=$1 want_cube=$2 want_to=$3; shift 3
	local c0=$(turns) d0=$(lines $T/desk.txt) w0=$(lines $T/win.txt)
	xdotool "$@"; sleep 2.5           # (and the cube settled back: a short drag, the same side)
	local c=$(( $(turns) - c0 )) d=$(( $(lines $T/desk.txt) - d0 )) w=$(( $(lines $T/win.txt) - w0 ))
	local cube=no to=none
	[ $c -gt 0 ] && cube=yes
	[ $d -gt 0 ] && to=desk; [ $w -gt 0 ] && to=win; [ $d -gt 0 ] && [ $w -gt 0 ] && to=both
	if [ $cube = $want_cube ] && [ $to = $want_to ]; then echo "   ok: $what (the cube: $cube; the click: $to)"
	else echo "   WRONG: $what: the cube $cube (want $want_cube), the click to $to (want $want_to)"; fail=1; fi
}
drag() {   # x y modifiers: a 60-pixel drag to the right with them held
	echo mousemove $1 $2 sleep 0.3 keydown $3 sleep 0.2 mousedown 1 sleep 0.2 mousemove $(( $1 + 30 )) $2 sleep 0.1 \
	     mousemove $(( $1 + 60 )) $2 sleep 0.2 mouseup 1 sleep 0.1 keyup $3
}
click() {  # x y modifiers
	echo mousemove $1 $2 sleep 0.3 keydown $3 sleep 0.2 click 1 sleep 0.1 keyup $3
}
echo "1. Control: the desktop's empty space turns the cube, an icon and a window get the click"
try "Control-drag on the empty desktop" yes none $(drag 300 650 ctrl)
try "Control-click on a desktop icon" no desk $(click 130 140 ctrl)
try "Control-click on a window" no win $(click 650 400 ctrl)
echo "2. Control-Option: the cube anywhere, the click to nothing"
try "Control-Option-drag over a window" yes none $(drag 560 400 ctrl+alt)
try "Control-Option-drag over a desktop icon" yes none $(drag 110 140 ctrl+alt)
try "Control-Option-drag on the empty desktop" yes none $(drag 300 650 ctrl+alt)
echo "3. Option alone: g4-wm's, moving the window"
g0=$(xdotool search --class CubeTestWin | head -1 | xargs -r xdotool getwindowgeometry | grep Position)
try "Option-drag over a window" no none $(drag 560 400 alt)
g1=$(xdotool search --class CubeTestWin | head -1 | xargs -r xdotool getwindowgeometry | grep Position)
[ "$g0" != "$g1" ] && echo "   ok: the window moved ($(echo $g0 | awk '{print $2}') to $(echo $g1 | awk '{print $2}'))" ||
	{ echo "   WRONG: Option-drag didn't move the window ($g0)"; fail=1; }
echo "4. cube-by-hand=none in the shortcuts: Control-Option goes on to the window"
printf 'cube-by-hand=none\n' > $T/home/.config/g4linux/shortcuts
xprop -root -f _G4_SHORTCUTS 32c -set _G4_SHORTCUTS $(date +%s); sleep 0.8
grep "shortcuts" $T/comp.log | tail -1 | sed 's/^g4-compositor: /   /'
try "Control-Option-click on a window" no win $(click 650 400 ctrl+alt)
try "Control-drag on the empty desktop, still" yes none $(drag 300 650 ctrl)
exit $fail
