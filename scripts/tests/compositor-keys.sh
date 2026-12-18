#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The overview's keys (in the forge VM): this Mac's defaults by its keyboard, the person's
# own from ~/.config/g4linux/shortcuts, read again when g4-shell sets _G4_SHORTCUTS; and
# Hot Corners asking through _G4_OVERVIEW.
#   scripts/tests/compositor-keys.sh [COMPOSITOR.c]
cd "$(dirname "$0")/../.."
SRC=${1:-shell/g4-compositor.c}
T=$(mktemp -d /tmp/compositor-keys.XXXXXX); mkdir -p $T/home/.config/g4linux $T/wm; chmod 700 $T/home
# (The compositor runs as a watchdog and its child: both go, by their path.)
stop() { pkill -f "$T/g4-compositor" 2>/dev/null; for k in $(seq 1 50); do pgrep -f "$T/g4-compositor" >/dev/null || break; sleep 0.2; done; }
cleanup() { stop; kill $XT $WM 2>/dev/null; sleep 0.3; kill $X 2>/dev/null; wait 2>/dev/null; rm -rf $T; }
trap cleanup EXIT
sed 's/if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) {/if (0) {/' "$SRC" > $T/c.c
gcc -O2 -std=gnu11 -o $T/g4-compositor $T/c.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm 2>&1 | grep error && exit 2
# (g4-wm: the overview lays out managed windows, and F10 needs a program in front.)
cp -r apps/wm/. $T/wm/; (cd $T/wm && make g4-wm >/dev/null 2>&1) || { echo "g4-wm didn't build"; exit 2; }
export HOME=$T/home
D=; for n in $(seq 40 89); do [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ] || { D=$n; break; }; done
Xvfb :$D -screen 0 1024x768x24 -nolisten tcp +extension Composite >/dev/null 2>&1 & X=$!
sleep 1; export DISPLAY=:$D
$T/wm/g4-wm >/dev/null 2>&1 & WM=$!; sleep 1
xterm -geometry 40x10+100+100 & XT=$!; sleep 1.5
xdotool search --class xterm windowactivate 2>/dev/null; sleep 0.5
fail=0
start() {
	# (On a busy VM the last one can still hold the screen a moment after it's gone: tried
	# again, as compositor-rest.sh does.)
	for try in 1 2 3; do
		stop; env "$@" $T/g4-compositor --debug 2>$T/comp.log & C=$!; sleep 1.5
		grep -q "another compositor" $T/comp.log || break
		sleep 1
	done
	grep -q "renderer" $T/comp.log || { echo "   the compositor didn't start: $(tail -1 $T/comp.log)"; exit 2; }
	grep "shortcuts" $T/comp.log | tail -1 | sed 's/^g4-compositor: /   /'
}
# A key, and which overview it opened (1 All Windows, 2 the front program's, 3 the desktop; - none).
try() {   # key(s) for xdotool, want
	n=$(grep -c "overview" $T/comp.log)
	xdotool key $1; sleep 0.9
	got=$(tail -n +1 $T/comp.log | grep "overview [0-9]" | sed -n "$((n + 1))p" | sed 's/.*overview \([0-9]\).*/\1/'); got=${got:--}
	[ "$got" != - ] && { xdotool key Escape; sleep 0.8; }
	[ "$got" = "$2" ] && echo "   ok: $1 -> $got" || { echo "   WRONG: $1 -> $got (want $2)"; fail=1; }
}
echo "1. a 12-inch PowerBook (PowerBook6,8): F9-F11 and Control-Up/Down"
start G4_SHELL_MODEL=PowerBook6,8
try F9 1; try ctrl+Up 1; try F10 2; try ctrl+Down 2; try F11 3; try shift+F9 1
echo "2. a 15-inch aluminium PowerBook (PowerBook5,8): Control-Up/Down and F11, not F9/F10"
start G4_SHELL_MODEL=PowerBook5,8
try F9 -; try F10 -; try ctrl+Up 1; try ctrl+Down 2; try F11 3
echo "3. the person's own: Command-Option-m for All Windows, no key for the desktop"
printf 'mission-control=Option+Command+m\nshow-desktop=none\n' > $T/home/.config/g4linux/shortcuts
start G4_SHELL_MODEL=PowerBook6,8
try super+alt+m 1; try F11 -; try F9 -; try F10 2
echo "4. changed, and g4-shell says so (_G4_SHORTCUTS): F9 again"
printf 'mission-control=F9\n' > $T/home/.config/g4linux/shortcuts
xprop -root -f _G4_SHORTCUTS 32c -set _G4_SHORTCUTS $(date +%s); sleep 0.8
grep "shortcuts" $T/comp.log | tail -1 | sed 's/^g4-compositor: /   /'
try F9 1; try super+alt+m -; try F11 3
echo "5. Hot Corners: _G4_OVERVIEW on the root window (all, app, desktop), then gone"
corner() {   # value, want
	n=$(grep -c "overview" $T/comp.log)
	xprop -root -f _G4_OVERVIEW 8s -set _G4_OVERVIEW "$1"; sleep 0.9
	got=$(grep "overview [0-9]" $T/comp.log | sed -n "$((n + 1))p" | sed 's/.*overview \([0-9]\).*/\1/'); got=${got:--}
	left=$(xprop -root _G4_OVERVIEW 2>&1 | grep -c "not found")
	[ "$got" != - ] && { xprop -root -f _G4_OVERVIEW 8s -set _G4_OVERVIEW "$1"; sleep 0.9; }   # (asked again: it closes)
	[ "$got" = "$2" ] && [ "$left" = 1 ] && echo "   ok: $1 -> $got, and the property gone" ||
		{ echo "   WRONG: $1 -> $got (want $2), property gone: $left"; fail=1; }
}
corner all 1; corner app 2; corner desktop 3
exit $fail
