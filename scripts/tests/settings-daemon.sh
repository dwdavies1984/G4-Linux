#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# g4-settingsd, which applies System Settings' choices at each login and keeps them
# applied: on the VM's headless screens.
#   - Xvfb :78: the keyboard (layout, repeat), the alert bell, and pointers. Xvfb has no
#     libinput devices, so its XTEST pointer is given xf86-input-libinput's properties
#     (the same names, types and formats) for g4-settingsd to find and set.
#   - the dummy X server :79 (settings-displays.sh start): screens unplugged and plugged
#     in again, and the night tint.
#   - a pretend /proc/asound and /dev/snd: the sound output following a USB card.
# First: scripts/tests/settings-app.sh build && ... root; settings-displays.sh start
#   bin/forge run scripts/tests/settings-daemon.sh
set -u
T=/tmp/g4s
R=$T/root
C=$T/config/g4linux
D=$T/build/g4settingsd-test
export HOME=$T/home XDG_CONFIG_HOME=$T/config G4_SETTINGS_ROOT=$R
ok=0; bad=0
pass() { echo "PASS  $*"; ok=$((ok + 1)); }
fail() { echo "FAIL  $*"; bad=$((bad + 1)); }
# (A copy by a name of its own, so the pkill below stops only these.)
cp $T/build/g4-settingsd $D
mkdir -p $C

echo "== --once on :78: the keyboard, the bell, the pointer"
export DISPLAY=:78
# Xvfb forgets everything when its last client goes (a real session always has some):
# a client held open meanwhile.
xdpyinfo > /dev/null 2>&1 || { echo "(no Xvfb on :78: scripts/tests/settings-app.sh start)"; exit 1; }
( exec xev -root > /dev/null 2>&1 ) &
holder=$!
sleep .5
setxkbmap us; xset r rate 660 25; xset b 50
P="Virtual core XTEST pointer"
xinput set-prop --type=int --format=8 "$P" "libinput Tapping Enabled" 1
xinput set-prop --type=float "$P" "libinput Accel Speed" 0
xinput set-prop --type=int --format=8 "$P" "libinput Natural Scrolling Enabled" 0
printf 'layout=gb-mac\nrepeat=yes\nrepeat-delay=300\nrepeat-rate=40\ntap-to-click=no\ntracking-speed=-50\nnatural-scrolling=yes\n' > $C/input
printf 'alert-volume=30\n' > $C/sound
$D --once
setxkbmap -query | grep -q '^layout: *gb$' && setxkbmap -query | grep -q '^variant: *mac$' && pass "layout gb-mac: gb, variant mac" || fail "layout: $(setxkbmap -query | tr '\n' ' ')"
xset q | grep -q 'auto repeat delay:  300    repeat rate:  40' && pass "key repeat: 300 ms, 40 a second" || fail "repeat: $(xset q | grep 'repeat delay')"
xset q | grep -q 'bell percent:  30' && pass "alert bell: 30 percent" || fail "bell: $(xset q | grep bell)"
props=$(xinput list-props "$P")
echo "$props" | grep -q 'libinput Tapping Enabled ([0-9]*):[[:space:]]*0$' && pass "tap to click off on the pointer with libinput's tapping" || fail "tap: $(echo "$props" | grep Tapping)"
echo "$props" | grep -q 'libinput Accel Speed ([0-9]*):[[:space:]]*-0.5' && pass "tracking speed -50: Accel Speed -0.5" || fail "speed: $(echo "$props" | grep Accel)"
echo "$props" | grep -q 'libinput Natural Scrolling Enabled ([0-9]*):[[:space:]]*1$' && pass "natural scrolling on" || fail "natural: $(echo "$props" | grep Natural)"

echo "== Only what the file has: someone who never changed a setting keeps X's"
xset r rate 500 33; printf 'layout=gb-mac\n' > $C/input
$D --once
xset q | grep -q 'auto repeat delay:  500    repeat rate:  33' && pass "no repeat settings in the file: X's left alone" || fail "repeat touched: $(xset q | grep 'repeat delay')"

echo "== Watching on :78"
printf 'layout=nz-mac\nrepeat=yes\nrepeat-delay=250\nrepeat-rate=30\ntap-to-click=yes\ntracking-speed=40\nnatural-scrolling=no\n' > $C/input.new
setsid $D > $T/settingsd78.log 2>&1 < /dev/null &
sleep 1.5
mv $C/input.new $C/input; sleep 1
setxkbmap -query | grep -q '^layout: *nz$' && xset q | grep -q 'repeat delay:  250' && pass "the input file changed: applied at once (nz, 250 ms)" || fail "watch input: $(setxkbmap -query | grep layout) $(xset q | grep 'repeat delay')"
xinput list-props "$P" | grep -q 'Accel Speed ([0-9]*):[[:space:]]*0.4' && pass "and the pointer's speed (0.4)" || fail "watch speed: $(xinput list-props "$P" | grep Accel)"
# A device coming back (as one plugged in): X gives it its own settings; g4-settingsd puts ours back.
xinput set-prop "$P" "libinput Accel Speed" -1; xinput set-prop "$P" "libinput Tapping Enabled" 0
# (A new keyboard and pointer pair, as a USB mouse plugged in brings: XInput's XISlaveAdded.)
xinput create-master G4Test; sleep 1.5
props=$(xinput list-props "$P")
echo "$props" | grep -q 'Accel Speed ([0-9]*):[[:space:]]*0.4' && echo "$props" | grep -q 'Tapping Enabled ([0-9]*):[[:space:]]*1$' &&
	pass "a device plugged in: the pointers' speed and tapping set again (XInput hierarchy event)" || fail "hotplug: $(echo "$props" | grep -E 'Accel|Tapping')"
xinput remove-master "G4Test pointer" 2>/dev/null
pkill -f "$D"; sleep .3

echo "== Sound output: a USB card unplugged and back (pretend /proc/asound, /dev/snd)"
sudo mkdir -p $R/proc/asound/card0 $R/proc/asound/card1 $R/dev/snd
echo PMac | sudo tee $R/proc/asound/card0/id > /dev/null; echo Headset | sudo tee $R/proc/asound/card1/id > /dev/null
sudo touch $R/dev/snd/controlC0 $R/dev/snd/controlC1
rm -f $HOME/.asoundrc; printf 'output=Headset\n' > $C/sound
setsid $D > $T/settingsd-snd.log 2>&1 < /dev/null &
sleep 1.5
grep -q 'defaults.pcm.card "Headset"' $HOME/.asoundrc 2>/dev/null && pass "at login, the Headset chosen and there: ~/.asoundrc names it" || fail "asoundrc: $(cat $HOME/.asoundrc 2>&1)"
sudo rm -rf $R/proc/asound/card1 $R/dev/snd/controlC1; sleep 2.5
[ ! -e $HOME/.asoundrc ] && pass "unplugged: ~/.asoundrc gone (the Mac's own sound)" || fail "still: $(cat $HOME/.asoundrc)"
sudo mkdir -p $R/proc/asound/card1; echo Headset | sudo tee $R/proc/asound/card1/id > /dev/null; sudo touch $R/dev/snd/controlC1; sleep 2.5
grep -q 'defaults.pcm.card "Headset"' $HOME/.asoundrc 2>/dev/null && pass "plugged in again: back to the Headset" || fail "not back: $(cat $HOME/.asoundrc 2>&1)"
pkill -f "$D"; sleep .3
printf 'pcm.!default { type hw card 0 }\n' > $HOME/.asoundrc
$D --once
grep -q 'type hw' $HOME/.asoundrc && pass "a person's own ~/.asoundrc is left alone" || fail "overwrote: $(cat $HOME/.asoundrc)"
rm -f $HOME/.asoundrc $C/sound

echo "== Screens on :79 (the dummy server): unplugged, and plugged in again"
export DISPLAY=:79 G4_SETTINGS_BUILTIN=DUMMY0
if xdpyinfo > /dev/null 2>&1; then
	pkill -f "$T/build/g4-settings( |$)"
	xrandr --output DUMMY0 --mode 1024x768 --pos 0x0 --output DUMMY1 --mode 1024x768 --pos 1024x0
	printf '[Screens DUMMY0 DUMMY1]\nDUMMY0=1024x768@60.00+0+0\nDUMMY1=1024x768@60.00+0+768\nprimary=DUMMY0\n\n[Night Tint]\nmode=off\nwarmth=50\nfrom=21:00\nto=07:00\n' > $C/displays
	setsid $D > $T/settingsd79.log 2>&1 < /dev/null &
	sleep 1.5
	g() { xrandr | sed -n "s/^$1 connected \(primary \)\{0,1\}\([0-9x+]*\).*/\2/p"; }
	[ "$(g DUMMY1)" = 1024x768+0+768 ] && pass "at login: the saved arrangement (the external below)" || fail "login: $(g DUMMY1)"
	# (back beside it, for what follows: a change of place alone isn't a change of screens)
	sed -i 's/^DUMMY1=1024x768@60.00+0+768/DUMMY1=1024x768@60.00+1024+0/' $C/displays
	xrandr --output DUMMY1 --mode 1024x768 --pos 1024x0
	# (The dummy driver's outputs stay connected once they've had a mode, so no unplugging
	# here: a third screen, DUMMY2, is plugged in, with an arrangement saved for all three.)
	printf '\n[Screens DUMMY0 DUMMY1 DUMMY2]\nDUMMY0=1024x768@60.00+0+0\nDUMMY1=1024x768@60.00+1024+0\nDUMMY2=800x600@60.32+0+768\nprimary=DUMMY0\n' >> $C/displays
	sleep 1
	# (On the dummy driver an output connects when it's given a mode: here at the right.)
	xrandr --addmode DUMMY2 800x600; xrandr --addmode DUMMY2 1024x768
	xrandr --output DUMMY2 --mode 1024x768 --right-of DUMMY1
	for _ in $(seq 1 10); do sleep .5; [ "$(g DUMMY2)" = 800x600+0+768 ] && break; done
	[ "$(g DUMMY2)" = 800x600+0+768 ] && [ "$(g DUMMY1)" = 1024x768+1024+0 ] &&
		pass "a third screen plugged in: turned on where it was arranged (800x600, below the built-in)" || fail "plug: $(g DUMMY1) $(g DUMMY2)"
	# The night tint at hours that include now, then hours that don't (the file changes: applied at once).
	gm() { xrandr --verbose | sed -n '/^DUMMY0 /,/^[A-Z]/p' | sed -n 's/^\tGamma: *//p' | head -1; }
	from=$(date -d '-2 min' +%H:%M); to=$(date -d '+5 min' +%H:%M)
	sed -i "s/^mode=.*/mode=scheduled/; s/^from=.*/from=$from/; s/^to=.*/to=$to/" $C/displays; sleep 1.5
	[ "$(gm)" != 1.0:1.0:1.0 ] && pass "night tint scheduled $from-$to: warm now ($(gm))" || fail "tint: $(gm)"
	from=$(date -d '+5 min' +%H:%M); to=$(date -d '+10 min' +%H:%M)
	sed -i "s/^from=.*/from=$from/; s/^to=.*/to=$to/" $C/displays; sleep 1.5
	[ "$(gm)" = 1.0:1.0:1.0 ] && pass "scheduled $from-$to: straight now" || fail "tint off: $(gm)"
	pkill -f "$D"
	cat $T/settingsd79.log
else
	echo "(no dummy server on :79: scripts/tests/settings-displays.sh start)"
fi
rm -f $D
kill $holder 2>/dev/null
echo "== $ok passed, $bad failed"
[ $bad = 0 ]
