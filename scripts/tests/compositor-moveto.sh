#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# A window drawn where its window manager says it's going (in the forge VM): with _G4_MOVE_TO
# (x, y) on it, as g4-wm sets it while a window is dragged and moves the real one only now
# and then, it's drawn there, wherever X has it meanwhile; without it, where X has it.
#   scripts/tests/compositor-moveto.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
SRC=${1:-shell/g4-compositor.c}
T=$(mktemp -d /tmp/compositor-moveto.XXXXXX); mkdir -p $T/home/.config/g4linux; chmod 700 $T/home
stop() { pkill -f "$T/g4-compositor" 2>/dev/null; for k in $(seq 1 50); do pgrep -f "$T/g4-compositor" >/dev/null || break; sleep 0.2; done; }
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
# A light grey window (224,224,224) at 300,200, 200x150; no window manager: exactly there.
$T/xclicks window MoveTest 300 200 200 150 >/dev/null & CW=$!; sleep 1
G4_PACE=33 $T/g4-compositor --debug 2>$T/comp.log & sleep 2
grep -q "renderer" $T/comp.log || { echo "   the compositor didn't start: $(tail -1 $T/comp.log)"; exit 2; }
win=$(xwininfo -root -tree | awk '/"MoveTest"/ {print $1; exit}')
fail=0
grey() {   # what, x y: is the window's grey drawn there (yes|no)
	import -window root $T/s.png
	local c=$(convert $T/s.png -crop 1x1+$2+$3 -format '%[fx:int(255*r)] %[fx:int(255*g)] %[fx:int(255*b)]' info:)
	[ "$c" = "224 224 224" ] && echo yes || echo no
}
check() {   # what, x y, want
	local got=$(grey "$1" $2 $3)
	[ "$got" = "$4" ] && echo "   ok: $1" || { echo "   WRONG: $1 (the window there: $got, want $4)"; fail=1; }
}
check "where X has it, at first" 400 275 yes
echo "1. _G4_MOVE_TO 600 400"
xprop -id $win -f _G4_MOVE_TO 32c -set _G4_MOVE_TO 600,400; sleep 0.5
check "drawn where it's going" 700 475 yes
check "and not where X has it" 400 275 no
echo "2. X moves it part way (320,220): still drawn where it's going"
xdotool windowmove $win 320 220; sleep 0.5
check "still where it's going" 700 475 yes
check "not where X has it" 420 295 no
echo "3. _G4_MOVE_TO gone: where X has it"
xprop -id $win -remove _G4_MOVE_TO; sleep 0.5
check "back where X has it" 420 295 yes
check "nothing left where it was going" 700 475 no
exit $fail
