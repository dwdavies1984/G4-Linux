#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Desktop & Dock's wallpapers: G4 Linux's in their order (the default, the photographs as
# CREDITS.md lists them, AltiVec and Tasman, then others by name) and the selected
# photograph's credit under them, as text (a row with markup in it is shown as written).
# In the forge VM: bin/forge run bash scripts/tests/settings-wallpapers.sh
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/settings-app.sh
T=/tmp/g4s R=$T/root W=$T/root/usr/share/g4linux/wallpapers OUT=$REPO/out/settings
export DISPLAY=:78
# a bus of its own (the VM's shared one can hang a GTK program starting up)
[ -n "${G4S_OWN_BUS:-}" ] || exec env G4S_OWN_BUS=1 dbus-run-session -- bash "$0" "$@"
$S build > /dev/null 2>&1; $S root > /dev/null 2>&1
grep -E "warning|error" $T/build/build.log 2>/dev/null | head -3
# (the pretend system is root's, as a real one is)
sudo cp $REPO/branding/art/wallpapers/g4/CREDITS.md $W/
# two of the Mac's, as a personal build has them (stand-ins), and a row with markup in it
sudo cp $W/AltiVec.jpg $W/10.4-Tiger.jpg; sudo cp $W/thumbs/AltiVec.jpg $W/thumbs/10.4-Tiger.jpg
sudo cp $W/tasman.jpg $W/dunes.jpg; sudo cp $W/thumbs/tasman.jpg $W/thumbs/dunes.jpg
sudo cp $W/tasman.jpg $W/zz-test.jpg; sudo cp $W/thumbs/tasman.jpg $W/thumbs/zz-test.jpg
printf '| `zz-test.jpg` | A <b>place</b> & more | <b>Bold</b> & <i>co | [CC BY 2.0](https://x/) | x | x |\n' | sudo tee -a $W/CREDITS.md > /dev/null
rm -f $T/config/g4linux/wallpaper
win() { timeout 5 xdotool search --onlyvisible --classname g4-settings 2>/dev/null | head -1; }
shot() { local w x y; w=$(win); [ -n "$w" ] || { echo "no window for $1"; return 1; }; x=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left X: *//p'); y=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left Y: *//p'); $T/vmshot $OUT/$1.png $x $y 680 ${2:-330}; echo "out/settings/$1.png"; }
$S start desktop > /dev/null; sleep 2.5
shot wallpapers-1-default
# the second picture (Split Apple): its credit
w=$(win); [ -n "$w" ] || { echo "no Settings window"; $S stop > /dev/null; exit 1; }; CX=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left X: *//p'); CY=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left Y: *//p')
xdotool mousemove $((CX + 255)) $((CY + 140)) click 1; sleep 1.5
shot wallpapers-2-split-apple
echo "chosen: $(cat $T/config/g4linux/wallpaper 2>/dev/null)"
# the last: scroll to the end, the markup row's picture
for i in $(seq 12); do xdotool mousemove $((CX + 330)) $((CY + 150)) click 5; sleep .1; done; sleep 1
shot wallpapers-3-end
# the row with markup in it (second in that row): its words exactly as written
xdotool mousemove $((CX + 255)) $((CY + 150)) click 1; sleep 1.2
shot wallpapers-4-markup-as-text
$S stop > /dev/null
