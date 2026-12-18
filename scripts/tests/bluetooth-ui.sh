#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Bluetooth's screens, natively in the forge VM (x86-64), against stand-ins for BlueZ and
# bluez-alsa (bluez-mock.py) on a private "system" bus: System Settings' Bluetooth and
# Sound panes, g4-settingsd's sound following, g4-shell's Bluetooth item and its pairing
# alert. Xvfb :79 at the 12-inch's 1024x768, g4-wm, a scratch home in /tmp/g4bt/home.
#   scripts/tests/bluetooth-ui.sh build          compile g4-settings, g4-settingsd, g4-shell, g4-wm
#   scripts/tests/bluetooth-ui.sh start          Xvfb, the bus and the stand-ins, g4-wm, g4-settingsd, g4-shell
#   scripts/tests/bluetooth-ui.sh settings PANE  open System Settings at PANE
#   scripts/tests/bluetooth-ui.sh shot NAME      screenshot -> out/bluetooth/NAME.png
#   scripts/tests/bluetooth-ui.sh state          the stand-in's devices, agents and calls (JSON)
#   scripts/tests/bluetooth-ui.sh test           the checks below, from a fresh start
#   scripts/tests/bluetooth-ui.sh x CMD...       run a command on that screen, with the test's bus
#   scripts/tests/bluetooth-ui.sh stop
# Run in the VM: bin/forge run scripts/tests/bluetooth-ui.sh test
set -u
REPO=$(cd "$(dirname "$0")/../.." && pwd)
T=/tmp/g4bt
B=$T/build
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/bluetooth
DPY=:79
mkdir -p $T/home/.config/gtk-3.0 $T/runtime $OUT
chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_RUNTIME_DIR=$T/runtime XDG_CACHE_HOME=$T/home/.cache
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
# (No GTK_THEME: g4-settingsd's look, as on the Mac, over XSETTINGS.)
export FONTCONFIG_FILE=$T/fonts.conf LANG=C.UTF-8 NO_AT_BRIDGE=1 TZ=Pacific/Auckland GTK_OVERLAY_SCROLLING=0
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=$T/system_bus DBUS_SESSION_BUS_ADDRESS=unix:path=$T/session_bus
export G4_SETTINGS_NO_UNIQUE=1 G4_SHELL_TEST=1
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' > $T/home/.config/gtk-3.0/settings.ini

state() {
	gdbus call --system --dest org.bluez --object-path /test --method org.g4linux.Test.State | sed "s/^('//; s/',)$//"
}
mock() { gdbus call --system --dest org.bluez --object-path /test --method "org.g4linux.Test.$1" "${@:2}" >/dev/null; }
shot() { import -display $DPY -window root "$OUT/$1.png" 2>/dev/null && echo "   $OUT/$1.png"; }
fail=0
check() { if eval "$2"; then echo "ok    $1"; else echo "FAIL  $1"; fail=1; fi; }
js() { state | python3 -c "import json,sys; s=json.load(sys.stdin); print($1)"; }
dev() { js "' '.join(str(s['devices']['$1'][k]) for k in ('Paired', 'Trusted', 'Connected'))"; }
# A click in the Bluetooth pane's window, X and Y from its top-left corner (the rows are
# about 46 pixels apart: the Pair buttons at 567, 215 + 46.5 * (row - 1)).
click() {
	local w x y; w=$(xdotool search --name '^Bluetooth$' | tail -1)
	# (xwininfo's absolute corner: xdotool's counts the frame's offset twice under g4-wm)
	read -r x y < <(xwininfo -id "$w" | awk '/Absolute upper-left X/ {x = $4} /Absolute upper-left Y/ {y = $4} END {print x, y}')
	xdotool mousemove $((x + $1)) $((y + $2)) click 1
}
row() { echo $(( 215 + (465 * ($1 - 1)) / 10 )); }

case "${1:-}" in
build)
	rm -rf $B && mkdir -p $B
	cp -a $REPO/apps/settings $B/settings && cp -a $REPO/apps/keychain $B/keychain 2>/dev/null
	(cd $B/settings && make -s -j8 CFLAGS="-O1 -g" all 2>&1 | grep -E 'warning|error')
	cp -a $REPO/shell $B/shell
	(cd $B/shell && make -s CFLAGS="-O1 -g" g4-shell 2>&1 | grep -E 'warning|error')
	cp -a $REPO/apps/wm $B/wm && (cd $B/wm && make -s clean && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error')
	ls -la $B/settings/g4-settings $B/settings/g4-settingsd $B/shell/g4-shell $B/wm/g4-wm | awk '{print $5, $9}' ;;
start)
	"$0" stop >/dev/null 2>&1
	Xvfb $DPY -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 &
	sleep 1
	cat > $T/bus.conf <<CONF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN" "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig><type>system</type><listen>unix:path=$T/system_bus</listen><auth>EXTERNAL</auth>
<policy context="default"><allow user="*"/><allow own="*"/><allow send_destination="*"/><allow receive_sender="*"/></policy></busconfig>
CONF
	rm -f $T/system_bus
	dbus-daemon --config-file=$T/bus.conf --fork --print-pid > $T/bus.pid 2>/dev/null
	# (and a session bus of its own: the menus, and nothing else's programs to wait on)
	rm -f $T/session_bus
	dbus-daemon --session --address=unix:path=$T/session_bus --fork --print-pid >> $T/bus.pid 2>/dev/null
	sleep .5
	python3 $REPO/scripts/tests/bluez-mock.py > $T/mock.log 2>&1 &
	echo $! > $T/mock.pid
	sleep 1
	$B/wm/g4-wm > $T/wm.log 2>&1 &
	sleep .5
	$B/settings/g4-settingsd > $T/settingsd.log 2>&1 &
	(cd $B/shell && ./g4-shell > $T/shell.log 2>&1 &)
	# (g4-settingsd's look in place before anything opens a window)
	for i in $(seq 40); do xprop -root _G4_APPEARANCE 2>/dev/null | grep -q '"' && break; sleep .25; done
	sleep 3
	echo "started: $(state | head -c 80)…" ;;
settings)
	pkill -x g4-settings
	$B/settings/g4-settings "${2:-bluetooth}" > $T/settings.log 2>&1 &
	# (the pane's window, named for it, then a moment for it to fill)
	case "${2:-bluetooth}" in sound) title=Sound ;; *) title=Bluetooth ;; esac
	timeout 60 xdotool search --sync --name "^$title\$" >/dev/null 2>&1
	sleep 2 ;;
shot) shot "$2" ;;
state) state ;;
x) shift; "$@" ;;
stop)
	pkill -x g4-settings; pkill -x g4-settingsd; pkill -f "$B/wm/g4-wm"; pkill -f "g4-shell" -U "$(id -u)" 2>/dev/null
	pkill -f "bluez-mock.py"; [ -f $T/bus.pid ] && kill $(cat $T/bus.pid) 2>/dev/null
	pkill -f "Xvfb $DPY"; echo stopped ;;
test)
	rm -f $T/home/.config/g4linux/sound $T/home/.config/g4linux/menubar $T/home/.asoundrc
	"$0" start
	# The menu bar's agent is BlueZ's default; the item is there (an adapter).
	check "g4-shell registers BlueZ's default agent" '[ "$(js "s[\"default_agent\"]")" = /org/g4linux/bluetooth/shell ]'
	shot bt-00-menubar
	"$0" settings bluetooth
	shot bt-01-pane
	check "the pane registers its own agent" 'js "s[\"agents\"]" | grep -q /org/g4linux/bluetooth/settings'
	check "the pane searches and is discoverable" '[ "$(js "s[\"adapter\"][\"Discovering\"], s[\"adapter\"][\"Discoverable\"]")" = "True True" ]'
	sleep 2; shot bt-02-nearby
	# The menu bar's Bluetooth menu.
	xdotool mousemove 732 11 click 1; sleep 1; shot bt-02b-menu; xdotool key Escape; sleep .5
	# Pairing from the pane, each way BlueZ asks; the questions as sheets on its window.
	# Phone (row 5): the code to compare; Pair.
	click 567 "$(row 5)"; sleep 2; shot bt-07-sheet-confirm
	xdotool key Return; sleep 3
	check "Phone: confirmed code, paired, trusted, connected" '[ "$(dev Phone)" = "True True True" ]'
	# Keyboard (row 4 now: the connected first, then the paired): the code to type on it,
	# digits lit as they're typed.
	click 567 "$(row 4)"; sleep 3; shot bt-08-sheet-passkey
	sleep 5
	check "Keyboard: passkey typed, paired, trusted, connected" '[ "$(dev Keyboard)" = "True True True" ]'
	check "the keyboard's code goes once it's paired" '! xdotool search --name "^Bluetooth Pairing Request$" >/dev/null'
	# Old Mouse (row 5 now): a PIN, 0000.
	click 567 "$(row 5)"; sleep 2; xdotool type --delay 80 0000; shot bt-09-sheet-pin; xdotool key Return; sleep 3
	check "Old Mouse: PIN, paired, trusted, connected" '[ "$(dev "Old Mouse")" = "True True True" ]'
	# Speaker (row 6): no question; and its sound follows it as it connects.
	click 567 "$(row 6)"; sleep 4
	check "Speaker: paired with no question, connected" '[ "$(dev Speaker)" = "True True True" ]'
	check "the sound goes to the Speaker as it connects" 'grep -q "^# bluetooth 10:00:00:00:00:04" $HOME/.asoundrc 2>/dev/null'
	shot bt-10-paired
	# The menu bar: the Phone's own menu offers its Internet (PAN); Connect to Network.
	xdotool mousemove 732 11 click 1; sleep 1
	xdotool key Down Down Down Down Down Down; sleep .3; xdotool key Right; sleep 1; shot bt-12-network
	xdotool key Down Return; sleep 2
	check "Connect to Network uses the phone's Internet (bnep)" '[ "$(js "s[\"devices\"][\"Phone\"][\"Network\"]")" = True ]'
	xdotool key Escape; sleep .3
	# Removing the Headphones (row 6, its ×): asked first.
	click 617 "$(row 6)"; sleep 2; shot bt-11-remove; xdotool key Return; sleep 2
	check "Headphones removed" '! js "s[\"devices\"]" | grep -q Headphones'
	mock Disconnect "Speaker"; sleep 3
	check "Speaker gone: the Mac's own sound again" '[ ! -e $HOME/.asoundrc ]'
	mock Connect "Visitor Phone" 2>/dev/null; true
	# A device asks to pair: the menu bar's alert, in the middle of the screen; Pair.
	( mock IncomingPair "Visitor Phone"; ) &
	sleep 2; shot bt-03-incoming
	w=$(xdotool search --name '^Bluetooth Pairing Request$' | tail -1)
	read -r x y wd ht < <(xwininfo -id "$w" | awk '/Absolute upper-left X/ {x = $4} /Absolute upper-left Y/ {y = $4}
		/Width:/ {w = $2} /Height:/ {h = $2} END {print x, y, w, h}')
	xdotool mousemove $((x + wd * 3 / 4)) $((y + ht - 16)) click 1; sleep 2
	check "an incoming pairing is confirmed and the device trusted" '[ "$(js "s[\"devices\"][\"Visitor Phone\"][\"Paired\"], s[\"devices\"][\"Visitor Phone\"][\"Trusted\"]")" = "True True" ]'
	# Bluetooth sound: the Speaker connects by itself, ~/.asoundrc follows; it goes, so does that.
	mock Connect "Speaker"; sleep 3
	check "a speaker connecting (the device's doing) sends the sound to it" 'grep -q "^# bluetooth 10:00:00:00:00:04" $HOME/.asoundrc 2>/dev/null'
	check "through bluealsa, behind plug" 'grep -q "type bluealsa" $HOME/.asoundrc && grep -q "type plug" $HOME/.asoundrc'
	"$0" settings sound; shot bt-04-sound
	mock Disconnect "Speaker"; sleep 3
	check "speaker gone: the Mac's own sound again" '[ ! -e $HOME/.asoundrc ]'
	mock Battery "Magic Mouse" 41; sleep 1
	"$0" settings bluetooth; shot bt-05-battery
	# Off: remembered by BlueZ itself; the pane says so.
	gdbus call --system --dest org.bluez --object-path /org/bluez/hci0 --method org.freedesktop.DBus.Properties.Set org.bluez.Adapter1 Powered '<false>' >/dev/null
	sleep 1; shot bt-06-off
	check "Bluetooth off disconnects the mouse" '[ "$(js "s[\"devices\"][\"Magic Mouse\"][\"Connected\"]")" = False ]'
	gdbus call --system --dest org.bluez --object-path /org/bluez/hci0 --method org.freedesktop.DBus.Properties.Set org.bluez.Adapter1 Powered '<true>' >/dev/null
	sleep 1
	grep -E 'CRITICAL|WARNING|Gtk-' $T/settings.log $T/shell.log $T/settingsd.log | grep -v 'Theme parsing' | head -10
	"$0" stop >/dev/null
	exit $fail ;;
*) sed -n 3,16p "$0" ;;
esac
