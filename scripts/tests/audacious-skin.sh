#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Does a fresh account with G4 Linux's Audacious preset start in the skinned
# (Winamp-style) interface? Runs Debian's Audacious in Xvfb with a new HOME.
set -u
SRC="$1"; OUT="$2"
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq audacious >/dev/null 2>&1
dpkg -l audacious | tail -1 | awk '{print $2, $3}'
ls /usr/share/audacious/Skins | tr '\n' ' '; echo
H=$(mktemp -d); mkdir -p "$H/.config/audacious"
cp "$SRC"/branding/desktop/audacious/* "$H/.config/audacious/"
Xvfb :6 -screen 0 1024x768x24 >/dev/null 2>&1 & xpid=$!
sleep 2
DISPLAY=:6 HOME=$H audacious > "$H/run.log" 2>&1 & apid=$!
sleep 8
DISPLAY=:6 import -window root "$OUT"
kill $apid; sleep 1; kill $xpid 2>/dev/null
grep -A3 "skins.so\|gtkui.so" "$H/.config/audacious/plugin-registry" | grep -E "^(iface|enabled)" | head -4
tail -3 "$H/run.log"
