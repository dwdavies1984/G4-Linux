#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Videos (apps/videos) on a headless screen in the forge VM (x86-64): Xvfb :87, g4-wm, the
# build root's theme, icons and Inter, a session bus of its own, a scratch home in
# /tmp/g4videos with sample videos made by ffmpeg, no sound (mpv's null output), and a
# stand-in g4-shell that notes what it was asked.
#   scripts/tests/videos-app.sh build            compile g4-videos, vmshot, g4-wm
#   scripts/tests/videos-app.sh data             a fresh home with the sample videos
#   scripts/tests/videos-app.sh start            Xvfb, the bus, g4-wm (once)
#   scripts/tests/videos-app.sh videos ARGS...   run g4-videos ARGS with the test's environment
#   scripts/tests/videos-app.sh shot NAME [X Y W H]   screenshot -> out/catalina-apps/NAME.png
#   scripts/tests/videos-app.sh x CMD...         run a command with the test's environment
#   scripts/tests/videos-app.sh stop | wipe
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
T=/tmp/g4videos
B=$T/build
H=$T/home
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/catalina-apps
DPY=${G4VIDEOS_DISPLAY:-:87}
mkdir -p $T/runtime $H $OUT && chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$H XDG_CONFIG_HOME=$H/.config XDG_DATA_HOME=$H/.local/share XDG_CACHE_HOME=$H/.cache
export XDG_STATE_HOME=$H/.local/state XDG_RUNTIME_DIR=$T/runtime
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=en_NZ.UTF-8 LC_ALL=en_NZ.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0
export TZ=Pacific/Auckland PATH=$B/bin:$PATH G4_VIDEOS_AO=${G4_VIDEOS_AO:-null}
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
gtk_settings() {
	mkdir -p $H/.config/gtk-3.0
	printf '[Settings]\ngtk-theme-name = %s\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' \
		"${G4VIDEOS_THEME:-G4}" > $H/.config/gtk-3.0/settings.ini
	printf 'XDG_VIDEOS_DIR="$HOME/Videos"\nXDG_DESKTOP_DIR="$HOME/Desktop"\nXDG_MUSIC_DIR="$HOME/Music"\n' > $H/.config/user-dirs.dirs
}
bus() {
	if [ -f $T/bus ] && kill -0 "$(cat $T/bus.pid 2>/dev/null)" 2>/dev/null; then
		export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"; return
	fi
	dbus-daemon --session --fork --print-address=3 --print-pid=4 3>$T/bus 4>$T/bus.pid
	export DBUS_SESSION_BUS_ADDRESS="$(cat $T/bus)"
}
# ffmpeg ARGS... -> one sample (quietly)
make_one() { ffmpeg -nostdin -hide_banner -loglevel error -y "$@"; }
case "${1:-}" in
build)
	rm -rf $B && mkdir -p $B/bin && cp -a $REPO/apps/videos $B/
	(cd $B/videos && make -j8 > build.log 2>&1; echo "videos: make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"; grep -E 'warning|error' build.log | head)
	ln -sf $B/videos/g4-videos $B/bin/g4-videos
	printf '#!/bin/sh\necho "g4-shell $*" >> %s/opened\n' "$T" > $B/bin/g4-shell; chmod 755 $B/bin/g4-shell
	gcc -O1 -o $B/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s clean && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -3)
	ls -la $B/videos/g4-videos | awk '{print $5, $9}' ;;
data)
	"$0" stop > /dev/null 2>&1
	rm -rf $H $T/DVD && mkdir -p "$H/Videos/Family" "$H/Desktop" "$H/Music/Voice Memos" && gtk_settings
	V=$H/Videos
	# A DVD's worth of picture: MPEG-2, NTSC 720x480, interlaced, at a DVD's rate (grain
	# keeps the bitrate honest).
	make_one -f lavfi -i "testsrc2=size=720x480:rate=30000/1001,noise=alls=10:allf=t" -f lavfi -i "sine=f=330:sample_rate=48000" \
		-t 40 -target ntsc-dvd -flags +ilme+ildct -top 1 -b:v 6000k "$V/DVD Concert.mpg"
	make_one -f lavfi -i "mandelbrot=size=640x360:rate=25" -f lavfi -i "sine=f=440:sample_rate=44100" -t 60 \
		-c:v libx264 -profile:v baseline -level 3.0 -pix_fmt yuv420p -b:v 900k -c:a aac -b:a 96k "$V/Holiday in Nelson.mp4"
	make_one -f lavfi -i "smptebars=size=640x480:rate=25,noise=alls=6:allf=t" -f lavfi -i "sine=f=220:sample_rate=44100" -t 20 \
		-c:v mpeg4 -vtag XVID -q:v 4 -c:a libmp3lame -b:a 128k "$V/Old Camcorder.avi"
	make_one -f lavfi -i "cellauto=size=1280x720:rate=25:rule=110,format=yuv420p" -f lavfi -i "sine=f=550:sample_rate=48000" -t 20 \
		-c:v libx264 -profile:v main -pix_fmt yuv420p -b:v 1500k -c:a aac "$V/Family/Wedding Highlights.mkv"
	# A screen recording, as g4-shell makes them: MPEG-4 Part 2, quality 5, no B-frames.
	make_one -f lavfi -i "testsrc=size=1024x768:rate=15" -f lavfi -i "anoisesrc=d=15:c=pink:a=0.05" -t 15 \
		-c:v mpeg4 -q:v 5 -bf 0 -pix_fmt yuv420p -c:a aac -b:a 64k -ac 1 "$H/Desktop/Screen Recording 2026-12-15 at 19.42.10.mp4"
	# A voice memo: Opus, sound only.
	make_one -f lavfi -i "anoisesrc=d=18:c=brown:a=0.3,lowpass=f=900" -c:a libopus -b:a 32k "$H/Music/Voice Memos/Memo 1.opus"
	# A DVD, authored from the MPEG-2 (VIDEO_TS, as on a disc), where dvdauthor is installed.
	if command -v dvdauthor > /dev/null; then
		export VIDEO_FORMAT=NTSC; mkdir -p "$T/DVD"
		dvdauthor -o "$T/DVD/MY_CONCERT" -t "$V/DVD Concert.mpg" > /dev/null 2>&1 && dvdauthor -o "$T/DVD/MY_CONCERT" -T > /dev/null 2>&1
		# ...and as a disc's image, for the drive's stand-in (G4_VIDEOS_DRIVES).
		command -v genisoimage > /dev/null && genisoimage -quiet -dvd-video -V MY_CONCERT -o "$T/DVD/concert.iso" "$T/DVD/MY_CONCERT" 2> /dev/null
	fi
	# Two languages, subtitles and chapters (Matroska), as a film's.
	printf '1\n00:00:01,000 --> 00:00:06,000\nKia ora, welcome.\n\n2\n00:00:07,000 --> 00:00:12,000\nThis is a test of subtitles.\n' > $T/subs.srt
	printf ';FFMETADATA1\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=0\nEND=8000\ntitle=Arrival\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=8000\nEND=16000\ntitle=The Lake\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=16000\nEND=24000\ntitle=Home Again\n' > $T/chapters.txt
	make_one -f lavfi -i "testsrc2=size=640x360:rate=25" -f lavfi -i "sine=f=300:sample_rate=48000" -f lavfi -i "sine=f=600:sample_rate=48000" \
		-i $T/subs.srt -i $T/chapters.txt -map 0:v -map 1:a -map 2:a -map 3:s -map_metadata 4 -map_chapters 4 -t 24 \
		-c:v libx264 -pix_fmt yuv420p -c:a aac -c:s srt -metadata:s:a:0 language=eng -metadata:s:a:1 language=fre \
		-metadata:s:s:0 language=eng "$V/Lake Weekend.mkv"
	# A playlist of three, by their names beside it.
	printf '#EXTM3U\nOld Camcorder.avi\nHoliday in Nelson.mp4\nDVD Concert.mpg\n' > "$V/Evening.m3u"
	touch -d "-3 days" "$V/Old Camcorder.avi"; touch -d "-9 days" "$V/Family/Wedding Highlights.mkv"; touch -d "-90 days" "$V/Holiday in Nelson.mp4"
	find $H/Videos $H/Desktop $H/Music $T/DVD -type f -printf '%s\t%P\n' 2> /dev/null | sort -k2 ;;
start)
	gtk_settings
	if ! xdpyinfo > /dev/null 2>&1; then
		setsid Xvfb $DPY -screen 0 1024x768x24 -nolisten tcp +extension RANDR +extension XVideo > $T/xvfb.log 2>&1 < /dev/null &
		sleep 2
	fi
	bus
	if ! xprop -root _NET_SUPPORTING_WM_CHECK 2> /dev/null | grep -q 'window id'; then
		setsid $T/wm/g4-wm > $T/wm.log 2>&1 < /dev/null &
		sleep 1
	fi
	echo started ;;
videos)
	shift; bus; gtk_settings; exec $B/videos/g4-videos "$@" ;;
shot)
	$B/vmshot $OUT/$2.png ${3:-} ${4:-} ${5:-} ${6:-} && echo "out/catalina-apps/$2.png" ;;
x)
	shift; bus; "$@" ;;
stop)
	pkill -f "$B/videos/g4-videos"; pkill -f "$T/wm/g4-wm"; pkill -f "Xvfb $DPY"
	[ -f $T/bus.pid ] && kill "$(cat $T/bus.pid)" 2> /dev/null; rm -f $T/bus $T/bus.pid
	echo stopped ;;
wipe)
	"$0" stop > /dev/null 2>&1
	rm -rf $T
	echo wiped ;;
*)
	sed -n '3,16p' "$0" ;;
esac
