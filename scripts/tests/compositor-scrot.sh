#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Screenshots show the windows (in the forge VM): a scrot of the screen shows a test
# window as it is; and when the screen has been asleep (X's own screen saver window up,
# as when the display sleeps), the desktop isn't set aside for that window, and a
# scrot taken just after it wakes shows the window again at once.
#   scripts/tests/compositor-scrot.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
SRC=${1:-shell/g4-compositor.c}
T=$(mktemp -d /tmp/compositor-scrot.XXXXXX); mkdir -p $T/home/.config/g4linux $T/wm; chmod 700 $T/home
stop() { pkill -f "$T/g4-compositor" 2>/dev/null; for k in $(seq 1 50); do pgrep -f "$T/g4-compositor" >/dev/null || break; sleep 0.2; done; }
cleanup() { stop; kill $W $WM 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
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
xsetroot -solid '#3a5a80'
$T/wm/g4-wm >$T/wm.log 2>&1 & WM=$!; sleep 1
# The test window: a light grey one at 300,200, 300x200 (xclicks).
$T/xclicks window ScrotTest 300 200 300 200 >/dev/null & W=$!; sleep 1.5
$T/g4-compositor --debug 2>$T/comp.log & sleep 2
grep -q "renderer" $T/comp.log || { echo "   the compositor didn't start: $(tail -1 $T/comp.log)"; exit 2; }
shot() { if command -v scrot >/dev/null; then scrot -o $T/$1.png; else import -window root $T/$1.png; fi; }
# How much of the window's middle (200x100 of it) is its own light grey, in percent.
grey() { convert $T/$1.png -crop 200x100+350+250 -fuzz 6% -fill black +opaque '#e0e0e0' -fill white -opaque '#e0e0e0' -format '%[fx:int(mean*100)]' info:; }
fail=0
check() {   # what, picture
	local g=$(grey $2)
	[ "$g" -ge 95 ] && echo "   ok: $1 (the window: $g% of it)" || { echo "   WRONG: $1: only $g% of the window shows"; cp $T/$2.png /tmp/compositor-scrot-$2.png; fail=1; }
}
echo "1. a screenshot ($(command -v scrot >/dev/null && echo scrot || echo import))"
shot plain; check "the test window in a screenshot" plain
echo "2. the screen asleep (X's screen saver window up), then woken"
n=$(wc -l < $T/comp.log)
xset s noblank; xset s activate; sleep 2
if tail -n +$((n + 1)) $T/comp.log | grep -q "fills the screen"; then
	echo "   WRONG: the desktop set aside for X's screen saver window: $(tail -n +$((n + 1)) $T/comp.log | grep 'fills the screen' | head -1)"; fail=1
else echo "   ok: the desktop not set aside for X's screen saver window"; fi
xset s reset; sleep 0.15; shot woke; check "a screenshot just after waking" woke
exit $fail
