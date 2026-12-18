#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# G4 Linux 27's screenshots and recording, Search and folders in the Dock (g4-shell's
# capture.h, search.h, stacks.h), natively in the forge VM (x86-64): Xvfb :83 at the
# 12-inch's 1024x768, g4-wm, g4-shell built here against the build root's data (icons,
# wallpapers, theme, Inter), a scratch home in /tmp/u27/home with things to find.
#   scripts/tests/shell-u27.sh build          compile g4-shell (and g4-wm, g4-compositor) here
#   scripts/tests/shell-u27.sh home           make the scratch home (Desktop, Downloads...)
#   scripts/tests/shell-u27.sh start [fx]     Xvfb, g4-wm, g4-shell (fx: and g4-compositor)
#   scripts/tests/shell-u27.sh shot NAME      screenshot -> out/shell-u27/NAME.png
#   scripts/tests/shell-u27.sh x CMD...       run a command (xdotool...) on that screen
#   scripts/tests/shell-u27.sh stop | log
# Run in the VM: bin/forge run scripts/tests/shell-u27.sh build
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/u27
B=${U27_B:-$T/shell}
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/shell-u27
DPY=${U27_DISPLAY:-:83}
mkdir -p $T/config/gtk-3.0 $T/runtime $OUT
chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_RUNTIME_DIR=$T/runtime XDG_CACHE_HOME=$T/home/.cache
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=en_NZ.UTF-8 NO_AT_BRIDGE=1 GTK_THEME=G4 TZ=Pacific/Auckland PATH=$T/bin:$PATH
export G4_SHELL_TEST=1
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF

case "${1:-}" in
build)
	# The data g4-shell reads from /usr/share/g4linux: the build root's, with this tree's
	# new shell files over it (dock.conf, the shutter).
	rm -rf $T/data && mkdir -p $T/data && cp -as $BR/usr/share/g4linux/. $T/data/ 2>/dev/null
	rm -f $T/data/shell/dock.conf && cp $REPO/shell/dock.conf $T/data/shell/dock.conf
	mkdir -p $T/data/sounds && cp $REPO/shell/shutter.wav $T/data/sounds/
	rm -rf $B && mkdir -p $B && cp -a $REPO/shell/. $B/ && cd $B || exit 1
	sed -i "s|^#define DATA \"/usr/share/g4linux\"|#define DATA \"$T/data\"|" g4-shell.c
	make g4-shell g4-compositor CFLAGS="-O2 -g" > build.log 2>&1
	echo "make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"
	grep -E 'warning|error' build.log | head -30
	mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s clean && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -5)
	# (If someone's half-way through changing g4-wm, the last committed one.)
	if [ ! -x $T/wm/g4-wm ]; then
		rm -rf $T/wm && mkdir -p $T/wm && git -C $REPO archive HEAD apps/wm | tar -x -C $T/wm --strip-components=2
		(cd $T/wm && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -5)
	fi
	gcc -O1 -o $T/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	# Stand-ins for the programs things open in: each notes how it was asked ($T/opened).
	mkdir -p $T/bin
	for p in g4-pictures g4-files g4-settings g4-run xdg-open g4-browser; do
		printf '#!/bin/sh\necho "%s $*" >> %s/opened\n' "$p" "$T" > $T/bin/$p; chmod 755 $T/bin/$p
	done
	# clipimg: what image the clipboard holds (its size), for Control's screenshots.
	printf '#include <gtk/gtk.h>\nint main(int c, char **v) { gtk_init(&c, &v); GdkPixbuf *p = gtk_clipboard_wait_for_image(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD)); if (p) printf("clipboard: %%dx%%d image\\n", gdk_pixbuf_get_width(p), gdk_pixbuf_get_height(p)); else printf("clipboard: no image\\n"); return 0; }\n' > $T/clipimg.c
	gcc -O1 -o $T/clipimg $T/clipimg.c $(pkg-config --cflags --libs gtk+-3.0)
	ls -la $B/g4-shell $B/g4-compositor $T/wm/g4-wm | awk '{print $5, $9}' ;;
home)
	rm -rf $T/home && mkdir -p $T/home/{Desktop,Documents/Work/Reports,Downloads,Pictures/Wallpapers,Music,.config/g4linux,.config/gtk-3.0,.hidden}
	touch $T/home/.config/g4linux/welcomed
	printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' > $T/home/.config/gtk-3.0/settings.ini
	cat > $T/home/.config/user-dirs.dirs <<'DIRS'
XDG_DESKTOP_DIR="$HOME/Desktop"
XDG_DOCUMENTS_DIR="$HOME/Documents"
XDG_DOWNLOAD_DIR="$HOME/Downloads"
XDG_PICTURES_DIR="$HOME/Pictures"
XDG_MUSIC_DIR="$HOME/Music"
DIRS
	# Downloads: pictures (the build root's wallpapers' small copies) and documents, dated.
	n=0
	for f in $(ls $BR/usr/share/g4linux/wallpapers/thumbs/*.jpg | head -8); do
		n=$((n + 1)); cp $f "$T/home/Downloads/$(basename $f .jpg | tr '_' '-').jpg"
		touch -d "-$((n * 3)) hours" "$T/home/Downloads/$(basename $f .jpg | tr '_' '-').jpg"
	done
	for f in "Tasman Itinerary.pdf" "PowerBook G4 Service Manual.pdf" "invoice-2026-12.odt" "g4linux-2026.12.4.iso.sha256" "notes.txt"; do
		echo "$f" > "$T/home/Downloads/$f"; n=$((n + 1)); touch -d "-$((n * 3)) hours" "$T/home/Downloads/$f"
	done
	for i in $(seq 1 22); do echo "draft $i" > "$T/home/Documents/Draft $i.txt"; touch -d "-$i days" "$T/home/Documents/Draft $i.txt"; done
	echo "budget" > "$T/home/Documents/Work/Budget 2027.ods"
	echo "report" > "$T/home/Documents/Work/Reports/Quarterly Report.odt"
	echo secret > "$T/home/.hidden/report-hidden.txt"
	cp $BR/usr/share/g4linux/wallpapers/thumbs/*.jpg $T/home/Pictures/Wallpapers/ 2>/dev/null
	echo "home in $T/home" ;;
start)
	shift
	if ! xdpyinfo >/dev/null 2>&1; then
		setsid Xvfb $DPY -screen 0 1024x768x24 -nolisten tcp +extension Composite +extension RANDR > $T/xvfb.log 2>&1 < /dev/null &
		sleep 2
	fi
	if ! xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q 'window id'; then
		setsid $T/wm/g4-wm > $T/wm.log 2>&1 < /dev/null &
		sleep 1
	fi
	if [ "${1:-}" = fx ] && ! pgrep -f "$B/g4-compositor" >/dev/null; then
		setsid $B/g4-compositor > $T/fx.log 2>&1 < /dev/null &
		sleep 2
	fi
	pkill -f "^$T/shell[^ ]*/g4-shell" 2>/dev/null; sleep .3     # (any of ours: one holds the keys)
	# (All of it redirected, so nothing keeps the caller's output open.)
	(cd $T/home && exec setsid dbus-run-session -- sh -c 'echo "$DBUS_SESSION_BUS_ADDRESS" > '$T'/bus; exec '$B'/g4-shell') > $T/shell.log 2>&1 < /dev/null &
	for _ in $(seq 1 40); do xdotool search --name '^dock$' >/dev/null 2>&1 && break; sleep .3; done
	sleep 2; pgrep -f "$B/g4-shell" > /dev/null && echo started || { echo died; cat $T/shell.log; } ;;
shot)
	$T/vmshot $OUT/$2.png ${3:-} ${4:-} ${5:-} ${6:-} && echo "out/shell-u27/$2.png" ;;
x)
	shift; "$@" ;;
stop)
	pkill -f "^$T/shell[^ ]*/g4-shell"; pkill -f "^$T/shell[^ ]*/g4-compositor"; pkill -f "^$T/wm/g4-wm"; pkill -f "^Xvfb $DPY "; echo stopped ;;
log)
	cat $T/shell.log ;;
*)
	sed -n '3,14p' "$0" ;;
esac
