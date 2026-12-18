#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# A window that asks to draw straight to the screen (_NET_WM_BYPASS_COMPOSITOR=1, as SDL's
# games do), in the forge VM: given back to X while it's focused and nothing covers it,
# composited again the moment something does, it loses the focus, or the overview opens;
# after each step, what the compositor says it did, and the screen checked (screentruth).
#   scripts/tests/compositor-bypass.sh [COMPOSITOR.c] [VAR=value...]
cd "$(dirname "$0")/../.."
. scripts/tests/own-procs.sh   # (processes stopped only by what was saved: no pattern kills)
SRC=${1:-shell/g4-compositor.c}; [ $# -gt 0 ] && shift
T=$(mktemp -d /tmp/compositor-bypass.XXXXXX); mkdir -p $T/wm $T/home; chmod 700 $T/home
PIDS=()
cleanup() { comp_stop; kill "${PIDS[@]}" 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
gcc -O2 -o $T/screentruth scripts/tests/screentruth.c -lX11 || exit 2
gcc -O2 -o $T/xpopup scripts/tests/xpopup.c -lX11 || exit 2
cp -r apps/wm/. $T/wm/; (cd $T/wm && make g4-wm >/dev/null 2>&1) || exit 2
export HOME=$T/home
D=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
sleep 1; export DISPLAY=:$D
xsetroot -solid '#3a5a80'
$T/wm/g4-wm >/dev/null 2>&1 & PIDS+=($!); sleep 1
env "$@" setsid $T/g4-compositor --debug 2>$T/comp.log & COMP=$!; PIDS+=($!); sleep 1.5
grep -q renderer $T/comp.log || { echo "the compositor didn't start"; exit 2; }
xterm -class BypassGame -geometry 60x18+80+90 -e top -d 0.3 & PIDS+=($!)
xlogo -geometry 220x220+700+420 & PIDS+=($!)
sleep 2
game=$(xdotool search --class BypassGame | head -1); logo=$(xdotool search --class XLogo | head -1)
xprop -id $game -f _NET_WM_BYPASS_COMPOSITOR 32c -set _NET_WM_BYPASS_COMPOSITOR 1
fail=0
said() { grep -c "$1" $T/comp.log; }
step() {   # what was done, what the compositor should now be doing (direct|composited)
	sleep 1.4
	local d=$(said "draws straight to the screen") c=$(said "composited again")
	local now=composited; [ $d -gt $c ] && now=direct
	# (In the overview windows are drawn small, in a grid: not their own pictures where
	# they are. There, only what the compositor does is checked.)
	local out="the screen wrong 0 times (not read: the overview)"
	[ "$3" = noread ] || out=$(SCREENTRUTH_WAIT_MS=250 SCREENTRUTH_MIN_CHANGES=0 $T/screentruth 3 all 2>&1 | tail -1)
	if [ "$now" = "$2" ] && echo "$out" | grep -q "wrong 0 times"; then echo "   ok: $1: $now; $out"
	else echo "   WRONG: $1: $now (want $2); $out"; fail=1; fi
}
xdotool windowactivate --sync $game; step "the game focused" direct
$T/xpopup 300 200 160 90 5 & PIDS+=($!); step "a menu over it" composited
sleep 3; step "the menu gone" direct
xdotool windowmove --sync $logo 300 200; step "another window moved under it" direct
xdotool windowactivate --sync $logo; step "the other window focused" composited
xdotool windowactivate --sync $game; step "the game focused again" direct
xdotool key F9; step "the overview" composited noread
xdotool key Escape; sleep 0.6; step "the overview gone" direct      # (its closing, then the half second)
grep -E "straight to the screen|composited again" $T/comp.log | sed 's/^g4-compositor: /   (compositor) /'
exit $fail
