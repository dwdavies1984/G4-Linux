#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Install G4 Linux (g4-installer) and the Setup Assistant on headless screens in the forge
# VM (x86-64): the build root's G4 theme, icons and Inter; a pretend system in /tmp/g4setup
# (G4 Linux's wallpapers, models.txt, an ADB keyboard of the ISO kind, the zone table);
# the installer driving tests/fake-install instead of g4-install; the assistant changing
# nothing (G4_SETUP_DRY) and joining Wi-Fi through scripts/tests/mock-iwd.py.
#
#   apps/setup/tests/run.sh build            compile both into /tmp/g4setup/build
#   apps/setup/tests/run.sh shots [SIZES]    every screen at each size (default 1024x768
#                                            1280x854 1440x900) -> out/setup/SIZE/*.png
#   apps/setup/tests/run.sh flow             each walked through with the keyboard, as a
#                                            person would, checking what it asked for
# Run in the VM: bin/forge run apps/setup/tests/run.sh build
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
SRC=$REPO/apps/setup
T=/tmp/g4setup
B=$T/build
R=$T/root
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/setup
DPY=${G4SETUP_DISPLAY:-:61}
mkdir -p $T/home $T/config/gtk-3.0 $T/runtime $OUT
chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/config XDG_RUNTIME_DIR=$T/runtime XDG_CACHE_HOME=$T/home/.cache
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=C.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0 TZ=Pacific/Auckland
export G4_SETUP_ROOT=$R G4_SETUP_DATA=$R/usr/share/g4linux G4_SETUP_MODEL=${G4_SETUP_MODEL:-PowerBook6,2} G4_SETUP_SAY_PAGE=1
export G4_INSTALL_BACKEND=$SRC/tests/fake-install FAKE_LOG=$T/fake-install.log
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
settings_ini() { printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = %s\n' "${1:-false}" > $T/config/gtk-3.0/settings.ini; }
settings_ini

pretend() {
	rm -rf $R && mkdir -p $R/usr/share/g4linux/setup $R/usr/share/zoneinfo $R/proc/bus/input $R/etc/env.d \
		$R/etc/g4linux $R/etc/runlevels/default
	cp -a $REPO/branding/art/wallpapers/g4 $R/usr/share/g4linux/wallpapers
	cp $REPO/branding/system/models.txt $REPO/branding/art/welcome-g4.png $R/usr/share/g4linux/
	cp $SRC/COPYING $R/usr/share/g4linux/setup/
	cp /usr/share/zoneinfo/zone1970.tab $R/usr/share/zoneinfo/
	echo "# g4-install" > $R/etc/g4linux/setup-pending
	ln -sf /etc/init.d/g4-setup-assistant $R/etc/runlevels/default/g4-setup-assistant
	# A 12-inch PowerBook's keyboard, as the kernel's adbhid lists it: handler 0xC4, the ISO kind
	# (another model: a plain USB keyboard, which says nothing of its kind).
	if [ "${G4_SETUP_MODEL#PowerBook}" = "$G4_SETUP_MODEL" ]; then
		printf 'I: Bus=0003 Vendor=046d Product=c31c Version=0110\nN: Name="USB Keyboard"\nH: Handlers=sysrq kbd event1 leds\nB: EV=120013\n' > $R/proc/bus/input/devices
		return
	fi
	cat > $R/proc/bus/input/devices <<'DEV'
I: Bus=0019 Vendor=0000 Product=0001 Version=0000
N: Name="Power Button"
H: Handlers=kbd event0
B: EV=3

I: Bus=0017 Vendor=0001 Product=22c4 Version=0100
N: Name="ADB keyboard"
P: Phys=adb2:2.c4/input
H: Handlers=sysrq kbd event1 leds
B: EV=120013

I: Bus=0017 Vendor=0001 Product=03c4 Version=0100
N: Name="ADB Powerbook buttons"
H: Handlers=kbd event2
B: EV=100003
DEV
}

xstart() {   # xstart WxH [desktop]: a fresh X server of that size (with the wallpaper on it)
	pkill -f "Xvfb $DPY " 2>/dev/null; sleep .5
	setsid Xvfb $DPY -screen 0 "${1}x24" -nolisten tcp +extension RANDR > $T/xvfb.log 2>&1 < /dev/null &
	for _ in $(seq 50); do xdpyinfo > /dev/null 2>&1 && break; sleep .1; done
	[ "${2:-}" = desktop ] && display -window root -resize "${1}^" -gravity center -extent "$1" \
		$R/usr/share/g4linux/wallpapers/aoraki-dusk.jpg 2>/dev/null
}
wm() { setsid /tmp/g4s/wm/g4-wm > $T/wm.log 2>&1 < /dev/null & sleep 1; }
stop() { pkill -f "$B/g4-installer" ; pkill -f "$B/g4-setup-assistant"; sleep .4; }
shot() { import -window root "$1"; echo "   ${1#$REPO/}"; }
page_is() {   # page_is LOG ID [SECONDS]: wait until the app says it's showing ID
	for _ in $(seq $(( ${3:-6} * 10 ))); do [ "$(grep '^page: ' "$1" | tail -n 1)" = "page: $2" ] && return 0; sleep .1; done
	echo "   (still not at $2: $(grep '^page: ' "$1" | tail -n 1))"; return 1
}
# The assistant's Continue: the card is the screen's 70% by 76%, within 690-820 by 560-640.
continue_btn() {
	local w=$1 h=$2 cw ch
	cw=$(( w * 70 / 100 )); [ $cw -lt 690 ] && cw=690; [ $cw -gt 820 ] && cw=820
	ch=$(( h * 76 / 100 )); [ $ch -lt 560 ] && ch=560; [ $ch -gt 640 ] && ch=640
	xdotool mousemove $(( (w + cw) / 2 - 82 )) $(( (h + ch) / 2 - 34 )) click 1
}
# The first row of a list that starts where Country or Region's and Wi-Fi's do.
first_row() {
	local w=$1 h=$2 ch
	ch=$(( h * 76 / 100 )); [ $ch -lt 560 ] && ch=560; [ $ch -gt 640 ] && ch=640
	xdotool mousemove $(( w / 2 )) $(( (h - ch) / 2 + 199 )) click 1
}
win_of() { xdotool search --sync --onlyvisible --name "$1" 2>/dev/null | tail -n 1; }
# click_in WINDOW X Y: from the window's right and bottom edges when X or Y is negative.
click_in() {
	local w=$1 x y wd ht
	eval "$(xdotool getwindowgeometry --shell "$w")"
	x=$2; y=$3; [ "$x" -lt 0 ] && x=$((WIDTH + x)); [ "$y" -lt 0 ] && y=$((HEIGHT + y))
	xdotool mousemove $((X + x)) $((Y + y)) click 1
}

installer_shots() {   # installer_shots SIZE DIR
	local size=$1 d=$2 log=$T/installer.log
	xstart "$size" desktop; wm
	FAKE_SCENARIO=macos-free FAKE_SPEED=1.2 setsid $B/g4-installer > $log 2>&1 < /dev/null &
	page_is $log intro 10; sleep 2; shot $d/i01-introduction.png
	xdotool key Return; page_is $log licence; sleep .8; shot $d/i02-licence.png
	xdotool key Return; page_is $log dest; sleep 1.5; shot $d/i03-destination-beside-macos.png
	# (the free space beside Mac OS X is chosen first, so Mac OS X's page comes next)
	xdotool key Return
	page_is $log macos; sleep .8; shot $d/i04-macos-one-key-away.png
	xdotool key Return; page_is $log ready; sleep .8; shot $d/i05-ready.png
	xdotool key Return; sleep 1.5; shot $d/i06-confirm-install-beside.png
	# the sheet: Return installs (the free space; Mac OS X stays)
	xdotool key Return; sleep 1
	page_is $log install 5; sleep 4; shot $d/i07-installing.png
	page_is $log done 60; sleep 1; shot $d/i08-done.png
	stop
	# Erase: a disk with Mac OS X and no room beside it
	FAKE_SCENARIO=macos-full FAKE_SPEED=.2 setsid $B/g4-installer > $log 2>&1 < /dev/null &
	page_is $log intro 10; sleep 2; xdotool key Return; page_is $log licence; xdotool key Return; page_is $log dest; sleep 1.5
	shot $d/i09-destination-erase-warning.png
	xdotool key Return; page_is $log ready; sleep .8; xdotool key Return; sleep 1.5
	shot $d/i10-confirm-erase-and-install.png
	xdotool key Escape; sleep .6
	stop
	# A failed install
	FAKE_SCENARIO=fail FAKE_SPEED=.2 setsid $B/g4-installer > $log 2>&1 < /dev/null &
	page_is $log intro 10; sleep 2; xdotool key Return; page_is $log licence; xdotool key Return; page_is $log dest; sleep 1
	xdotool key Return; page_is $log macos; xdotool key Return; page_is $log ready; xdotool key Return; sleep 1.2
	xdotool key Return
	page_is $log failed 30; sleep .8; shot $d/i11-failed.png
	stop
	# On battery, an empty disk and a USB stick
	FAKE_SCENARIO=blank FAKE_POWER=no setsid $B/g4-installer > $log 2>&1 < /dev/null &
	page_is $log intro 10; sleep 2; shot $d/i12-introduction-on-battery.png
	xdotool key Return; page_is $log licence; xdotool key Return; page_is $log dest; sleep 1.2
	shot $d/i13-destination-empty-disk.png
	stop
	pkill -f "g4s/wm/g4-wm" 2>/dev/null
}

assistant_shots() {   # assistant_shots SIZE DIR
	local size=$1 d=$2 log=$T/assistant.log
	# Before the login window: no window manager, as root would see it (here: changing nothing).
	xstart "$size"
	pretend
	G4_SETUP_DRY=1 G4_IWD_BUS=session dbus-run-session -- bash -c "
		python3 $REPO/scripts/tests/mock-iwd.py > $T/iwd.log 2>&1 &
		sleep 1
		exec $B/g4-setup-assistant --system" > $log 2>&1 < /dev/null &
	page_is $log welcome 10; sleep 1.4; shot $d/a01-welcome.png
	xdotool key Return; page_is $log region; sleep 1; shot $d/a02-region.png
	xdotool key Return; page_is $log keyboard; sleep 1; shot $d/a03-keyboard.png
	xdotool key Return; page_is $log wifi; sleep 2; shot $d/a04-wifi.png
	stop
	# Wi-Fi with a network chosen and its password typed; then the account, filled in
	G4_SETUP_DRY=1 G4_IWD_BUS=session dbus-run-session -- bash -c "
		python3 $REPO/scripts/tests/mock-iwd.py > $T/iwd.log 2>&1 &
		sleep 1
		exec $B/g4-setup-assistant --system --page wifi" > $log 2>&1 < /dev/null &
	page_is $log wifi 10; sleep 2
	# the list's first row ("Kiwi Home"), clicked, then its password
	first_row ${size%x*} ${size#*x}; sleep .8
	xdotool type --delay 30 'g4linux2026'; sleep .5; shot $d/a05-wifi-password.png
	xdotool key Return; sleep 2.5; shot $d/a06-wifi-joined.png
	stop
	G4_SETUP_DRY=1 setsid $B/g4-setup-assistant --system --page account > $log 2>&1 < /dev/null &
	page_is $log account 10; sleep 1; shot $d/a07-account-empty.png
	xdotool type --delay 25 'Dylan Davies'; xdotool key Tab Tab; xdotool type --delay 25 'tasman27'; xdotool key Tab
	xdotool type --delay 25 'tasman27'; sleep .5; shot $d/a08-account-filled.png
	# the picture: the Tasman photographs, in a circle (from the Verify field: back four to it)
	xdotool key shift+Tab shift+Tab shift+Tab shift+Tab space; sleep 1; shot $d/a08b-account-picture.png
	xdotool key Right Return; sleep .8; shot $d/a08c-account-picture-chosen.png
	continue_btn ${size%x*} ${size#*x}
	page_is $log making 5; sleep 1.5; shot $d/a09-setting-up.png
	page_is $log ready 20; sleep 1; shot $d/a10-ready.png
	stop

	# After the welcome film, as the person (a window manager now, the desktop behind)
	xstart "$size" desktop; wm
	rm -rf $T/config/g4linux; mkdir -p $T/config/g4linux
	echo marker > $T/config/g4linux/setup-user
	G4_SETUP_ONLINE=0 G4_IWD_BUS=session dbus-run-session -- bash -c "
		python3 $REPO/scripts/tests/mock-iwd.py > $T/iwd.log 2>&1 &
		sleep 1
		exec $B/g4-setup-assistant --after-film" > $log 2>&1 < /dev/null &
	page_is $log wifi 10; sleep 2; shot $d/a11-after-film-wifi.png
	xdotool key Return; page_is $log appearance; sleep 1; shot $d/a12-appearance.png
	xdotool key Return; page_is $log wallpaper; sleep 1.2; shot $d/a13-wallpaper.png
	xdotool key Return; page_is $log diagnostics; sleep 1; shot $d/a14-help-improve.png
	xdotool key Return; page_is $log done; sleep 1; shot $d/a15-done.png
	stop
	# Dark, purple, and another photograph, chosen as a person would (the second picture)
	echo marker > $T/config/g4linux/setup-user
	printf 'mode=dark\naccent=purple\n' > $T/config/g4linux/appearance
	settings_ini; sed -i 's/G4$/G4/' $T/config/gtk-3.0/settings.ini
	G4_SETUP_ONLINE=1 setsid $B/g4-setup-assistant --after-film --page appearance > $log 2>&1 < /dev/null &
	page_is $log appearance 10; sleep 1; shot $d/a16-appearance-dark-chosen.png
	stop
	pkill -f "g4s/wm/g4-wm" 2>/dev/null
}

case "${1:-}" in
build)
	rm -rf $B && mkdir -p $B && cp -a $SRC/. $B/ && cd $B || exit 1
	make -j8 CFLAGS="-O2 -g" all > build.log 2>&1
	echo "make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"
	grep -E 'warning|error' build.log | head -20
	[ -x /tmp/g4s/wm/g4-wm ] || { mkdir -p /tmp/g4s/wm && cp -a $REPO/apps/wm/. /tmp/g4s/wm/ && (cd /tmp/g4s/wm && make -s CFLAGS="-O1"); }
	ls -la $B/g4-installer $B/g4-setup-assistant | awk '{print $5, $9}' ;;
shots)
	# (G4_SETUP_MODEL=PowerMac6,1 run.sh shots 1024x768: an iMac G4's, into out/setup/1024x768-PowerMac6,1)
	shift
	tag=""; [ "$G4_SETUP_MODEL" != PowerBook6,2 ] && tag="-$G4_SETUP_MODEL"
	for size in ${*:-1024x768 1280x854 1440x900}; do
		d=$OUT/$size$tag; rm -rf "$d"; mkdir -p "$d"
		echo "== $size"
		pretend
		installer_shots "$size" "$d"
		assistant_shots "$size" "$d"
	done
	pkill -f "Xvfb $DPY " ;;
flow)
	"$SRC/tests/flow.sh" ;;
*) sed -n '3,16p' "$0" ;;
esac
