#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Photos' screenshots -> out/catalina-apps/photos-*.png, Light and Dark: Years, Months,
# Days, All Photos, one photo with Info, an album, Favourites, Import from a card, the
# Imports, Recently Deleted, and the first index under way. Made-up photos.
#   scripts/tests/photos-screens.sh [COUNT]
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/photos-app.sh
T=/tmp/g4photos
H=$HOME/g4photos-test
COUNT=${1:-2000}
export G4_PHOTOS_CARDS=$H/card/EOS_DIGITAL G4_PHOTOS_TEST=1
WIN="31 33 962 668"   # (the window, as g4-wm places it)
key() { $S x xdotool key "$@"; sleep .8; }
click() { $S x xdotool mousemove "$1" "$2" click "${3:-1}"; sleep "${4:-1.2}"; }
sql() { python3 -c "import sqlite3,sys; c=sqlite3.connect('$H/.local/share/g4linux/photos/library.db'); c.executescript(sys.argv[1]); c.commit()" "$1"; }

$S build | head -1
$S data "$COUNT" 20 | tail -1
$S start > /dev/null
$S photos --index > /dev/null
# An album of favourites' sort, and some favourites.
sql "INSERT INTO albums(name, created) VALUES('Summer at the Bay', 0);
     INSERT INTO album_photos(album, photo, pos) SELECT 1, id, id FROM photos WHERE model = 'iPhone 12' AND gps = 1 ORDER BY taken DESC LIMIT 17;
     UPDATE photos SET fav = 1 WHERE id IN (SELECT id FROM photos WHERE model LIKE 'Canon%' ORDER BY taken DESC LIMIT 14);"

shots() {       # THEME SUFFIX
	export G4PHOTOS_THEME=$1
	$S stop > /dev/null; $S start > /dev/null
	setsid $S photos > $T/run.log 2>&1 < /dev/null &
	sleep 5
	names=(x years months days all)
	for v in 1 2 3 4; do
		key ctrl+$v
		sleep 2.5
		$S shot photos-${names[$v]}$2 $WIN > /dev/null
	done
	key Left
	key Return
	sleep 1.5
	key ctrl+i
	sleep 1
	$S shot photos-viewer$2 $WIN > /dev/null
	key Escape
	key Escape
	click 132 330 1 2.5
	$S shot photos-album$2 $WIN > /dev/null
	click 104 172 1 2.5
	$S shot photos-favourites$2 $WIN > /dev/null
	click 114 276 1 4
	$S shot photos-import$2 $WIN > /dev/null
	if [ -z "$2" ]; then
		# (once: an import, and three deleted)
		read -r BX BY < <(grep -a "import button" $T/run.log | tail -1 | sed 's/.* at \([0-9]*\),\([0-9]*\).*/\1 \2/')
		click "$BX" "$BY" 1 6
		click 94 147 1 2
		for i in 1 2 3; do key Right; key Delete; key alt+d; sleep .5; done
	fi
	click 96 197 1 2.5
	$S shot photos-imports$2 $WIN > /dev/null
	click 125 222 1 2.5
	$S shot photos-deleted$2 $WIN > /dev/null
	$S stop > /dev/null
}
shots G4 ""
shots Adwaita-dark -dark
# The first index, under way (slowed down to be seen), the window usable meanwhile.
export G4PHOTOS_THEME=G4
$S fresh > /dev/null
$S start > /dev/null
G4_PHOTOS_INDEX_DELAY_MS=4 setsid $S photos > $T/run.log 2>&1 < /dev/null &
sleep 5
$S shot photos-indexing $WIN > /dev/null
$S stop > /dev/null
ls $REPO/out/catalina-apps/photos-*.png | wc -l
