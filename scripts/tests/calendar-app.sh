#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Calendar (apps/calendar) and Contacts (apps/contacts) on a headless screen in the forge
# VM (x86-64): Xvfb :81, the build root's G4 theme, icons and Inter, g4-wm for the
# frames, a scratch home in /tmp/g4cal, a session bus of its own, and a local CalDAV
# and CardDAV server (Radicale, on 127.0.0.1:5232, with made-up test users only).
#   scripts/tests/calendar-app.sh build              compile g4-calendar, g4-contacts, vmshot, g4-wm
#   scripts/tests/calendar-app.sh home               a fresh scratch home
#   scripts/tests/calendar-app.sh cal ARGS...        run g4-calendar ARGS with the test's environment
#   scripts/tests/calendar-app.sh contacts ARGS...   the same for g4-contacts
#   scripts/tests/calendar-app.sh start [ARGS]       start Xvfb (once), the bus, g4-wm and g4-calendar ARGS
#   scripts/tests/calendar-app.sh start-contacts [ARGS]
#   scripts/tests/calendar-app.sh shot NAME [X Y W H] screenshot -> out/catalina-apps/NAME.png
#   scripts/tests/calendar-app.sh x CMD...           run a command (xdotool...) with the test's environment
#   scripts/tests/calendar-app.sh radicale | radicale-stop
#   scripts/tests/calendar-app.sh stop | log
# Run in the VM: bin/forge run scripts/tests/calendar-app.sh build
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/g4cal
B=$T/build
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/catalina-apps
DPY=${G4CAL_DISPLAY:-:81}
mkdir -p $T/home $T/runtime $OUT
chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_DATA_HOME=$T/home/.local/share
export XDG_CACHE_HOME=$T/home/.cache XDG_STATE_HOME=$T/home/.local/state XDG_RUNTIME_DIR=$T/runtime
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=en_NZ.UTF-8 LC_ALL=en_NZ.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0
export TZ=Pacific/Auckland G4_CALENDAR_NO_UNIQUE=1 G4_CONTACTS_NO_UNIQUE=1 PATH=$B:$PATH
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
gtk_settings() {
	mkdir -p $HOME/.config/gtk-3.0
	printf '[Settings]\ngtk-theme-name = %s\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\ngtk-decoration-layout = close,minimize,maximize:\n' \
		"${G4CAL_THEME:-G4}" > $HOME/.config/gtk-3.0/settings.ini
}
# A session bus of its own (the address kept for the commands that follow).
bus() {
	if [ -f $T/bus ] && kill -0 "$(cat $T/bus.pid 2>/dev/null)" 2>/dev/null; then
		export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
		return
	fi
	dbus-daemon --session --fork --print-address=3 --print-pid=4 3>$T/bus 4>$T/bus.pid
	export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
}

case "${1:-}" in
build)
	rm -rf $B && mkdir -p $B/apps && cp -a $REPO/apps/calendar $REPO/apps/dav $REPO/apps/reminders $B/apps/ &&
		[ -d $REPO/apps/contacts ] && cp -a $REPO/apps/contacts $B/apps/
	(cd $B/apps/calendar && make clean >/dev/null && make -j8 LIBSECRET=${G4CAL_LIBSECRET:-0} > build.log 2>&1; echo "calendar: make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"; grep -E 'warning|error' build.log | head -20)
	if [ -d $B/apps/contacts ]; then
		(cd $B/apps/contacts && make clean >/dev/null && make -j8 LIBSECRET=${G4CAL_LIBSECRET:-0} > build.log 2>&1; echo "contacts: make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"; grep -E 'warning|error' build.log | head -20)
		ln -sf $B/apps/contacts/g4-contacts $B/g4-contacts
	fi
	ln -sf $B/apps/calendar/g4-calendar $B/g4-calendar
	gcc -O1 -o $B/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s clean && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -5)
	ls -la $B/apps/calendar/g4-calendar $B/apps/contacts/g4-contacts $T/wm/g4-wm 2>/dev/null | awk '{print $5, $9}' ;;
home)
	pkill -f "$B/apps/calendar/g4-calendar" 2>/dev/null; pkill -f "$B/apps/contacts/g4-contacts" 2>/dev/null
	rm -rf $T/home && mkdir -p $T/home && gtk_settings && echo "fresh home in $T/home" ;;
cal)
	shift; bus; gtk_settings; exec $B/apps/calendar/g4-calendar "$@" ;;
contacts)
	shift; bus; gtk_settings; exec $B/apps/contacts/g4-contacts "$@" ;;
start|start-contacts)
	which=$1; shift; gtk_settings
	if ! xdpyinfo >/dev/null 2>&1; then
		setsid Xvfb $DPY -screen 0 1024x768x24 -nolisten tcp +extension RANDR > $T/xvfb.log 2>&1 < /dev/null &
		sleep 2
	fi
	xsetroot -solid '#5f7896' 2>/dev/null
	bus
	if [ -z "${G4CAL_NO_WM:-}" ] && ! xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q 'window id'; then
		setsid $T/wm/g4-wm > $T/wm.log 2>&1 < /dev/null &
		sleep 1
	fi
	if [ $which = start ]; then prog=$B/apps/calendar/g4-calendar; name='^Calendar$'; else prog=$B/apps/contacts/g4-contacts; name='^Contacts$'; fi
	pkill -f "$prog" 2>/dev/null; sleep .3
	setsid $prog "$@" > $T/app.log 2>&1 < /dev/null &
	for _ in $(seq 1 40); do xdotool search --name "$name" >/dev/null 2>&1 && break; sleep .3; done
	sleep 1.5; pgrep -f "$prog" > /dev/null && echo started || { echo died; cat $T/app.log; } ;;
shot)
	$B/vmshot $OUT/$2.png ${3:-} ${4:-} ${5:-} ${6:-} && echo "out/catalina-apps/$2.png" ;;
x)
	shift; bus; "$@" ;;
radicale)
	# Test users only: alice and bob, passwords made up here.
	mkdir -p $T/radicale/collections
	printf 'alice:%s\nbob:%s\n' "$(htpasswd -nbB alice wonderland-test | cut -d: -f2)" "$(htpasswd -nbB bob builder-test | cut -d: -f2)" > $T/radicale/users
	cat > $T/radicale/config <<CONF
[server]
hosts = 127.0.0.1:5232
[auth]
type = htpasswd
htpasswd_filename = $T/radicale/users
htpasswd_encryption = bcrypt
[storage]
filesystem_folder = $T/radicale/collections
[logging]
level = warning
CONF
	pkill -f "radicale --config $T/radicale/config" 2>/dev/null; sleep .3
	setsid python3 -m radicale --config $T/radicale/config > $T/radicale/log 2>&1 < /dev/null &
	for _ in $(seq 1 30); do curl -s -o /dev/null http://127.0.0.1:5232/ && break; sleep .3; done
	curl -s -o /dev/null -w 'radicale: %{http_code}\n' http://127.0.0.1:5232/ ;;
radicale-stop)
	pkill -f "radicale --config $T/radicale/config"; echo "radicale stopped" ;;
stop)
	pkill -f "$B/apps/calendar/g4-calendar"; pkill -f "$B/apps/contacts/g4-contacts"
	[ -f $T/bus.pid ] && kill "$(cat $T/bus.pid)" 2>/dev/null; rm -f $T/bus $T/bus.pid
	echo stopped ;;
stop-all)
	"$0" stop; "$0" radicale-stop
	pkill -f "$T/wm/g4-wm"; pkill -f "Xvfb $DPY"; echo "all stopped" ;;
log)
	cat $T/app.log ;;
*)
	sed -n '3,20p' "$0" ;;
esac
