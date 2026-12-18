#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Mail (apps/mail) on a headless screen in the forge VM (x86-64), against the test
# mail server (scripts/tests/mail-server.sh): Xvfb :161 at 1024x768 (the 12-inch
# PowerBook's screen), G4 Linux's window manager, the build root's G4 theme, icons and
# Inter, a private session bus (recorded, for the notifications and the Dock badge),
# and a scratch home in /tmp/g4mt. The test authority is trusted with SSL_CERT_FILE
# (G4MT_CA: another's, such as scripts/tests/mail-app-password.sh's fake providers).
#   scripts/tests/mail-app.sh build          compile g4-mail, g4-wm and vmshot
#   scripts/tests/mail-app.sh home           a fresh home, with a Contacts address book
#   scripts/tests/mail-app.sh start [ARGS]   start the screen (once) and g4-mail ARGS
#   scripts/tests/mail-app.sh shot NAME      screenshot -> out/mail/NAME.png
#   scripts/tests/mail-app.sh x CMD...       run a command (xdotool...) with the test's environment
#   scripts/tests/mail-app.sh stop | quit | log | bus   (quit: the screen and bus too)
# Run in the VM: bin/forge run scripts/tests/mail-app.sh build
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/g4mt
B=$T/build
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/mail
DPY=${G4MT_DISPLAY:-:161}
mkdir -p $T/home $T/runtime $OUT
chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_DATA_HOME=$T/home/.local/share
export XDG_CACHE_HOME=$T/home/.cache XDG_RUNTIME_DIR=$T/runtime
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=en_NZ.UTF-8 LC_ALL=en_NZ.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0 TZ=Pacific/Auckland
export SSL_CERT_FILE=${G4MT_CA:-/tmp/g4mail/srv/ca.pem} G4_MAIL_ISPDB=https://localhost:10443/v1.1/
[ -f $T/bus ] && export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><dir>$BR/usr/share/fonts/jetbrains-mono</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF

case "${1:-}" in
build)
	rm -rf $B && mkdir -p $B && cp -a $REPO/apps/mail/. $B/ && cd $B || exit 1
	make -j8 CFLAGS="-O1 -g" all mail-test > build.log 2>&1
	echo "make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"
	grep -E 'warning|error' build.log | head -20
	gcc -O1 -o $T/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s clean && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -5)
	ls -la $B/g4-mail $T/wm/g4-wm | awk '{print $5, $9}' ;;
home)
	pkill -f "$B/g4-mail" 2>/dev/null
	rm -rf $T/home && mkdir -p $T/home/.config/gtk-3.0 $T/home/Downloads $T/home/.local/share/g4linux/contacts/personal
	printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' \
		> $T/home/.config/gtk-3.0/settings.ini
	printf 'XDG_DOWNLOAD_DIR="$HOME/Downloads"\n' > $T/home/.config/user-dirs.dirs
	C=$T/home/.local/share/g4linux/contacts/personal
	printf 'personal\n' > $C/displayname
	printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Mere Ngata\r\nEMAIL;TYPE=home:mere@example.org\r\nEND:VCARD\r\n' > $C/mere.vcf
	printf 'BEGIN:VCARD\r\nVERSION:4.0\r\nFN:Tom Wilson\r\nitem1.EMAIL;TYPE=work:tom.wilson@example.net\r\nEND:VCARD\r\n' > $C/tom.vcf
	printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Priya\r\n Patel\r\nEMAIL:priya@example.com\r\nEND:VCARD\r\n' > $C/priya.vcf
	echo "fresh home in $T/home" ;;
start)
	shift
	# our own screen only: other tests in this VM have theirs (never type into those)
	if [ -e /tmp/.X11-unix/X${DPY#:} ] && ! { [ -f $T/xvfb.pid ] && kill -0 "$(cat $T/xvfb.pid)" 2>/dev/null; }; then
		echo "display $DPY belongs to something else: set G4MT_DISPLAY"; exit 1
	fi
	if ! xdpyinfo >/dev/null 2>&1; then
		setsid Xvfb $DPY -screen 0 ${G4MT_SIZE:-1024x768}x24 -nolisten tcp +extension RANDR > $T/xvfb.log 2>&1 < /dev/null &
		echo $! > $T/xvfb.pid
		sleep 2
	fi
	if [ ! -f $T/bus ] || ! dbus-send --session --dest=org.freedesktop.DBus --print-reply / org.freedesktop.DBus.ListNames >/dev/null 2>&1; then
		dbus-daemon --session --fork --print-address=1 > $T/bus < /dev/null
		export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
		setsid dbus-monitor "interface='org.freedesktop.Notifications'" "interface='com.canonical.Unity.LauncherEntry'" \
			> $T/dbus.log 2>&1 < /dev/null &
	fi
	if ! xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q 'window id'; then
		setsid $T/wm/g4-wm > $T/wm.log 2>&1 < /dev/null &
		sleep 1
	fi
	pkill -f "$B/g4-mail" 2>/dev/null; sleep .3
	# G4MT_GDB=1: under gdb, with a backtrace in the log if it falls over
	setsid ${G4MT_GDB:+gdb -q -batch -ex run -ex bt --args} $B/g4-mail "$@" > $T/mail.log 2>&1 < /dev/null &
	for _ in $(seq 1 40); do xdotool search --class '^Mail$' >/dev/null 2>&1 && break; sleep .3; done
	sleep 2; pgrep -f "$B/g4-mail" > /dev/null && echo started || { echo died; cat $T/mail.log; } ;;
shot)
	[ -f $T/xvfb.pid ] && kill -0 "$(cat $T/xvfb.pid)" 2>/dev/null || { echo "not our screen"; exit 1; }
	$T/vmshot $OUT/$2.png ${3:-} ${4:-} ${5:-} ${6:-} && echo "out/mail/$2.png" ;;
x)
	[ -f $T/xvfb.pid ] && kill -0 "$(cat $T/xvfb.pid)" 2>/dev/null || { echo "not our screen"; exit 1; }
	shift; "$@" ;;
stop)
	pkill -f "$B/g4-mail"; echo stopped ;;
quit)
	# everything this test started: Mail, its window manager, the screen, the bus
	pkill -f "$B/g4-mail"
	[ -f $T/xvfb.pid ] && { DISPLAY=$DPY pkill -f "$T/wm/g4-wm"; kill "$(cat $T/xvfb.pid)" 2>/dev/null; rm -f $T/xvfb.pid; }
	[ -f $T/bus ] && { pkill -f "dbus-monitor .*Unity.LauncherEntry"; dbus-send --session --dest=org.freedesktop.DBus / org.freedesktop.DBus.Exit 2>/dev/null; rm -f $T/bus; }
	echo "quit" ;;
log)
	cat $T/mail.log ;;
bus)
	cat $T/dbus.log ;;
*)
	sed -n '3,16p' "$0" ;;
esac
