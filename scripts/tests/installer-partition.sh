#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run the installer's own partition and format steps against a loop disk:
# an Apple partition map with an HFS bootstrap and an ext4 system. Runs as
# root in the forge VM (Debian's parted, e2fsprogs and hfsutils):
#   sudo scripts/tests/installer-partition.sh REPO
set -uo pipefail
INST="$1/installer/g4-install"
command -v hformat >/dev/null || DEBIAN_FRONTEND=noninteractive apt-get install -y -q hfsutils 2>&1 | tail -1
LOG=/var/tmp/installer-partition.log; : > "$LOG"
img=$(mktemp /var/tmp/disk.XXXX); truncate -s 8G "$img"
DISK=$(losetup -P --show -f "$img")
trap 'losetup -d "$DISK"; rm -f "$img"' EXIT
exec 3>>"$LOG"
auto=1; LAYOUT=erase
msg() { echo "$2"; }
eval "$(sed -n '/^fail() {/,/^}/p; /^note() /p; /^part_of() {/,/^}/p; /^mib() /p; /^partition() {/,/^}/p; /^format() {/,/^}/p' "$INST")"
partition && format && echo "installer chose: boot $BOOTPART, system $ROOTPART"
echo "--- partition map:"
parted -s "$DISK" print | sed -n '/^Number/,$p'
echo "--- Apple partition types:"
dd if="$DISK" bs=512 skip=1 count=3 2>/dev/null | strings -n 6 | grep -E "Apple_|bootstrap|g4linux" | tr '\n' ' '; echo
echo "--- file systems:"
blkid "$BOOTPART" "$ROOTPART"
hmount "$BOOTPART" >/dev/null && hvol 2>/dev/null | head -2; humount 2>/dev/null
grep -iE "error|fail|could not" "$LOG" | head -5
