#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# What scripts/tests/bluetooth-vhci.sh puts into the emulated G4, from a PowerPC build
# root (the forge's, or a copy) that has net-wireless/bluez and media-sound/bluez-alsa
# installed: their files (and media-libs/sbc's), BlueZ's emulator btvirt and btmgmt
# (built here from BlueZ's own source with --enable-testing: not on the disc), bt-test,
# G4 Linux's Bluetooth settings (branding/system), and a kernel's modules.
#   scripts/tests/bluetooth-vhci-payload.sh BUILDROOT KERNEL-OUT PAYLOAD-DIR
# KERNEL-OUT: kernel/build.sh's out/kernel/VERSION (with the test fragment's hci_vhci).
set -euo pipefail
BR=$1 KO=$2 P=$3
REPO=$(cd "$(dirname "$0")/../.." && pwd)
in_br() { sudo chroot "$BR" /usr/bin/env -i HOME=/root QEMU_CPU=7447a PATH=/usr/sbin:/usr/bin:/sbin:/bin /bin/bash -lc "$*"; }
mkdir -p "$P"

# The packages' files, as installed.
: > "$P/files.txt"
for pkg in net-wireless/bluez media-sound/bluez-alsa media-libs/sbc; do
	d=$(ls -d "$BR"/var/db/pkg/$pkg-[0-9]* | head -1)
	awk '$1 == "obj" || $1 == "sym" {print $2}' "$d/CONTENTS" >> "$P/files.txt"
done
sudo tar -C "$BR" -cf "$P/bt-root.tar" --no-recursion $(sed 's|^/||' "$P/files.txt" | while read -r f; do [ -e "$BR/$f" ] || [ -L "$BR/$f" ] && echo "$f"; done)

# btvirt and btmgmt, from BlueZ's source with its tests on.
v=$(basename "$(ls -d "$BR"/var/db/pkg/net-wireless/bluez-[0-9]*)" | sed 's/^bluez-//; s/-r[0-9]*$//')
if [ ! -x "$BR/var/tmp/bt-testing/bluez-$v/emulator/btvirt" ]; then
	sudo mkdir -p "$BR/var/tmp/bt-testing"
	sudo tar -C "$BR/var/tmp/bt-testing" -xf "$HOME/work/distfiles/bluez-$v.tar.xz"
	# The emulator on a big-endian host: some of its events take a handle (or a reason)
	# that is already little-endian and swap it again (cpu_to_le16 on a wire value), which
	# a little-endian PC never notices. A connection's handle came out as 256, the kernel
	# knew no such connection, and pairing stalled. (Test-only: btvirt isn't on the disc.)
	# Data passed between its controllers likewise read the handle in the packet's header as
	# the host's own order, found no connection, and dropped every packet (SDP timed out).
	sudo sed -i -E -e 's/(\.handle = )cpu_to_le16\(cmd->handle\);/\1cmd->handle;/' \
		-e 's/(ev\.status = )cpu_to_le16\(cmd->reason\);/\1cmd->reason;/' \
		-e 's/acl_(handle|flags)\(hdr(\.|->)handle\)/acl_\1(le16_to_cpu(hdr\2handle))/g' \
		-e 's/(hdr\.handle = )acl_handle_pack\(conn->handle, ACL_START\);/\1cpu_to_le16(acl_handle_pack(conn->handle, ACL_START));/' \
		"$BR/var/tmp/bt-testing/bluez-$v/emulator/btdev.c"
	in_br "cd /var/tmp/bt-testing/bluez-$v && ./configure --quiet --enable-testing --disable-obex --disable-mesh \
		--disable-cups --disable-midi --disable-systemd --disable-manpages --enable-library && \
		make -j8 emulator/btvirt tools/btmgmt >/dev/null"
fi
sudo cp "$BR/var/tmp/bt-testing/bluez-$v/emulator/btvirt" "$BR/var/tmp/bt-testing/bluez-$v/tools/btmgmt" "$P/"
# bt-test, for PowerPC.
sudo cp "$REPO/scripts/tests/bt-test.c" "$BR/var/tmp/bt-testing/"
in_br "cd /var/tmp/bt-testing && gcc -O2 -o bt-test bt-test.c \$(pkg-config --cflags --libs gio-2.0)"
sudo cp "$BR/var/tmp/bt-testing/bt-test" "$P/"

# G4 Linux's settings for them, as g4-setup puts them.
cp "$REPO/branding/system/bluetooth-main.conf" "$REPO/branding/system/bluealsa.confd" \
	"$REPO/branding/system/70-g4-bluetooth.rules" "$P/"
# The kernel's modules (with hci_vhci and uhid), in place of the disc's.
tar -C "$KO/modules" -cf "$P/modules.tar" lib/modules
sudo chown -R "$(id -u)" "$P"
ls -la "$P"
