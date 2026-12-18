#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The live disc's desktop, in the preview: the window that offers to install, the
# G4 menu's "Install G4 Linux…", and the installer opening from the window's button.
# Run in the VM, with the preview mounted; look at out/screens/live/.
set -u
cd "$(dirname "$0")/../.."
D=out/screens/live; mkdir -p "$D"; SCREEN=7; fail=0
ours() { local p; for p in $(pgrep -u 1000); do sudo grep -qz "^DISPLAY=:$SCREEN\$" /proc/$p/environ 2>/dev/null && echo "$p"; done; }
stop() { local p; for p in $(ours); do sudo kill "$p" 2>/dev/null; done; sleep 3; for p in $(ours); do sudo kill -9 "$p" 2>/dev/null; done; }
x() { DISPLAY=:$SCREEN xdotool "$@"; }
shot() { DISPLAY=:$SCREEN import -window root "$D/$1.png"; }
named() { x search --onlyvisible --name "$1" 2>/dev/null | head -n 1; }
pkill -f "Xvfb :$SCREEN "; sleep 1
Xvfb ":$SCREEN" -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 & sleep 2
# This tree's session, shell settings and Window Maker settings, in the preview.
M="${G4_WORK:-$HOME/work}/preview/root"
sudo install -m 755 branding/desktop/g4-session "$M/usr/bin/g4-session"
sudo install -m 644 branding/desktop/windowmaker/WindowMaker "$M/etc/X11/WindowMaker/WindowMaker"
# An account with the disc's Dock, as g4-live sets it up (its installer item opening
# the installer's terminal with a placeholder in it: sudo, which is setuid, cannot
# run under the preview's user-mode emulation), and Window Maker
# settings from before 2026.12.1 (a background of its own), which must not
# cover the wallpaper.
scripts/preview.sh user "rm -rf /tmp/live; mkdir /tmp/live; cp -r /etc/skel/. /tmp/live/; mkdir -p /tmp/live/.config/g4linux /tmp/live/.config/windowmaker/Defaults; sed \"s|-x sudo g4-install|-x sh -c 'sleep 600'|\" /usr/share/g4linux/live/dock.conf > /tmp/live/.config/g4linux/dock.conf; sed 's/WorkspaceBack = ();/WorkspaceBack = (solid, \"#1c2440\");/' /etc/X11/WindowMaker/WindowMaker > /tmp/live/.config/windowmaker/Defaults/WindowMaker; DISPLAY=:$SCREEN G4_SESSION_TEST=1 G4_LIVE=1 G4_SHELL_TEST=1 HOME=/tmp/live XDG_CONFIG_HOME=/tmp/live/.config XDG_CACHE_HOME=/tmp/live/.cache XDG_DATA_HOME=/tmp/live/.local/share nohup dbus-run-session -- g4-session >/tmp/live-session.log 2>&1 &"
w=""; for _ in $(seq 1 60); do w=$(named "Welcome to G4 Linux"); [ -n "$w" ] && break; sleep 5; done
sleep 8; shot welcome
if [ -z "$w" ]; then echo "FAIL  no welcome window"; fail=1; else echo "ok    the welcome window"; fi
# The wallpaper, not Window Maker's dark blue (28,36,64), beside the window.
px=$(convert "$D/welcome.png" -format '%[fx:int(255*p{120,400}.r)],%[fx:int(255*p{120,400}.g)],%[fx:int(255*p{120,400}.b)]' info:)
if [ "$px" != "28,36,64" ]; then echo "ok    the wallpaper ($px)"; else echo "FAIL  Window Maker's background covers the wallpaper"; fail=1; fi
# The G4 menu: the installer first. (The G4 is the menu bar's first item.)
x mousemove 18 11 click 1; sleep 6; shot g4-menu; x key Escape; sleep 2
# The window's install button (its default: Return) starts the installer's terminal.
# Its window takes minutes to draw under the preview's emulation, so the test looks
# for the terminal itself, with the installer's role.
if [ -n "$w" ]; then
  x windowactivate --sync "$w" 2>/dev/null; sleep 2; x key --window "$w" Return
  started=""
  for _ in $(seq 1 40); do
    for p in $(ours); do
      tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null | grep -q "g4-terminal.*--role=g4-install" && started=yes
    done
    [ -n "$started" ] && break; sleep 3
  done
  sleep 3; shot installer
  if [ -n "$started" ] && [ -z "$(named 'Welcome to G4 Linux')" ]; then echo "ok    Install G4 Linux… opens the installer"; else echo "FAIL  the installer did not open"; fail=1; fi
fi
stop; pkill -f "Xvfb :$SCREEN "
exit $fail
