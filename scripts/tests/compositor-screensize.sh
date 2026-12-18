#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The screen changing size under g4-compositor (in the forge VM): a resizable Xephyr in an
# Xvfb, g4-wm, a wallpaper and windows; xrandr to 800x600 (a new 800x600 wallpaper set
# there) and back to 1024x768 before the wallpaper is made again (so the old pixmap is
# smaller than the screen: reading past it was an X error), then the full-size one; and
# Chromium B.S.U., in a window (it asks to bypass the compositor) and full screen (SDL
# switches the screen to 800x600 and back). After each: the compositor still running,
# what it says, and the screen checked against the windows' pictures (screentruth).
#   scripts/tests/compositor-screensize.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
. scripts/tests/own-procs.sh   # (processes stopped only by what was saved: no pattern kills)
SRC=${1:-shell/g4-compositor.c}
BR=/home/dylandavies.linux/work/buildroot-ppc
T=$(mktemp -d /tmp/compositor-screensize.XXXXXX); mkdir -p $T/wm $T/home; chmod 700 $T/home
PIDS=()
cleanup() { kill "${PIDS[@]}" 2>/dev/null; group_stop "$G"; comp_stop; sleep 0.3; kill $XE $XV 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
gcc -O2 -o $T/screentruth scripts/tests/screentruth.c -lX11 || exit 2
gcc -O2 -o $T/setroot out/savers/setroot.c $(pkg-config --cflags --libs cairo-xlib x11) || exit 2
cp -r apps/wm/. $T/wm/; (cd $T/wm && make g4-wm >/dev/null 2>&1) || exit 2
W=$BR/usr/share/g4linux/wallpapers/10.15-Catalina.jpg
convert "$W" -resize 1024x768! $T/w1024.png; convert "$W" -resize 800x600! $T/w800.png
export HOME=$T/home
V=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { V=$n; break; }; done
E=$((V + 1)); while [ -e /tmp/.X11-unix/X$E ] || [ -e /tmp/.X$E-lock ]; do E=$((E + 1)); done
Xvfb :$V -screen 0 1280x1024x24 -nolisten tcp >/dev/null 2>&1 & XV=$!; sleep 1.5
DISPLAY=:$V Xephyr :$E -screen 1024x768 -resizeable -nolisten tcp >$T/xephyr.log 2>&1 & XE=$!; sleep 2
export DISPLAY=:$E
$T/setroot $T/w1024.png
$T/wm/g4-wm >/dev/null 2>&1 & PIDS+=($!); sleep 1
setsid $T/g4-compositor --debug 2>$T/comp.log & COMP=$!; C=$!; PIDS+=($C); sleep 2
grep -q renderer $T/comp.log || { echo "the compositor didn't start: $(tail -2 $T/comp.log)"; exit 2; }
grep -m1 renderer $T/comp.log | cut -c1-120
xterm -geometry 60x14+60+80 -e top -d 0.5 & PIDS+=($!)
xlogo -geometry 200x200+500+300 & PIDS+=($!)
sleep 2
fail=0
alive() { kill -0 $C 2>/dev/null; }
check() {   # what
	sleep 1.5
	if ! alive; then echo "   WRONG: $1: the compositor stopped: $(tail -2 $T/comp.log)"; fail=1; return; fi
	local all=$(SCREENTRUTH_WAIT_MS=300 SCREENTRUTH_MIN_CHANGES=0 $T/screentruth 3 all 2>&1); local out=$(echo "$all" | tail -1)
	echo "$out" | grep -q "wrong 0 times" && echo "   ok: $1: $out" ||
		{ echo "   WRONG: $1: $out"; echo "$all" | head -2 | sed 's/^/      /'; fail=1; import -window root /tmp/compositor-screensize-wrong.png; }
}
check "1024x768, as it starts"
xrandr -s 800x600; sleep 0.5; $T/setroot $T/w800.png; check "800x600, a wallpaper of that size"
xrandr -s 1024x768; check "1024x768 again, the 800x600 wallpaper still up"
$T/setroot $T/w1024.png; check "the full-size wallpaper back"
import -window root $T/back.png
echo "   (the screen now: $(xdpyinfo | sed -n 's/.*dimensions: *\([0-9x]*\) pixels.*/\1/p'))"
echo "Chromium B.S.U. in a window (it asks to bypass the compositor):"
HOME=$T/home setsid chromium-bsu -v 2 -na >$T/game1.log 2>&1 & G=$!
n=0; while [ -z "$(xdotool search --onlyvisible --classname chromium-bsu 2>/dev/null)" ] && [ $n -lt 40 ]; do sleep 0.5; n=$((n+1)); done
gw=$(xdotool search --onlyvisible --classname chromium-bsu | head -1); [ -n "$gw" ] && xdotool windowactivate --sync $gw 2>/dev/null; sleep 3
alive && grep -q "draws straight to the screen" $T/comp.log && echo "   ok: it draws straight to the screen" || { echo "   WRONG: it doesn't draw straight to the screen (or the compositor stopped)"; fail=1; }
group_stop $G; G=; sleep 1.5; check "the game gone"
echo "Chromium B.S.U. full screen (SDL switches the screen to 800x600):"
HOME=$T/home setsid chromium-bsu -f -v 2 -na >$T/game2.log 2>&1 & G=$!
sleep 6; echo "   (the screen: $(xdpyinfo | sed -n 's/.*dimensions: *\([0-9x]*\) pixels.*/\1/p'))"
alive && echo "   ok: the compositor running" || { echo "   WRONG: the compositor stopped"; fail=1; }
group_stop $G; G=; sleep 3; echo "   (the screen after: $(xdpyinfo | sed -n 's/.*dimensions: *\([0-9x]*\) pixels.*/\1/p'))"
check "the game gone, the screen back"
grep -E "the screen is|fills the screen|compositing again|straight to the screen|composited again" $T/comp.log | sed 's/^g4-compositor: /   (compositor) /'
grep -ciE "x error|badmatch" $T/comp.log | sed 's/^/   X errors in its log: /'
exit $fail
