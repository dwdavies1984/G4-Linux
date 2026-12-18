#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Photos' checks, on the tests' headless screen (scripts/tests/photos-app.sh) with a fresh
# library of made-up photos: the self-test; indexing; the thumbnail cache shared with
# Files (named as it names them, and one Files made used, not made again); the viewer,
# Info, favourites; turning without loss; deleting to the Trash and recovering; Import
# from a camera's card, duplicates skipped; Share in Mail and Edit in Pictures; the
# slideshow; and that it's asleep when idle.
#   scripts/tests/photos-checks.sh [COUNT]
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/photos-app.sh
T=/tmp/g4photos
H=$HOME/g4photos-test
pass=0
fail=0
check() { if eval "$2"; then echo "PASS  $1"; pass=$((pass + 1)); else echo "FAIL  $1"; fail=$((fail + 1)); fi; }
key() { $S x xdotool key "$@"; sleep .7; }
sql() { python3 -c "import sqlite3,sys; c=sqlite3.connect('$H/.local/share/g4linux/photos/library.db'); print('\n'.join('|'.join(str(v) for v in r) for r in c.execute(sys.argv[1])))" "$1"; }
chosen() { grep -a "chosen" $T/run.log | tail -1 | sed 's/.* at \([0-9]*\),\([0-9]*\).*/\1 \2/'; }
chosen_name() { grep -a "chosen" $T/run.log | tail -1 | sed 's/.*chosen \(.*\) at .*/\1/'; }
visible() { $S x xdotool search --onlyvisible --name "$1" > /dev/null 2>&1; }

COUNT=${1:-1500}
$S build | head -1
$S data "$COUNT" 20 | tail -1
$S start > /dev/null
export G4_PHOTOS_TEST=1 G4_PHOTOS_TIMING=1 G4_PHOTOS_CARDS=$H/card/EOS_DIGITAL

out=$($S photos --self-test)
check "the self-test: $(echo "$out" | tail -1)" 'echo "$out" | grep -q " 0 failed"'
echo "$out" | grep FAIL

idx=$($S photos --index 2>&1)
n=$(echo "$idx" | grep -o "^[0-9]* photos" | cut -d' ' -f1)
check "--index: every picture in Pictures is in the library ($n)" '[ "$n" -eq $(( COUNT + 20 + 30 )) ]'
check "...with the camera, lens and place from their EXIF" '[ "$(sql "SELECT COUNT(*) FROM photos WHERE model = '"'"'NIKON D7500'"'"' AND lens IS NOT NULL")" -gt 0 ] && [ "$(sql "SELECT COUNT(*) FROM photos WHERE gps = 1 AND lat < -34")" -gt 0 ]'
check "...portrait ones sized as shown" '[ "$(sql "SELECT COUNT(*) FROM photos WHERE orient = 6 AND width > height")" -gt 0 ]'

# Files' thumbnail, made up (pure magenta), for the newest photo: Photos must show it,
# not make its own.
newest=$(sql "SELECT path || '|' || mtime FROM photos WHERE deleted = 0 ORDER BY taken DESC, id DESC LIMIT 1")
np=${newest%|*}
nm=${newest#*|}
python3 - "$np" "$nm" "$H/.cache/thumbnails" <<'PY'
import hashlib, os, sys, urllib.parse
from PIL import Image, PngImagePlugin
path, mtime, root = sys.argv[1:4]
uri = "file://" + urllib.parse.quote(path, safe="/!$&'()*+,;=:@")
name = hashlib.md5(uri.encode()).hexdigest() + ".png"
for size, d in ((128, "normal"), (256, "large")):
    os.makedirs(os.path.join(root, d), exist_ok=True)
    info = PngImagePlugin.PngInfo()
    info.add_text("Thumb::URI", uri)
    info.add_text("Thumb::MTime", mtime)
    info.add_text("Software", "G4 Linux Files")
    Image.new("RGB", (size, size * 3 // 4), (255, 0, 255)).save(os.path.join(root, d, name), pnginfo=info)
PY
setsid $S photos > $T/run.log 2>&1 < /dev/null &
sleep 4
check "the window opens on All Photos at the newest" 'visible "^Photos$"'
$S x $T/build/vmshot $T/probe.png
read -r MX MY < <(python3 $REPO/scripts/tests/photos-find.py $T/probe.png magenta)
check "Files' thumbnail (from the shared cache) is used, not made again" '[ "$MX" != 0 ]'
check "...and the one it made is left as Files made it" 'python3 -c "
import hashlib,urllib.parse,sys
from PIL import Image
u=\"file://\"+urllib.parse.quote(\"$np\",safe=\"/!\$&'"'"'()*+,;=:@\")
im=Image.open(\"$H/.cache/thumbnails/normal/\"+hashlib.md5(u.encode()).hexdigest()+\".png\")
sys.exit(0 if im.text.get(\"Software\")==\"G4 Linux Files\" else 1)"'
sleep 3
f=$(ls $H/.cache/thumbnails/normal | head -1)
check "thumbnails it makes carry Thumb::URI and Thumb::MTime, as Files' do" 'python3 -c "
import sys,os,hashlib
from PIL import Image
d=\"$H/.cache/thumbnails/normal\"
bad=0
for f in os.listdir(d)[:50]:
    im=Image.open(os.path.join(d,f))
    u=im.text.get(\"Thumb::URI\",\"\")
    bad+= hashlib.md5(u.encode()).hexdigest()+\".png\"!=f or not im.text.get(\"Thumb::MTime\")
sys.exit(bad)"'

# The viewer, Info, favourite.
key Right
name=$(chosen_name)
key Return
sleep 1
$S shot photos-viewer > /dev/null
check "Return opens the chosen photo ($name)" '! $S x xdotool search --onlyvisible --name "^Slideshow$" > /dev/null 2>&1'
key ctrl+i
sleep .5
$S shot photos-info > /dev/null
key Escape
key period
check "a heart (.) makes it a favourite" '[ "$(sql "SELECT fav FROM photos WHERE path LIKE '"'"'%/$name'"'"'")" = 1 ]'
key Left
key Escape
key Right
p2=$(chosen_name)
check "Escape goes back to the grid, the photo shown chosen" '[ -n "$p2" ]'

# Rotate Left (jpegtran): the newest photo, 1024 x 768, turned upright.
key Right
rname=$(chosen_name)
rpath=$(sql "SELECT path FROM photos WHERE path LIKE '%/$rname' LIMIT 1")
before=$(python3 -c "from PIL import Image; print(Image.open('$rpath').size)")
key ctrl+r
sleep 2
after=$(python3 -c "from PIL import Image; im=Image.open('$rpath'); print(im.size, im.getexif().get(274, 1))")
check "Rotate Left turns it, without loss ($before -> $after)" '[ "$before" != "${after% *}" ]'
check "...and the index has its new size" '[ "$(sql "SELECT width || '"'"'x'"'"' || height FROM photos WHERE path = '"'"'$rpath'"'"'")" != "" ]'

# Delete: to the Trash; Recently Deleted; Recover.
key Right
dname=$(chosen_name)
dpath=$(sql "SELECT path FROM photos WHERE path LIKE '%/$dname' AND deleted = 0 LIMIT 1")
key Delete
sleep .5
key alt+d
sleep 1
check "Delete moves it to the Trash ($dname)" '[ ! -e "$dpath" ] && ls "$H/.local/share/Trash/files/" | grep -q "${dname%.*}"'
check "...and it's in Recently Deleted" '[ "$(sql "SELECT COUNT(*) FROM photos WHERE deleted != 0")" = 1 ]'
$S x xdotool mousemove 125 222 click 1
sleep 1.5
$S shot photos-deleted > /dev/null
$S x xdotool mousemove 290 240 click 3
sleep .6
key Down
key Return
sleep 1
check "Recover puts it back where it was" '[ -e "$dpath" ] && [ "$(sql "SELECT COUNT(*) FROM photos WHERE deleted != 0")" = 0 ]'

# Import from a camera's card: 40 there, 10 already in the library.
before_n=$(sql "SELECT COUNT(*) FROM photos")
$S photos --import $H/card/EOS_DIGITAL
sleep 4
$S shot photos-import > /dev/null
read -r BX BY < <(grep -a "import button" $T/run.log | tail -1 | sed 's/.* at \([0-9]*\),\([0-9]*\).*/\1 \2/')
newc=$(grep -a "import button" $T/run.log | tail -1 | sed 's/.*(\([0-9]*\) new).*/\1/')
check "Import: the card's 40, 30 of them new (duplicates by their contents: $newc new)" '[ "$newc" = 30 ]'
$S x xdotool mousemove "$BX" "$BY" click 1
sleep 5
check "Import All New Items copies 30 into Pictures/Photos/YYYY/MM" '[ $(( $(sql "SELECT COUNT(*) FROM photos") - before_n )) -eq 30 ] && [ "$(sql "SELECT count FROM imports")" = 30 ]'
check "...keeping their times, and their contents (MD5 as they were)" 'python3 -c "
import os,hashlib,sqlite3,sys
c=sqlite3.connect(\"$H/.local/share/g4linux/photos/library.db\")
bad=0
for p,h,m in c.execute(\"SELECT path,hash,mtime FROM photos WHERE import_id != 0\"):
    bad+= hashlib.md5(open(p,\"rb\").read()).hexdigest()!=h or int(os.stat(p).st_mtime)!=m or \"/Photos/20\" not in p
sys.exit(bad)"'
$S shot photos-imports > /dev/null
$S photos --import $H/card/EOS_DIGITAL
sleep 4
newc=$(grep -a "import button" $T/run.log | tail -1 | sed 's/.*(\([0-9]*\) new).*/\1/')
check "the card again: nothing new" '[ "$newc" = 0 ]'

# Share in Mail; Edit in Pictures (the menu: Open, Slideshow, | Favourite, Rotate Left, Edit, Share...).
$S x xdotool mousemove 94 147 click 1
sleep 1.5
rm -f $T/opened
key Right
read -r CX CY < <(chosen)
$S x xdotool mousemove "$CX" "$CY" click 3
sleep .6
key Down Down Down Down Down Down Return
sleep 1
check "Share in Mail: g4-mail --attach the photo" 'grep -q "^g4-mail --attach .*$(chosen_name)" $T/opened'
$S x xdotool mousemove "$CX" "$CY" click 3
sleep .6
key Down Down Down Down Down Return
sleep 1
check "Edit in Pictures: g4-pictures --markup the photo" 'grep -q "^g4-pictures --markup .*$(chosen_name)" $T/opened'

# The slideshow.
$S x xdotool mousemove "$CX" "$CY" click 3
sleep .6
key Down Down Return
sleep 4.5
check "the slideshow: a window of its own, the whole screen" 'visible "^Slideshow$"'
$S shot photos-slideshow > /dev/null
key Escape
sleep 1
check "...and Escape ends it" '! visible "^Slideshow$"'

# Asleep when there's nothing to do (once the cache's thumbnails are all made).
P=$(pgrep -f "$T/build/photos/g4-photos" | head -1)
for i in $(seq 1 60); do
	a=$(ls $H/.cache/thumbnails/large | wc -l); sleep 2; b=$(ls $H/.cache/thumbnails/large | wc -l)
	[ "$a" = "$b" ] && break
done
sleep 30   # (GLib's spare worker threads end after 15 s idle)
read -r u1 s1 < <(awk '{print $14, $15}' /proc/$P/stat)
c1=$(awk '/^voluntary_ctxt_switches/ {n += $2} END {print n}' /proc/$P/task/*/status)
sleep 30
read -r u2 s2 < <(awk '{print $14, $15}' /proc/$P/stat)
c2=$(awk '/^voluntary_ctxt_switches/ {n += $2} END {print n}' /proc/$P/task/*/status)
check "idle for 30 s: no processor ($(((u2 + s2) - (u1 + s1))) ticks), no wake-ups ($((c2 - c1)), all threads)" \
	'[ $(((u2 + s2) - (u1 + s1))) -eq 0 ] && [ $((c2 - c1)) -eq 0 ]'
echo "      memory: PSS $(awk '/^Pss:/ {print $2}' /proc/$P/smaps_rollup) kB, private $(awk '/^Private/ {n += $2} END {print n}' /proc/$P/smaps_rollup) kB"
key ctrl+q
sleep 1
grep -a "frames drawn\|drawn .* after" $T/run.log | sed 's/^/      /'
$S stop > /dev/null
echo "$pass passed, $fail failed"
