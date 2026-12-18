#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Today's screenshots -> out/catalina-apps/today*.png: Light and Dark, the Today view (its
# top, and scrolled to the widgets below), the Notifications tab, and Edit. Made-up data,
# and a made-up forecast (today-weather-server.py), so nothing goes to the internet.
#   scripts/tests/today-screens.sh [--no-build]
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/today-app.sh
T=/tmp/g4today
H=$T/home
BR=$HOME/work/buildroot-ppc
export G4_TODAY_WEATHER_URL=http://127.0.0.1:8765/weatherapi/locationforecast/2.0/compact

shots() {       # THEME WALLPAPER SUFFIX
	export G4TODAY_THEME=$1
	$S stop > /dev/null 2>&1
	$S data > /dev/null
	echo "$2" > $H/.config/g4linux/wallpaper
	setsid python3 $REPO/scripts/tests/today-weather-server.py - 8765 $T/met.log > /dev/null 2>&1 < /dev/null &
	local srv=$!
	$S start --daemon > /dev/null
	$S today --show; sleep 2.5
	$S shot today$3
	$S x xdotool mousemove 850 400 click --repeat 12 --delay 30 5; sleep 1
	$S shot today-widgets$3
	$S today --notifications; sleep 1.5
	$S shot today-notifications$3
	$S today --hide; sleep 1; $S today --show; sleep 1.5
	$S x xdotool mousemove 853 682 click 1; sleep 1
	$S shot today-edit$3
	$S today --hide; sleep .5
	kill $srv
}

[ "${1:-}" = --no-build ] || $S build | head -2
shots G4 $BR/usr/share/g4linux/wallpapers/tasman.jpg ""
shots Adwaita-dark $BR/usr/share/g4linux/wallpapers/southern-lights.jpg -dark
$S stop > /dev/null
