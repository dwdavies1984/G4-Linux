#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Today (apps/today) on a headless screen in the forge VM (x86-64): Xvfb :84 with a
# menu bar's worth of strut (a stand-in window), the build root's theme, icons, Inter and
# wallpapers, a scratch home in /tmp/g4today, a session bus of its own, and made-up
# events, reminders and notifications. The weather is MET Norway's real forecast unless
# G4_TODAY_WEATHER_URL points at a copy.
#   scripts/tests/today-app.sh build             compile g4-today (and Calendar, for its helper), vmshot, g4-wm
#   scripts/tests/today-app.sh data              a fresh home with the day's things
#   scripts/tests/today-app.sh start [--daemon]  Xvfb (once), the bus, g4-wm, the struts, Calendar's helper
#   scripts/tests/today-app.sh today ARGS...     run g4-today ARGS with the test's environment
#   scripts/tests/today-app.sh shot NAME         screenshot -> out/catalina-apps/NAME.png
#   scripts/tests/today-app.sh x CMD...          run a command with the test's environment
#   scripts/tests/today-app.sh stop
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/g4today
B=$T/build
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/catalina-apps
DPY=${G4TODAY_DISPLAY:-:84}
mkdir -p $T/home $T/runtime $OUT && chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_DATA_HOME=$T/home/.local/share
export XDG_CACHE_HOME=$T/home/.cache XDG_STATE_HOME=$T/home/.local/state XDG_RUNTIME_DIR=$T/runtime
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=en_NZ.UTF-8 LC_ALL=en_NZ.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0
export TZ=Pacific/Auckland PATH=$B/bin:$PATH
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
gtk_settings() {
	mkdir -p $HOME/.config/gtk-3.0
	printf '[Settings]\ngtk-theme-name = %s\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' \
		"${G4TODAY_THEME:-G4}" > $HOME/.config/gtk-3.0/settings.ini
}
bus() {
	if [ -f $T/bus ] && kill -0 "$(cat $T/bus.pid 2>/dev/null)" 2>/dev/null; then
		export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"; return
	fi
	dbus-daemon --session --fork --print-address=3 --print-pid=4 3>$T/bus 4>$T/bus.pid
	export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
}
case "${1:-}" in
build)
	rm -rf $B && mkdir -p $B/apps $B/bin && cp -a $REPO/apps/today $REPO/apps/calendar $REPO/apps/dav $REPO/apps/reminders $B/apps/
	(cd $B/apps/today && make -j8 > build.log 2>&1; echo "today: make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"; grep -E 'warning|error' build.log | head)
	(cd $B/apps/calendar && make -j8 LIBSECRET=0 > build.log 2>&1; echo "calendar: make exit=$? warnings=$(grep -c -E 'warning|error' build.log)")
	ln -sf $B/apps/today/g4-today $B/bin/g4-today; ln -sf $B/apps/calendar/g4-calendar $B/bin/g4-calendar
	gcc -O1 -o $B/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	gcc -O1 -o $B/strut $REPO/scripts/tests/today-strut.c $(pkg-config --cflags --libs gtk+-3.0 x11)
	mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s clean && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -3)
	ls -la $B/apps/today/g4-today | awk '{print $5, $9}' ;;
data)
	"$0" stop >/dev/null 2>&1
	rm -rf $T/home && mkdir -p $T/home && gtk_settings
	G4_BUILDROOT=$BR python3 $REPO/scripts/tests/today-data.py $T/home
	echo "home with made-up data in $T/home" ;;
today)
	shift; bus; gtk_settings; exec $B/apps/today/g4-today "$@" ;;
start)
	shift; gtk_settings
	if ! xdpyinfo >/dev/null 2>&1; then
		setsid Xvfb $DPY -screen 0 1024x768x24 -nolisten tcp +extension RANDR > $T/xvfb.log 2>&1 < /dev/null &
		sleep 2
	fi
	bus
	if ! xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q 'window id'; then
		setsid $T/wm/g4-wm > $T/wm.log 2>&1 < /dev/null & sleep 1
	fi
	# The menu bar's and Dock's room (struts), and the wallpaper drawn behind.
	pgrep -f "$B/strut" >/dev/null || { setsid $B/strut > $T/strut.log 2>&1 < /dev/null & sleep 1; }
	pgrep -f "$B/apps/calendar/g4-calendar --daemon" >/dev/null || { setsid $B/apps/calendar/g4-calendar --daemon > $T/cal.log 2>&1 < /dev/null & sleep 1.5; }
	if [ "${1:-}" = --daemon ]; then
		pkill -f "$B/apps/today/g4-today" 2>/dev/null; sleep .3
		setsid $B/apps/today/g4-today --daemon > $T/today.log 2>&1 < /dev/null & sleep 1.5
		pgrep -f "$B/apps/today/g4-today --daemon" > /dev/null && echo "today daemon started" || { echo died; cat $T/today.log; }
	else
		echo started
	fi ;;
shot)
	$B/vmshot $OUT/$2.png ${3:-} ${4:-} ${5:-} ${6:-} && echo "out/catalina-apps/$2.png" ;;
x)
	shift; bus; "$@" ;;
stop)
	pkill -f "$B/apps/today/g4-today"; pkill -f "$B/apps/calendar/g4-calendar"; pkill -f "$B/strut"
	pkill -f "$T/wm/g4-wm"; pkill -f "Xvfb $DPY"
	[ -f $T/bus.pid ] && kill "$(cat $T/bus.pid)" 2>/dev/null; rm -f $T/bus $T/bus.pid
	echo stopped ;;
*)
	sed -n '3,17p' "$0" ;;
esac
