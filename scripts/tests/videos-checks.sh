#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Videos' checks and screenshots, on the tests' headless screen (scripts/tests/videos-app.sh)
# with sample videos made by ffmpeg: the self-test; the thumbnail helper (and its cache
# entries, named and labelled as Files' and Photos'); the library; playing each sample
# (MPEG-2 as a DVD's, H.264, MPEG-4 Part 2 as our screen recordings, Matroska, and a voice
# memo's Opus); the keys; where you stopped, kept and resumed; Continue Watching; New Screen
# Recording; and nothing running while paused.
#   scripts/tests/videos-checks.sh            (Automatic: XVideo, here mpv's X11 output: Xvfb has no XVideo ports)
#   G4_VIDEOS_RENDER=sw scripts/tests/videos-checks.sh   (the software renderer; the screenshots are this way)
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/videos-app.sh
T=/tmp/g4videos
H=$T/home
pass=0
fail=0
check() { if eval "$2"; then echo "PASS  $1"; pass=$((pass + 1)); else echo "FAIL  $1"; fail=$((fail + 1)); fi; }
key() { $S x xdotool key "$@"; sleep .8; }
hover() { $S x xdotool mousemove 500 400; sleep .3; $S x xdotool mousemove 512 412; sleep .5; }
pos_of() { python3 -c "
import configparser,sys
c=configparser.ConfigParser(interpolation=None); c.read('$H/.local/share/g4linux/videos/library.ini')
for s in c.sections():
    if c[s].get('path','').endswith(sys.argv[1]): print(c[s].get('position','0')); break
else: print(0)" "$1"; }
gone() {        # the last one quite closed (else the next would be handed to it, not start)
	for i in $(seq 1 40); do pgrep -f "$T/build/videos/g4-videos" > /dev/null || return 0; sleep .25; done
	pkill -f "$T/build/videos/g4-videos"; sleep .5
}
play() {        # FILE [SECONDS]: opens it, lets it play
	gone
	setsid $S videos "$1" > $T/play.log 2>&1 < /dev/null &
	sleep "${2:-3}"
}
WIN="0 0 1024 768"

$S build | head -1
$S data > /dev/null
$S start > /dev/null
export G4_VIDEOS_TEST=1 G4_VIDEOS_TIMING=1

out=$($S videos --self-test)
check "the self-test: $(echo "$out" | tail -1)" 'echo "$out" | grep -q " 0 failed"'

# The thumbnail helper.
mkdir -p $T/scratch
info=$($S videos --thumbnail "$H/Videos/DVD Concert.mpg" $T/scratch/dvd.png 256; echo "exit=$?")
check "--thumbnail: a frame of the DVD's MPEG-2, and its length and size ($(echo $info | tr '\n' ' '))" \
	'echo "$info" | grep -q "^40.0[0-9]* 720 480 0" && echo "$info" | grep -q "exit=0" && [ -s $T/scratch/dvd.png ]'
check "...labelled as the shared cache's thumbnails are (Thumb::URI, Thumb::MTime)" 'python3 -c "
from PIL import Image; import sys
im=Image.open(\"$T/scratch/dvd.png\"); t=im.text
sys.exit(0 if t.get(\"Thumb::URI\",\"\").startswith(\"file:///\") and t.get(\"Thumb::MTime\") and im.size[0]==256 else 1)"'
info=$($S videos --thumbnail "$H/Music/Voice Memos/Memo 1.opus" $T/scratch/memo.png 256; echo "exit=$?")
check "...a voice memo: sound only, no picture ($(echo $info | tr '\n' ' '))" 'echo "$info" | grep -q " 0 0 1" && echo "$info" | grep -q "exit=2"'

# The library: thumbnails for every video, made one at a time.
setsid $S videos > $T/lib.log 2>&1 < /dev/null &
for i in $(seq 1 30); do
	[ "$(ls $H/.cache/thumbnails/large 2> /dev/null | wc -l)" -ge 5 ] && break
	sleep 1
done
sleep 1
n=$(ls $H/.cache/thumbnails/large 2> /dev/null | wc -l)
check "the library makes each video's thumbnail ($n of 5), in the shared cache" '[ "$n" -ge 5 ]'
check "...and knows each one's length" '[ "$(grep -c "^duration=" $H/.local/share/g4linux/videos/library.ini)" -ge 5 ]'
key ctrl+w

# The DVD's picture: plays, pauses, seeks; where you stopped is kept.
F="$H/Videos/DVD Concert.mpg"
play "$F" 4
check "the DVD's MPEG-2 opens and plays ($(grep -a -o 'drawn by [A-Za-z0-9 ]*' $T/play.log | tail -1))" 'grep -aq "DVD Concert: playing" $T/play.log'
hover
[ "${G4_VIDEOS_RENDER:-}" = sw ] && $S shot videos-player > /dev/null
WID=$($S x xdotool search --name "^DVD Concert$" | head -1)
bypass() { [ -n "$WID" ] && timeout 5 $S x xprop -id "$WID" _NET_WM_BYPASS_COMPOSITOR; }
check "playing, it asks the compositor to stand aside (_NET_WM_BYPASS_COMPOSITOR = 1)" 'bypass | grep -q "= 1"'
key space
check "...and paused, asks it back" 'bypass | grep -q "not found\|no such"'
at=$(grep -a "paused at" $T/play.log | tail -1 | sed 's/.*paused at \([0-9.]*\).*/\1/')
check "Space pauses it (at ${at:-?} s)" '[ -n "$at" ]'
key shift+Right
key Down
check "Down: the volume down by 5" 'grep -aq "volume 95" $T/play.log'
state() { [ -n "$WID" ] && timeout 5 $S x xprop -id "$WID" _NET_WM_STATE; }
key f
sleep 1
check "F: full screen" 'state | grep -q FULLSCREEN'
key f
sleep 1
check "...and F again: back" 'state | grep -q "_NET_WM_STATE" && ! state | grep -q FULLSCREEN'
# Paused: does anything run?
P=$(pgrep -f "$T/build/videos/g4-videos" | head -1)
sleep 4
read -r u1 s1 < <(awk '{print $14, $15}' /proc/$P/stat)
c1=$(awk '/^voluntary_ctxt_switches/ {n += $2} END {print n}' /proc/$P/task/*/status)
sleep 20
read -r u2 s2 < <(awk '{print $14, $15}' /proc/$P/stat)
c2=$(awk '/^voluntary_ctxt_switches/ {n += $2} END {print n}' /proc/$P/task/*/status)
check "paused for 20 s: no processor ($(((u2 + s2) - (u1 + s1))) ticks), wake-ups $((c2 - c1)) (all threads, mpv's too)" \
	'[ $(((u2 + s2) - (u1 + s1))) -le 1 ] && [ $((c2 - c1)) -le 20 ]'
key ctrl+w
sleep 1
p=$(pos_of "DVD Concert.mpg")
check "closing keeps where you stopped (${p} s: paused at ${at}, then 15 on)" 'python3 -c "import sys; sys.exit(0 if abs(float(\"$p\") - float(\"${at:-0}\") - 15) < 1.5 else 1)"'
play "$F" 3
from=$(grep -a "DVD Concert: open" $T/play.log | tail -1 | sed 's/.*from \([0-9.]*\).*/\1/')
check "opened again, it carries on from there (from ${from})" 'python3 -c "import sys; sys.exit(0 if abs(float(\"${from:-0}\") - float(\"$p\")) < 1.5 else 1)"'
# New Screen Recording, from the player's menu (Open File, Open Location, Open Folder, Show
# Library, New Screen Recording).
rm -f $T/opened
$S x xdotool mousemove 500 300 click 3
sleep .8
key Down Down Down Down Down Return
check "New Screen Recording asks the shell for its toolbar, set to record (g4-shell --open record)" 'grep -q "^g4-shell --open record" $T/opened'
key ctrl+w
grep -a "frames \(drawn\|played\)" $T/play.log | sed 's/^/      /'

# The others: each plays (frames drawn), the memo as sound alone.
for f in "Videos/Holiday in Nelson.mp4" "Videos/Old Camcorder.avi" "Videos/Family/Wedding Highlights.mkv" \
	 "Desktop/Screen Recording 2026-12-15 at 19.42.10.mp4"; do
	play "$H/$f" 3
	key ctrl+w
	sleep .5
	codec=$(grep -a "frames \(drawn\|played\)" $T/play.log | sed 's/.*: [^,]*, \(.*\) [0-9]*x[0-9]* at.*/\1/' | head -1)
	frames=$(grep -a "frames \(drawn\|played\)" $T/play.log | sed 's/.*: \([0-9]*\) frames \(drawn\|played\).*/\1/')
	check "$(basename "$f") plays ($codec: ${frames:-0} frames in 3 s)" '[ "${frames:-0}" -gt 20 ]'
done
if [ -d $T/DVD/MY_CONCERT/VIDEO_TS ]; then
	play $T/DVD/MY_CONCERT 4
	key ctrl+w
	sleep .5
	check "a DVD (a disc's VIDEO_TS folder) plays, through mpv's DVD reader ($(grep -a -o 'MY CONCERT: open, [0-9x]*' $T/play.log | tail -1))" \
		'grep -aq "MY CONCERT: open, 720x" $T/play.log && grep -aq "MY CONCERT: playing" $T/play.log'
fi
play "$H/Music/Voice Memos/Memo 1.opus" 3
check "a voice memo (Opus) plays as sound alone" 'grep -aq "Memo 1: open, 0x0 (sound only)" $T/play.log && grep -aq "Memo 1: playing" $T/play.log'
hover
[ "${G4_VIDEOS_RENDER:-}" = sw ] && $S shot videos-sound > /dev/null
key ctrl+w

# Choosing: two languages, subtitles and chapters (a Matroska film).
play "$H/Videos/Lake Weekend.mkv" 3
check "a film's choices: 2 sound, 1 subtitles, 3 chapters" 'grep -aq "to choose from: 2 sound, 1 subtitles, 3 chapters" $T/play.log'
check "...in words (English, French)" 'grep -aq "sound: English" $T/play.log && grep -aq "sound: French" $T/play.log'
# (the menu: Open File, Open Location, Open Folder, Show Library, New Screen Recording, Movie Inspector; Sound: English, French)
$S x xdotool mousemove 400 300 click 3
sleep .8
key Down Down Down Down Down Down Down Down Return
sleep 1
check "choosing French from the menu switches the sound to it" 'grep -aq "sound 2," $T/play.log'
hover
key Page_Down
sleep 1
check "Page Down: the next chapter" 'grep -aq "chapter 2," $T/play.log'
hover
[ "${G4_VIDEOS_RENDER:-}" = sw ] && $S shot videos-chapters > /dev/null
key ctrl+w

# A playlist, and a folder through.
play "$H/Videos/Evening.m3u" 3
check "an .m3u: its three, one after another" 'grep -aq "3 in the playlist" $T/play.log'
hover
key Page_Down
sleep 2
check "...Page Down: the next of them" 'grep -aq "playlist item 2" $T/play.log'
key ctrl+w
play "$H/Videos" 3
n=$(grep -a -o "[0-9]* in the playlist" $T/play.log | head -1)
check "a folder: every video in it, one after another ($n)" '[ "${n%% *}" -ge 4 ]'
key ctrl+w

# An address: a video, and sound alone (a station's stand-in), from a server on this machine.
(cd $H && setsid python3 -m http.server 8799 --bind 127.0.0.1 > /dev/null 2>&1 < /dev/null &)
sleep 1
# (an MPEG stream: Python's little server can't serve parts of a file, which an MP4 with its
# index at the end needs)
play "http://127.0.0.1:8799/Videos/DVD%20Concert.mpg" 5
check "Open Location: a video from an address plays" 'grep -aq "open, 720x480" $T/play.log && grep -aq ": playing at" $T/play.log'
key ctrl+w
play "http://127.0.0.1:8799/Music/Voice%20Memos/Memo%201.opus" 3
check "...and sound alone, as a radio station's" 'grep -aq "(sound only)" $T/play.log && grep -aq ": playing at" $T/play.log'
key ctrl+w
pkill -f "http.server 8799"

# A DVD in the drive, not mounted (a disc's image stands in for the drive).
if [ -f $T/DVD/concert.iso ]; then
	d=$(G4_VIDEOS_DRIVES=$T/DVD/concert.iso $S videos --discs)
	check "a DVD in the drive, not mounted, is found ($(echo $d))" 'echo "$d" | grep -q "DVD.MY_CONCERT"'
	play $T/DVD/concert.iso 5
	check "...and plays (its title, through mpv's DVD reader)" 'grep -aq "to choose from: .* 1 titles" $T/play.log && grep -aq ": playing at" $T/play.log'
	key ctrl+w
	export G4_VIDEOS_DRIVES=$T/DVD/concert.iso
fi

# The library again: Continue Watching has the DVD, part-way.
for theme in G4 Adwaita-dark; do
	export G4VIDEOS_THEME=$theme
	suffix=$([ $theme = G4 ] && echo "" || echo "-dark")
	setsid $S videos > $T/lib.log 2>&1 < /dev/null &
	sleep 3
	$S x xdotool search --name "^Videos$" > /dev/null && $S x xdotool mousemove 980 740
	$S shot videos-watch-now$suffix 70 46 884 628 > /dev/null
	key ctrl+2
	sleep 1
	$S shot videos-library$suffix 70 46 884 628 > /dev/null
	key ctrl+w
	sleep 1
done
check "Continue Watching shows what's part-watched (screenshot: out/catalina-apps/videos-watch-now.png)" '[ -s $REPO/out/catalina-apps/videos-watch-now.png ]'
$S stop > /dev/null
echo "$pass passed, $fail failed"
