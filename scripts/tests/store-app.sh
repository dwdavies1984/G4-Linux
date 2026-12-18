#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The App Store on the preview's screen: Featured (its banners first), a shelf, and
# a search. Run in the VM with the preview mounted; look at out/screens/store/.
#   scripts/tests/store-app.sh [BINARY] [STORE_CONF]
set -u
cd "$(dirname "$0")/../.."
BIN="${1:-g4-store}"; CONF="${2:-}"
D=out/screens/store; mkdir -p "$D"; DPY=7
x() { DISPLAY=:$DPY xdotool "$@"; }
shot() { DISPLAY=:$DPY import -window root "$D/$1.png"; }
pkill -f "Xvfb :$DPY "; sleep 1
Xvfb ":$DPY" -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 & sleep 2
[ -n "$CONF" ] && scripts/preview.sh user "mkdir -p ~/.cache/g4linux && cp $CONF ~/.cache/g4linux/store.conf"
scripts/preview.sh user "DISPLAY=:$DPY G4_STORE_OFFLINE=1 nohup dbus-run-session -- $BIN >/tmp/store-app.log 2>&1 &"
for _ in $(seq 1 60); do [ -n "$(x search --onlyvisible --name '^App Store$' 2>/dev/null)" ] && break; sleep 3; done
sleep 8; shot featured
w=$(x search --onlyvisible --name '^App Store$' | head -1)
eval "$(x getwindowgeometry --shell "$w")"
# The sidebar's second row: Music and Video.
x mousemove $((X + 80)) $((Y + 92)) click 1; sleep 5; shot shelf
x mousemove $((X + 80)) $((Y + 30)) click 1 type "player"; sleep 6; shot search
scripts/preview.sh root "pkill -f 'binfmt.* [^ ]*[g]4-store'" >/dev/null 2>&1
pkill -f "Xvfb :$DPY "
ls -la "$D"
