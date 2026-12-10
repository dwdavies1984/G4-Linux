#!/usr/bin/env bash
# Make the bootable G4 Linux CD. Runs inside the forge VM:
#
#   bin/forge iso        -> out/g4linux.iso, or out/g4linux-public.iso for a public image
#                           (needs bin/forge image first)
#   bin/forge run env VELOCITY_ISO=out/g4linux-cd.iso forge/iso.sh    another name
#
# Open Firmware (hold C at the chime) boots GRUB from the CD's HFS+ side;
# GRUB loads the kernel and the initramfs; the initramfs mounts
# velocity/root.sfs. GRUB's own grub-mkrescue runs inside the build root, so
# the boot loader and its modules always come from the same GRUB.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
LIVE="${VELOCITY_LIVE:-$WORK/live}"   # root.sfs and release (tests use their own)
KOUT="$ROOT/out/kernel/current"
# A public edition's CD is named so, so the two are never mixed up.
EDITION="$(cat "$WORK/image-root/etc/g4linux-edition" 2>/dev/null || echo personal)"
[ "$EDITION" = public ] && ISO="${VELOCITY_ISO:-$ROOT/out/g4linux-public.iso}"
ISO="${VELOCITY_ISO:-${ISO:-$ROOT/out/g4linux.iso}}"
case "$ISO" in /*) ;; *) ISO="$ROOT/$ISO" ;; esac

[ -f "$LIVE/root.sfs" ] || { echo "no system image: run bin/forge image" >&2; exit 1; }
[ "$(cat "$LIVE/release")" = "$(cat "$KOUT/release")" ] ||
  { echo "the image was made with another kernel: run bin/forge image again" >&2; exit 1; }
[ -x "$BR/usr/bin/grub-mkrescue" ] && [ -x "$BR/usr/bin/xorriso" ] ||
  { echo "the build root needs GRUB and xorriso: bin/forge br emerge -1 sys-boot/grub dev-libs/libisoburn" >&2; exit 1; }

OUT="$LIVE/initramfs.xz" "$ROOT/forge/initramfs.sh"

log "Laying out the CD"
stage="/tmp/velocity-cd"   # inside the build root
sudo rm -rf "$BR$stage"; sudo mkdir -p "$BR$stage/boot/grub" "$BR$stage/velocity"
sudo install -m 0644 "$KOUT/vmlinux" "$BR$stage/boot/vmlinux"
sudo install -m 0644 "$LIVE/initramfs.xz" "$BR$stage/boot/initramfs.xz"
sudo install -m 0644 "$ROOT/live/cd/grub.cfg" "$BR$stage/boot/grub/grub.cfg"
# Tests add kernel arguments to every menu entry (VELOCITY_APPEND), such as a
# serial console the emulator can log.
[ -z "${VELOCITY_APPEND:-}" ] ||
  sudo sed -i "s|^\(\s*linux /boot/vmlinux .*\)\$|\1 $VELOCITY_APPEND|" "$BR$stage/boot/grub/grub.cfg"
# The 700 MB image is linked in, not copied (same disk).
sudo ln "$LIVE/root.sfs" "$BR$stage/velocity/root.sfs" 2>/dev/null ||
  sudo cp "$LIVE/root.sfs" "$BR$stage/velocity/root.sfs"
date -u +%Y-%m-%d | sudo tee "$BR$stage/velocity/built" >/dev/null

log "Writing the CD image (grub-mkrescue, emulated)"
chroot_mount "$BR"
in_chroot "$BR" "grub-mkrescue --compress=xz -o /tmp/velocity.iso $stage -- -volid G4LINUX" 2>&1 |
  grep -vE '^xorriso : (UPDATE|NOTE)' || true
[ -s "$BR/tmp/velocity.iso" ] || { echo "grub-mkrescue made no CD image" >&2; exit 1; }
sudo rm -rf "$BR$stage"
mkdir -p "$ROOT/out"
sudo mv "$BR/tmp/velocity.iso" "$ISO.part"
sudo chown "$(id -u):$(id -g)" "$ISO.part"; mv "$ISO.part" "$ISO"
size=$(stat -c %s "$ISO")
log "${ISO#$ROOT/}: $((size / 1048576)) MB"
if [ "$size" -gt $((700 * 1048576)) ]; then
  echo "   larger than a 700 MB CD-R: burn it to a DVD-R (the PowerBook's drive reads both)"
fi
