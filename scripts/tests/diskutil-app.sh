#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Disk Utility (apps/diskutil) in the forge VM (x86-64), on a headless screen, with
# image files only: never a real disk. "USB sticks" are files in /tmp/g4du/sticks,
# attached as loop devices through udisks (so they're the test user's); the test builds
# (make test) show those as USB sticks and write to them, and to nothing else that isn't
# removable. A "disc drive" is a file there too, named *.disc, which the test helper
# burns into through cdrskin's stdio: drives.
#   scripts/tests/diskutil-app.sh build          compile the app, the helpers (test and real), vmshot, g4-wm
#   scripts/tests/diskutil-app.sh sticks         make and attach the test sticks, an ISO, a disc file
#   scripts/tests/diskutil-app.sh unsticks       detach and delete them
#   scripts/tests/diskutil-app.sh polkit-on      install the test helper and policy, a rule for this account
#   scripts/tests/diskutil-app.sh polkit-off     take them away again, and stop udisks
#   scripts/tests/diskutil-app.sh start [ARGS]   start Xvfb (once), g4-wm and Disk Utility with ARGS
#   scripts/tests/diskutil-app.sh shot NAME      screenshot -> out/diskutil/NAME.png
#   scripts/tests/diskutil-app.sh x CMD...       run a command (xdotool...) with the test's environment
#   scripts/tests/diskutil-app.sh stop | log
# Run in the VM: bin/forge run scripts/tests/diskutil-app.sh build
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
SRC=$REPO/apps/diskutil
T=/tmp/g4du
B=$T/build
S=$T/sticks
BR=$HOME/work/buildroot-ppc
OUT=$REPO/out/diskutil
DPY=${G4DU_DISPLAY:-:79}
mkdir -p $T/home/Desktop $T/config/gtk-3.0 $T/runtime $T/images $S $OUT
chmod 700 $T/runtime
export DISPLAY=$DPY HOME=$T/home XDG_CONFIG_HOME=$T/config XDG_RUNTIME_DIR=$T/runtime XDG_CACHE_HOME=$T/home/.cache
export XDG_DATA_DIRS=$BR/usr/share:/usr/local/share:/usr/share
export FONTCONFIG_FILE=$T/fonts.conf LANG=C.UTF-8 NO_AT_BRIDGE=1 GTK_OVERLAY_SCROLLING=0 TZ=Pacific/Auckland
export G4_DISKUTIL_NO_UNIQUE=1 G4_DISKUTIL_TEST_STICKS=$S G4_DISKUTIL_TEST_SYSTEM=$S/system
export G4_DISKUTIL_TEST_DISC=$S/Combo.cdr.disc
[ -f $T/fonts.conf ] || cat > $T/fonts.conf <<CONF
<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig><include ignore_missing="yes">/etc/fonts/fonts.conf</include><dir>$BR/usr/share/fonts/inter</dir><cachedir>$T/fccache</cachedir></fontconfig>
CONF
printf '[Settings]\ngtk-theme-name = G4\ngtk-icon-theme-name = G4\ngtk-font-name = Inter 10\ngtk-enable-animations = false\n' > $T/config/gtk-3.0/settings.ini

# attach FILE: a loop device through udisks, as this account; prints /dev/loopN
attach() { udisksctl loop-setup --no-user-interaction -f "$1" 2>&1 | sed -n 's/.* as \(\/dev\/loop[0-9]*\)\.*$/\1/p'; }

case "${1:-}" in
build)
	rm -rf $B && mkdir -p $B && cp -a $SRC/. $B/ && cd $B || exit 1
	make -j8 CFLAGS="-O2" all test TEST_DIR=$S > build.log 2>&1
	echo "make exit=$? warnings=$(grep -c -E 'warning|error' build.log)"
	grep -E 'warning|error' build.log | head -20
	gcc -O1 -o $T/vmshot $REPO/overlay/.shchk/files/vm/vmshot.c $(pkg-config --cflags --libs gtk+-3.0)
	mkdir -p $T/wm && cp -a $REPO/apps/wm/. $T/wm/ && (cd $T/wm && make -s clean && make -s CFLAGS="-O1" 2>&1 | grep -E 'warning|error' | head -5)
	ls -la $B/g4-diskutil $B/g4-diskutil-test $B/g4-diskutil-helper $B/g4-diskutil-helper-test $T/wm/g4-wm | awk '{print $5, $9}' ;;
sticks)
	sudo systemctl start udisks2
	# Three sticks: a FAT32 stick with files, an ext4 one on a GUID map, and a blank card.
	truncate -s 256M "$S/SanDisk Cruzer Blade.img"
	truncate -s 128M "$S/Kingston DataTraveler.img"
	truncate -s 64M "$S/SD Card.img"
	d1=$(attach "$S/SanDisk Cruzer Blade.img"); d2=$(attach "$S/Kingston DataTraveler.img"); d3=$(attach "$S/SD Card.img")
	echo "sticks: $d1 $d2 $d3"
	sudo parted -s $d1 mklabel msdos mkpart primary fat32 1MiB 100% && sudo partprobe $d1 && sleep 1
	sudo mkfs.vfat -F 32 -n CRUZER ${d1}p1 > /dev/null
	sudo parted -s $d2 mklabel gpt mkpart Backups ext4 1MiB 64MiB mkpart Photos fat32 64MiB 100% && sudo partprobe $d2 && sleep 1
	sudo mkfs.ext4 -q -L Backups ${d2}p1 && sudo mkfs.vfat -n PHOTOS ${d2}p2 > /dev/null
	sudo udevadm settle
	udisksctl mount --no-user-interaction -b ${d1}p1 && cp -r $REPO/branding/art/wallpapers/g4/thumbs "$(findmnt -no TARGET ${d1}p1)/Pictures" 2>/dev/null
	# The disc drive, with a blank CD-R in it
	rm -f $S/Combo.cdr.disc && touch $S/Combo.cdr.disc
	# An ISO to burn and restore: G4 Linux's in miniature
	rm -rf $T/isosrc && mkdir -p $T/isosrc/boot && head -c 20000000 /dev/urandom > $T/isosrc/boot/vmlinux && echo "G4 Linux test" > $T/isosrc/README
	xorriso -as mkisofs -quiet -r -J -V G4LINUX27 -o $T/images/g4linux-27-test.iso $T/isosrc 2>&1 | tail -2
	ls -la $S $T/images | awk '{print $5, $9}' ;;
unsticks)
	for f in "$S"/*.img; do
		for l in $(losetup -j "$f" | cut -d: -f1); do
			for p in $l $l?*; do udisksctl unmount --no-user-interaction -b $p 2>/dev/null; done
			udisksctl loop-delete --no-user-interaction -b $l 2>/dev/null || sudo losetup -d $l
		done
	done
	sudo umount $S/system 2>/dev/null
	rm -f "$S"/*.img "$S"/*.disc; echo "sticks gone" ;;
polkit-on)
	# The test helper where the policy says, the policy, and a rule that lets this
	# account do Disk Utility's and udisks's actions (noting which pkexec asked about).
	sudo install -m 755 $B/g4-diskutil-helper-test /usr/libexec/g4-diskutil-helper
	sudo install -m 644 $SRC/org.g4linux.diskutil.policy /usr/share/polkit-1/actions/
	printf 'polkit.addRule(function(action, subject) {\n\tif (action.id.indexOf("org.g4linux.diskutil.") == 0 || action.id.indexOf("org.freedesktop.udisks2.") == 0) {\n\t\tpolkit.spawn(["/usr/bin/logger", "-t", "g4du-test", action.id]);\n\t\tif (subject.user == "%s") return polkit.Result.YES;\n\t}\n});\n' "$(id -un)" |
		sudo tee /etc/polkit-1/rules.d/49-g4du-test.rules > /dev/null
	sudo systemctl restart polkit; sudo systemctl start udisks2; sleep 1; echo "polkit: on" ;;
polkit-off)
	sudo rm -f /usr/libexec/g4-diskutil-helper /usr/share/polkit-1/actions/org.g4linux.diskutil.policy /etc/polkit-1/rules.d/49-g4du-test.rules
	sudo systemctl restart polkit; sudo systemctl stop udisks2; echo "polkit: off" ;;
start)
	shift
	if ! xdpyinfo >/dev/null 2>&1; then
		setsid Xvfb $DPY -screen 0 1024x768x24 -nolisten tcp +extension RANDR > $T/xvfb.log 2>&1 < /dev/null &
		sleep 2
	fi
	if ! xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q 'window id'; then
		setsid $T/wm/g4-wm > $T/wm.log 2>&1 < /dev/null &
		sleep 1
	fi
	pkill -f "$B/g4-diskutil-test" 2>/dev/null; sleep .3
	setsid $B/g4-diskutil-test "$@" > $T/app.log 2>&1 < /dev/null &
	for _ in $(seq 1 30); do xdotool search --name '^Disk Utility$' >/dev/null 2>&1 && break; sleep .3; done
	sleep 1.5; pgrep -f "$B/g4-diskutil-test" > /dev/null && echo started || { echo died; cat $T/app.log; } ;;
shot)
	$T/vmshot $OUT/$2.png ${3:-} ${4:-} ${5:-} ${6:-} && echo "out/diskutil/$2.png" ;;
x)
	shift; "$@" ;;
stop)
	pkill -f "$B/g4-diskutil-test"; echo stopped ;;
log)
	cat $T/app.log ;;
*)
	sed -n '3,21p' "$0" ;;
esac
