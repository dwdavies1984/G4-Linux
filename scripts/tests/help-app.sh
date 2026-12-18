#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Help Improve G4 Linux on the preview's screen, in the states its owner sees: not
# connected, and a session under way (with what the team found and fixed, and what
# ran). Run in the VM with the preview mounted; look at out/screens/help/.
#   scripts/tests/help-app.sh [BINARY]       (default: the installed g4-help)
set -u
cd "$(dirname "$0")/../.."
BIN="${1:-g4-help}"
D=out/screens/help; mkdir -p "$D"; DPY=7
x() { DISPLAY=:$DPY xdotool "$@"; }
shot() { DISPLAY=:$DPY import -window root "$D/$1.png"; }
pkill -f "Xvfb :$DPY "; sleep 1
Xvfb ":$DPY" -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 & sleep 2
DISPLAY=:$DPY xsetroot -solid '#3a5f8f'
open_app() {
  scripts/preview.sh user "DISPLAY=:$DPY G4_HELP_MODEL=PowerBook6,2 nohup dbus-run-session -- $BIN >/tmp/help-app.log 2>&1 &"
  for _ in $(seq 1 60); do [ -n "$(x search --onlyvisible --name '^Help Improve G4 Linux$' 2>/dev/null)" ] && break; sleep 3; done
  sleep 6
}
# The app runs through QEMU's binfmt helper; the pattern matches neither itself nor this script.
close_app() { scripts/preview.sh root "pkill -f 'binfmt.* [^ ]*[g]4-help'" >/dev/null 2>&1; sleep 2; }

# 1. Not connected.
scripts/preview.sh root 'rm -rf /var/lib/g4-help' >/dev/null
open_app; shot not-connected; close_app

# 2. A session under way.
now=$(date +%s)
scripts/preview.sh root "mkdir -p /var/lib/g4-help && cd /var/lib/g4-help && echo 1 > agent.pid &&
printf 'status=working\nid=G4-7K2Q-PX3M\nstarted=$((now - 600))\nexpires=$((now + 13800))\nteam_ago=4\nchecked=$now\nerror=\nrunning=dmesg --level=err,warn | tail -40\n' > state &&
printf 'found\tThe brightness keys did nothing: the graphics driver had no control for this backlight.\nfixed\tThe brightness keys work now (F1 and F2). Try them!\nfound\tThe AirPort card dropped out under load: a DMA limit in its driver.\ninfo\tRestarting the Mac in a minute to try a new kernel. The session carries on afterwards.\n' > notes &&
printf 'ran\tuname -a; cat /proc/cpuinfo\ndone\t0\t412\nran\tdmesg | grep -i backlight\ndone\t0\t903\nran\tcat /sys/class/backlight/*/max_brightness\ndone\t1\t120\nput\t/boot/g4-test-vmlinux\t9437184\nrefused\ta message not signed by the G4 Linux team\nran\tdmesg --level=err,warn | tail -40\n' > log &&
chmod 644 state notes log agent.pid" >/dev/null
open_app; shot session
x search --onlyvisible --name '^Help Improve G4 Linux$' windowactivate --sync 2>/dev/null
x key Tab Tab Tab Right 2>/dev/null; sleep 3; shot session-log
close_app
scripts/preview.sh root 'rm -rf /var/lib/g4-help' >/dev/null
pkill -f "Xvfb :$DPY "
ls -la "$D"
