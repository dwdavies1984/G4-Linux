#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The CD's start-up path the way the PowerBook takes it: Open Firmware finds
# GRUB on the disc, GRUB shows its menu and loads the kernel and initramfs.
# Uses forge/iso.sh with a small test system (live-boot-chain.sh's), so it
# can run before the real image exists; needs GRUB in the build root.
# Runs inside the forge VM:  bin/forge run scripts/tests/grub-cd.sh
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "$ROOT/forge/lib.sh"
T="$WORK/test"
[ -f "$T/cd/g4linux/root.sfs" ] || { echo "no test system: run scripts/tests/live-boot-chain.sh first" >&2; exit 2; }
[ -x "$T/busybox" ] || { echo "no test busybox: run scripts/tests/busybox-cross.sh first" >&2; exit 2; }
mkdir -p "$T/live"
sudo ln -f "$T/cd/g4linux/root.sfs" "$T/live/root.sfs"   # (root owns it)
cp "$ROOT/out/kernel/current/release" "$T/live/release"
# The serial console lets the check see the test system's login prompt.
G4_LIVE="$T/live" G4_ISO="$T/grub-test.iso" BUSYBOX="$T/busybox" \
  G4_APPEND="console=ttyS0" "$ROOT/forge/iso.sh" || exit 1
"$ROOT/scripts/qemu-cd.sh" --check --iso "$T/grub-test.iso" --minutes "${1:-6}"
d="$ROOT/out/screens/grub-cd"; rm -rf "$d"; mkdir -p "$d"
mv "$ROOT"/out/screens/cd-*.png "$d/" 2>/dev/null
echo "screenshots: out/screens/grub-cd/"
