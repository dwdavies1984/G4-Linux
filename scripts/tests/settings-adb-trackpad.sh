#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# System Settings' Tap to click on an ADB trackpad (every G4 laptop before 2005), which
# pbbuttonsd sets: g4-settingsd (the same code as the pane's) with a stand-in pbbcmd
# (answering as pbbuttonsd does, and noting each change) and a pretend
# /proc/bus/input/devices.
#   scripts/tests/settings-adb-trackpad.sh [BUILD]   BUILD: where g4-settingsd is
#                                                    (/tmp/g4s/build)
# Run in the VM, with Xvfb: bin/forge run scripts/tests/settings-adb-trackpad.sh
set -u
B=${1:-/tmp/g4s/build}
T=$(mktemp -d /tmp/g4adb.XXXX); trap 'kill $xvfb 2>/dev/null; rm -rf "$T"' EXIT
DPY=:${G4ADB_DISPLAY:-94}   # (a display number nothing else uses)
Xvfb $DPY -screen 0 1024x768x24 -nolisten tcp > /dev/null 2>&1 & xvfb=$!
sleep 1
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/config G4_SETTINGS_ROOT=$T/root PATH=$T/bin:$PATH
mkdir -p $T/home $T/config/g4linux $T/root/proc/bus/input $T/bin
ok=0; bad=0
pass() { echo "PASS  $*"; ok=$((ok + 1)); }
fail() { echo "FAIL  $*"; bad=$((bad + 1)); }
# pbbcmd as pbbuttonsd answers it: "query SYSINFO TPMode NoTapTyping" prints the three
# numbers; "config TPMode N" sets it. $T/sysinfo, $T/mode, $T/notap hold its state;
# $T/calls every change asked for; $T/down makes it fail as with no pbbuttonsd.
cat > $T/bin/pbbcmd <<STUB
#!/bin/sh
[ -e $T/down ] && { echo "Server not found"; exit 1; }
case "\$1" in
query) echo "\$(cat $T/sysinfo) \$(cat $T/mode) \$(cat $T/notap) " ;;
config) echo "\$2 \$3" >> $T/calls; [ "\$2" = TPMode ] && echo "\$3" > $T/mode ;;
esac
STUB
chmod +x $T/bin/pbbcmd
adb() { printf 'I: Bus=0017 Vendor=0001 Product=0004 Version=0000\nN: Name="ADB mouse"\nP: Phys=adb3:2.04/input\nH: Handlers=mouse0 event2\n\n' > $T/root/proc/bus/input/devices; }
noadb() { printf 'I: Bus=0003 Vendor=05ac Product=0304\nN: Name="Mitsumi Electric Apple Optical USB Mouse"\nH: Handlers=mouse0 event3\n\n' > $T/root/proc/bus/input/devices; }
state() { echo "$1" > $T/sysinfo; echo "$2" > $T/mode; echo "${3:-1}" > $T/notap; rm -f $T/calls $T/down; }
input() { printf '%b' "$1" > $T/config/g4linux/input; }
calls() { cat $T/calls 2>/dev/null | tr '\n' ';'; }
once() { "$B/g4-settingsd" --once > /dev/null 2>&1; }

adb; state 0 2; input 'tap-to-click=no\n'; once
[ "$(calls)" = "TPMode 0;" ] && pass "ADB trackpad tapping (drag), Tap to click off: TPMode 0" || fail "off: '$(calls)'"
adb; state 0 0; input 'tap-to-click=yes\n'; once
[ "$(calls)" = "TPMode 2;" ] && pass "ADB trackpad not tapping, Tap to click on: TPMode 2 (tap and drag)" || fail "on: '$(calls)'"
adb; state 0 2; input 'tap-to-click=yes\n'; once
[ -z "$(calls)" ] && pass "already tapping (drag), Tap to click on: nothing sent (the 12-inch as it is)" || fail "unchanged: '$(calls)'"
adb; state 0 1; input 'tap-to-click=yes\n'; once
[ -z "$(calls)" ] && pass "tap without drag counts as on: nothing sent" || fail "tap only: '$(calls)'"
adb; state 0 2; input 'layout=nz-mac\n'; once
[ -z "$(calls)" ] && pass "no Tap to click in the file (never changed): pbbuttonsd's own left alone" || fail "unset: '$(calls)'"
adb; state 256 2; input 'tap-to-click=no\n'; once
[ -z "$(calls)" ] && pass "pbbuttonsd says the trackpad is USB (2005 models): nothing sent" || fail "USB pad: '$(calls)'"
noadb; state 0 2; input 'tap-to-click=no\n'; once
[ -z "$(calls)" ] && pass "no ADB mouse (a Mac mini with a USB mouse): pbbuttonsd not asked" || fail "no ADB: '$(calls)'"
adb; state 0 2; touch $T/down; input 'tap-to-click=no\n'; once; rc=$?
[ -z "$(calls)" ] && [ "$rc" = 0 ] && pass "pbbuttonsd not running: nothing sent, no failure" || fail "server down: rc $rc '$(calls)'"

echo "$ok passed, $bad failed"
[ "$bad" = 0 ]
