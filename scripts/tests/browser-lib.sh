# SPDX-License-Identifier: GPL-2.0-or-later
# Shared by the browser's tests: G4 Linux's browser run in the preview (PowerPC code under
# emulation), on a screen, D-Bus and profile of its own, so that a browser someone has open
# in the preview is left alone. Run in the VM, from the source tree, with the preview mounted.
M=~/work/preview/root
SCREEN=5
T=/tmp/g4-browser-test      # inside the preview: the test profile and the browser's log

ours() {
  local p
  for p in $(pgrep -u 1000); do
    sudo grep -qz "^DISPLAY=:$SCREEN\$" "/proc/$p/environ" 2>/dev/null && echo "$p"
  done
}
stop_browser() {
  local p
  for p in $(ours); do sudo kill "$p" 2>/dev/null; done; sleep 2
  for p in $(ours); do sudo kill -9 "$p" 2>/dev/null; done
}
start_browser() {           # start_browser URL
  stop_browser
  pgrep -f "Xvfb :$SCREEN " >/dev/null || { Xvfb ":$SCREEN" -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 & sleep 2; }
  scripts/preview.sh user "mkdir -p $T/config; cp ~/.config/user-dirs.dirs $T/config/ 2>/dev/null; DISPLAY=:$SCREEN XDG_DATA_HOME=$T/data XDG_CACHE_HOME=$T/cache XDG_CONFIG_HOME=$T/config nohup dbus-run-session -- g4-browser '$1' >$T/log 2>&1 &"
}
crashes() { local n; n=$(sudo grep -c "uncaught target signal" "$M$T/log" 2>/dev/null); echo "${n:-0}"; }
title() {                   # the browser window's; tooltips and menus are windows too
  local w
  for w in $(DISPLAY=:$SCREEN xdotool search --onlyvisible --name . 2>/dev/null); do
    DISPLAY=:$SCREEN xwininfo -id "$w" 2>/dev/null | grep -q "Override Redirect State: no" || continue
    DISPLAY=:$SCREEN xdotool getwindowname "$w"; return
  done
}
shot() { mkdir -p "out/screens/$(dirname "$1")"; DISPLAY=:$SCREEN import -window root "out/screens/$1.png"; }
