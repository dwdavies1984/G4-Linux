#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The installed disk's boot partition as a real Mac's firmware needs it. The emulator's
# firmware can't check this (it neither looks for blessed folders nor runs the BootX
# script), so this looks at the disk: GRUB's BootX of type tbxi in a blessed folder, and
# the boot-device the installer chose for the firmware (it can't set it in the
# emulator, whose NVRAM has no "common" partition). Run in the VM:
#   scripts/tests/check-bootstrap.sh DISK-IMAGE
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/forge/lib.sh"
disk=$1; fail=0

read -r off size < <(python3 "$ROOT/scripts/tests/apm-partition.py" "$disk" bootstrap)
[ -n "${size:-}" ] || { echo "FAIL  no bootstrap partition on $disk"; exit 1; }
copy="$BR/tmp/check-bootstrap.hfs"
sudo dd if="$disk" of="$copy" bs=1M iflag=skip_bytes,count_bytes skip="$off" count="$size" status=none
blessed=$(od -An -tu4 --endian=big -j 1116 -N 4 "$copy" | tr -d ' ')
listing=$("$ROOT/forge/buildroot.sh" --run "export HOME=/tmp; hmount /tmp/check-bootstrap.hfs >/dev/null && hls -l :System:Library:CoreServices; humount >/dev/null" 2>&1)
sudo rm -f "$copy"
if [ "${blessed:-0}" != 0 ]; then echo "ok    the boot partition has a blessed folder ($blessed)"; else echo "FAIL  the boot partition has no blessed folder"; fail=1; fi
if grep -qE "tbxi/chrp .* BootX$" <<<"$listing"; then echo "ok    BootX is of type tbxi"; else echo "FAIL  BootX is not of type tbxi:"; echo "$listing"; fail=1; fi

read -r off size < <(python3 "$ROOT/scripts/tests/apm-partition.py" "$disk" g4linux)
lo=$(sudo losetup -f --show -r -o "$off" --sizelimit "$size" "$disk"); m=$(mktemp -d)
sudo mount -o ro,noload "$lo" "$m"
chosen=$(sudo grep -o "boot-device: .*" "$m/var/log/g4-install.log" | tail -n 1)
sudo umount "$m"; sudo losetup -d "$lo"; rmdir "$m"
case "$chosen" in
	'boot-device: hd:'[0-9]*',\System\Library\CoreServices\grub.elf') echo "ok    the installer chose $chosen" ;;
	*) echo "FAIL  the installer's boot-device: ${chosen:-none chosen}"; fail=1 ;;
esac
exit $fail
