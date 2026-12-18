#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The volume keys on the desktop, in the preview: the Mac's picture of the volume
# comes up low in the middle of the screen, its blocks lit to the level, and dark
# when muted. Run in the VM, with the preview mounted; look at out/screens/volume/.
set -u
cd "$(dirname "$0")/../.."
D=out/screens/volume; mkdir -p "$D"; DPY=7; fail=0
ours() { local p; for p in $(pgrep -u 1000); do sudo grep -qz "^DISPLAY=:$DPY\$" /proc/$p/environ 2>/dev/null && echo "$p"; done; }
x() { DISPLAY=:$DPY xdotool "$@"; }
shot() { DISPLAY=:$DPY import -window root "$D/$1.png"; }
# The first of the sixteen blocks: the picture is 200 px square, centred, its middle
# at 70% of the screen's height; the blocks' row is 160 px down, from 21 px in.
px() { convert "$D/$1.png" -format '%[fx:int(255*p{437,601}.r)]' info:; }
pkill -f "Xvfb :$DPY "; sleep 1
Xvfb ":$DPY" -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 & sleep 2
scripts/preview.sh user "rm -rf /tmp/vol; mkdir /tmp/vol; cp -r /etc/skel/. /tmp/vol/; mkdir -p /tmp/vol/.config/g4linux; touch /tmp/vol/.config/g4linux/welcomed; DISPLAY=:$DPY G4_SHELL_TEST=1 HOME=/tmp/vol XDG_CONFIG_HOME=/tmp/vol/.config XDG_CACHE_HOME=/tmp/vol/.cache XDG_DATA_HOME=/tmp/vol/.local/share nohup dbus-run-session -- g4-session >/tmp/vol-session.log 2>&1 &"
for _ in $(seq 1 60); do [ -n "$(x search --onlyvisible --name '^dock$' 2>/dev/null)" ] && break; sleep 5; done
sleep 20; shot before
x key XF86AudioRaiseVolume; sleep 0.7; shot up
x key XF86AudioMute; sleep 0.7; shot muted
sleep 3; shot gone
b=$(px before); u=$(px up); m=$(px muted); g=$(px gone)
echo "block 0: before $b, up $u, muted $m, after $g"
if [ "$u" -ge 200 ]; then echo "ok    volume up: the picture, its first block lit"; else echo "FAIL  no picture of the volume after volume up"; fail=1; fi
if [ "$m" -lt 150 ]; then echo "ok    mute: its blocks dark"; else echo "FAIL  mute did not darken the blocks"; fail=1; fi
if [ "$g" = "$b" ]; then echo "ok    gone a moment later"; else echo "FAIL  the picture stayed"; fail=1; fi
for p in $(ours); do sudo kill "$p" 2>/dev/null; done; sleep 2; for p in $(ours); do sudo kill -9 "$p" 2>/dev/null; done; pkill -f "Xvfb :$DPY "
exit $fail
