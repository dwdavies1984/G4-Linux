#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Stop the major-update tests (major-update-e2e.sh, boot-test.sh) and everything they started,
# and unmount their stand-ins: only processes whose root is under ~/work/major, the tests'
# own scripts and mirrors (other work shares the forge VM).
#   bin/forge run scripts/tests/major-update/stop.sh
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
. "$ROOT/forge/lib.sh"
W="$WORK/major"
pkill -f 'scripts/tests/major-update-e2e.sh' 2>/dev/null
pkill -f 'scripts/tests/major-update/boot-test.sh' 2>/dev/null
pkill -f 'scripts/tests/major-update/serve.py' 2>/dev/null
pkill -f "qemu-system-ppc.*$W/disks/" 2>/dev/null
for p in /proc/[0-9]*; do
  r=$(sudo readlink "$p/root" 2>/dev/null)
  case "$r" in "$W"/*) sudo kill -9 "${p#/proc/}" 2>/dev/null ;; esac
done
sleep 1
for d in "$W"/t27 "$W"/t27-* "$W"/small-* "$W"/large-* "$W"/mnt; do
  [ -d "$d" ] && chroot_umount "$d" 2>/dev/null
  mountpoint -q "$d" 2>/dev/null && { sudo umount "$d" 2>/dev/null || sudo umount -l "$d"; }
done
echo "stopped; mounts left under $W: $(findmnt -rn -o TARGET | grep -c "^$W/")"
