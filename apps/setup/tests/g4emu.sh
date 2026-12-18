#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The emulated G4 (QEMU mac99 with a PMU, 1.25 GB, 1024x768) driven a step at a time, to
# install from a test CD with Install G4 Linux and go through the Setup Assistant, with a
# picture of each screen. Runs in the forge VM; one machine, its own monitor socket.
#
#   g4emu.sh make-cd [ROOT.SFS]    a test CD: the image's system with this tree's installer,
#                                  Install G4 Linux, the Setup Assistant and its service laid
#                                  in (the PowerPC programs built in the build root) ->
#                                  out/g4linux-setup-test.iso
#   g4emu.sh live                  start the CD's live desktop (direct boot), the disk attached
#                                  (G4EMU_ISO=another CD, a copy of a release's say, with its
#                                  initramfs in $WORK/setup-test/live; G4EMU_APPEND=its menu's
#                                  kernel arguments; G4EMU_KERNEL, G4EMU_INITRD: the kernel and
#                                  initramfs to start, a release's own, say, to match its modules)
#   g4emu.sh disk                  start from the installed disk (Open Firmware, GRUB)
#   g4emu.sh shot NAME             the screen -> out/setup/emulated/NAME.png
#   g4emu.sh key KEY...            keys through the monitor (ret, tab, spc, down, shift-tab...)
#   g4emu.sh type TEXT             letters, digits, space and a shell's symbols
#   g4emu.sh click DX DY           move the pointer by DX DY, then click
#   g4emu.sh serial [N]            the last N lines of the serial console
#   g4emu.sh disk-busy             seconds since the disk image last changed
#   g4emu.sh stop
set -u
REPO=/Users/dylandavies/Git/PowerBookG4
. "$REPO/forge/lib.sh"
E=$WORK/setup-test
ISO=${G4EMU_ISO:-$REPO/out/g4linux-setup-test.iso}
DISK=$E/disk.img
SOCK=$E/monitor.sock
SERIAL=$E/serial.log
SHOTS=$REPO/out/setup/emulated
KERNEL=${G4EMU_KERNEL:-$REPO/out/kernel/current/vmlinux}
INITRD=${G4EMU_INITRD:-$E/live/initramfs.xz}
mkdir -p "$E" "$SHOTS"

mon() { echo "$*" | socat - "UNIX-CONNECT:$SOCK" > /dev/null 2>&1; }
running() { pgrep -f "qemu-system-ppc.*$SOCK" > /dev/null; }

qemu() {   # qemu ARGS...: the machine, in the background, niced (other builds come first)
	running && { echo "already running"; exit 1; }
	: > "$SERIAL"; rm -f "$SOCK"
	setsid nice -n 10 qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1280 -g 1024x768x32 \
		-netdev user,id=n0 -device sungem,netdev=n0 -drive "file=$DISK,format=raw,if=ide,index=0" \
		"$@" -display none -serial "file:$SERIAL" -monitor "unix:$SOCK,server,nowait" \
		> "$E/qemu-stderr.log" 2>&1 < /dev/null &
	sleep 2; running && echo "started (serial: $SERIAL)" || { cat "$E/qemu-stderr.log"; exit 1; }
}

case "${1:-}" in
make-cd)
	sfs=${2:-$WORK/live/root.sfs}
	[ -f "$sfs" ] || { echo "no $sfs" >&2; exit 1; }
	log "Building the PowerPC programs in the build root"
	# (in_chroot: the G4's processor for qemu, QEMU_CPU, which sudo alone would drop; the
	# build root's own programs use AltiVec)
	sudo rm -rf "$BR/tmp/g4setup-ppc"; sudo mkdir -p "$BR/tmp/g4setup-ppc"
	sudo cp -a "$REPO/apps/setup/." "$BR/tmp/g4setup-ppc/"
	chroot_mount "$BR"
	in_chroot "$BR" 'cd /tmp/g4setup-ppc && make clean >/dev/null && nice make -j4 CFLAGS="-O2 -pipe -mcpu=7450 -maltivec -mabi=altivec" 2>&1 | grep -E "warning|error"; file g4-installer g4-setup-assistant' || exit 1
	# g4-dm with the Setup Assistant's hand-over (apps/dm), newer than the image's
	sudo rm -rf "$BR/tmp/g4dm-ppc"; sudo mkdir -p "$BR/tmp/g4dm-ppc"; sudo cp -a "$REPO/apps/dm/." "$BR/tmp/g4dm-ppc/"
	in_chroot "$BR" 'cd /tmp/g4dm-ppc && make clean >/dev/null && nice make -j4 CFLAGS="-O2 -pipe -mcpu=7450 -maltivec -mabi=altivec" 2>&1 | grep -E "warning|error"; file g4-dm' || exit 1
	log "Unpacking $sfs"
	sudo rm -rf "$E/root" && sudo unsquashfs -n -q -d "$E/root" "$sfs" > /dev/null || exit 1
	R=$E/root
	log "Laying in the installer and the Setup Assistant"
	sudo make -C "$BR/tmp/g4setup-ppc" install DESTDIR="$R" PREFIX=/usr > /dev/null || exit 1
	sudo install -m 755 "$BR/tmp/g4dm-ppc/g4-dm" "$R/usr/sbin/g4-dm"
	sudo install -m 755 "$REPO/apps/setup/g4-setup-assistant.initd" "$R/etc/init.d/g4-setup-assistant"
	sudo install -m 755 "$REPO/installer/g4-install" "$R/usr/sbin/g4-install"
	sudo install -m 755 "$REPO/installer/g4-live.initd" "$R/etc/init.d/g4-live"
	sudo install -m 644 "$REPO/installer/live/dock.conf" "$REPO/installer/live/root_profile" "$R/usr/share/g4linux/live/"
	log "Packing the test system"
	mkdir -p "$E/live"; rm -f "$E/live/root.sfs"
	sudo mksquashfs "$R" "$E/live/root.sfs" -comp xz -Xbcj powerpc -b 1M -noappend -no-progress -quiet || exit 1
	sudo chown "$(id -u):$(id -g)" "$E/live/root.sfs"
	cp "$REPO/out/kernel/current/release" "$E/live/release"
	log "The CD"
	G4_LIVE=$E/live G4_ISO=$ISO G4_APPEND="console=tty0 console=ttyS0" "$REPO/forge/iso.sh" || exit 1
	ls -la "$ISO" ;;
live)
	[ -f "$DISK" ] || truncate -s 10G "$DISK"   # (G4 Linux needs 8 GB and a little more)
	qemu -drive "file=$ISO,format=raw,if=ide,index=2,media=cdrom,readonly=on" \
		-kernel "$KERNEL" -initrd "$INITRD" -append "g4linux.live ${G4EMU_APPEND:-} console=tty0 console=ttyS0" ;;
disk)
	bootpart=$(parted -sm "$DISK" print 2>/dev/null | awk -F: '$6 == "bootstrap" { print $1 }' | tail -n 1)
	qemu -boot c -prom-env "boot-device=hd:${bootpart:-2},\\System\\Library\\CoreServices\\grub.elf" ;;
shot)
	ppm=$E/screen.ppm; rm -f "$ppm"
	mon "screendump $ppm"; sleep 2
	[ -s "$ppm" ] && python3 -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])' "$ppm" "$SHOTS/$2.png" &&
		echo "out/setup/emulated/$2.png" ;;
key)
	shift; for k in "$@"; do mon "sendkey $k"; sleep .4; done ;;
type)
	s=$2
	for ((i = 0; i < ${#s}; i++)); do
		c=${s:i:1}
		case "$c" in
			[a-z0-9]) k=$c ;; [A-Z]) k="shift-$(tr 'A-Z' 'a-z' <<< "$c")" ;;
			' ') k=spc ;; '-') k=minus ;; '.') k=dot ;; '_') k=shift-minus ;;
			'/') k=slash ;; '|') k=shift-backslash ;; '>') k=shift-dot ;; '<') k=shift-comma ;;
			'=') k=equal ;; '+') k=shift-equal ;; ':') k=shift-semicolon ;; ';') k=semicolon ;;
			"'") k=apostrophe ;; '"') k=shift-apostrophe ;; ',') k=comma ;; '~') k=shift-grave_accent ;;
			'$') k=shift-4 ;; '&') k=shift-7 ;; '*') k=shift-8 ;; '(') k=shift-9 ;; ')') k=shift-0 ;;
			'[') k=bracket_left ;; ']') k=bracket_right ;; '!') k=shift-1 ;; '#') k=shift-3 ;; *) continue ;;
		esac
		mon "sendkey $k"; sleep .35
	done ;;
click)
	mon "mouse_move $2 $3"; sleep .4; mon "mouse_button 1"; sleep .2; mon "mouse_button 0" ;;
serial)
	tail -n "${2:-20}" "$SERIAL" ;;
disk-busy)
	echo $(( $(date +%s) - $(stat -c %Y "$DISK") )) ;;
stop)
	mon quit; sleep 2; pkill -f "qemu-system-ppc.*$SOCK"; echo stopped ;;
*) sed -n '3,22p' "$0" ;;
esac
