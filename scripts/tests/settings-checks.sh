#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# System Settings driven with xdotool on the forge VM's headless screen, and the files
# it writes checked: each pane's settings land where the desktop reads them.
# First: scripts/tests/settings-app.sh build && ... root && ... polkit-on
#   bin/forge run scripts/tests/settings-checks.sh [SECTION...]
# Sections: desktop effects keyboard energy lock users password datetime wifi search
# (all of them when none is named). Screenshots: out/settings/check-*.png.
set -u
S=/Users/dylandavies/Git/PowerBookG4/scripts/tests/settings-app.sh
T=/tmp/g4s
R=$T/root
C=$T/config/g4linux
export DISPLAY=:78
ME=$(id -un)
ok=0; bad=0
pass() { echo "PASS  $*"; ok=$((ok + 1)); }
fail() { echo "FAIL  $*"; bad=$((bad + 1)); }
# Coordinates below are relative to the window's client area (its toolbar's top left),
# found each time the window opens (it takes each pane's height, and moves to fit).
OX=0; OY=0
locate() {
	local w x y; w=$(timeout 5 xdotool search --onlyvisible --classname g4-settings 2>/dev/null | head -1)
	[ -n "$w" ] || return
	# (xwininfo: xdotool counts the frame's offset twice under a reparenting window manager)
	x=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left X: *//p'); y=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left Y: *//p')
	OX=$x; OY=$y
}
title() { local w; w=$(timeout 5 xdotool search --onlyvisible --classname g4-settings | head -1); [ -n "$w" ] && xdotool getwindowname "$w"; }
click() { xdotool mousemove $(($1 + OX)) $(($2 + OY)) click 1; sleep "${3:-.4}"; }
key() { xdotool key --delay 60 "$@"; sleep .3; }
type() { xdotool type --delay 40 "$1"; sleep .3; }
# combo X Y KEY [N]: focus the combo (opened, then closed), and press KEY (Down, Up, Home, End) N times.
combo() { xdotool mousemove $(($1 + OX)) $(($2 + OY)) click 1; sleep .5; xdotool key Escape; sleep .2; for _ in $(seq 1 "${4:-1}"); do xdotool key "$3"; sleep .25; done; sleep .4; }
scroll() { xdotool mousemove $((340 + OX)) $((400 + OY)); for _ in $(seq 1 "$1"); do xdotool click 5; sleep .05; done; sleep .4; }
shot() { local w h; w=$(timeout 5 xdotool search --onlyvisible --classname g4-settings | head -1); [ -n "$w" ] || return
	locate; h=$(xwininfo -id "$w" | sed -n 's/.*Height: *//p'); $T/vmshot $REPO_OUT/check-$1.png $OX $OY 680 "$h" > /dev/null; }
REPO_OUT=/Users/dylandavies/Git/PowerBookG4/out/settings
root_prop() { xprop -root "$1" 2>/dev/null | sed -n 's/^[^=]*= "\(.*\)"$/\1/p'; }
value() { sed -n "s/^$2=//p" "$1" 2>/dev/null | tail -1; }   # value FILE KEY
start() { rm -f $T/fx.log; xprop -root -remove _G4_OPEN 2>/dev/null; xprop -root -remove _G4_WALLPAPER 2>/dev/null; $S start "$@" > /dev/null; locate; }

desktop() {
	echo "== Desktop & Dock"
	rm -f $C/wallpaper $C/dock-size $C/dock-style
	start desktop
	click 114 150
	[ "$(cat $C/wallpaper 2>/dev/null)" = "$R/usr/share/g4linux/wallpapers/AltiVec.jpg" ] &&
		pass "wallpaper: ~/.config/g4linux/wallpaper names AltiVec.jpg" || fail "wallpaper file: $(cat $C/wallpaper 2>&1)"
	[ "$(root_prop _G4_WALLPAPER)" = "$R/usr/share/g4linux/wallpapers/AltiVec.jpg" ] &&
		pass "wallpaper: the menu bar asked to change it (_G4_WALLPAPER, as g4-shell --wallpaper)" || fail "_G4_WALLPAPER: $(root_prop _G4_WALLPAPER)"
	click 540 429 .8
	size=$(value $C/dock-size Size); mag=$(value $C/dock-size Magnify)
	[ -n "$size" ] && [ "$size" -ge 75 ] && [ "$size" -le 85 ] && [ "$mag" = $((size + 8)) ] &&
		pass "dock: Size=$size, Magnify=$mag (above the size, as g4-shell keeps it)" || fail "dock-size: Size=$size Magnify=$mag"
	[ "$(root_prop _G4_OPEN)" = dock ] && pass "dock: the menu bar told (_G4_OPEN dock)" || fail "_G4_OPEN: $(root_prop _G4_OPEN)"
	shot desktop
	click 251 480 .8
	[ "$(value $C/dock-size Magnify)" = 0 ] && pass "magnification off: Magnify=0" || fail "Magnify: $(value $C/dock-size Magnify)"
	grep -q '^\[Dock\]' $C/dock-size && pass "dock-size is a [Dock] key file (g4-shell's load_dock_size)" || fail "no [Dock] group"
	# The Dock's style: a stand-in g4-shell notes the SIGTERM that restarts the real one.
	rm -f $T/shell.log
	printf '#!/bin/bash\ntrap "echo term >> /tmp/g4s/shell.log; exit 0" TERM\nwhile :; do sleep 1 & wait $!; done\n' > $T/bin/g4-shell; chmod 755 $T/bin/g4-shell
	setsid $T/bin/g4-shell < /dev/null > /dev/null 2>&1 &
	sleep .5
	click 373 335 1
	grep -qx 'Style=modern' $C/dock-style && grep -qx '\[Dock\]' $C/dock-style && pass "Dock style Modern: dock-style [Dock] Style=modern" || fail "dock-style: $(cat $C/dock-style 2>&1)"
	grep -q term $T/shell.log 2>/dev/null && pass "g4-shell ended, for the session to start it afresh with the new style" || fail "g4-shell not told"
	shot dock-style
	click 284 335 1
	grep -qx 'Style=classic' $C/dock-style && pass "Classic again: Style=classic" || fail "dock-style: $(cat $C/dock-style)"
	# The glass: dragged, the Dock is restarted once, when the slider's let go.
	rm -f $T/shell.log
	setsid $T/bin/g4-shell < /dev/null > /dev/null 2>&1 &
	sleep .5
	xdotool mousemove $((OX + 540)) $((OY + 373)) mousedown 1; sleep .2
	for i in $(seq 1 12); do xdotool mousemove $((OX + 540 - i * 20)) $((OY + 373)); sleep .08; done
	sleep .3; xdotool mouseup 1; sleep 1.2
	sh=$(value $C/dock-style Shade)
	[ -n "$sh" ] && [ "$sh" -le 15 ] && grep -qx 'Style=classic' $C/dock-style && pass "glass dragged light: Shade=$sh, the style kept" || fail "dock-style: $(cat $C/dock-style)"
	[ "$(grep -c term $T/shell.log 2>/dev/null)" = 1 ] && pass "the Dock restarted once for the whole drag" || fail "restarts: $(grep -c term $T/shell.log 2>/dev/null)"
	setsid $T/bin/g4-shell < /dev/null > /dev/null 2>&1 &
	sleep .3; key Right Right Right; sleep 1.5
	[ "$(value $C/dock-style Shade)" = $((sh + 3)) ] && [ "$(grep -c term $T/shell.log)" = 2 ] &&
		pass "three steps with the arrow keys: Shade=$((sh + 3)), one restart once they rest" || fail "keys: $(value $C/dock-style Shade), $(grep -c term $T/shell.log) restarts"
	shot dock-glass
	pkill -f "$T/bin/g4-shell"; rm -f $T/bin/g4-shell
}

effects() {
	echo "== Desktop Effects (a stand-in g4-compositor)"
	pkill -f "$T/bin/g4-compositor"; rm -f $C/effects $C/effects-on $C/no-effects
	start desktop
	setsid $T/bin/g4-compositor < /dev/null > /dev/null 2>&1 &
	sleep .5
	scroll 6
	click 251 427
	[ -e $C/effects-on ] && [ ! -e $C/no-effects ] && pass "smooth effects on: effects-on, no no-effects (g4-session starts it at login)" || fail "effects-on/no-effects"
	[ "$(grep -c started $T/fx.log)" = 1 ] && pass "the compositor already running: not started twice" || fail "started: $(cat $T/fx.log)"
	click 54 587
	[ "$(tr '\n' ' ' < $C/effects)" = "shadows=1 fade=1 genie=1 cube=1 wobbly=1 " ] &&
		pass "wobbly windows: effects has all five keys, wobbly=1 and the others as they were" || fail "effects: $(cat $C/effects)"
	grep -q usr1 $T/fx.log && pass "the compositor told (SIGUSR1)" || fail "no SIGUSR1: $(cat $T/fx.log)"
	click 54 459
	[ "$(value $C/effects shadows)" = 0 ] && [ "$(value $C/effects wobbly)" = 1 ] && pass "window shadows off: shadows=0, wobbly still 1" || fail "effects: $(cat $C/effects)"
	shot effects
	click 251 427 1
	[ -e $C/no-effects ] && [ ! -e $C/effects-on ] && pass "smooth effects off: no-effects, effects-on gone" || fail "off files"
	grep -q term $T/fx.log && ! pgrep -f "$T/bin/g4-compositor" > /dev/null && pass "the compositor stopped (SIGTERM)" || fail "not stopped: $(cat $T/fx.log)"
	click 251 427 1
	[ "$(grep -c started $T/fx.log)" = 2 ] && pass "on again: the compositor started" || fail "not restarted: $(cat $T/fx.log)"
	pkill -f "$T/bin/g4-compositor"
}

keyboard() {
	echo "== Keyboard & Trackpad"
	setxkbmap us; xset r rate 660 25; xset r on; rm -f $C/input
	start keyboard
	combo 337 307 Home; sleep 1.5
	setxkbmap -query | grep -q '^layout: *nz$' && pass "layout New Zealand: X's keymap is nz (setxkbmap -query)" || fail "layout: $(setxkbmap -query | grep layout)"
	[ "$(value $C/input layout)" = nz-mac ] && pass "input: layout=nz-mac (g4-setup's name)" || fail "input: $(cat $C/input 2>&1)"
	click 504 112; key End
	xset q | grep -q 'repeat rate:  50' && pass "key repeat fastest: 50 a second (xset q)" || fail "rate: $(xset q | grep 'repeat rate')"
	click 385 168; key End
	xset q | grep -q 'auto repeat delay:  200' && pass "delay shortest: 200 ms" || fail "delay: $(xset q | grep 'repeat delay')"
	[ "$(value $C/input repeat-rate)" = 50 ] && [ "$(value $C/input repeat-delay)" = 200 ] && [ "$(value $C/input repeat)" = yes ] &&
		pass "input: repeat=yes, repeat-delay=200, repeat-rate=50" || fail "input: $(cat $C/input)"
	shot keyboard
	click 504 112; key Home
	xset q | grep -q 'auto repeat:  off' && [ "$(value $C/input repeat)" = no ] && pass "key repeat Off: X's auto repeat off, repeat=no" || fail "off: $(xset q | grep 'auto repeat:')"
	head -1 $C/input | grep -q '^# Keyboard & Trackpad' && pass "input starts with its comment" || fail "header: $(head -1 $C/input)"
	sudo rm -f $R/ran
	click 352 359 1.5
	[ "$(sudo tail -1 $R/ran 2>/dev/null)" = "g4-setup --keyboard nz-mac" ] && pass "Use at the Login Screen Too: helper ran g4-setup --keyboard nz-mac" ||
		fail "login layout: $(sudo cat $R/ran 2>&1)"
	shot keyboard-login
	xset r on; setxkbmap us
}

energy() {
	echo "== Energy Saver (the real g4-power, through pkexec)"
	sudo mkdir -p /etc/g4linux; printf 'adapter = automatic\nbattery = reduced\n' | sudo tee /etc/g4linux/energy > /dev/null
	sudo ln -sfn /etc/g4linux/energy $R/etc/g4linux/energy
	rm -f $C/lock
	start energy
	click 54 321 2
	grep -q '^battery = highest' /etc/g4linux/energy && grep -q '^adapter = automatic' /etc/g4linux/energy &&
		pass "battery Highest: pkexec /usr/bin/g4-power --set battery highest wrote /etc/g4linux/energy" || fail "energy: $(cat /etc/g4linux/energy)"
	click 54 224 2
	grep -q '^adapter = reduced' /etc/g4linux/energy && pass "adapter Reduced" || fail "energy: $(cat /etc/g4linux/energy)"
	shot energy
	click 334 515; key End
	[ "$(value $C/lock display-sleep)" = 0 ] && pass "display off after Never: lock's display-sleep=0" || fail "display-sleep: $(value $C/lock display-sleep)"
	key Home Right Right Right
	[ "$(value $C/lock display-sleep)" = 5 ] && pass "display off after 5 minutes: display-sleep=5" || fail "display-sleep: $(value $C/lock display-sleep)"
	combo 311 568 Down
	[ "$(value $C/lock require-password)" = 5 ] && pass "require the password after 5 seconds: require-password=5" || fail "require-password: $(value $C/lock require-password)"
	head -2 $C/lock | grep -q 'g4-lock' && [ "$(grep -c '=' $C/lock)" = 2 ] &&
		pass "a new lock file: its comment and only the two settings changed (g4-lock's defaults for the rest)" || fail "lock: $(cat $C/lock)"
	shot energy-display
}

lock() {
	echo "== Lock Screen"
	rm -f $C/lock $T/g4-lock.log
	printf '#!/bin/sh\necho "g4-lock $*" >> /tmp/g4s/g4-lock.log\n' > $T/bin/g4-lock; chmod 755 $T/bin/g4-lock
	start lock
	sleep 2
	pid=$(pgrep -f "savers/drift --window 0x" | head -1)
	[ -n "$pid" ] && pass "preview: drift runs with --window (pid $pid)" || fail "no drift preview: $(pgrep -af drift)"
	[ -n "$pid" ] && [ "$(ps -o ni= -p $pid | tr -d ' ')" = 19 ] && [ "$(ps -o pgid= -p $pid | tr -d ' ')" = "$pid" ] &&
		pass "preview: at nice 19, in a process group of its own (as g4-lock runs savers)" || fail "nice/pgid: $(ps -o ni=,pgid= -p $pid)"
	win=$(tr '\0' '\n' < /proc/$pid/environ 2>/dev/null | sed -n 's/^G4_SAVER_WINDOW=//p')
	[ -n "$win" ] && xwininfo -id "$win" 2>/dev/null | grep -q 'Width: 240' && pass "preview: its window ($win) is the pane's 240 x 180" || fail "window: $win $(xwininfo -id $win 2>&1 | grep -E 'Width|Height')"
	shot lock-drift
	click 95 109 1
	[ "$(value $C/lock saver)" = blank ] && pass "Black screen: saver=blank" || fail "saver: $(value $C/lock saver)"
	! pgrep -f "savers/drift --window" > /dev/null && pass "the preview's drift stopped" || fail "drift still running"
	click 100 152 2
	[ "$(value $C/lock saver)" = cube ] && pass "Spinning Cube: saver=cube" || fail "saver: $(value $C/lock saver)"
	shot lock-cube
	click 109 195 1
	[ "$(value $C/lock saver)" = drift ] && pass "Drifting Wallpaper again: saver=drift" || fail "saver: $(value $C/lock saver)"
	combo 313 318 Down 3
	[ "$(value $C/lock screen-saver)" = 5 ] && pass "start the screen saver after 5 minutes: screen-saver=5" || fail "screen-saver: $(value $C/lock screen-saver)"
	click 251 352
	[ "$(value $C/lock saver-on-battery)" = yes ] && pass "on battery too: saver-on-battery=yes" || fail "saver-on-battery: $(value $C/lock saver-on-battery)"
	combo 311 475 End
	[ "$(value $C/lock require-password)" = never ] && pass "require the password Never: require-password=never" || fail "require-password: $(value $C/lock require-password)"
	click 251 509
	[ "$(value $C/lock lock-on-lid)" = yes ] && pass "lock when the lid closes: lock-on-lid=yes" || fail "lock-on-lid: $(value $C/lock lock-on-lid)"
	click 313 542 1
	grep -qx "g4-lock --now" $T/g4-lock.log 2>/dev/null && pass "Lock Screen Now: g4-lock --now" || fail "lock now: $(cat $T/g4-lock.log 2>&1)"
	shot lock-lower
	# The settings g4-lock reads, and nothing else: its parser takes every line.
	[ "$(grep -v '^#' $C/lock | cut -d= -f1 | sort | tr '\n' ' ')" = "lock-on-lid require-password saver saver-on-battery screen-saver " ] &&
		pass "lock holds exactly the five settings changed" || fail "lock: $(cat $C/lock)"
	rm -f $T/bin/g4-lock
}

users() {
	echo "== Users & Login"
	rm -f $T/home/.face; sudo rm -f $R/ran $R/var/lib/g4linux/pictures/$ME.png
	start users
	click 431 205; key ctrl+a; type "Dylan Tester"; key Return; sleep 1.5
	[ "$(sudo tail -1 $R/ran 2>/dev/null)" = "usermod -c Dylan Tester -- $ME" ] && pass "full name: helper ran usermod -c 'Dylan Tester' -- $ME" || fail "name: $(sudo cat $R/ran 2>&1)"
	click 251 324 1.5
	grep -qx "autologin=$ME" $R/etc/g4linux/login.conf && pass "log in automatically: login.conf autologin=$ME" || fail "autologin: $(grep autologin $R/etc/g4linux/login.conf)"
	shot users-auto
	click 251 324 1.5
	grep -qx "autologin=" $R/etc/g4linux/login.conf && pass "automatic login off: autologin=" || fail "autologin off: $(grep autologin $R/etc/g4linux/login.conf)"
	click 203 125 1.5
	shot users-chooser
	key ctrl+l; type "$R/usr/share/g4linux/wallpapers/tasman.jpg"; key Return; sleep 2
	size=$(python3 -c "import struct; d=open('$T/home/.face','rb').read(); print('%dx%d' % struct.unpack('>II', d[16:24]) if d[:8]==b'\x89PNG\r\n\x1a\n' else 'not a PNG')" 2>&1)
	[ "$size" = 256x256 ] && pass "picture: ~/.face, a 256 x 256 PNG cut from the middle (the lock screen's)" || fail "face: $size"
	sudo cmp -s $T/home/.face $R/var/lib/g4linux/pictures/$ME.png && pass "picture: the login window's copy, /var/lib/g4linux/pictures/$ME.png" || fail "login copy missing"
	shot users-picture
	click 68 98 .8
	shot users-menu
	key Down Down Return; sleep 1.5
	[ ! -e $T/home/.face ] && sudo test ! -e $R/var/lib/g4linux/pictures/$ME.png && pass "Remove Picture: ~/.face and the login window's copy gone" || fail "remove: $(ls -la $T/home/.face 2>&1)"
}

password() {
	echo "== Change Password (a stand-in passwd with pam_passwdqc's prompts)"
	export G4_SETTINGS_PASSWD=/Users/dylandavies/Git/PowerBookG4/out/settings/vm/fake-passwd
	rm -f $T/passwd.log
	start users
	click 319 240 1
	# The dialog's entries, from where g4-wm put it (measured with it at 291,263).
	dlg() { local w x y; DX=0; DY=0
		for _ in $(seq 1 20); do w=$(timeout 3 xdotool search --onlyvisible --name '^Change Password$' 2>/dev/null | head -1); [ -n "$w" ] && break; sleep .25; done
		[ -n "$w" ] || { echo "(no Change Password window)"; return 1; }
		x=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left X: *//p'); y=$(xwininfo -id "$w" | sed -n 's/.*Absolute upper-left Y: *//p')
		DX=$((x - 291)); DY=$((y - 263)); }
	entry() { xdotool mousemove $((566 + DX)) $(($1 + DY)) click 1; sleep .2; key ctrl+a; type "$2"; }
	fill() { dlg; entry 340 "$1"; entry 374 "$2"; entry 408 "$3"; key Return; sleep "${4:-2.5}"; }
	fill old-secret LongEnough1 Different1 .8
	shot password-mismatch
	[ ! -e $T/passwd.log ] && pass "new and verify differ: refused before passwd runs" || fail "passwd ran on a mismatch"
	fill old-secret short short
	shot password-weak
	[ ! -e $T/passwd.log ] && pass "a weak new password: passwd refused it (its second 'Enter new password:' stops it)" || fail "weak accepted: $(cat $T/passwd.log)"
	fill wrong-old LongEnough1 LongEnough1
	shot password-wrong
	[ ! -e $T/passwd.log ] && pass "the wrong current password: not changed" || fail "changed with the wrong old one"
	fill old-secret Tasman-27-ok Tasman-27-ok 3
	shot password-done
	[ "$(cat $T/passwd.log 2>/dev/null)" = "old-secret -> Tasman-27-ok" ] && pass "changed: passwd got the old one, then the new one twice" || fail "passwd.log: $(cat $T/passwd.log 2>&1)"
	key Return
	unset G4_SETTINGS_PASSWD
}

datetime() {
	echo "== Date & Time"
	rm -f $C/clock; sudo rm -f $R/ran $R/set-time
	start datetime
	click 251 249 1
	[ "$(value $C/clock 24-hour)" = yes ] && pass "24-hour clock: clock has 24-hour=yes" || fail "clock: $(cat $C/clock 2>&1)"
	[ "$(root_prop _G4_OPEN)" = clock ] && pass "the menu bar's clock told (_G4_OPEN clock)" || fail "_G4_OPEN: $(root_prop _G4_OPEN)"
	click 251 217 1.5
	[ "$(sudo cat $R/ran 2>/dev/null | tr '\n' ';')" = "rc-update del chronyd default;" ] && [ ! -e $R/etc/runlevels/default/chronyd ] &&
		pass "network time off: chronyd out of the default runlevel" || fail "ntp: $(sudo cat $R/ran 2>&1)"
	shot datetime-manual
	click 272 250 1.2      # (Set…, in the row that came)
	shot datetime-set
	key Return; sleep 1.5
	t=$(sudo cat $R/set-time 2>/dev/null); now=$(date +%s)
	[ -n "$t" ] && [ $((now - t)) -lt 120 ] && [ $((t - now)) -lt 120 ] && pass "Set… (as it was): set-time $t, within the minute" || fail "set-time: '$t' now $now"
	combo 287 406 End; sleep 1.5      # (the Time Zone group, below the new row)
	[ "$(cat $R/etc/timezone)" = UTC ] && [ "$(readlink $R/etc/localtime)" = ../usr/share/zoneinfo/UTC ] && pass "region UTC: the time zone UTC" || fail "zone: $(cat $R/etc/timezone)"
	shot datetime-utc
	# Pacific by its place in the list (the regions, sorted as strcmp sorts them), from the top.
	n=$(grep -v '^#' /usr/share/zoneinfo/zone1970.tab | cut -f3 | grep / | cut -d/ -f1 | LC_ALL=C sort -u | grep -n '^Pacific$' | cut -d: -f1)
	combo 287 406 Home; for _ in $(seq 2 $n); do xdotool key Down; sleep .15; done; sleep .5
	combo 303 443 Home; xdotool key Down; sleep 1.8
	[ "$(cat $R/etc/timezone)" = Pacific/Auckland ] && pass "Pacific, then Auckland (arrowed past Apia: only the city it rests on is set)" || fail "zone: $(cat $R/etc/timezone)"
	[ "$(sudo grep -c . $R/ran)" = 1 ] || true
	click 251 217 1.5
	[ -e $R/etc/runlevels/default/chronyd ] && sudo grep -q "rc-service chronyd start" $R/ran && pass "network time on again: rc-update add, rc-service start" || fail "ntp on: $(sudo cat $R/ran)"
	shot datetime
}

wifi() {
	echo "== Wi-Fi and Software Update"
	start update
	click 561 150
	[ "$(root_prop _G4_OPEN)" = update ] && pass "Software Update…: the menu bar's window (_G4_OPEN update)" || fail "_G4_OPEN: $(root_prop _G4_OPEN)"
	click 373 150
	[ "$(root_prop _G4_OPEN)" = about ] && pass "About This PowerBook…: _G4_OPEN about" || fail "_G4_OPEN: $(root_prop _G4_OPEN)"
	xprop -root -remove _G4_OPEN
	click 122 18 1; click 153 300 1      # Show All, then Wi-Fi's picture
	[ "$(root_prop _G4_OPEN)" = wifi ] && pass "choosing Wi-Fi opens the menu bar's Wi-Fi window (_G4_OPEN wifi)" || fail "_G4_OPEN: $(root_prop _G4_OPEN)"
	xprop -root -remove _G4_OPEN
	click 306 143
	[ "$(root_prop _G4_OPEN)" = wifi ] && pass "Wi-Fi Settings…: _G4_OPEN wifi" || fail "_G4_OPEN: $(root_prop _G4_OPEN)"
}

search() {
	echo "== Show All, back and forward, search"
	start
	[ "$(title)" = "System Settings" ] && pass "opens at Show All" || fail "title: $(title)"
	shot home
	click 247 300 1
	[ "$(title)" = Sound ] && pass "Sound's picture opens Sound in place" || fail "title: $(title)"
	click 31 18 1
	[ "$(title)" = "System Settings" ] && pass "Back: Show All again" || fail "back: $(title)"
	click 71 18 1
	[ "$(title)" = Sound ] && pass "Forward: Sound again" || fail "forward: $(title)"
	click 122 18 1
	[ "$(title)" = "System Settings" ] && pass "Show All button" || fail "show all: $(title)"
	click 580 18; type bright; sleep .8
	shot search-bright
	key Return; sleep 1
	[ "$(title)" = Displays ] && pass "search 'bright', Return: Displays (its keywords have brightness)" || fail "search: $(title)"
	key ctrl+bracketleft; sleep .8
	[ "$(title)" = "System Settings" ] && pass "Command-[ goes back" || fail "cmd-[: $(title)"
	click 580 18; key ctrl+a; type "time zone"; sleep .8
	shot search-timezone
	key Return; sleep 1
	[ "$(title)" = "Date & Time" ] && pass "search 'time zone': Date & Time" || fail "search: $(title)"
}

for s in ${@:-desktop effects keyboard energy lock users password datetime wifi search}; do "$s"; done
$S stop > /dev/null
echo "== $ok passed, $bad failed"
[ $bad = 0 ]
