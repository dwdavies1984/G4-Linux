#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Radio on the preview's screen: the stations near you (from the directory, live),
# then a genre. Run in the VM with the preview mounted; look at out/screens/radio/.
#   scripts/tests/radio-app.sh [BINARY]
set -u
cd "$(dirname "$0")/../.."
BIN="${1:-g4-radio}"
D=out/screens/radio; mkdir -p "$D"; DPY=7
x() { DISPLAY=:$DPY xdotool "$@"; }
shot() { DISPLAY=:$DPY import -window root "$D/$1.png"; }
pkill -f "Xvfb :$DPY "; sleep 1
Xvfb ":$DPY" -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 & sleep 2
scripts/preview.sh user "rm -f ~/.config/g4linux/radio.conf; DISPLAY=:$DPY nohup dbus-run-session -- $BIN >/tmp/radio-app.log 2>&1 &"
for _ in $(seq 1 60); do [ -n "$(x search --onlyvisible --name '^Radio$' 2>/dev/null)" ] && break; sleep 3; done
sleep 15; shot near-you
w=$(x search --onlyvisible --name '^Radio$' | head -1)
eval "$(x getwindowgeometry --shell "$w")"
# Genres: Jazz is the third under the heading.
x mousemove $((X + 60)) $((Y + 250)) click 1; sleep 12; shot genre
scripts/preview.sh root "pkill -f 'binfmt.* [^ ]*[g]4-radio'" >/dev/null 2>&1
pkill -f "Xvfb :$DPY "
ls -la "$D"
