#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Appearance (Light, Dark, Auto and the accent colours) on a headless screen in the forge
# VM: Xvfb :162 (its own; it won't use one it didn't start), G4 Linux's window manager,
# the theme from this tree (branding/desktop/theme) as /tmp/g4ap/share/themes/G4, the
# build root's icons and Inter, a private session bus, and a scratch home.
#   scripts/tests/appearance.sh build          build g4-settings and g4-settingsd, g4-wm and vmshot
#   scripts/tests/appearance.sh theme          install the theme from the tree (again)
#   scripts/tests/appearance.sh screen         start the screen, window manager and bus (once)
#   scripts/tests/appearance.sh daemon         (re)start g4-settingsd: the XSETTINGS manager
#   scripts/tests/appearance.sh set K=V...     write ~/.config/g4linux/appearance (mode=, accent=, highlight=)
#   scripts/tests/appearance.sh run CMD...     start a program on the screen (in the background)
#   scripts/tests/appearance.sh shot NAME      screenshot -> out/appearance/NAME.png
#   scripts/tests/appearance.sh x CMD...       run a command with the test's environment
#   scripts/tests/appearance.sh quit           stop everything this test started
# Run in the VM: bin/forge run scripts/tests/appearance.sh build
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/g4ap
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/appearance
DPY=${G4AP_DISPLAY:-:162}
mkdir -p $T/home $T/runtime $T/share/themes $OUT
chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_DATA_HOME=$T/home/.local/share
export XDG_CACHE_HOME=$T/home/.cache XDG_RUNTIME_DIR=$T/runtime
export XDG_DATA_DIRS=$T/share:$BR/usr/share:/usr/local/share:/usr/share
export GTK_PATH=${G4AP_GTK_PATH-$T/gtkpath}   # (libg4-appearance, as the daemon names it in Gtk/Modules)
export FONTCONFIG_FILE=$T/fonts.conf LANG=en_NZ.UTF-8 LC_ALL=en_NZ.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0 TZ=${TZ:-Pacific/Auckland}
[ -f $T/bus ] && export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><dir>$BR/usr/share/fonts/jetbrains-mono</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
ours() { [ -f $T/xvfb.pid ] && kill -0 "$(cat $T/xvfb.pid)" 2>/dev/null; }

case "${1:-}" in
build)
	rm -rf $T/settings && mkdir -p $T/settings && cp -a $REPO/apps/settings/. $T/settings/ && cd $T/settings || exit 1
	make -j8 CFLAGS="-O1 -g" g4-settings g4-settingsd libg4-appearance.so > build.log 2>&1
	mkdir -p $T/gtkpath/modules && cp libg4-appearance.so $T/gtkpath/modules/
	echo "settings: make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"; grep -E 'warning|error' build.log | head -20
	gcc -O1 -o $T/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	if [ ! -x $T/wm/g4-wm ]; then
		mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s CFLAGS="-O1" > build.log 2>&1)
		[ -x $T/wm/g4-wm ] || cp /tmp/g4mt/wm/g4-wm $T/wm/ 2>/dev/null
	fi
	ls -la $T/settings/g4-settings $T/settings/g4-settingsd $T/wm/g4-wm 2>&1 | awk '{print $5, $9}' ;;
theme)
	rm -rf $T/share/themes/G4 && cp -a $REPO/branding/desktop/theme $T/share/themes/G4 && echo "theme installed" ;;
home)
	rm -rf $T/home && mkdir -p $T/home/.config/gtk-3.0 $T/home/.config/g4linux
	printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' \
		> $T/home/.config/gtk-3.0/settings.ini
	echo "fresh home" ;;
screen)
	# Someone else's only if the lock's X server is alive (a dead one's lock and socket are stale, as Xvfb itself says).
	if ! ours && [ -e /tmp/.X${DPY#:}-lock ] && kill -0 "$(tr -dc 0-9 < /tmp/.X${DPY#:}-lock)" 2>/dev/null; then
		echo "display $DPY belongs to something else"; exit 1
	fi
	if ! ours; then
		setsid Xvfb $DPY -screen 0 ${G4AP_SIZE:-1024x768}x24 -nolisten tcp +extension RANDR > $T/xvfb.log 2>&1 < /dev/null &
		echo $! > $T/xvfb.pid; sleep 2
		dbus-daemon --session --fork --print-address=1 > $T/bus < /dev/null
		export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
		setsid $T/wm/g4-wm > $T/wm.log 2>&1 < /dev/null &
		sleep 1
	fi
	echo "screen $DPY" ;;
daemon)
	ours || { echo "not our screen"; exit 1; }
	pkill -f "$T/settings/g4-settingsd"; sleep .3
	setsid $T/settings/g4-settingsd > $T/settingsd.log 2>&1 < /dev/null &
	sleep 1; pgrep -f "$T/settings/g4-settingsd" > /dev/null && echo "daemon running" || { echo "daemon died"; cat $T/settingsd.log; } ;;
set)
	shift; mkdir -p $T/home/.config/g4linux
	f=$T/home/.config/g4linux/appearance; touch $f
	for kv in "$@"; do k=${kv%%=*}; grep -v "^$k=" $f > $f.new; echo "$kv" >> $f.new; mv $f.new $f; done
	cat $f ;;
run)
	ours || { echo "not our screen"; exit 1; }
	shift; setsid "$@" > $T/run.log 2>&1 < /dev/null & echo "started $1" ;;
shot)
	ours || { echo "not our screen"; exit 1; }
	$T/vmshot $OUT/$2.png ${3:-} ${4:-} ${5:-} ${6:-} && echo "out/appearance/$2.png" ;;
x)
	ours || { echo "not our screen"; exit 1; }
	shift; "$@" ;;
quit)
	pkill -f "$T/settings/g4-settingsd"; pkill -f "$T/settings/g4-setting[s]"
	if ours; then DISPLAY=$DPY pkill -f "$T/wm/g4-wm"; kill "$(cat $T/xvfb.pid)"; rm -f $T/xvfb.pid; fi
	[ -f $T/bus ] && { dbus-send --session --dest=org.freedesktop.DBus / org.freedesktop.DBus.Exit 2>/dev/null; rm -f $T/bus; }
	echo "quit" ;;
*)
	sed -n '3,18p' "$0" ;;
esac
