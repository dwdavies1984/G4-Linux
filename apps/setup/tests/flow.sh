#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# What Install G4 Linux and the Setup Assistant do, walked through with the keyboard as a
# person would, on a headless 1024x768 screen in the forge VM. Run by tests/run.sh flow
# (after tests/run.sh build). Each check prints ok or FAIL; the exit status counts FAILs.
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
SRC=$REPO/apps/setup
T=/tmp/g4setup
B=$T/build
R=$T/root
LOG=$T/flow.log
fails=0
ok() { echo "ok    $*"; }
bad() { echo "FAIL  $*"; fails=$((fails + 1)); }
check() { local what=$1; shift; if "$@"; then ok "$what"; else bad "$what"; fi; }
page_is() {
	for _ in $(seq $(( ${3:-6} * 10 ))); do [ "$(grep '^page: ' "$1" | tail -n 1)" = "page: $2" ] && return 0; sleep .1; done
	return 1
}
stop() { pkill -f "$B/g4-installer"; pkill -f "$B/g4-setup-assistant"; sleep .4; }
DPY=${G4SETUP_DISPLAY:-:61}; BR=$HOME/work/buildroot-ppc; OUT=$REPO/out/setup
. <(sed -n '/^export /p; /^settings_ini()/p; /^pretend() {/,/^}/p; /^xstart() {/,/^}/p; /^wm() /p; /^first_row() {/,/^}/p; /^continue_btn() {/,/^}/p' "$SRC/tests/run.sh")
settings_ini
pretend
xstart 1024x768; wm

echo "== Install G4 Linux"
to_ready() {   # to_ready SCENARIO: start, and go on to "Ready to Install"
	: > "$FAKE_LOG"
	FAKE_SCENARIO=$1 FAKE_SPEED=.05 setsid $B/g4-installer > $LOG 2>&1 < /dev/null &
	page_is $LOG intro 10; sleep 2; xdotool key Return; page_is $LOG licence; xdotool key Return; page_is $LOG dest; sleep 1
	xdotool key Return; sleep .5
	[ "$(grep '^page: ' $LOG | tail -n 1)" = "page: macos" ] && { xdotool key Return; sleep .4; }
	page_is $LOG ready
}
to_ready macos-free
check "Mac OS X with room beside it: the free space is offered first, and Mac OS X's page comes" grep -q '^page: macos' $LOG
xdotool key Return; sleep 1; xdotool key Escape; sleep .8
check "Cancel at the sheet: g4-install isn't run at all" test ! -s "$FAKE_LOG"
xdotool key Return; sleep 1; xdotool key Return
page_is $LOG done 20
check "Install (the free space): CONFIRM names the layout and the disk" grep -qx 'CONFIRM=free /dev/sda' "$FAKE_LOG"
check "...and no account is asked for (the Setup Assistant makes it)" grep -qx 'USERNAME=' "$FAKE_LOG"
check "...and it ends on Summary" grep -q '^page: done' $LOG
stop

to_ready macos-full
xdotool key Return; sleep 1; xdotool key Return; sleep 1
check "Erasing: Return at the sheet cancels, nothing is sent" test ! -s "$FAKE_LOG"
check "...and the installer stays on Ready to Install" test "$(grep '^page: ' $LOG | tail -n 1)" = "page: ready"
xdotool key Return; sleep 1; xdotool key Tab Return
page_is $LOG done 20
check "Erase and Install (Tab, then Return): CONFIRM=erase /dev/sda" grep -qx 'CONFIRM=erase /dev/sda' "$FAKE_LOG"
stop

to_ready fail
xdotool key Return; sleep 1; xdotool key Return
page_is $LOG failed 20
check "A failure part way shows the failure page" grep -q '^page: failed' $LOG
stop

: > "$FAKE_LOG"
FAKE_SCENARIO=blank setsid $B/g4-installer > $LOG 2>&1 < /dev/null &
page_is $LOG intro 10; sleep 2; xdotool key Return; page_is $LOG licence; xdotool key Return; page_is $LOG dest; sleep 1
xdotool key Return; page_is $LOG ready; xdotool key Return; sleep 1; xdotool key Tab Return
page_is $LOG done 20
check "An empty disk and a USB stick: the Mac's own disk is chosen, not the stick" grep -qx 'DISK=/dev/sda' "$FAKE_LOG"
stop

# A slow CD: the disks come while Introduction is up, and the only disk is too small.
: > "$FAKE_LOG"
FAKE_SCENARIO=small FAKE_PROBE_DELAY=2 setsid $B/g4-installer > $LOG 2>&1 < /dev/null &
page_is $LOG intro 10; w=$(xdotool search --sync --onlyvisible --name "Install G4 Linux" | head -n 1)
w1=$(xwininfo -id "$w" | awk '/Width:/ { print $2 }'); sleep 4; w2=$(xwininfo -id "$w" | awk '/Width:/ { print $2 }')
check "A slow CD, the disks found while Introduction is up: the window keeps its width ($w1 px, then $w2 px)" test "$w1" = "$w2"
xdotool key Return
check "...and Continue still goes on, though no disk is big enough" page_is $LOG licence
xdotool key Return; page_is $LOG dest; sleep 1; xdotool key Return; sleep 1
check "...and Destination keeps it there, saying the disk is too small" test "$(grep '^page: ' $LOG | tail -n 1)" = "page: dest"
stop

echo "== The Setup Assistant, before the login window (changing nothing)"
G4_SETUP_DRY=1 G4_IWD_BUS=session dbus-run-session -- bash -c "
	python3 $REPO/scripts/tests/mock-iwd.py > $T/iwd.log 2>&1 &
	sleep 1
	exec $B/g4-setup-assistant --system" > $LOG 2>&1 < /dev/null &
page_is $LOG welcome 10; sleep 2
xdotool key Return; page_is $LOG region; sleep .6
# Australia, then Adelaide
xdotool key Down; sleep .3
xdotool key Return; page_is $LOG keyboard
sleep .5
xdotool key Return; page_is $LOG wifi; sleep 2
first_row 1024 768; sleep .6
xdotool type --delay 20 'g4linux2026'; xdotool key Return; sleep 2.5
check "Wi-Fi: \"Kiwi Home\" joined with the password typed in the card" grep -q 'joined Kiwi Home' $T/iwd.log
continue_btn 1024 768; page_is $LOG account
xdotool type --delay 15 'Mere Tasman'; xdotool key Tab Tab; xdotool type --delay 15 'abc'; xdotool key Tab; xdotool type --delay 15 'abc'
xdotool key Return; sleep .6
check "A password shorter than 4: stays on the account page" test "$(grep '^page: ' $LOG | tail -n 1)" = "page: account"
# (the password field has the keyboard again: typed afresh, then Verify)
xdotool key ctrl+a; xdotool type --delay 15 'kauri27'; xdotool key Tab ctrl+a; xdotool type --delay 15 'kauri27'
xdotool key Return
page_is $LOG ready 30
check "It reaches the login window's hand-over" grep -q '^page: ready' $LOG
check "Keyboard: the ISO keyboard in Australia -> British" grep -q 'g4-setup --keyboard gb-mac' $LOG
check "Time zone: Australia's (Sydney)" grep -q -- '--timezone Australia/Sydney' $LOG
check "Computer name from the first name: meres-powerbook" grep -q -- '--hostname meres-powerbook' $LOG
check "Formats: en_AU" grep -q 'LANG="en_AU.UTF-8"' $LOG
check "The account: useradd ... mere, in wheel" grep -qE 'useradd -m -c Mere Tasman -G wheel.* mere$' $LOG
check "The password: chpasswd (never on a command line)" bash -c "grep -q 'would run: chpasswd$' $LOG && ! grep -q kauri27 $LOG"
check "The keychain, from that password" grep -q 'would make the keychain of mere' $LOG
check "The marker for after the film" grep -q 'setup-user' $LOG
check "setup-pending and the service's start-up link go" grep -q 'would remove .*setup-pending' $LOG
xdotool key Return; sleep 1
check "Continue on the last page hands the first session to g4-dm (once, through its pipe)" grep -q "would hand mere's first session to the login screen" $LOG
check "Continue on the last page ends it (the login window next)" bash -c "! pgrep -f '^$B/g4-setup-assistant' >/dev/null"
stop

echo "== The Setup Assistant, after the welcome film"
rm -rf $T/config/g4linux; mkdir -p $T/config/g4linux
start=$(date +%s%N)
$B/g4-setup-assistant --after-film > $LOG 2>&1
ms=$(( ($(date +%s%N) - start) / 1000000 ))
check "No marker: it exits at once, with no window (${ms} ms)" bash -c "[ $ms -lt 1500 ] && ! grep -q '^page:' $LOG"
echo marker > $T/config/g4linux/setup-user
G4_SETUP_ONLINE=1 setsid $B/g4-setup-assistant --after-film > $LOG 2>&1 < /dev/null &
page_is $LOG appearance 10; sleep 2
check "Already online: Wi-Fi is left out" bash -c "! grep -q '^page: wifi' $LOG"
# Dark: the middle picture (the screen is 1024x768)
xdotool mousemove 512 340 click 1; sleep .5
# (a window manager may take the first click to bring the window forward)
[ -e $T/config/g4linux/appearance ] || { xdotool click 1; sleep .5; }
check "Dark, written where System Settings writes it" grep -qx 'mode=dark' $T/config/g4linux/appearance
xdotool key Return; page_is $LOG wallpaper; sleep 1
check "The wallpaper page starts on Aoraki at sunset, and saves nothing unless changed" test ! -e $T/config/g4linux/wallpaper
xdotool key Return; page_is $LOG diagnostics; sleep .6
xdotool key Return; page_is $LOG done; sleep .6
check "Help Improve G4 Linux: off unless ticked" grep -qx 'share=no' $T/config/g4linux/diagnostics
check "...and nothing sent" bash -c "! grep -q 'pkexec' $LOG"
xdotool key Return; sleep 1
check "Get Started: the marker goes, and it ends" bash -c "[ ! -e $T/config/g4linux/setup-user ] && ! pgrep -f '^$B/g4-setup-assistant' >/dev/null"
stop
pkill -f "g4s/wm/g4-wm"; pkill -f "Xvfb $DPY "
echo "== $fails failed"
exit $fails
