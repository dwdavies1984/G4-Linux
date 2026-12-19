#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The whole console of a start-up, as a person would see it under the default `quiet`, for
# a spotless boot: the emulated G4 starts a CD's own kernel and initramfs with its menu's
# first entry, plus a serial port as the last console, so that everything written to the
# console (/dev/console: the initramfs, OpenRC, the session) and every kernel message
# shown under quiet lands in the log. Screenshots every few seconds show the screen too.
# Runs in the forge VM:
#
#   scripts/tests/boot-console.sh NAME --iso FILE [--minutes N]      a live CD
#   scripts/tests/boot-console.sh NAME --disk FILE [--minutes N]     an installed disk
#   scripts/tests/boot-console.sh NAME --firmware --iso FILE|--disk FILE   the whole way:
#        Open Firmware and GRUB on the screen (screenshots every 2 s at first), no serial console
#
# Writes out/boot/NAME/console.log (the console, as written), NAME/lines.txt (each line
# once, with when it first came, that isn't the kernel's own banner) and NAME/shot-*.png.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="${G4_WORK:-$HOME/work}"
name="${1:?name}"; shift
iso=""; disk=""; minutes=12; firmware=0
while [ $# -gt 0 ]; do
  case "$1" in
    --iso) iso="$2"; shift ;;
    --disk) disk="$2"; shift ;;
    --minutes) minutes="$2"; shift ;;
    --firmware) firmware=1 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
OUT="$ROOT/out/boot/$name"; rm -rf "$OUT"; mkdir -p "$OUT"
T="$WORK/boot-console-$name"; sudo rm -rf "$T"; mkdir -p "$T"

QEMU=(qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1280 -g 1024x768x32
      -netdev user,id=n0 -device sungem,netdev=n0)
args=""
if [ -n "$iso" ]; then
  QEMU+=(-drive "file=$iso,format=raw,if=ide,index=2,media=cdrom,readonly=on")
  if [ "$firmware" = 1 ]; then
    QEMU+=(-boot d -prom-env 'boot-device=cd:,\boot\grub\powerpc.elf')
  else
    # The CD's kernel, initramfs and its menu's first entry, as GRUB would start them.
    xorriso -osirrox on -indev "$iso" -extract /boot/vmlinux "$T/vmlinux" \
      -extract /boot/initramfs.xz "$T/initramfs.xz" -extract /boot/grub/grub.cfg "$T/grub.cfg" >/dev/null 2>&1
    args=$(awk '$1 == "linux" { $1 = ""; $2 = ""; sub(/^ +/, ""); print; exit }' "$T/grub.cfg")
    QEMU+=(-kernel "$T/vmlinux" -initrd "$T/initramfs.xz")
  fi
fi
if [ -n "$disk" ] && [ "$firmware" = 1 ]; then
  # An installed disk the whole way: Open Firmware starts GRUB from the disk's bootstrap
  # partition, as scripts/qemu-cd.sh --from-disk does.
  QEMU+=(-drive "file=$disk,format=raw,if=ide,index=0")
  bootpart=$(parted -sm "$disk" print 2>/dev/null | awk -F: '$6 == "bootstrap" { print $1 }' | tail -n 1)
  QEMU+=(-boot c -prom-env "boot-device=hd:${bootpart:-2},\\System\\Library\\CoreServices\\grub.elf")
elif [ -n "$disk" ]; then
  # An installed disk: its own kernel, initramfs (if it has one) and GRUB's default entry,
  # read from its G4 Linux partition. (By offset, from the Apple partition map: the VM's
  # kernel may not read that map, so a loop device's partitions can't be counted on.)
  QEMU+=(-drive "file=$disk,format=raw,if=ide,index=0")
  read -r off size < <(python3 "$ROOT/scripts/tests/apm-partition.py" "$disk" g4linux)
  loop=$(sudo losetup -f --show -r -o "$off" --sizelimit "$size" "$disk")
  mnt="$T/mnt"; mkdir -p "$mnt"
  if sudo mount -r "$loop" "$mnt" 2>/dev/null && [ -f "$mnt/boot/grub/grub.cfg" ]; then
    sudo cp "$mnt/boot/grub/grub.cfg" "$T/grub.cfg"
    k=$(awk '$1 == "linux" { print $2; exit }' "$T/grub.cfg"); i=$(awk '$1 == "initrd" { print $2; exit }' "$T/grub.cfg")
    sudo cp "$mnt$k" "$T/vmlinux"; [ -n "$i" ] && sudo cp "$mnt$i" "$T/initrd"
    sudo chown "$(id -u)" "$T"/*
    args=$(awk '$1 == "linux" { $1 = ""; $2 = ""; sub(/^ +/, ""); print; exit }' "$T/grub.cfg")
  fi
  mountpoint -q "$mnt" && sudo umount "$mnt"
  sudo losetup -d "$loop"
  [ -f "$T/vmlinux" ] || { echo "no /boot/grub/grub.cfg with a kernel on $disk" >&2; exit 1; }
  QEMU+=(-kernel "$T/vmlinux")
  [ -f "$T/initrd" ] && QEMU+=(-initrd "$T/initrd")
fi
[ "$firmware" = 1 ] || QEMU+=(-append "$args console=tty0 console=ttyS0")
shown="${args:-the menu, from Open Firmware}"
echo "$shown" > "$OUT/args.txt"
echo "== $name: $shown"

SOCK="$T/monitor"
"${QEMU[@]}" -display none -serial "file:$OUT/console.log" -monitor "unix:$SOCK,server,nowait" \
  2> "$OUT/qemu-stderr.log" &
qpid=$!
trap 'kill $qpid 2>/dev/null || true' EXIT
shot() {
  local ppm="$T/screen.ppm"; rm -f "$ppm"
  echo "screendump $ppm" | socat - "UNIX-CONNECT:$SOCK" >/dev/null 2>&1 || return 0
  sleep 1
  [ -s "$ppm" ] && python3 -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])' "$ppm" "$OUT/$1.png"
}
start=$(date +%s); n=0
while kill -0 "$qpid" 2>/dev/null; do
  el=$(( $(date +%s) - start ))
  [ "$el" -ge $((minutes * 60)) ] && break
  n=$((n + 1)); shot "shot-$(printf %03d $n)-$(printf %04d $el)s"
  # (often at first, for Open Firmware's and GRUB's text; then every 15 s)
  if [ "$firmware" = 1 ] && [ "$el" -lt 180 ]; then sleep 2; else sleep 15; fi
done
kill $qpid 2>/dev/null || true; wait $qpid 2>/dev/null || true
# Each console line once, in order; the kernel's own banner (its first lines) is not ours to
# hide under quiet, but everything else is listed.
tr -d '\r' < "$OUT/console.log" | sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g' | awk 'NF && !seen[$0]++' > "$OUT/lines.txt"
echo "   $(wc -l < "$OUT/lines.txt") distinct console lines; $n screenshots: out/boot/$name/"
