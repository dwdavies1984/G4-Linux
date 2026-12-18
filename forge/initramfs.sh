#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the live CD's initramfs: a static busybox and live/initramfs/init,
# packed as a compressed cpio archive. Runs inside the forge VM:
#   bin/forge initramfs        -> $WORK/live/initramfs.xz
#
# For tests, BUSYBOX=FILE uses another static busybox and OUT=FILE writes
# somewhere else.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"

bb="${BUSYBOX:-$BR/bin/busybox}"
out="${OUT:-$WORK/live/initramfs.xz}"
file "$bb" 2>/dev/null | grep -q "statically linked" ||
  { echo "no static busybox in the build root: bin/forge br emerge -1 sys-apps/busybox" >&2; exit 1; }

tmp="$(mktemp -d)"; trap 'sudo rm -rf "$tmp"' EXIT
mkdir -p "$tmp"/{bin,dev,proc,sys,mnt/cdrom,mnt/lower,mnt/rw,mnt/root}
cp "$bb" "$tmp/bin/busybox"
install -m 0755 "$ROOT/live/initramfs/init" "$tmp/init"
# The console must exist before devtmpfs is mounted, for the kernel's own output.
sudo mknod -m 600 "$tmp/dev/console" c 5 1
sudo mknod -m 666 "$tmp/dev/null" c 1 3

mkdir -p "$(dirname "$out")"
(cd "$tmp" && find . -print0 | sort -z | sudo cpio --null -o -H newc --quiet) |
  xz --check=crc32 --lzma2=preset=9,dict=1MiB > "$out"
log "initramfs: $out ($(du -h "$out" | cut -f1))"
