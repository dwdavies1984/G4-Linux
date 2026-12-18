#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Cross-compile a static busybox for the G4 with the forge's native cross
# compiler, for testing the CD's start-up program before the build root has
# its own. Prints the path of the result.
set -euo pipefail
. "$1/forge/lib.sh"
V=1.37.0
src="$WORK/distfiles/busybox-$V.tar.bz2"
[ -f "$src" ] || curl -fsSL -o "$src" "https://busybox.net/downloads/busybox-$V.tar.bz2"
echo "ad8fd06f082699774f990a53d7a73b189ed404fe0a2166aff13eae4d9d8ee5c9239493befe949c98801fe7897520dbff3ed0224faa7205854ce4fa975e18467e  $src" | sha512sum -c --quiet
sudo rm -rf "$XR/tmp/bb" && sudo mkdir -p "$XR/tmp/bb" && sudo tar -xjf "$src" -C "$XR/tmp/bb"
sudo chroot "$XR" /bin/bash -c "cd /tmp/bb/busybox-$V && make -s defconfig >/dev/null && \
  sed -i -e 's/^# CONFIG_STATIC is not set/CONFIG_STATIC=y/' -e 's/^CONFIG_TC=y/# CONFIG_TC is not set/' \
         -e 's/^CONFIG_FEATURE_TC_INGRESS=y/# CONFIG_FEATURE_TC_INGRESS is not set/' -e 's/^CONFIG_SHA1_HWACCEL=y/# CONFIG_SHA1_HWACCEL is not set/' -e 's/^CONFIG_SHA256_HWACCEL=y/# CONFIG_SHA256_HWACCEL is not set/' .config && \
  make -s oldconfig </dev/null >/dev/null 2>&1; \
  make -s -j\$(nproc) CROSS_COMPILE=$TARGET- CFLAGS='-O2 -mcpu=7450' busybox >/tmp/bb/build.log 2>&1 || { tail -20 /tmp/bb/build.log; exit 1; }"
mkdir -p "$WORK/test"
cp "$XR/tmp/bb/busybox-$V/busybox" "$WORK/test/busybox"
file "$WORK/test/busybox" | cut -d, -f1-4
