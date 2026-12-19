#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# g4-wm's tests, headless in the forge VM (x86_64): Xvfb on :88, G4 Linux's GTK theme,
# icons and Inter font from the build root, and a scratch home in ~/work/g4wm/home (G4WM_TMP: elsewhere;
# not /tmp, which is the VM's memory).
#   bin/forge run apps/wm/tests/run.sh build        compile g4-wm and the GTK test program
#   bin/forge run apps/wm/tests/run.sh all          everything: build, then each test (a fresh X each)
#   bin/forge run apps/wm/tests/run.sh test [NAME]  the tests (or those whose names contain NAME)
#   bin/forge run apps/wm/tests/run.sh memcheck     a plain build's memory over 2000 windows
#   bin/forge run apps/wm/tests/run.sh perf [REF]   memory and idle wake-ups (the tree's, or a commit's)
#   bin/forge run apps/wm/tests/run.sh ppc [NAME]   the tests against the G4's own (PowerPC) build
#   bin/forge run apps/wm/tests/run.sh comp         with g4-compositor (a copy, on llvmpipe)
#   bin/forge run apps/wm/tests/run.sh shell [--comp] with the real menu bar and Dock (a copy)
#   bin/forge run apps/wm/tests/run.sh start        Xvfb and g4-wm, to try things by hand
#   bin/forge run apps/wm/tests/run.sh shot NAME    screenshot -> out/g4-wm/NAME.png
#   bin/forge run apps/wm/tests/run.sh x CMD...     run a command on the display
#   bin/forge run apps/wm/tests/run.sh stop | log
set -u
# (A session bus of the tests' own: GTK programs ask the desktop portal as they start, and
# the VM's own session's portal, with no display to start on, kept each waiting 25 s.)
if [ -z "${G4WM_OWN_BUS:-}" ] && command -v dbus-run-session >/dev/null 2>&1; then
	case "${1:-}" in
	test|all|ppc|comp|shell|perf|memcheck) G4WM_OWN_BUS=1 exec dbus-run-session -- sh "$0" "$@" ;;
	esac
fi
REPO=$(cd "$(dirname "$0")/../../.." && pwd)
T=${G4WM_TMP:-$HOME/work/g4wm}
BR=/home/dylandavies.linux/work/buildroot-ppc
mkdir -p $T/home $T/config/gtk-3.0 $T/runtime $REPO/out/g4-wm
chmod 700 $T/runtime
export DISPLAY=:88 HOME=$T/home XDG_CONFIG_HOME=$T/config XDG_RUNTIME_DIR=$T/runtime XDG_CACHE_HOME=$T/home/.cache
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=C.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0 PYTHONDONTWRITEBYTECODE=1
export XCURSOR_PATH=$BR/usr/share/icons XCURSOR_THEME=macOS
export ASAN_OPTIONS=detect_leaks=${LEAKS:-0}:fast_unwind_on_malloc=0:abort_on_error=0:log_path=$T/asan UBSAN_OPTIONS=print_stacktrace=1:log_path=$T/ubsan
export G4WM_OUT=$REPO/out/g4-wm G4WM_BIN=$T/g4-wm G4WM_GTKTEST=$T/gtktest G4WM_TMP=$T
export G4_ROOT=$BR          # (g4-wm's dock.conf, icons and Applications: the build root's)
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-decoration-layout = close,minimize,maximize:\ngtk-enable-animations = false\n' > $T/config/gtk-3.0/settings.ini

# Xvfb and g4-wm started here by hand: each in a process group of its own, its pid (its group) kept in
# $T/xvfb.pid and $T/wm.pid, and stopped only through that (scripts/tests/own-procs.sh), never by name: the
# forge VM is shared. (wmtest.py keeps its Xvfb's pid in the same file, so either finds the other's.)
. "$REPO/scripts/tests/own-procs.sh"
# (a pid kept from an earlier start: stopped only while it's still the program started then, as pids come round again)
saved_stop() {
	p=$(cat $T/$1.pid 2>/dev/null)
	[ -n "$p" ] && [ "$(cat /proc/$p/cmdline 2>/dev/null | tr '\0' '\n' | head -n 1)" = "$2" ] && group_stop "$p"
	rm -f $T/$1.pid
}
xstart() {
	saved_stop xvfb Xvfb
	o=$(cat /tmp/.X88-lock 2>/dev/null | tr -dc 0-9)
	if [ -n "$o" ] && [ -d /proc/$o ]; then
		echo "display :88 is in use by another program (pid $o): not ours to stop"; exit 1
	fi
	rm -f /tmp/.X88-lock /tmp/.X11-unix/X88
	setsid Xvfb :88 -screen 0 1024x768x24 -nolisten tcp +extension Composite > $T/xvfb.log 2>&1 < /dev/null &
	echo $! > $T/xvfb.pid
	for i in 1 2 3 4 5 6 7 8 9 10; do xdpyinfo >/dev/null 2>&1 && break; sleep .3; done
	xsetroot -solid '#3a5f8a' 2>/dev/null
}
wmstart() {
	saved_stop wm $T/g4-wm
	setsid $T/g4-wm --debug "$@" > $T/wm.log 2>&1 < /dev/null &
	echo $! > $T/wm.pid
	sleep .6
	kill -0 "$(cat $T/wm.pid)" 2>/dev/null && echo "g4-wm started" || { echo "g4-wm died"; cat $T/wm.log; }
}
case "${1:-}" in
build)
	sh "$REPO/apps/wm/tests/build-vm.sh" ;;
start)
	shift; xstart; wmstart "$@" ;;
stop)
	saved_stop wm $T/g4-wm; saved_stop xvfb Xvfb; echo stopped ;;
test)
	shift; python3 "$REPO/apps/wm/tests/wmtest.py" "$@" ;;
all)
	sh "$REPO/apps/wm/tests/build-vm.sh" || exit 1
	python3 "$REPO/apps/wm/tests/wmtest.py" ;;
ppc)
	# The G4's build (big-endian, through qemu-user) against the same tests.
	shift
	sudo mkdir -p $BR/tmp/g4wm-ppc/.cache && sudo chmod -R 777 $BR/tmp/g4wm-ppc
	G4WM_BIN="$REPO/apps/wm/tests/ppc-wm.sh" G4WM_XTCP=1 G4WM_SLOW=4 G4WM_CACHE=$BR/tmp/g4wm-ppc/.cache \
		python3 "$REPO/apps/wm/tests/wmtest.py" "$@" ;;
comp)
	# With g4-compositor: a copy of shell/g4-compositor.c built here and allowed llvmpipe
	# (Xvfb has no GPU); or COMP_SRC=file for a changed copy (its _G4_FRAME reading).
	mkdir -p $T/comp
	sed 's|if (strstr(renderer, "softpipe") \|\| strstr(renderer, "llvmpipe")) {|if (0) {|' "${COMP_SRC:-$REPO/shell/g4-compositor.c}" > $T/comp/g4-compositor.c
	gcc -O2 -std=gnu11 -o $T/comp/g4-compositor $T/comp/g4-compositor.c $(pkg-config --cflags --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm || exit 1
	python3 "$REPO/apps/wm/tests/comptest.py" ;;
shell)
	# With the real menu bar and Dock: a copy of shell/g4-shell.c built here, reading
	# G4 Linux's data from the build root. (shell --comp: with the compositor too.)
	shift
	mkdir -p $T/shell
	cp "$REPO"/shell/*.h $T/shell/
	sed "s|#define DATA \"/usr/share/g4linux\"|#define DATA \"$BR/usr/share/g4linux\"|" "$REPO/shell/g4-shell.c" > $T/shell/g4-shell.c
	gcc -O1 -std=gnu11 -w -o $T/shell/g4-shell $T/shell/g4-shell.c $(pkg-config --cflags --libs gtk+-3.0 alsa x11 xcomposite xext xrandr) -lm || exit 1
	python3 "$REPO/apps/wm/tests/shelltest.py" "$@" ;;
memcheck)
	# A plain build, as shipped (-O2, no sanitizers): does its memory stay put?
	(cd $T/build && make -s clean && make -s CFLAGS="-O2" && cp g4-wm $T/g4-wm-plain && make -s clean)
	G4WM_BIN=$T/g4-wm-plain python3 "$REPO/apps/wm/tests/memcheck.py" ;;
perf)
	# Memory and idle wake-ups of a plain build (-O2, as shipped): of the tree, or of a
	# commit (run.sh perf fc67562), for before and after.
	rm -rf $T/perf && mkdir -p $T/perf
	if [ -n "${2:-}" ]; then
		git -C "$REPO" archive "$2" apps/wm | tar -x -C $T/perf --strip-components=2
	else
		cp "$REPO"/apps/wm/*.c "$REPO"/apps/wm/*.h "$REPO"/apps/wm/Makefile $T/perf/
	fi
	(cd $T/perf && make -s CFLAGS="-O2" 2>&1 | grep -E "warning|error") ; [ -x $T/perf/g4-wm ] || exit 1
	G4WM_BIN=$T/perf/g4-wm python3 "$REPO/apps/wm/tests/perf.py" ${3:-60} ;;
shot)
	import -window root "$REPO/out/g4-wm/$2.png" && echo "out/g4-wm/$2.png" ;;
x)
	shift; "$@" ;;
log)
	tail -n "${2:-60}" $T/wm.log ;;
*)
	sed -n '3,13p' "$0" ;;
esac
