#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Photos' speed with a 5,000-photo library, in the forge VM: natively (x86-64), and the
# PowerPC build under qemu-ppc (user mode) for a G4's proportions. (qemu isn't a G4: its
# numbers say how the work divides, not a G4's own; the real ones need a G4.)
#   - indexing: the first time (the disk's cache emptied first), and again (nothing new)
#   - thumbnails: made from the photo, read back from the cache, and a tile from that
#   - opening, indexed: how soon the grid is drawn
#   - scrolling All Photos quickly with nothing in the thumbnail cache: frame times
#   scripts/tests/photos-perf.sh [PPC-BINARY]   (from the build root: overlay/.shchk/ppc/photos/g4-photos)
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/photos-app.sh
T=/tmp/g4photos
H=$HOME/g4photos-test
BR=$HOME/work/buildroot-ppc
PPC=${1:-$REPO/overlay/.shchk/ppc/photos/g4-photos}
export G4_PHOTOS_TIMING=1 G4_PHOTOS_CARDS=$H/card/EOS_DIGITAL

$S build | head -1
n=$(python3 -c "import sqlite3; print(sqlite3.connect('$H/.local/share/g4linux/photos/library.db').execute('SELECT COUNT(*) FROM photos').fetchone()[0])" 2> /dev/null || echo 0)
if [ "$n" -lt 5000 ]; then
	$S data 4900 100 | tail -1
fi
du -sh $H/Pictures | sed 's/^/library on disk: /'
$S fresh > /dev/null

echo "== x86-64"
sync; sudo sh -c 'echo 3 > /proc/sys/vm/drop_caches' 2> /dev/null && echo "(disk cache emptied)"
$S photos --index 2>&1 | grep -a "indexed\|in the library"
$S photos --index 2>&1 | grep -a "indexed"
$S photos --thumbs-bench 200
$S start > /dev/null
for i in 1 2 3; do
	setsid $S photos > $T/open.log 2>&1 < /dev/null &
	sleep 3
	grep -a "drawn .* after" $T/open.log
	$S x xdotool key ctrl+q; sleep 1
done
scroll() {      # LOG
	rm -rf $H/.cache/thumbnails
	G4_PHOTOS_NO_BACKGROUND=1 setsid $S photos > $1 2>&1 < /dev/null &
	sleep ${2:-3}
	$S x xdotool mousemove 600 400
	$S x xdotool click --repeat 150 --delay 30 4
	$S shot photos-scrolling > /dev/null
	sleep ${3:-3}
	$S x xdotool key ctrl+q; sleep ${4:-2}
	grep -a "frames drawn" $1
	echo "   thumbnails made meanwhile: $(ls $H/.cache/thumbnails/normal 2> /dev/null | wc -l) normal, $(ls $H/.cache/thumbnails/large 2> /dev/null | wc -l) large"
}
echo "scrolling up 150 notches (14,400 pixels) in 4.5 s, the thumbnail cache empty:"
scroll $T/scroll.log
$S stop > /dev/null

if [ -x "$PPC" ]; then
	echo "== PowerPC (qemu-ppc, user mode)"
	export QEMU_CPU=7450 QEMU_LD_PREFIX=$BR
	run_ppc() { $S x env GDK_PIXBUF_MODULE_FILE=$BR/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache GIO_MODULE_DIR=$BR/usr/lib/gio/modules qemu-ppc $PPC "$@"; }
	$S fresh > /dev/null
	run_ppc --index 2>&1 | grep -a "indexed\|in the library"
	run_ppc --index 2>&1 | grep -a "indexed"
	run_ppc --thumbs-bench 60
	$S start > /dev/null
	for i in 1 2 3; do
		run_ppc > $T/open.log 2>&1 < /dev/null &
		sleep 15
		grep -a "drawn .* after" $T/open.log
		$S x xdotool key ctrl+q; sleep 3
		pkill -f "qemu-ppc $PPC"; sleep 1
	done
	echo "scrolling (as above), the PowerPC build:"
	rm -rf $H/.cache/thumbnails
	G4_PHOTOS_NO_BACKGROUND=1 run_ppc > $T/scroll-ppc.log 2>&1 < /dev/null &
	sleep 15
	$S x xdotool mousemove 600 400
	$S x xdotool click --repeat 150 --delay 30 4
	sleep 5
	$S x xdotool key ctrl+q; sleep 5
	pkill -f "qemu-ppc $PPC"
	grep -a "frames drawn" $T/scroll-ppc.log
	echo "   thumbnails made meanwhile: $(ls $H/.cache/thumbnails/normal 2> /dev/null | wc -l)"
	$S stop > /dev/null
fi
