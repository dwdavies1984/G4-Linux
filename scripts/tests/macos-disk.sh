#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Mac OS beside G4 Linux, in the emulated G4: a disk laid out as a dual-boot Mac's
# (Apple partition map; G4 Linux's HFS bootstrap and ext4; a "Macintosh HD" with Mac OS X's
# file layout; a Mac OS 9 volume), and g4-macos-boot run on it in the emulated G4's Linux,
# with its kernel's own HFS: what it finds, the boot script it writes into the bootstrap
# partition (read back with hfsutils), and the system starting on.
#
# We have no Apple software: the Mac OS volumes are pretend ones, made with hfsutils (HFS,
# where a real Mac OS X is on HFS+: the only difference to g4-macos-boot is the type it
# mounts). OpenBIOS doesn't run CHRP boot scripts, so the menu itself is checked here as
# text; pressing X to start Mac OS X needs a real dual-boot Mac.
# Runs inside the forge VM:  bin/forge run scripts/tests/macos-disk.sh [MINUTES]
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "$ROOT/forge/lib.sh"
T="$WORK/test"
IMGF="$T/macos-disk.img"
release="$(cat "$ROOT/out/kernel/current/release")"
G="$BR/usr/lib/grub/powerpc-ieee1275"
[ -f "$T/cd/g4linux/root.sfs" ] || { echo "no test system: run scripts/tests/live-boot-chain.sh first" >&2; exit 2; }
[ -f "$G/grub.chrp" ] && [ -x "$BR/usr/bin/hformat" ] || { echo "the build root needs GRUB and hfsutils" >&2; exit 2; }

log "A dual-boot disk: G4 Linux's bootstrap and system, Mac OS X, Mac OS 9"
rm -f "$IMGF"; truncate -s 8G "$IMGF"
parted -s "$IMGF" mklabel mac &&
  parted -s -a optimal "$IMGF" unit MiB mkpart bootstrap hfs 1 9 &&
  parted -s -a optimal "$IMGF" unit MiB mkpart g4linux ext4 9 6000 &&
  parted -s -a optimal "$IMGF" unit MiB mkpart macosx hfs 6000 7000 &&
  parted -s -a optimal "$IMGF" unit MiB mkpart macos9 hfs 7000 8191 || exit 1
n=$(parted -sm "$IMGF" print | awk -F: '$6 == "bootstrap" { print $1 }')
parted -s "$IMGF" set "$n" boot on || exit 1
span() { parted -sm "$IMGF" unit B print | awk -F: -v name="$1" '$6 == name { sub("B", "", $2); sub("B", "", $4); print $1, $2, $4 }'; }
read -r bn bstart bsize <<<"$(span bootstrap)"
read -r rn rstart rsize <<<"$(span g4linux)"
read -r xn xstart xsize <<<"$(span macosx)"
read -r nn nstart nsize <<<"$(span macos9)"
echo "   bootstrap $bn, G4 Linux $rn, Mac OS X $xn, Mac OS 9 $nn"
LB=$(sudo losetup -f --show -o "$bstart" --sizelimit "$bsize" "$IMGF") || exit 1
LR=$(sudo losetup -f --show -o "$rstart" --sizelimit "$rsize" "$IMGF") || exit 1
LX=$(sudo losetup -f --show -o "$xstart" --sizelimit "$xsize" "$IMGF") || exit 1
LN=$(sudo losetup -f --show -o "$nstart" --sizelimit "$nsize" "$IMGF") || exit 1
M="$BR/mnt/macos-disk"
cleanup() { sudo umount "$M" 2>/dev/null; sudo losetup -d "$LB" "$LR" "$LX" "$LN" 2>/dev/null; }
trap cleanup EXIT

log "G4 Linux's system: the test system, kernel $release and its modules, g4-macos-boot"
sudo mkfs.ext4 -q -F -L g4linux "$LR" || exit 1
uuid=$(sudo blkid -s UUID -o value "$LR")
sudo mkdir -p "$M"; sudo mount "$LR" "$M" || exit 1
sudo unsquashfs -q -f -d "$M" "$T/cd/g4linux/root.sfs" >/dev/null || exit 1
rootdev="/dev/sda$rn"
echo "$rootdev / ext4 noatime 0 1" | sudo tee "$M/etc/fstab" >/dev/null
sudo install -D -m 0644 "$ROOT/out/kernel/current/vmlinux" "$M/boot/vmlinux-$release"
sudo mkdir -p "$M/lib/modules"
if [ -f "$ROOT/out/kernel/current/modules.tar" ]; then   # (kernel/build.sh; a modules/ folder before)
	sudo tar -xf "$ROOT/out/kernel/current/modules.tar" -C "$M/lib/modules" --strip-components=2 "lib/modules/$release"
else
	sudo cp -a "$ROOT/out/kernel/current/modules/lib/modules/$release" "$M/lib/modules/"
fi
sudo install -D -m 0755 "$ROOT/branding/system/g4-macos-boot" "$M/usr/libexec/g4linux/g4-macos-boot"
# Run before the system's own init: g4-macos-boot on the disk, said on the serial console.
{
	echo '#!/bin/sh'
	echo 'mount -t proc proc /proc; mount -t sysfs sysfs /sys; mount -t devtmpfs devtmpfs /dev 2>/dev/null'
	echo 'mount -t tmpfs tmpfs /tmp'
	echo 'modprobe hfs; modprobe hfsplus'
	echo '{'
	echo '	echo "== macos-test: model $(tr -d "\\000" < /proc/device-tree/model)"'
	echo '	echo "== macos-test: detect"'
	echo '	/usr/libexec/g4linux/g4-macos-boot --detect /dev/sda'
	echo '	echo "== macos-test: install"'
	echo "	G4_NO_FIRMWARE=1 /usr/libexec/g4linux/g4-macos-boot --install /dev/sda$bn"
	echo '	echo "== macos-test: the bootstrap now"'
	echo "	HOME=/tmp hmount /dev/sda$bn >/dev/null && HOME=/tmp hcopy -r :System:Library:CoreServices:BootX /tmp/bootx &&"
	echo '		HOME=/tmp hls -l :System:Library:CoreServices; HOME=/tmp humount >/dev/null'
	echo '	cat /tmp/bootx'
	echo '	echo "== macos-test: end"'
	echo '} > /dev/ttyS0 2>&1'
	echo 'umount /tmp; umount /sys; umount /proc'
	echo 'exec /sbin/init'
} | sudo tee "$M/sbin/macos-test-init" >/dev/null
sudo chmod 0755 "$M/sbin/macos-test-init"
sudo mkdir -p "$M/boot/grub"; sudo cp -a "$G" "$M/boot/grub/"
printf '%s\n' "set timeout=3" "insmod part_apple" "insmod ext2" "search --no-floppy --fs-uuid --set=root $uuid" \
	"menuentry 'G4 GNU/Linux' {" "	linux /boot/vmlinux-$release root=$rootdev ro console=ttyS0 init=/sbin/macos-test-init" "}" |
	sudo tee "$M/boot/grub/grub.cfg" >/dev/null
sudo umount "$M"

log "The bootstrap (GRUB, blessed), Mac OS X's and Mac OS 9's volumes (pretend ones)"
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
  humount
  printf '<?xml version=\"1.0\"?>\n<plist version=\"1.0\">\n<dict>\n\t<key>ProductName</key>\n\t<string>Mac OS X</string>\n\t<key>ProductVersion</key>\n\t<string>10.5.8</string>\n</dict>\n</plist>\n' > /tmp/SystemVersion.plist
  printf 'not really BootX\n' > /tmp/BootX
  hformat -l 'Macintosh HD' $LX >/dev/null
  hmount $LX >/dev/null
  hmkdir :System; hmkdir :System:Library; hmkdir :System:Library:CoreServices
  hcopy -r /tmp/BootX :System:Library:CoreServices:BootX
  hattrib -t tbxi -c chrp :System:Library:CoreServices:BootX
  hcopy -r /tmp/SystemVersion.plist :System:Library:CoreServices:SystemVersion.plist
  hcopy -r /tmp/empty :mach_kernel
  hattrib -b :System:Library:CoreServices
  humount
  hformat -l 'Mac OS 9' $LN >/dev/null
  hmount $LN >/dev/null
  hmkdir ':System Folder'
  hcopy -r /tmp/empty ':System Folder:Mac OS ROM'
  hcopy -r /tmp/empty ':System Folder:System'
  hattrib -b ':System Folder'
  humount" || exit 1
cleanup; trap - EXIT

log "Starting the emulated G4 from the disk"
"$ROOT/scripts/qemu-cd.sh" --check --from-disk --disk "$IMGF" --minutes "${1:-6}"
d="$ROOT/out/screens/macos-disk"; rm -rf "$d"; mkdir -p "$d"
mv "$ROOT"/out/screens/cd-*.png "$d/" 2>/dev/null
L="$ROOT/out/logs/qemu-cd.log"
echo "--- what g4-macos-boot said in the emulated G4 ---"
tr -d '\r' < "$L" | sed -n '/== macos-test: model/,/== macos-test: end/p'
pass=0; fail=0
ok() { echo "ok   $*"; pass=$((pass + 1)); }
no() { echo "FAIL $*"; fail=$((fail + 1)); }
out=$(tr -d '\r' < "$L")
echo "$out" | grep -q "^macosx /dev/sda$xn $xn Mac OS X 10.5.8 (Leopard)$" && ok "Mac OS X 10.5.8 found on partition $xn" || no "Mac OS X not found"
echo "$out" | grep -q "^macos9 /dev/sda$nn $nn Mac OS 9$" && ok "Mac OS 9 found on partition $nn (the emulated G4 is a PowerMac3,1, which starts it)" || no "Mac OS 9 not found"
echo "$out" | grep -qF "ascii X of \" Starting Mac OS X 10.5.8 (Leopard)...\" type cr \" hd:$xn,\\\\:tbxi\" \$boot endof" &&
	ok "the bootstrap's BootX is the menu: X starts hd:$xn's blessed startup file" || no "BootX isn't the menu"
echo "$out" | grep "BootX" | grep -q "tbxi/chrp" && ok "BootX is still of type tbxi, creator chrp" || no "BootX's type: $(echo "$out" | grep -m1 'BootX')"
echo "$out" | sed -n '/== macos-test: the bootstrap now/,/== macos-test: end/p' | grep -q "<OS-BADGE-ICONS>" &&
	ok "GRUB's picture for the firmware's picker kept in it" || no "the picker's picture lost"
echo "$out" | grep -q "INIT: version" && ok "and the system's own init took over" || no "the system's init didn't start"
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
