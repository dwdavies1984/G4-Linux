#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The installed disk's start-up path, before the real system exists: a disk
# image laid out as the installer lays it out (Apple partition map, an HFS
# bootstrap partition holding GRUB as grub-install --macppc-directory leaves
# it, ext4 with /boot/grub, our kernel and the Phase 0 test system), then the
# emulated G4 starts from it: Open Firmware, GRUB from the bootstrap
# partition, GRUB's menu and the kernel from ext4, a login prompt.
#
# The forge VM's kernel reads neither Apple partition maps nor HFS, so this
# can't run the installer's own steps (the full install test does, in the
# emulator): partitions are reached through loop devices at their offsets,
# HFS is written with the build root's hfsutils, and GRUB's files are made
# with grub-mkimage the way grub-install makes them.
# Runs inside the forge VM:  bin/forge run scripts/tests/disk-boot.sh [MINUTES]
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "$ROOT/forge/lib.sh"
T="$WORK/test"
IMGF="$T/disk-boot.img"
release="$(cat "$ROOT/out/kernel/current/release")"
G="$BR/usr/lib/grub/powerpc-ieee1275"
[ -f "$T/cd/g4linux/root.sfs" ] || { echo "no test system: run scripts/tests/live-boot-chain.sh first" >&2; exit 2; }
[ -f "$G/grub.chrp" ] && [ -x "$BR/usr/bin/hformat" ] || { echo "the build root needs GRUB and hfsutils" >&2; exit 2; }

log "Partitioning a disk image as the installer does (erase the disk)"
rm -f "$IMGF"; truncate -s 8G "$IMGF"
parted -s "$IMGF" mklabel mac &&
  parted -s -a optimal "$IMGF" unit MiB mkpart bootstrap hfs 1 9 &&
  parted -s -a optimal "$IMGF" unit MiB mkpart g4linux ext4 9 8191 || exit 1
n=$(parted -sm "$IMGF" print | awk -F: '$6 == "bootstrap" { print $1 }')
parted -s "$IMGF" set "$n" boot on || exit 1
span() { parted -sm "$IMGF" unit B print | awk -F: -v name="$1" '$6 == name { sub("B", "", $2); sub("B", "", $4); print $1, $2, $4 }'; }
read -r bn bstart bsize <<<"$(span bootstrap)"
read -r rn rstart rsize <<<"$(span g4linux)"
echo "   bootstrap: partition $bn; system: partition $rn"
parted -s "$IMGF" print | sed -n '/^Number/,$p' | sed 's/^/   /'

LB=$(sudo losetup -f --show -o "$bstart" --sizelimit "$bsize" "$IMGF") || exit 1
LR=$(sudo losetup -f --show -o "$rstart" --sizelimit "$rsize" "$IMGF") || exit 1
M="$BR/mnt/disk-boot"
cleanup() { sudo umount "$M" 2>/dev/null; sudo losetup -d "$LB" "$LR" 2>/dev/null; }
trap cleanup EXIT

log "The system partition: ext4, the test system, kernel $release, GRUB's modules"
sudo mkfs.ext4 -q -F -L g4linux "$LR" || exit 1
uuid=$(sudo blkid -s UUID -o value "$LR")
sudo mkdir -p "$M"; sudo mount "$LR" "$M" || exit 1
sudo unsquashfs -q -f -d "$M" "$T/cd/g4linux/root.sfs" >/dev/null || exit 1
rootdev="/dev/sda$rn"   # the emulated G4 sees the image as sda
echo "$rootdev / ext4 noatime 0 1" | sudo tee "$M/etc/fstab" >/dev/null
sudo install -D -m 0644 "$ROOT/out/kernel/current/vmlinux" "$M/boot/vmlinux-$release"
sudo mkdir -p "$M/boot/grub"; sudo cp -a "$G" "$M/boot/grub/"
# What grub-mkconfig writes for one kernel with the installer's settings (no
# initramfs, root by device name), plus a serial console for this test.
sudo tee "$M/boot/grub/grub.cfg" >/dev/null <<EOF
set timeout=3
insmod part_apple
insmod ext2
search --no-floppy --fs-uuid --set=root $uuid
menuentry 'G4 GNU/Linux' {
	linux /boot/vmlinux-$release root=$rootdev ro quiet console=ttyS0
}
EOF
sudo umount "$M"

log "The bootstrap partition: HFS with GRUB in a blessed CoreServices folder"
"$ROOT/forge/buildroot.sh" --run "set -e
  printf 'search.fs_uuid %s root\nset prefix=(\$root)/boot/grub\n' $uuid > /tmp/load.cfg
  grub-mkimage -O powerpc-ieee1275 -d /usr/lib/grub/powerpc-ieee1275 -o /tmp/core.elf \
    -c /tmp/load.cfg -p /boot/grub part_apple ext2 search_fs_uuid
  : > /tmp/empty
  hformat -l bootstrap $LB >/dev/null
  hmount $LB >/dev/null
  hmkdir :System; hmkdir :System:Library; hmkdir :System:Library:CoreServices
  hcopy -r /usr/lib/grub/powerpc-ieee1275/grub.chrp :System:Library:CoreServices:BootX
  hattrib -t tbxi -c chrp :System:Library:CoreServices:BootX
  hcopy -r /tmp/core.elf :System:Library:CoreServices:grub.elf
  hcopy -r /tmp/empty :mach_kernel
  hattrib -b :System:Library:CoreServices
  hls -l :System:Library:CoreServices
  humount" || exit 1
cleanup; trap - EXIT

log "Starting the emulated G4 from the disk"
"$ROOT/scripts/qemu-cd.sh" --check --from-disk --disk "$IMGF" --minutes "${1:-6}"
d="$ROOT/out/screens/disk-boot"; rm -rf "$d"; mkdir -p "$d"
mv "$ROOT"/out/screens/cd-*.png "$d/" 2>/dev/null
echo "screenshots: out/screens/disk-boot/"
