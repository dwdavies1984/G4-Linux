#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Today with the real menu bar: g4-shell (this tree's, built here as shell-u27.sh does)
# and g4-today --daemon on the tests' screen (today-app.sh's :84 and home). The menu
# bar's ☰ opens and closes it; Do Not Disturb holds banners back but not the history;
# the history shows in the Notifications tab.
#   scripts/tests/today-shell.sh
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
S=$REPO/scripts/tests/today-app.sh
T=/tmp/g4today
H=$T/home
BR=$HOME/work/buildroot-ppc
SH=$T/shell
pass=0
fail=0
check() { if eval "$2"; then echo "PASS  $1"; pass=$((pass + 1)); else echo "FAIL  $1"; fail=$((fail + 1)); fi; }
visible() { $S x xdotool search --onlyvisible --name '^Today$' > /dev/null 2>&1; }
notify() {      # SUMMARY BODY
	$S x gdbus call --session --dest org.freedesktop.Notifications --object-path /org/freedesktop/Notifications \
		--method org.freedesktop.Notifications.Notify "Calendar" 0 "x-office-calendar" "$1" "$2" '[]' '{}' 5000 > /dev/null
}

# g4-shell, reading the build root's data.
rm -rf $T/data $SH && mkdir -p $T/data $SH && cp -as $BR/usr/share/g4linux/. $T/data/ 2> /dev/null
rm -f $T/data/shell/dock.conf && cp $REPO/shell/dock.conf $T/data/shell/dock.conf
cp -a $REPO/shell/. $SH/ && cd $SH || exit 1
sed -i "s|^#define DATA \"/usr/share/g4linux\"|#define DATA \"$T/data\"|" g4-shell.c
make g4-shell CFLAGS="-O2" > build.log 2>&1 || { echo "g4-shell didn't build:"; grep -E 'error' build.log | head; exit 1; }
cd /

$S stop > /dev/null 2>&1
[ -x $T/build/apps/today/g4-today ] || $S build | head -2
$S data > /dev/null
touch $H/.config/g4linux/welcomed
export G4_SHELL_TEST=1 G4_TODAY_NO_NETWORK=1 GTK_THEME=G4
# Xvfb, g4-wm and the rest as today-app.sh does, then g4-shell in place of the stand-in.
$S start > /dev/null
pkill -f "$T/build/strut"
setsid $S x $SH/g4-shell > $T/shell.log 2>&1 < /dev/null &
sleep 4
setsid $S x env G_MESSAGES_DEBUG=g4-today G4_TODAY_TIMING=1 $T/build/apps/today/g4-today --daemon > $T/today.log 2>&1 < /dev/null &
sleep 2
$S shot today-shell-bar > /dev/null

# The ☰: the menu bar's last item, at its right end.
click() { $S x xdotool mousemove "$1" "$2" click 1; sleep "${3:-1.2}"; }
click 1012 11
check "the menu bar's ☰ opens Today" 'visible'
$S shot today-shell > /dev/null
click 1012 11
check "...and again closes it" '! visible'

# Do Not Disturb: on, a notification has no banner but is kept.
echo $(($(date +%s) + 3600)) > $H/.config/g4linux/do-not-disturb
notify "Quiet one" "Sent while Do Not Disturb was on"
sleep 1.5
$S shot today-shell-dnd > /dev/null
check "Do Not Disturb on: the history has it" 'grep -q "\"summary\": \"Quiet one\"" $H/.cache/g4linux/notifications.jsonl'
rm -f $H/.config/g4linux/do-not-disturb
notify "Loud one" "Sent with Do Not Disturb off"
sleep 1.5
$S shot today-shell-banner > /dev/null
check "Do Not Disturb off: the history has it" 'grep -q "\"summary\": \"Loud one\"" $H/.cache/g4linux/notifications.jsonl'
sleep 5
$S x xdotool mousemove 1012 11 click 1; sleep 1.2
$S today --notifications; sleep 1.5
$S shot today-shell-history > /dev/null
check "the Notifications tab is open" 'visible'
$S today --hide; sleep 1
echo "      $(grep -a -E 'drawn' $T/today.log | tail -2 | tr '\n' ';')"
echo "      screenshots: out/catalina-apps/today-shell*.png (see -dnd: no banner; -banner: one)"
pkill -f "$SH/g4-shell"
$S stop > /dev/null
echo "$pass passed, $fail failed"
