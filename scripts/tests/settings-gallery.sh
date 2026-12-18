#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# System Settings' screenshots for out/settings/: each pane on the 12-inch's 1024 x 768,
# in its g4-wm window, and a few moments (search, the keep question, a refused password).
# First: settings-app.sh build, root, polkit-on; settings-displays.sh start (for two screens).
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/settings-app.sh
T=/tmp/g4s
OUT=$REPO/out/settings
export DISPLAY=:78
# (drift, in Lock Screen's preview, draws the wallpaper: the pretend system's Tasman)
mkdir -p $T/config/g4linux; printf '%s' $T/root/usr/share/g4linux/wallpapers/tasman.jpg > $T/config/g4linux/wallpaper
win() { timeout 5 xdotool search --onlyvisible --classname g4-settings 2>/dev/null | head -1; }
# frame NAME: the window with its title bar.
frame() { local w x y h; w=$(win); [ -n "$w" ] || return
	x=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left X: *//p'); y=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left Y: *//p')
	h=$(xwininfo -id "$w" | sed -n 's/.*Height: *//p'); $T/vmshot $OUT/$1.png $((x - 1)) $((y - 26)) 682 $((h + 27)); echo "out/settings/$1.png"; }
client() { local w; w=$(win); CX=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left X: *//p'); CY=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left Y: *//p'); }
open() { if [ "$1" = all ]; then $S start > /dev/null; else $S start "$1" > /dev/null; fi; sleep "${2:-1.5}"; }

open all; frame 01-show-all
client; xdotool mousemove $((CX + 580)) $((CY + 18)) click 1; sleep .3; xdotool type --delay 50 "sound"; sleep .8; frame 02-search
open desktop; frame 03-desktop-dock
open displays; frame 04-displays
open sound; frame 06-sound
open keyboard; frame 07-keyboard-trackpad
open energy; frame 08-energy-saver
open lock 3.5; frame 09-lock-screen
open users; frame 10-users-login
export G4_SETTINGS_PASSWD=$REPO/out/settings/vm/fake-passwd
open users; client; xdotool mousemove $((CX + 319)) $((CY + 240)) click 1; sleep 1.2
xdotool type --delay 40 old-secret; xdotool key Tab; xdotool type --delay 40 short; xdotool key Tab; xdotool type --delay 40 short; xdotool key Return; sleep 2.5
$T/vmshot $OUT/11-change-password.png 0 0 1024 768; echo out/settings/11-change-password.png
unset G4_SETTINGS_PASSWD
open wifi; frame 12-wifi
open datetime; frame 13-date-time
open update; frame 14-software-update
$S stop > /dev/null
# Two screens (the dummy X server on :79): the arrangement, and the keep question.
if DISPLAY=:79 xdpyinfo > /dev/null 2>&1; then
	export DISPLAY=:79 G4S_DISPLAY=:79 G4_SETTINGS_BUILTIN=DUMMY0
	open displays; frame 05-displays-two-screens
	client; xdotool mousemove $((CX + 300)) $((CY + 456)) click 1; sleep .5; xdotool key Escape; sleep .2; xdotool key Down; sleep 2
	$T/vmshot $OUT/05b-keep-these-settings.png $((CX - 120)) $((CY - 60)) 920 700; echo out/settings/05b-keep-these-settings.png
	d=$(timeout 3 xdotool search --onlyvisible --name '^Keep Display Settings$' | head -1)
	[ -n "$d" ] && { xdotool windowactivate --sync "$d"; xdotool key Escape; sleep 1.5; }
	$S stop > /dev/null
fi
