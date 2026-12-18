#!/usr/bin/env bash
# Build a disk image for the emulated G4 from Gentoo's official PowerPC
# stage3 (64-bit time, OpenRC) plus our kernel's modules. Runs inside the
# forge VM: `bin/forge rootfs`.
#
# This is a test rig, not the distro: it proves our kernel boots a real
# Gentoo userland. Login on the serial console: root / velocity.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
ROOTFS="$WORK/rootfs-test"
IMG="$WORK/images/velocity-test.ext4"
KOUT="$ROOT/out/kernel/current"

[ -f "$KOUT/release" ] || { echo "no kernel yet: run bin/forge kernel first" >&2; exit 1; }
mkdir -p "$WORK/images"

# ---- 1. Fetch the newest stage3 and verify Gentoo's signature ----
fetch_stage3 ppc stage3-ppc-t64-openrc
tarball="$STAGE3"

# ---- 2. Unpack as root, keeping owners, permissions and file capabilities ----
log "Unpacking into $ROOTFS"
sudo rm -rf "$ROOTFS"; sudo mkdir -p "$ROOTFS"
sudo tar -xpf "$tarball" -C "$ROOTFS" --xattrs-include='*.*' --numeric-owner

# ---- 3. Make it bootable in QEMU ----
log "Configuring for the emulated G4"
release="$(cat "$KOUT/release")"
moddir="$ROOTFS/lib/modules"; [ -L "$ROOTFS/lib" ] && moddir="$ROOTFS/usr/lib/modules"
sudo mkdir -p "$moddir"
# (modules.tar: kernel/build.sh; a modules/ folder from kernels built before)
if [ -f "$KOUT/modules.tar" ]; then
  sudo tar -xf "$KOUT/modules.tar" -C "$moddir" --strip-components=2 "lib/modules/$release"
else
  sudo cp -a "$KOUT/modules/lib/modules/$release" "$moddir/"
fi

sudo tee "$ROOTFS/etc/fstab" >/dev/null <<'EOF'
/dev/sda   /   ext4   noatime   0 1
EOF
sudo sed -i 's/^hostname=.*/hostname="velocity"/' "$ROOTFS/etc/conf.d/hostname"
hash="$(openssl passwd -6 velocity)"
sudo sed -i "s|^root:[^:]*:|root:${hash}:|" "$ROOTFS/etc/shadow"
# Login prompt on the Zilog serial port (ttyS0), which QEMU wires to the terminal.
sudo sed -i 's|^#s0:.*|s0:12345:respawn:/sbin/agetty -L 115200 ttyS0 vt100|' "$ROOTFS/etc/inittab"
grep -q '^s0:' "$ROOTFS/etc/inittab" || \
  echo 's0:12345:respawn:/sbin/agetty -L 115200 ttyS0 vt100' | sudo tee -a "$ROOTFS/etc/inittab" >/dev/null

# A banner at the end of boot, so automated runs can see the machine came up.
sudo tee "$ROOTFS/etc/local.d/velocity-firstlight.start" >/dev/null <<'EOF'
#!/bin/sh
{
  echo "=== VELOCITY FIRST LIGHT ==="
  uname -a
  grep -E '^(cpu|clock|machine|motherboard)' /proc/cpuinfo
  grep -E '^(MemTotal|MemFree|LowTotal|HighTotal)' /proc/meminfo
  echo "init: $(readlink /proc/1/exe)  libc: $(ldd --version 2>&1 | head -1)"
  echo "=== END FIRST LIGHT ==="
} > /dev/console 2>&1
EOF
sudo chmod +x "$ROOTFS/etc/local.d/velocity-firstlight.start"

# ---- 4. Pack into an ext4 image (no loop devices needed) ----
log "Building $IMG"
rm -f "$IMG"
sudo mkfs.ext4 -q -L velocity-root -d "$ROOTFS" "$IMG" 4G
sudo chown "$(id -u):$(id -g)" "$IMG"
echo "   image: $IMG ($(du -h --apparent-size "$IMG" | cut -f1) sparse, $(du -h "$IMG" | cut -f1) used)"
