#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Test the live CD's start-up chain before the real system is built: our
# initramfs (with a cross-built static busybox) finds a CD holding
# g4linux/root.sfs, mounts it under a RAM overlay and starts its system. The
# system here is the Phase 0 test disk (Gentoo's stage3), squashed. Runs
# inside the forge VM; first run scripts/tests/busybox-cross.sh.
#
#   scripts/tests/live-boot-chain.sh     -> PASS or FAIL, log in out/logs/
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "$ROOT/forge/lib.sh"
T="$WORK/test"
LOG="$ROOT/out/logs/live-boot-chain.log"
KERNEL="$ROOT/out/kernel/current/vmlinux"
[ -x "$T/busybox" ] || { echo "no test busybox: run scripts/tests/busybox-cross.sh" >&2; exit 2; }

# 1. The initramfs, with the test busybox.
BUSYBOX="$T/busybox" OUT="$T/initramfs.xz" "$ROOT/forge/initramfs.sh" || exit 1

# 2. A CD holding the squashed test system.
if [ ! -f "$T/cd/g4linux/root.sfs" ] || [ "$(stat -c %s "$T/cd/g4linux/root.sfs")" -lt 100000000 ] ||
   [ "$WORK/images/velocity-test.ext4" -nt "$T/cd/g4linux/root.sfs" ]; then
  mnt="$(mktemp -d)"
  # noload: the test disk's journal may need replaying, which a read-only mount can't do.
  sudo mount -o loop,ro,noload "$WORK/images/velocity-test.ext4" "$mnt" || exit 1
  mkdir -p "$T/cd/g4linux"
  sudo mksquashfs "$mnt" "$T/cd/g4linux/root.sfs" -noappend -comp zstd -quiet -processors "$(nproc)"
  sudo umount "$mnt"; rmdir "$mnt"
fi
xorriso -as mkisofs -quiet -V G4LINUX -R -J -o "$T/chain.iso" "$T/cd" || exit 1

# 3. Boot it: kernel and initramfs given directly, the CD as the only disk.
mkdir -p "$(dirname "$LOG")"; : > "$LOG"
qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1280 \
  -kernel "$KERNEL" -initrd "$T/initramfs.xz" \
  -append "g4linux.live console=ttyS0 loglevel=6" \
  -drive "file=$T/chain.iso,format=raw,if=ide,index=2,media=cdrom,readonly=on" \
  -netdev user,id=n0 -device sungem,netdev=n0 -monitor none \
  -display none -serial "file:$LOG" 2>/dev/null &
qpid=$!
trap 'kill $qpid 2>/dev/null || true' EXIT

verdict=TIMEOUT; start=$(date +%s)
while [ $(( $(date +%s) - start )) -lt 900 ]; do
  sleep 5
  if grep -q "login:" "$LOG"; then verdict=PASS; break; fi
  if grep -qE "Kernel panic|rescue shell|can't find|cannot find" "$LOG"; then verdict=FAIL; sleep 3; break; fi
  kill -0 $qpid 2>/dev/null || { verdict=FAIL; break; }
done
echo "live boot chain: $verdict after $(( $(date +%s) - start )) s"
grep -iE "g4linux|squashfs|overlay|switch_root|root.sfs|cdrom|sr0" "$LOG" | head -20
[ "$verdict" = PASS ]
