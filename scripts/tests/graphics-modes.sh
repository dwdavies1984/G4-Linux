#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# GRUB's Graphics menu and g4linux.graphics= (in the forge VM, or anywhere with GRUB's
# tools): g4-graphics writes X's settings for each mode, g4-session starts the
# compositor only in auto, the installed Mac's submenu (41_g4linux) and the CD's are
# GRUB script GRUB can read, with the right kernel arguments.
#   scripts/tests/graphics-modes.sh
set -u
cd "$(dirname "$0")/../.."
pass=0; fail=0
ok() { echo "ok   $*"; pass=$((pass + 1)); }
no() { echo "FAIL $*"; fail=$((fail + 1)); }
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT

# A 12-inch PowerBook's /sys: the GeForce FX Go5200 on nouveau (graphics-detect.sh's machine).
machine() {   # NAME DRIVER
	local s="$T/$1/sys" d
	mkdir -p "$s/bus/pci/drivers/$2"
	d="$s/bus/pci/devices/0000:00:10.0"; mkdir -p "$d"
	echo 0x030000 > "$d/class"; echo 0x10de > "$d/vendor"; echo 0x0329 > "$d/device"
	[ "$2" = none ] || ln -s "../../../bus/pci/drivers/$2" "$d/driver"
}
graphics() {   # NAME, the kernel's command line: X's settings
	echo "$2" > "$T/$1/cmdline"
	G4_SYSFS="$T/$1/sys" G4_XORG_DIR="$T/$1/xorg" G4_CMDLINE="$T/$1/cmdline" G4_DMESG=true branding/system/g4-graphics
	cat "$T/$1/xorg/10-g4-graphics.conf" 2>/dev/null
}
echo "1. g4-graphics"
machine pb pb-nouveau 2>/dev/null; rm -rf "$T/pb"; machine pb nouveau
c=$(graphics pb "root=/dev/sda3 quiet")
echo "$c" | grep -q 'Driver "nouveau"' && ! echo "$c" | grep -q GLX && ok "auto (nothing said): nouveau, OpenGL on" || no "auto: $c"
c=$(graphics pb "quiet g4linux.graphics=noeffects")
echo "$c" | grep -q 'Driver "nouveau"' && ! echo "$c" | grep -q GLX && ok "noeffects: nouveau, OpenGL on" || no "noeffects: $c"
c=$(graphics pb "g4linux.graphics=nogl")
echo "$c" | grep -q 'Driver "nouveau"' && echo "$c" | grep -q 'Option "GLX" "Disable"' && ok "nogl: nouveau, GLX off" || no "nogl: $c"
c=$(graphics pb "g4linux.graphics=auto g4linux.graphics=nogl")
echo "$c" | grep -q 'Option "GLX" "Disable"' && ok "the last g4linux.graphics= counts" || no "the last one: $c"
c=$(graphics pb "g4linux.graphics=nonsense")
echo "$c" | grep -q 'Driver "nouveau"' && ! echo "$c" | grep -q GLX && ok "a value it doesn't know: auto" || no "unknown value: $c"
# Safe graphics: the kernel's driver kept off (no driver bound), X on Open Firmware's framebuffer.
rm -rf "$T/safe"; machine safe none
s0=$(date +%s%N)
c=$(graphics safe "nouveau.modeset=0 radeon.modeset=0 g4linux.graphics=safe")
ms=$(( ($(date +%s%N) - s0) / 1000000 ))
echo "$c" | grep -q 'Driver "fbdev"' && echo "$c" | grep -q 'Option "fbdev" "/dev/fb0"' && echo "$c" | grep -q 'Option "GLX" "Disable"' &&
	ok "safe: fbdev on /dev/fb0, GLX off" || no "safe: $c"
[ "$ms" -lt 2000 ] && ok "safe: no wait for a driver that won't come ($ms ms)" || no "safe: waited $ms ms"
c=$(graphics safe "quiet")
[ -z "$c" ] && ok "no driver and auto: left to X, as before" || no "no driver, auto: $c"

echo "2. g4-session's choice of the compositor"
choice() {   # the kernel's command line: started or not
	# (The part of g4-session that decides, run with this command line.)
	sed -n '/^graphics=\$(tr/,/^fi$/p' branding/desktop/g4-session |
		sed -e "s|/proc/cmdline|$T/cl|" -e 's|g4-compositor &|echo started|' -e 's|command -v g4-compositor >/dev/null|true|' > "$T/choice.sh"
	echo "$1" > "$T/cl"
	( gpu_proven() { return 0; }; HOME="$T/home"; . "$T/choice.sh" )
}
[ "$(choice 'quiet')" = started ] && ok "auto: the compositor started" || no "auto: not started"
for m in safe nogl noeffects; do
	[ -z "$(choice "g4linux.graphics=$m")" ] && ok "$m: no compositor" || no "$m: the compositor started"
done

echo "3. GRUB: the installed Mac's submenu (41_g4linux) and the CD's menu"
LIB=$(ls /usr/share/grub/grub-mkconfig_lib "$HOME"/work/buildroot-ppc/usr/share/grub/grub-mkconfig_lib 2>/dev/null | head -1)
CHECK=$(command -v grub-script-check || command -v grub2-script-check)
if [ -z "$LIB" ] || [ -z "$CHECK" ]; then echo "     (no GRUB tools here: skipped)"; else
	# GRUB's own library, with the device questions answered as on a 12-inch PowerBook.
	mkdir -p "$T/lib" "$T/boot"
	{ cat "$LIB"; cat <<-'STUB'
		make_system_path_relative_to_its_root() { echo "/boot/${1##*/}"; }
		prepare_grub_to_access_device() { echo "search --no-floppy --fs-uuid --set=root 1234-ABCD"; }
	STUB
	} > "$T/lib/grub-mkconfig_lib"
	touch "$T/boot/vmlinux-7.3.8-g4linux" "$T/boot/vmlinux-7.3.9-g4linux" "$T/boot/vmlinux-7.3.9-g4linux.old"
	out=$(pkgdatadir="$T/lib" G4_BOOT="$T/boot" GRUB_DEVICE=/dev/sda3 GRUB_DEVICE_BOOT=/dev/sda3 \
		GRUB_CMDLINE_LINUX_DEFAULT="quiet splash logo.nologo radeon.agpmode=-1 vt.global_cursor_default=0" sh branding/system/41_g4linux)
	echo "$out" > "$T/41.cfg"
	"$CHECK" "$T/41.cfg" && ok "41_g4linux's output is GRUB script GRUB reads" || { no "41_g4linux's output doesn't check"; cat "$T/41.cfg"; }
	echo "$out" | grep -q "linux /boot/vmlinux-7.3.9-g4linux root=/dev/sda3 ro .* nouveau.modeset=0 radeon.modeset=0 g4linux.graphics=safe" &&
		ok "Safe graphics: the newest kernel, root, the usual arguments, the drivers off" || no "Safe graphics' entry: $(echo "$out" | grep -m1 'linux /boot')"
	[ "$(echo "$out" | grep -c 'menuentry ')" = 3 ] && echo "$out" | grep -q "g4linux.graphics=nogl" && echo "$out" | grep -q "g4linux.graphics=noeffects" &&
		ok "three entries: safe, nogl, noeffects" || no "entries: $(echo "$out" | grep -c 'menuentry ')"
	echo "$out" | grep -q "search --no-floppy" && ok "each finds its disk first" || no "no search line"
	# A Mac mini (its device tree's model): a fourth entry, for a DVI screen that stays dark.
	mkdir -p "$T/dt-mini"; printf 'PowerMac10,1\0' > "$T/dt-mini/model"
	mini=$(pkgdatadir="$T/lib" G4_BOOT="$T/boot" G4_DT="$T/dt-mini" GRUB_DEVICE=/dev/sda3 GRUB_DEVICE_BOOT=/dev/sda3 \
		GRUB_CMDLINE_LINUX_DEFAULT="quiet splash logo.nologo radeon.agpmode=-1 vt.global_cursor_default=0" sh branding/system/41_g4linux)
	echo "$mini" > "$T/41-mini.cfg"
	"$CHECK" "$T/41-mini.cfg" && [ "$(echo "$mini" | grep -c 'menuentry ')" = 4 ] &&
		echo "$mini" | grep -q "linux /boot/vmlinux-7.3.9-g4linux root=/dev/sda3 ro .* video=DVI-I-1:D radeon.tv=0" &&
		ok "a Mac mini: a fourth entry, the DVI port's digital output forced" || no "the Mac mini's entry: $(echo "$mini" | grep -c 'menuentry ')"
	mkdir -p "$T/dt-pb"; printf 'PowerBook6,2\0' > "$T/dt-pb/model"
	pb=$(pkgdatadir="$T/lib" G4_BOOT="$T/boot" G4_DT="$T/dt-pb" GRUB_DEVICE=/dev/sda3 GRUB_DEVICE_BOOT=/dev/sda3 \
		GRUB_CMDLINE_LINUX_DEFAULT="quiet splash logo.nologo radeon.agpmode=-1 vt.global_cursor_default=0" sh branding/system/41_g4linux)
	[ "$pb" = "$out" ] && ok "the 12-inch PowerBook: the same three entries as before" || no "the 12-inch's submenu changed"
	"$CHECK" live/cd/grub.cfg && ok "the CD's menu is GRUB script GRUB reads" || no "the CD's grub.cfg doesn't check"
	[ "$(grep -c 'g4linux.graphics=' live/cd/grub.cfg)" -ge 4 ] && ok "the CD's Graphics submenu: safe (twice), nogl, noeffects" || no "the CD's entries"
	grep -q 'video=DVI-I-1:D radeon.tv=0' live/cd/grub.cfg && ok "the CD's Graphics submenu: the Mac mini's DVI entry" || no "the CD has no Mac mini DVI entry"
fi
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
