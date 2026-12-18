#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# g4-graphics, on pretend machines: each G4 laptop's graphics chip, as the kernel
# shows it in /sys, must get the right X driver; anything else is left to X.
#   scripts/tests/graphics-detect.sh
set -u
cd "$(dirname "$0")/../.."
pass=0; fail=0
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
# machine NAME DRIVER VENDOR DEVICE: a /sys with a host bridge, the display chip, and USB.
machine() {
	local s="$T/$1/sys" d
	mkdir -p "$s/bus/pci/drivers/$2" "$s/bus/pci/drivers/ohci-pci"
	d="$s/bus/pci/devices/0000:00:0b.0"; mkdir -p "$d"
	echo 0x060000 > "$d/class"; echo 0x106b > "$d/vendor"; echo 0x0034 > "$d/device"
	d="$s/bus/pci/devices/0000:00:10.0"; mkdir -p "$d"
	echo 0x030000 > "$d/class"; echo "$3" > "$d/vendor"; echo "$4" > "$d/device"
	[ "$2" = none ] || ln -s "../../../bus/pci/drivers/$2" "$d/driver"
	d="$s/bus/pci/devices/0001:10:1a.0"; mkdir -p "$d"
	echo 0x0c0310 > "$d/class"; echo 0x106b > "$d/vendor"; echo 0x0035 > "$d/device"
	ln -s "../../../bus/pci/drivers/ohci-pci" "$d/driver"
}
expect() {
	local name="$1" want="$2" got
	G4_SYSFS="$T/$name/sys" G4_XORG_DIR="$T/$name/xorg" branding/system/g4-graphics
	got=$(sed -n 's/^\tDriver "\(.*\)"/\1/p' "$T/$name/xorg/10-g4-graphics.conf" 2>/dev/null)
	if [ "$got" = "$want" ]; then echo "ok   $name: ${want:-left to X}"; pass=$((pass + 1));
	else echo "FAIL $name: wanted '${want:-left to X}', got '${got:-nothing}'"; fail=$((fail + 1)); fi
}
machine pb12-fx5200 nouveau 0x10de 0x0329;     expect pb12-fx5200 nouveau
machine pb17-gf4-440 nouveau 0x10de 0x0179;    expect pb17-gf4-440 nouveau
machine pb15-9700 radeon 0x1002 0x4e56;        expect pb15-9700 radeon
machine ibook-9200 radeon 0x1002 0x5c63;       expect ibook-9200 radeon
machine ti-rage128 aty128fb 0x1002 0x4c46;     expect ti-rage128 fbdev
machine qemu-vga bochs-drm 0x1234 0x1111;      expect qemu-vga ""
# A driver X doesn't know is left alone; and a moved disk's old file goes.
mkdir -p "$T/qemu-vga/xorg"; echo stale > "$T/qemu-vga/xorg/10-g4-graphics.conf"; expect qemu-vga ""
grep -q 'Option "fbdev" "/dev/fb0"' "$T/ti-rage128/xorg/10-g4-graphics.conf" &&
	{ echo "ok   ti-rage128: on /dev/fb0"; pass=$((pass + 1)); } || { echo "FAIL ti-rage128: no framebuffer"; fail=$((fail + 1)); }
# The 3D each chip gets: Mesa Amber over DRI2 for the Radeons before the 9500, from the
# kernel's family line or, when that has left the log, the chip's PCI id; today's Mesa
# over DRI3 for the others, the 12-inch's GeForce FX among them, as before.
mkdir -p "$T/root/usr/lib"; touch "$T/root/usr/lib/libGLX_amber.so.0"
gl() {   # NAME KERNEL-LOG-LINE: the DRI and GLX vendor options written
	printf '%s\n' "$2" > "$T/$1/dmesg"
	G4_SYSFS="$T/$1/sys" G4_XORG_DIR="$T/$1/xorg" G4_ROOT="$T/root" G4_DMESG="cat $T/$1/dmesg" branding/system/g4-graphics
	sed -n 's/^\tOption "DRI" "\(.\)"/DRI\1/p; s/^\tOption "GlxVendorLibrary" "\(.*\)"/\1/p' "$T/$1/xorg/10-g4-graphics.conf" | tr '\n' ' '
}
check() {   # WHAT GOT WANTED
	if [ "$2" = "$3" ]; then echo "ok   $1"; pass=$((pass + 1));
	else echo "FAIL $1: wanted '$3', got '$2'"; fail=$((fail + 1)); fi
}
check "ibook-9200, the kernel's line: Amber, DRI2" "$(gl ibook-9200 '[drm] initializing kernel modesetting (RV280 0x1002:0x5C63 0x106B:0x0000 0x01).')" "DRI2 amber "
check "ibook-9200, no line in the log: Amber, DRI2, by its PCI id" "$(gl ibook-9200 '')" "DRI2 amber "
machine ti-9000 radeon 0x1002 0x4c66
check "ti-9000 (RV250), no line in the log: Amber, DRI2" "$(gl ti-9000 '')" "DRI2 amber "
check "pb15-9700, no line in the log: today's Mesa, DRI3" "$(gl pb15-9700 '')" "DRI3 "
check "pb12-fx5200, the kernel's line: today's Mesa, DRI3" "$(gl pb12-fx5200 'nouveau 0000:00:10.0: NVIDIA NV34 (034900a1)')" "DRI3 "
check "pb12-fx5200, no line in the log: the same" "$(gl pb12-fx5200 '')" "DRI3 "
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
