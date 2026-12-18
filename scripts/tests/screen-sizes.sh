#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# G4 Linux's login window and desktop on a screen of each G4 laptop's size, in the preview:
# the login window in its test mode, then a fresh account's first login. No emulated
# machine is needed (QEMU's firmware draws only a few sizes). Run in the VM, with the
# preview mounted; look at out/screens/sizes/.
#   1024x768  12-inch PowerBooks, iBooks      1280x854  15-inch PowerBooks
#   1440x960  15-inch Hi-Res (2005)           1440x900  17-inch PowerBooks
#   1680x1050 17-inch Hi-Res (2005)
set -u
cd "$(dirname "$0")/../.."
D=out/screens/sizes; mkdir -p "$D"; SCREEN=7
ours() { local p; for p in $(pgrep -u 1000); do sudo grep -qz "^DISPLAY=:$SCREEN\$" /proc/$p/environ 2>/dev/null && echo "$p"; done; }
stop() { local p; for p in $(ours); do sudo kill "$p" 2>/dev/null; done; sleep 3; for p in $(ours); do sudo kill -9 "$p" 2>/dev/null; done; }
for size in ${*:-1024x768 1280x854 1440x900 1440x960 1680x1050}; do
  pkill -f "Xvfb :$SCREEN "; sleep 1
  Xvfb ":$SCREEN" -screen 0 "${size}x24" -nolisten tcp >/dev/null 2>&1 & sleep 2
  scripts/preview.sh user "DISPLAY=:$SCREEN nohup g4-login --test >/tmp/sizes-login.log 2>&1 &"
  sleep 45; DISPLAY=:$SCREEN import -window root "$D/login-$size.png"; stop
  scripts/preview.sh user "rm -rf /tmp/sizes; mkdir /tmp/sizes; cp -r /etc/skel/. /tmp/sizes/; DISPLAY=:$SCREEN HOME=/tmp/sizes XDG_CONFIG_HOME=/tmp/sizes/.config XDG_CACHE_HOME=/tmp/sizes/.cache XDG_DATA_HOME=/tmp/sizes/.local/share nohup dbus-run-session -- g4-session >/tmp/sizes-session.log 2>&1 &"
  sleep 150; DISPLAY=:$SCREEN import -window root "$D/desktop-$size.png"; stop
  echo "$size: login $(identify -format %wx%h "$D/login-$size.png"), desktop $(identify -format %wx%h "$D/desktop-$size.png")"
done
pkill -f "Xvfb :$SCREEN "
