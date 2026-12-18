#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Photos (apps/photos) on a headless screen in the forge VM (x86-64): Xvfb :86 at the
# 12-inch's 1024x768, g4-wm, the build root's theme, icons and Inter, a session bus of its
# own, and a scratch home on the VM's disk (not /tmp, which is memory: indexing and
# thumbnails should meet a disk), $HOME/g4photos-test, with made-up photos.
#   scripts/tests/photos-app.sh build                  compile g4-photos, vmshot, g4-wm
#   scripts/tests/photos-app.sh data [COUNT] [BIG]     a fresh home: COUNT photos (3000), BIG 12 MP ones (100)
#   scripts/tests/photos-app.sh fresh                  the same photos, but no index or thumbnails yet
#   scripts/tests/photos-app.sh start                  Xvfb, the bus, g4-wm (once)
#   scripts/tests/photos-app.sh photos ARGS...         run g4-photos ARGS with the test's environment
#   scripts/tests/photos-app.sh shot NAME [X Y W H]    screenshot -> out/catalina-apps/NAME.png
#   scripts/tests/photos-app.sh x CMD...               run a command with the test's environment
#   scripts/tests/photos-app.sh stop | wipe            stop all; wipe: remove the scratch home too
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/g4photos
B=$T/build
H=$HOME/g4photos-test
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/catalina-apps
DPY=${G4PHOTOS_DISPLAY:-:86}
mkdir -p $T/runtime $H $OUT && chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$H XDG_CONFIG_HOME=$H/.config XDG_DATA_HOME=$H/.local/share XDG_CACHE_HOME=$H/.cache
export XDG_STATE_HOME=$H/.local/state XDG_RUNTIME_DIR=$T/runtime XDG_PICTURES_DIR=$H/Pictures
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=en_NZ.UTF-8 LC_ALL=en_NZ.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0
export TZ=Pacific/Auckland PATH=$B/bin:$PATH
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
gtk_settings() {
	mkdir -p $H/.config/gtk-3.0
	printf '[Settings]\ngtk-theme-name = %s\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' \
		"${G4PHOTOS_THEME:-G4}" > $H/.config/gtk-3.0/settings.ini
	mkdir -p $H/.config && printf 'XDG_PICTURES_DIR="$HOME/Pictures"\n' > $H/.config/user-dirs.dirs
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
	rm -rf $B && mkdir -p $B/bin && cp -a $REPO/apps/photos $B/
	(cd $B/photos && make -j8 > build.log 2>&1; echo "photos: make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"; grep -E 'warning|error' build.log | head)
	ln -sf $B/photos/g4-photos $B/bin/g4-photos
	# Stand-ins for what Photos opens: each notes how it was asked.
	for p in g4-mail g4-pictures; do
		printf '#!/bin/sh\necho "%s $*" >> %s/opened\n' "$p" "$T" > $B/bin/$p; chmod 755 $B/bin/$p
	done
	gcc -O1 -o $B/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s clean && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -3)
	ls -la $B/photos/g4-photos | awk '{print $5, $9}' ;;
data)
	"$0" stop > /dev/null 2>&1
	rm -rf $H && mkdir -p $H && gtk_settings
	python3 $REPO/scripts/tests/photos-data.py $H "${2:-3000}" "${3:-100}" ;;
fresh)
	rm -rf $H/.local/share/g4linux/photos $H/.cache/thumbnails $H/.config/g4linux/photos.ini
	echo "no index, no thumbnails" ;;
start)
	gtk_settings
	if ! xdpyinfo > /dev/null 2>&1; then
		setsid Xvfb $DPY -screen 0 1024x768x24 -nolisten tcp +extension RANDR > $T/xvfb.log 2>&1 < /dev/null &
		sleep 2
	fi
	bus
	if ! xprop -root _NET_SUPPORTING_WM_CHECK 2> /dev/null | grep -q 'window id'; then
		setsid $T/wm/g4-wm > $T/wm.log 2>&1 < /dev/null &
		sleep 1
	fi
	echo started ;;
photos)
	shift; bus; gtk_settings; exec $B/photos/g4-photos "$@" ;;
shot)
	$B/vmshot $OUT/$2.png ${3:-} ${4:-} ${5:-} ${6:-} && echo "out/catalina-apps/$2.png" ;;
x)
	shift; bus; "$@" ;;
stop)
	pkill -f "$B/photos/g4-photos"; pkill -f "$T/wm/g4-wm"; pkill -f "Xvfb $DPY"
	[ -f $T/bus.pid ] && kill "$(cat $T/bus.pid)" 2> /dev/null; rm -f $T/bus $T/bus.pid
	echo stopped ;;
wipe)
	"$0" stop > /dev/null 2>&1
	rm -rf $H $T
	echo wiped ;;
*)
	sed -n '3,17p' "$0" ;;
esac
