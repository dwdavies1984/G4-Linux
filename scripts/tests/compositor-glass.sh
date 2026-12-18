#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Glass (in the forge VM): a menu (override-redirect, 32-bit, see-through all over) and a
# framed program's sidebar (a 32-bit frame and program's window, WM_STATE, see-through only
# in its sidebar) that say where their glass is (_G4_GLASS_REGION) show the wallpaper under
# them frosted, not the window behind them (an opaque green one); the rest of the framed
# window stays opaque, and all of a window that says it has none just now (behind others) is
# drawn opaque, without blending; a frame with no title bar (g4-wm's integrated style) has its glass up
# to its top, round its rounded corner; the frost follows the window when it moves, a new wallpaper, and Dark
# (_G4_APPEARANCE); with
# glass=0 (SIGUSR1) _G4_GLASS leaves the root window and the green shows through again; and
# a menu that says nothing shows what's behind it, as before.
#   scripts/tests/compositor-glass.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
SRC=${1:-shell/g4-compositor.c}
T=$(mktemp -d /tmp/compositor-glass.XXXXXX); mkdir -p $T/home/.config/g4linux; chmod 700 $T/home
stop() { pkill -f "$T/g4-compositor" 2>/dev/null; for k in $(seq 1 50); do pgrep -f "$T/g4-compositor" >/dev/null || break; sleep 0.2; done; }
cleanup() { stop; kill $WALL $WALL2 $GREEN $GREEN2 $MENU $MENU2 $FR $FI $FE $CM 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
gcc -O2 -o $T/xglass scripts/tests/xglass.c -lX11 || exit 2
gcc -O2 -o $T/glassstate scripts/tests/glassstate.c $(pkg-config --cflags --libs gtk+-3.0 x11) || exit 2
export HOME=$T/home
D=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
[ -z "$D" ] && { echo "no free display"; exit 2; }
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
for k in 1 2 3 4 5 6 7 8 9 10; do [ -e /tmp/.X11-unix/X$D ] && break; sleep 0.3; done
export DISPLAY=:$D
# The wallpaper: red on the left, blue on the right.
$T/xglass wall c82828 2828c8 >/dev/null & WALL=$!; sleep 1
G4_PACE=33 $T/g4-compositor --debug 2>$T/comp.log & sleep 2
grep -q "renderer" $T/comp.log || { echo "   the compositor didn't start: $(tail -1 $T/comp.log)"; exit 2; }
fail=0
px() { convert $T/$1.png -crop 1x1+$2+$3 -format '%[fx:int(255*r)] %[fx:int(255*g)] %[fx:int(255*b)]' info:; }
near() {   # what, got "r g b", want "r g b"
	set -- "$1" $2 $3; local what=$1 r=$2 g=$3 b=$4; shift 4
	local d=$(( (r - $1) * (r - $1) + (g - $2) * (g - $2) + (b - $3) * (b - $3) ))
	[ $d -le 300 ] && echo "   ok: $what ($r,$g,$b)" || { echo "   WRONG: $what: $r,$g,$b (want about $1,$2,$3)"; fail=1; }
}
shot() { sleep ${2:-0.8}; import -window root $T/$1.png; }
# Expected: 120 (grey 240 at half, premultiplied) + 0.498 x the frost. The frost is the
# wallpaper with its colours 1.4 times as strong and its brightness Y kept to Light's range
# (196 + 0.23 Y) or Dark's (24 + 0.30 Y): of red (200,40,40), Light (255,149,149); of blue
# (40,40,200), (184,184,255); of yellow (220,220,40), Light (255,255,19), Dark (113,113,0).
# Through to the green window: 120 + 0.498 x (40,200,40).
echo "1. _G4_GLASS: 2 on the root window, 1 on the window holding the compositor's selection"
v=$(xprop -root _G4_GLASS | awk -F' = ' '{print $2}')
o=$($T/xglass owner); ov=$(xprop -id $o _G4_GLASS | awk -F' = ' '{print $2}')
[ "$v" = 2 ] && [ "$ov" = 1 ] && echo "   ok: _G4_GLASS 2 on the root, 1 on the owner" || { echo "   WRONG: _G4_GLASS '$v' on the root, '$ov' on the owner $o"; fail=1; }
s=$($T/glassstate); [ "$s" = on ] && echo "   ok: a program counts glass on" || { echo "   WRONG: a program counts glass $s"; fail=1; }
# A green window behind everything that follows.
$T/xglass solid 28c828 40 60 944 600 >/dev/null & GREEN=$!; sleep 0.8
echo "2. a menu with glass, over the green window, on the red half"
$T/xglass menu 100 100 220 300 >/dev/null & MENU=$!
shot a
near "the frosted wallpaper under the menu, not the window behind" "$(px a 200 250)" "247 194 194"
near "the green window beside it, as it is" "$(px a 400 250)" "40 200 40"
echo "3. a framed window: its sidebar glass, the rest opaque (on the blue half)"
$T/xglass framed 600 120 380 400 >/dev/null & FR=$!
shot b
near "the frosted wallpaper under the sidebar" "$(px b 690 300)" "212 212 247"
near "the window beside its sidebar, opaque" "$(px b 850 300)" "200 200 200"
near "its title bar, opaque" "$(px b 850 130)" "180 180 180"
echo "4. the framed window moved to the red half: the frost under it moves with it"
frame=$(xwininfo -root -children | awk '/380x400\+600\+120/ {print $1; exit}')
[ -z "$frame" ] && { echo "   the framed window wasn't found"; exit 2; }
xdotool windowmove $frame 360 120
shot c 1.2
near "the frosted red under the sidebar, where it is now" "$(px c 440 300)" "247 194 194"
echo "4b. a frame with no title bar (g4-wm's integrated): the glass from the frame's top, round its corner"
$T/xglass integrated 40 440 300 300 >/dev/null & FI=$!
shot c2 1.2
near "the frost in the frame's top row, over the sidebar" "$(px c2 100 440)" "247 194 194"
near "the frost under the sidebar" "$(px c2 100 600)" "247 194 194"
near "outside the frame's rounded corner, the window behind" "$(px c2 40 440)" "40 200 40"
near "inside the rounded corner, the frost (beside the frame's border)" "$(px c2 45 445)" "247 194 194"
kill $FI 2>/dev/null
echo "4c. a framed window that says it has no glass just now (a window behind): drawn opaque"
$T/xglass framed 60 440 300 300 empty >/dev/null & FE=$!
shot c3 1.2
near "its sidebar as it painted it, not blended with what's behind" "$(px c3 120 600)" "120 120 120"
kill $FE 2>/dev/null
echo "5. a new wallpaper (all yellow): the frost made again"
$T/xglass wall dcdc28 dcdc28 >/dev/null & WALL2=$!
shot d 1.5
near "the frosted yellow under the menu" "$(px d 200 250)" "247 247 129"
echo "5b. Dark: the frost made again, within Dark's brightness"
$T/xglass look dark
shot d2 1.5
near "the frosted yellow under the menu, Dark" "$(px d2 200 250)" "176 176 120"
echo "6. glass=0: _G4_GLASS taken away, the window behind shows through the menu"
echo glass=0 > $HOME/.config/g4linux/effects
pkill -USR1 -f "$T/g4-compositor"
shot e 1.2
v=$(xprop -root _G4_GLASS 2>&1)
case "$v" in *"not found"*|*"no such atom"*) echo "   ok: no _G4_GLASS";; *) echo "   WRONG: _G4_GLASS still there: $v"; fail=1;; esac
near "through the menu, the green window (no frost)" "$(px e 200 250)" "140 220 140"
echo "7. glass on again; a menu that says nothing of glass shows what's behind it"
echo glass=1 > $HOME/.config/g4linux/effects
pkill -USR1 -f "$T/g4-compositor"
kill $MENU 2>/dev/null; $T/xglass menu 100 100 220 300 none >/dev/null & MENU2=$!
shot f 1.2
near "through a menu without glass, the green window" "$(px f 200 250)" "140 220 140"
echo "8. the compositor killed (SIGKILL: nothing cleared): programs count glass off, also once another"
echo "   compositor, with no glass, holds the selection (a stale _G4_GLASS left on the root)"
for p in $(pgrep -f "$T/g4-compositor"); do kill -9 $p; done; sleep 1
s=$($T/glassstate); [ "$s" = off ] && echo "   ok: with no compositor, glass off" || { echo "   WRONG: with no compositor, glass $s"; fail=1; }
$T/xglass cm >/dev/null & CM=$!; sleep 0.5
v=$(xprop -root _G4_GLASS | awk -F' = ' '{print $2}')
s=$($T/glassstate); [ "$s" = off ] && echo "   ok: another compositor's selection, a stale _G4_GLASS ($v): glass off" || { echo "   WRONG: glass $s under another compositor, _G4_GLASS $v"; fail=1; }
kill $CM 2>/dev/null
grep "glass:" $T/comp.log | sed 's/^/   log: /'
exit $fail
