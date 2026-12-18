#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# A window its program fades (in the forge VM): a full-screen window at half opacity
# (_NET_WM_WINDOW_OPACITY, as Launchpad sets it each frame as it fades) shows the
# desktop through it, half and half; what's under it keeps changing on the screen while
# it's up (the compositor keeps a picture of what's under it, and must draw it again
# when that changes); at opacity 0 the desktop shows, and with no opacity the window.
#   scripts/tests/compositor-fade.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
SRC=${1:-shell/g4-compositor.c}
T=$(mktemp -d /tmp/compositor-fade.XXXXXX); mkdir -p $T/home/.config/g4linux; chmod 700 $T/home
stop() { pkill -f "$T/g4-compositor" 2>/dev/null; for k in $(seq 1 50); do pgrep -f "$T/g4-compositor" >/dev/null || break; sleep 0.2; done; }
cleanup() { stop; kill $PW $CW 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
gcc -O2 -o $T/xclicks scripts/tests/xclicks.c -lX11 || exit 2
gcc -O2 -o $T/xpaced scripts/tests/xpaced.c -lX11 || exit 2
export HOME=$T/home
D=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
[ -z "$D" ] && { echo "no free display"; exit 2; }
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
for k in 1 2 3 4 5 6 7 8 9 10; do [ -e /tmp/.X11-unix/X$D ] && break; sleep 0.3; done
export DISPLAY=:$D
# (No wallpaper pixmap: the compositor's own plain desktop, 31,36,51.)
G4_PACE=33 $T/g4-compositor --debug 2>$T/comp.log & sleep 2
grep -q "renderer" $T/comp.log || { echo "   the compositor didn't start: $(tail -1 $T/comp.log)"; exit 2; }
# Under it: a window whose bar moves along a step every 100 ms (xpaced, not asking to be told).
$T/xpaced 100 100 60 none >/dev/null & PW=$!; sleep 1
# Over it: a light grey window the size of the screen (no window manager: exactly there).
$T/xclicks window FadeCover 0 0 1024 768 >/dev/null & CW=$!; sleep 1.5
cover=$(xwininfo -root -tree | awk '/"FadeCover"/ {print $1; exit}')
[ -z "$cover" ] && { echo "   the cover window didn't appear"; exit 2; }
fail=0
px() { convert $T/$1.png -crop 1x1+$2+$3 -format '%[fx:int(255*r)] %[fx:int(255*g)] %[fx:int(255*b)]' info:; }
near() {   # what, got "r g b", want "r g b"
	set -- "$1" $2 $3; local what=$1 r=$2 g=$3 b=$4; shift 4
	local d=$(( (r - $1) * (r - $1) + (g - $2) * (g - $2) + (b - $3) * (b - $3) ))
	[ $d -le 300 ] && echo "   ok: $what ($r,$g,$b)" || { echo "   WRONG: $what: $r,$g,$b (want about $1,$2,$3)"; fail=1; }
}
echo "1. opacity half (0x7fffffff)"
xprop -id $cover -f _NET_WM_WINDOW_OPACITY 32c -set _NET_WM_WINDOW_OPACITY 0x7fffffff; sleep 1
import -window root $T/a.png; sleep 0.55; import -window root $T/b.png
# The plain desktop (31,36,51) half under the grey (224,224,224): about 127,130,137.
near "the desktop through it, half and half" "$(px a 900 700)" "127 130 137"
convert $T/a.png -crop 200x100+100+100 +repage $T/a-under.png; convert $T/b.png -crop 200x100+100+100 +repage $T/b-under.png
d=$(compare -metric AE -fuzz 3% $T/a-under.png $T/b-under.png /dev/null 2>&1 | cut -d' ' -f1)
[ "${d%%.*}" -gt 200 ] && echo "   ok: what's under it changes on the screen ($d pixels in 0.55 s)" || { echo "   WRONG: what's under it doesn't change on the screen (a kept picture never drawn again): $d pixels"; fail=1; }
echo "2. opacity 0, then none"
xprop -id $cover -f _NET_WM_WINDOW_OPACITY 32c -set _NET_WM_WINDOW_OPACITY 0; sleep 0.6; import -window root $T/c.png
near "at opacity 0, the desktop" "$(px c 900 700)" "31 36 51"
xprop -id $cover -remove _NET_WM_WINDOW_OPACITY; sleep 0.6; import -window root $T/d.png
near "with no opacity, the window" "$(px d 900 700)" "224 224 224"
exit $fail
