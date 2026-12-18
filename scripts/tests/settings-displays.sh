#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# System Settings' Displays pane on two screens: X.Org's dummy driver (16 virtual
# outputs; DUMMY0 stands for the built-in screen, DUMMY1 an external one) on :79,
# with g4-wm. Resolutions, keeping or going back, arranging by dragging, mirroring,
# the night tint's gamma, and the brightness through the helper.
# First: scripts/tests/settings-app.sh build && ... root && ... polkit-on
#   bin/forge run scripts/tests/settings-displays.sh [start|checks|stop]
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/settings-app.sh
T=/tmp/g4s
R=$T/root
C=$T/config/g4linux
export DISPLAY=:79 G4S_DISPLAY=:79 G4_SETTINGS_BUILTIN=DUMMY0
ok=0; bad=0
pass() { echo "PASS  $*"; ok=$((ok + 1)); }
fail() { echo "FAIL  $*"; bad=$((bad + 1)); }

up() {
	sudo pkill -f "Xorg :79" 2>/dev/null; sleep 1
	sudo Xorg :79 -config $REPO/out/settings/vm/dummy.conf -noreset -nolisten tcp -logfile $T/xorg79.log > /dev/null 2>&1 &
	for _ in $(seq 1 20); do xdpyinfo > /dev/null 2>&1 && break; sleep .5; done
	xrandr --output DUMMY0 --mode 1024x768
	for m in 1280x1024 1024x768 800x600; do xrandr --addmode DUMMY1 $m; done
	xrandr --addmode DUMMY0 800x600
	xrandr --output DUMMY1 --mode 1280x1024 --right-of DUMMY0
	xrandr | grep -E "^DUMMY[01] "
}

# Coordinates are relative to the window's client area (its toolbar's top left).
OX=0; OY=0
locate() {
	local w; w=$(timeout 5 xdotool search --onlyvisible --classname g4-settings 2>/dev/null | head -1)
	[ -n "$w" ] || return
	OX=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left X: *//p'); OY=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left Y: *//p')
}
# The middle of a screen as the Arrangement draws it: its drawing area is at 29,91,
# 610 x 190, fitted as the pane fits it (view_fit in pane-displays.c), from xrandr.
middle() {
	xrandr | awk -v want="$1" '/ connected/ { for (i = 3; i <= NF; i++) if ($i ~ /^[0-9]+x[0-9]+\+[0-9]+\+[0-9]+$/) {
			split($i, a, /[x+]/); n++; name[n] = $1; w[n] = a[1]; h[n] = a[2]; x[n] = a[3]; y[n] = a[4] } }
		END { minx = miny = 1e9; maxx = maxy = -1e9
			for (i = 1; i <= n; i++) { if (x[i] < minx) minx = x[i]; if (y[i] < miny) miny = y[i];
				if (x[i] + w[i] > maxx) maxx = x[i] + w[i]; if (y[i] + h[i] > maxy) maxy = y[i] + h[i] }
			k = (610 - 40) / (maxx - minx); if ((190 - 40) / (maxy - miny) < k) k = (190 - 40) / (maxy - miny); if (k > .16) k = .16
			x0 = (610 - (maxx - minx) * k) / 2 - minx * k; y0 = (190 - (maxy - miny) * k) / 2 - miny * k
			for (i = 1; i <= n; i++) if (name[i] == want) printf "%d %d\n", 29 + x0 + (x[i] + w[i] / 2) * k, 91 + y0 + (y[i] + h[i] / 2) * k }'
}
click() { xdotool mousemove $(($1 + OX)) $(($2 + OY)) click 1; sleep "${3:-.5}"; }
combo() { xdotool mousemove $(($1 + OX)) $(($2 + OY)) click 1; sleep .5; xdotool key Escape; sleep .2; for _ in $(seq 1 "${4:-1}"); do xdotool key "$3"; sleep .3; done; sleep .5; }
shot() { $T/vmshot $REPO/out/settings/check-$1.png $OX $OY 680 690 > /dev/null; }
geom() { xrandr | sed -n "s/^$1 connected \(primary \)\{0,1\}\([0-9x+]*\).*/\2/p"; }
saved() { sed -n "s/^$1=//p" $C/displays 2>/dev/null; }
# keep: answer the "Keep these display settings?" question with Keep.
keep() { local d; for _ in $(seq 1 20); do d=$(xdotool search --onlyvisible --name '^Keep Display Settings$' 2>/dev/null | head -1); [ -n "$d" ] && break; sleep .25; done
	[ -n "$d" ] || { echo "(no question)"; return 1; }
	shot "${1:-keep}"; xdotool windowactivate --sync "$d" 2>/dev/null; xdotool windowfocus "$d"; sleep .3; xdotool key Return; sleep 1.5; }

checks() {
	rm -f $C/displays
	$S start displays > /dev/null; sleep 1; locate
	shot displays-two
	[ "$(geom DUMMY0)" = 1024x768+0+0 ] && [ "$(geom DUMMY1)" = 1280x1024+1024+0 ] && pass "two screens: built-in 1024x768, external 1280x1024 to its right" || fail "start: $(geom DUMMY0) $(geom DUMMY1)"
	read mx my < <(middle DUMMY1); click $mx $my
	# The external's sizes as the pane lists them: distinct, biggest first.
	sizes=$(xrandr | sed -n '/^DUMMY1 /,/^[A-Z]/p' | awk '/^   [0-9]+x[0-9]+ /{split($1,a,"x"); print a[1]*a[2], $1}' | sort -rn -k1,1 -s | awk '!seen[$2]++{print $2}')
	# (Down: the size after the current one, 1280x1024.)
	s1=$(echo "$sizes" | grep -A2 -x 1280x1024 | sed -n 2p); s2=$(echo "$sizes" | grep -A2 -x 1280x1024 | sed -n 3p)
	combo 300 456 Down
	keep keep-question
	[ "$(geom DUMMY1)" = "$s1+1024+0" ] && pass "external to the next size down ($s1), kept" || fail "DUMMY1: $(geom DUMMY1), wanted $s1"
	saved DUMMY1 | grep -q "^$s1@[0-9.]*+1024+0$" && saved DUMMY0 | grep -q '^1024x768@[0-9.]*+0+0$' && grep -q '^\[Screens DUMMY0 DUMMY1\]' $C/displays &&
		pass "saved: [Screens DUMMY0 DUMMY1] DUMMY0=$(saved DUMMY0) DUMMY1=$(saved DUMMY1)" || fail "displays: $(cat $C/displays 2>&1)"
	combo 300 456 Down
	sleep 1; [ "$(geom DUMMY1)" = "$s2+1024+0" ] && pass "then $s2, while it asks" || fail "second size: $(geom DUMMY1), wanted $s2"
	shot keep-countdown
	sleep 17
	[ "$(geom DUMMY1)" = "$s1+1024+0" ] && pass "unanswered: back to $s1 after 15 seconds" || fail "no revert: $(geom DUMMY1)"
	saved DUMMY1 | grep -q "^$s1@" && pass "and the file still has $s1" || fail "saved: $(saved DUMMY1)"
	# Drag the external screen from beside the built-in to below it.
	sleep .5; shot arrange-before
	read mx my < <(middle DUMMY1); read bx by < <(middle DUMMY0)
	xdotool mousemove $((OX + mx)) $((OY + my)) mousedown 1; sleep .2
	# (to under the built-in: its middle, a screen's height lower)
	tx=$bx; ty=$((by + (by - 91) + 20))
	for i in 1 2 3 4 5 6 7 8 9 10; do xdotool mousemove $((OX + mx + (tx - mx) * i / 10)) $((OY + my + (ty - my) * i / 10)); sleep .03; done
	sleep .2; xdotool mouseup 1; sleep 1.5
	g=$(geom DUMMY1)
	[ "${g##*+}" = 768 ] && [ "${g%%+*}" = "$s1" ] && pass "dragged below: the external now at $g, touching the built-in's bottom edge" || fail "drag: $g"
	saved DUMMY1 | grep -q '+768$' && pass "the new place saved ($(saved DUMMY1))" || fail "saved: $(saved DUMMY1)"
	shot arranged-below
	click 54 296 .5
	keep
	d0=$(geom DUMMY0); d1=$(geom DUMMY1)
	[ "$d0" = "$d1" ] && [ "${d0#*+}" = "0+0" ] && pass "mirror: both the same ($d0), at 0,0" || fail "mirror: $d0 $d1"
	shot mirrored
	click 54 296 .5
	keep
	d0=$(geom DUMMY0); d1=$(geom DUMMY1)
	[ "${d0#*+}" = "0+0" ] && [ "$d1" != "$d0" ] && [ "${d1##*+}" = 0 ] && pass "mirror off: side by side again ($d0, $d1)" || fail "unmirror: $d0 $d1"
	# The night tint: its gamma, on the screens' CRTCs.
	xdotool mousemove $((OX + 620)) $((OY + 450)); for _ in $(seq 1 8); do xdotool click 5; sleep .05; done; sleep .5
	shot displays-lower
}

lower() {
	$S stop > /dev/null; $S start displays > /dev/null; sleep 1; locate
	xdotool mousemove $((OX + 340)) $((OY + 400)); for _ in $(seq 1 10); do xdotool click 5; sleep .05; done; sleep .5
	shot displays-bottom
	gamma() { xrandr --verbose | sed -n '/^DUMMY0 /,/^[A-Z]/p' | sed -n 's/^\tGamma: *//p' | head -1; }
	[ "$(gamma)" = 1.0:1.0:1.0 ] && pass "gamma straight to begin with" || fail "gamma: $(gamma)"
	# Brightness: elogind can't here (no backlight of its own, a remote session): the helper.
	echo 11 | sudo tee $R/sys/class/backlight/nv_backlight/brightness > /dev/null
	click 491 488; xdotool key Home Right Right Right Right; sleep 2
	[ "$(sudo cat $R/sys/class/backlight/nv_backlight/brightness)" = 5 ] && pass "brightness 5 of 16 (through the helper, as elogind refused)" ||
		fail "brightness: $(sudo cat $R/sys/class/backlight/nv_backlight/brightness)"
	combo 294 580 Down
	[ "$(sed -n 's/^mode=//p' $C/displays)" = on ] && pass "night tint On: displays [Night Tint] mode=on" || fail "tint: $(grep -A4 'Night Tint' $C/displays)"
	g1=$(gamma); [ -n "$g1" ] && [ "$g1" != 1.0:1.0:1.0 ] && pass "the screens' gamma warmer: $g1" || fail "gamma on: $g1"
	click 431 620; xdotool key End; sleep .8
	g2=$(gamma); [ "$(sed -n 's/^warmth=//p' $C/displays)" = 100 ] && [ "$g2" != "$g1" ] && pass "warmth 100: warmth=100, gamma $g2" || fail "warmth: $g2 $(grep warmth $C/displays)"
	shot tint-on
	combo 294 580 Down
	[ "$(sed -n 's/^mode=//p' $C/displays)" = scheduled ] && grep -q '^from=21:00$' $C/displays && grep -q '^to=07:00$' $C/displays &&
		pass "Scheduled: mode=scheduled, from=21:00, to=07:00" || fail "scheduled: $(grep -A5 'Night Tint' $C/displays)"
	h=$(date +%H); [ "$h" -ge 21 ] || [ "$h" -lt 7 ] && want=warm || want=straight
	g3=$(gamma); { [ $want = warm ] && [ "$g3" != 1.0:1.0:1.0 ]; } || { [ $want = straight ] && [ "$g3" = 1.0:1.0:1.0 ]; } &&
		pass "at $(date +%H:%M) the schedule says $want: gamma $g3" || fail "schedule: $g3 at $(date +%H:%M)"
	shot tint-scheduled
	combo 294 580 Home
	[ "$(gamma)" = 1.0:1.0:1.0 ] && [ "$(sed -n 's/^mode=//p' $C/displays)" = off ] && pass "Off: gamma straight again, mode=off" || fail "off: $(gamma)"
}

case "${1:-}" in
start) up ;;
lower) lower; echo "== $ok passed, $bad failed" ;;
checks) checks; echo "== $ok passed, $bad failed" ;;
stop) pkill -f "$T/wm/g4-wm" ; pkill -f "$T/build/g4-settings( |$)"; sudo pkill -f "Xorg :79"; echo stopped ;;
*) sed -n '3,10p' "$0" ;;
esac
