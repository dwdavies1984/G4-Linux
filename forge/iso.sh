#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Make the bootable G4 Linux CD. Runs inside the forge VM:
#
#   bin/forge iso        -> out/g4linux.iso, or out/g4linux-public.iso for a public image
#                           (needs bin/forge image first)
#   bin/forge run env G4_ISO=out/g4linux-cd.iso forge/iso.sh    another name
#
# Open Firmware (hold C at the chime) boots GRUB from the CD's HFS+ side;
# GRUB loads the kernel and the initramfs; the initramfs mounts
# g4linux/root.sfs. GRUB's own grub-mkrescue runs inside the build root, so
# the boot loader and its modules always come from the same GRUB.
# Read whole before it runs, so that editing it during a long build is safe.
{
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
LIVE="${G4_LIVE:-$WORK/live}"   # root.sfs and release (tests use their own)
KOUT="$ROOT/out/kernel/current"
# A public edition's CD is named so, so the two are never mixed up.
EDITION="$(cat "$WORK/image-root/etc/g4linux-edition" 2>/dev/null || echo personal)"
[ "$EDITION" = public ] && ISO="${G4_ISO:-$ROOT/out/g4linux-public.iso}"
ISO="${G4_ISO:-${ISO:-$ROOT/out/g4linux.iso}}"
case "$ISO" in /*) ;; *) ISO="$ROOT/$ISO" ;; esac

[ -f "$LIVE/root.sfs" ] || { echo "no system image: run bin/forge image" >&2; exit 1; }
[ "$(cat "$LIVE/release")" = "$(cat "$KOUT/release")" ] ||
  { echo "the image was made with another kernel: run bin/forge image again" >&2; exit 1; }
[ -x "$BR/usr/bin/grub-mkrescue" ] && [ -x "$BR/usr/bin/xorriso" ] ||
  { echo "the build root needs GRUB and xorriso: bin/forge br emerge -1 sys-boot/grub dev-libs/libisoburn" >&2; exit 1; }

OUT="$LIVE/initramfs.xz" "$ROOT/forge/initramfs.sh"

# Every file in the system image must read back. Not by mounting it here: this VM's
# kernel lacks xz's PowerPC filter (CONFIG_XZ_DEC_POWERPC), so a mounted test reports
# false "I/O errors" (it did for 2026.12.5). unsquashfs decodes it as a G4 does.
log "Checking every file in the system image reads back (unsquashfs)"
chk="$(mktemp -d)"
if ! sudo unsquashfs -n -no-xattrs -f -d "$chk/x" "$LIVE/root.sfs" > "$chk/log" 2>&1; then
  tail -5 "$chk/log" >&2; sudo rm -rf "${chk:?}"; echo "the system image doesn't read back" >&2; exit 1
fi
sudo rm -rf "${chk:?}"
log "Laying out the CD"
stage="/tmp/g4-cd"   # inside the build root
sudo rm -rf "$BR$stage"; sudo mkdir -p "$BR$stage/boot/grub" "$BR$stage/g4linux"
sudo install -m 0644 "$KOUT/vmlinux" "$BR$stage/boot/vmlinux"
sudo install -m 0644 "$LIVE/initramfs.xz" "$BR$stage/boot/initramfs.xz"
sudo install -m 0644 "$ROOT/live/cd/grub.cfg" "$BR$stage/boot/grub/grub.cfg"
# Tests add kernel arguments to every menu entry (G4_APPEND), such as a
# serial console the emulator can log.
[ -z "${G4_APPEND:-}" ] ||
  sudo sed -i "s|^\(\s*linux /boot/vmlinux .*\)\$|\1 $G4_APPEND|" "$BR$stage/boot/grub/grub.cfg"
# The 700 MB image is linked in, not copied (same disk).
sudo ln "$LIVE/root.sfs" "$BR$stage/g4linux/root.sfs" 2>/dev/null ||
  sudo cp "$LIVE/root.sfs" "$BR$stage/g4linux/root.sfs"
date -u +%Y-%m-%d | sudo tee "$BR$stage/g4linux/built" >/dev/null

log "Writing the CD image (grub-mkrescue, emulated)"
chroot_mount "$BR"
in_chroot "$BR" "grub-mkrescue --compress=xz -o /tmp/g4linux.iso $stage -- -volid G4LINUX" 2>&1 |
  grep -vE '^xorriso : (UPDATE|NOTE)' || true
[ -s "$BR/tmp/g4linux.iso" ] || { echo "grub-mkrescue made no CD image" >&2; exit 1; }
sudo rm -rf "$BR$stage"
mkdir -p "$ROOT/out"
sudo mv "$BR/tmp/g4linux.iso" "$ISO.part"
sudo chown "$(id -u):$(id -g)" "$ISO.part"; mv "$ISO.part" "$ISO"
size=$(stat -c %s "$ISO")
log "${ISO#$ROOT/}: $((size / 1048576)) MB"
# And the image on the CD is that same system image, byte for byte.
m="$(mktemp -d)"
if sudo mount -o loop,ro "$ISO" "$m" 2>/dev/null; then
  if ! sudo cmp -s "$m/g4linux/root.sfs" "$LIVE/root.sfs"; then sudo umount "$m"; echo "the CD's system image differs from the one checked" >&2; exit 1; fi
  sudo umount "$m"
fi
rmdir "$m"
# G4 Linux fits a CD-R (the user's requirement since G4 Linux 27): an 80-minute CD-R holds
# 703 MiB, and 700 keeps a margin. G4_ALLOW_DVD=1 lets a bigger personal build through.
if [ "$size" -gt $((700 * 1048576)) ]; then
  if [ "${G4_ALLOW_DVD:-0}" = 1 ]; then
    echo "   larger than a 700 MB CD-R: burn it to a DVD-R (G4_ALLOW_DVD=1)"
  else
    echo "the CD image is $((size / 1048576)) MiB, over a CD-R's 700: trim the disc (docs/park/disc-size.md), or G4_ALLOW_DVD=1 for a personal build" >&2
    exit 1
  fi
fi
exit
}
