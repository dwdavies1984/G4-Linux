#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Calendar's and Contacts' screenshots (out/catalina-apps/), and the UI checks between
# them: a birthday from Contacts in Calendar, adding an account through Settings'
# dialog (the made-up test user on the local Radicale only), light and dark.
# Clicks are at positions measured on calendar-app.sh's 1024x768 screen with g4-wm.
# Run in the VM:  bin/forge run scripts/tests/calendar-screens.sh
S=/Users/dylandavies/Git/PowerBookG4/scripts/tests/calendar-app.sh
D=/Users/dylandavies/Git/PowerBookG4/scripts/tests/calendar-data.py
X() { $S x "$@"; }
win() { for _ in 1 2 3 4 5 6 7 8 9 10; do w=$(X xdotool search --name "$1" | head -1); [ -n "$w" ] && { echo $w; return; }; sleep .5; done; }
key() { X xdotool key --clearmodifiers "$@"; sleep .6; }
click() { X xdotool mousemove "$1" "$2" click "${3:-1}"; sleep .8; }

$S build | head -2
curl -s -o /dev/null http://127.0.0.1:5232/ || $S radicale
$S stop >/dev/null 2>&1
$S home >/dev/null
python3 $D week /tmp/g4cal/week.ics 2026-12-14
$S cal --list 2026-12-17 >/dev/null
$S cal --import /tmp/g4cal/week.ics --calendar Work >/dev/null
$S contacts --import /tmp/g4cal/cards.vcf >/dev/null

# Calendar: the week, with a birthday from Contacts (Aroha's, 19 December).
$S start --view week --date 2026-12-17; sleep 1
$S cal --list 2026-12-19 | grep -q "Aroha Ngata’s Birthday" && echo "PASS a birthday from Contacts is in Calendar" || echo "FAIL birthday"
$S shot cal-week-birthdays
key ctrl+3; $S shot cal-month-light2
# Settings: General, then Accounts (positions measured on this 1024x768 screen).
key ctrl+comma; sleep 1.5; $S shot cal-settings-general
click 451 235; $S shot cal-settings-accounts
# Add an account through the dialog: Other, then the test user.
click 307 528; sleep 1; $S shot cal-add-account
click 512 475; sleep 1; $S shot cal-add-other
X xdotool type --delay 25 alice; X xdotool key Tab; sleep .2
X xdotool type --delay 25 wonderland-test; X xdotool key Tab; sleep .2
X xdotool type --delay 25 "http://127.0.0.1:5232/"; sleep .3
$S shot cal-add-filled
key Return; sleep 6
$S shot cal-add-done
grep -q "user=alice" /tmp/g4cal/home/.config/g4linux/accounts.ini && echo "PASS an account added through the dialog" || echo "FAIL account dialog"
X xdotool key --window $(win "^Calendar Settings$") Escape 2>/dev/null; sleep .5
W=$(win "^Calendar Settings$"); [ -n "$W" ] && X xdotool windowclose $W 2>/dev/null; sleep 1
key ctrl+2; sleep 4; $S shot cal-with-account
# The year, and dark.
key ctrl+4; $S shot cal-year
$S stop >/dev/null
G4CAL_THEME=Adwaita-dark $S start --view week --date 2026-12-17; sleep 1; $S shot cal-week-dark
key ctrl+3; $S shot cal-month-dark
X xdotool mousemove 430 420 click --repeat 2 --delay 80 1; sleep 1.5; $S shot cal-popover-dark
key Escape
$S stop >/dev/null

# Contacts: Aroha's card, editing it, the Work group, dark.
$S start-contacts; sleep 1
W=$(win "^Contacts$"); X xdotool windowactivate --sync $W; sleep .3
key ctrl+f; X xdotool type --delay 40 "ngata"; sleep 1.2
$S shot contacts-card
key ctrl+l; sleep 1; $S shot contacts-edit
key ctrl+l; sleep 1
X xdotool key --clearmodifiers ctrl+a BackSpace; sleep 1
click 100 164; sleep 1; $S shot contacts-group   # the Work group
$S stop >/dev/null
G4CAL_THEME=Adwaita-dark $S start-contacts; sleep 1
W=$(win "^Contacts$"); X xdotool windowactivate --sync $W; sleep .3
key ctrl+f; X xdotool type --delay 40 "ngata"; sleep 1.2
$S shot contacts-dark
$S stop >/dev/null
echo done
