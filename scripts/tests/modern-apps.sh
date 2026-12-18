#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The system apps in the modern layout, on headless screens in the forge VM (x86-64):
# each app built from this tree, G4 Linux's window manager, the theme from this tree
# (branding/desktop/theme, as G4), the build root's icons and Inter, Light or Dark, at
# 1024x768 (:240) or 1280x854 (:241), screenshots beside the reference in out/modern/APP/.
#   scripts/tests/modern-apps.sh build APP...      compile apps/APP (and g4-wm, vmshot)
#   scripts/tests/modern-apps.sh screen            start the screen and g4-wm (once per size)
#   scripts/tests/modern-apps.sh run APP [ARGS]    start apps/APP's program on the screen
#   scripts/tests/modern-apps.sh shot APP NAME     screenshot -> out/modern/APP/NAME.png
#   scripts/tests/modern-apps.sh side APP NAME REF the shot beside a reference -> NAME-vs.png
#   scripts/tests/modern-apps.sh x CMD...          run a command with the test's environment
#   scripts/tests/modern-apps.sh stop [APP]        stop APP (or every app this started)
# Environment: SIZE=1024 (default) or 1280; LOOK=light (default) or dark.
# Run in the VM: bin/forge run scripts/tests/modern-apps.sh build settings
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/g4mod
BR=$HOME/work/buildroot-ppc
SIZE=${SIZE:-1024}
LOOK=${LOOK:-light}
case $SIZE in 1280) DPY=:241 GEOM=1280x854 ;; *) DPY=:240 GEOM=1024x768 ;; esac
mkdir -p $T/home/Desktop $T/home/Documents $T/home/Downloads $T/home/Music $T/home/Pictures $T/home/Videos \
	$T/config/gtk-3.0 $T/runtime $T/share/themes $T/bin
chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/config XDG_RUNTIME_DIR=$T/runtime XDG_CACHE_HOME=$T/home/.cache
export XDG_DATA_DIRS=$T/share:$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=en_NZ.UTF-8 LC_ALL=en_NZ.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0
export TZ=Pacific/Auckland PATH=$T/bin:$PATH GSETTINGS_BACKEND=memory
export G4_ACTIVITY_NO_UNIQUE=1 G4_CALCULATOR_NO_UNIQUE=1 G4_ARCHIVE_NO_UNIQUE=1 G4_DISKUTIL_NO_UNIQUE=1 G4_SETTINGS_NO_UNIQUE=1
[ "$LOOK" = dark ] && export GTK_THEME=G4:dark || export GTK_THEME=G4
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><dir>$BR/usr/share/fonts/jetbrains-mono</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\ngtk-shell-shows-menubar = true\ngtk-shell-shows-app-menu = true\n' > $T/config/gtk-3.0/settings.ini
[ -f $T/bus ] && export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
[ -f $T/config/user-dirs.dirs ] || printf 'XDG_DESKTOP_DIR="$HOME/Desktop"\nXDG_DOCUMENTS_DIR="$HOME/Documents"\nXDG_DOWNLOAD_DIR="$HOME/Downloads"\nXDG_MUSIC_DIR="$HOME/Music"\nXDG_PICTURES_DIR="$HOME/Pictures"\nXDG_VIDEOS_DIR="$HOME/Videos"\n' > $T/config/user-dirs.dirs

# Each app's program, as its Makefile builds it.
prog() {
	case $1 in
	keychain|passwords) echo passwords/g4-passwords ;;
	*) echo $1/g4-$1 ;;
	esac
}

case "${1:-}" in
build)
	shift
	[ -x $T/vmshot ] || gcc -O1 -o $T/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	if [ ! -x $T/wm/g4-wm ] || [ -n "${WM:-}" ]; then
		rm -rf $T/wm && mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s clean >/dev/null 2>&1; make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -5)
	fi
	rm -rf $T/share/themes/G4 && cp -a $REPO/branding/desktop/theme $T/share/themes/G4
	for a in "$@"; do
		rm -rf $T/src/$a && mkdir -p $T/src/$a && cp -a $REPO/apps/$a/. $T/src/$a/ || continue
		(cd $T/src/$a && make -j6 CFLAGS="-O1 -g" KC_DIR=$REPO/apps/keychain > build.log 2>&1); r=$?
		echo "$a: make exit=$r warnings=$(grep -c -E 'warning:|error:' $T/src/$a/build.log)"
		grep -E 'warning:|error:' $T/src/$a/build.log | head -15
	done ;;
theme)
	rm -rf $T/share/themes/G4 && cp -a $REPO/branding/desktop/theme $T/share/themes/G4 && echo "theme from the tree" ;;
screen)
	if ! xdpyinfo >/dev/null 2>&1; then
		setsid Xvfb $DPY -screen 0 ${GEOM}x24 -nolisten tcp +extension RANDR > $T/xvfb$DPY.log 2>&1 < /dev/null &
		sleep 2
	fi
	if [ ! -f $T/bus ] || ! dbus-send --session --dest=org.freedesktop.DBus --print-reply / org.freedesktop.DBus.GetId >/dev/null 2>&1; then
		dbus-daemon --session --fork --print-address > $T/bus && export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
	fi
	if ! xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q 'window id'; then
		setsid $T/wm/g4-wm > $T/wm$DPY.log 2>&1 < /dev/null &
		sleep 1
	fi
	# The window manager's frames follow Light and Dark as g4-settingsd would tell it.
	if [ "$LOOK" = dark ]; then a="dark accent=#0a84ff mode=dark"; else a="light accent=#007aff mode=light"; fi
	xprop -root -f _G4_APPEARANCE 8u -set _G4_APPEARANCE "$a"
	xsetroot -solid '#3a5f8a' 2>/dev/null
	echo "screen $DPY $GEOM $LOOK" ;;
run)
	a=$2; shift 2
	p=$T/src/$(prog $a)
	pkill -f "^$p( |$)" 2>/dev/null; sleep .3
	setsid $p "$@" > $T/$a.log 2>&1 < /dev/null &
	sleep ${WAIT:-2.5}
	pgrep -f "^$p" > /dev/null && echo "started $a" || { echo "$a died"; tail -20 $T/$a.log; } ;;
shot)
	mkdir -p $REPO/out/modern/$2
	[ -z "${KEEP_POINTER:-}" ] && xdotool mousemove 1 ${GEOM#*x} && sleep .3
	$T/vmshot $REPO/out/modern/$2/$3.png ${4:-} ${5:-} ${6:-} ${7:-} && echo "out/modern/$2/$3.png" ;;
side)
	# ours on the left, the reference on the right, both scaled to the same height
	o=$REPO/out/modern/$2/$3.png; r=$REPO/out/reference/catalina/$4
	convert "$o" -resize x768 /tmp/g4mod-o.png && convert "$r" -resize x768 /tmp/g4mod-r.png &&
	montage /tmp/g4mod-o.png /tmp/g4mod-r.png -tile 2x1 -geometry +8+8 -background '#808080' $REPO/out/modern/$2/$3-vs.png &&
	echo "out/modern/$2/$3-vs.png" ;;
x)
	shift; "$@" ;;
stop)
	if [ -n "${2:-}" ]; then pkill -f "^$T/src/$(prog $2)"; else pkill -f "^$T/src/"; fi; echo stopped ;;
log)
	cat $T/$2.log ;;
*)
	sed -n '3,15p' "$0" ;;
esac
