#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The desktop G4s' ATI chips in the emulated G4: QEMU's ati-vga is a Rage 128 Pro
# (model rage128p: the Cube's, the AGP Power Mac G4's, the PCI Graphics G4's) or a
# Radeon 7000 (rv100: the QuickSilver's and the eMac's family). The live CD's system
# starts on it with this tree's g4-graphics laid in; instead of the whole start-up
# (a quarter of an hour in the emulator), a short script runs as the system comes up:
# which kernel driver took the chip (and whether Open Firmware's framebuffer, offb,
# kept it from it), what g4-graphics writes for X, and X itself on that, uncomposited,
# with a window, whose picture is kept. Everything it saw is printed.
#
#   scripts/tests/graphics-qemu-ati.sh [rage128p|rv100|both] [ISO]   in the forge VM
#   G4_KERNEL=vmlinux ...   another kernel (a test build); G4_LOGLEVEL=7 for all its lines
#
# (QEMU 10.0's OpenBIOS can't set up the rv100 model ("Cannot manage 'VGA controller'"),
# and the kernel then stops before its console: only the Rage 128 runs here.)
# (QEMU's ati-vga is a 2D chip only: no 3D engine and no command processor, so the
# Radeon's 3D can't be tried here; mesa-amber's r100 needs a real Mac.)
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK="${G4_WORK:-$HOME/work}"
which=${1:-both}
ISO="${2:-$ROOT/out/g4linux-public.iso}"
SHOTS="$ROOT/out/screens/graphics-qemu"
. "$ROOT/scripts/tests/own-procs.sh"     # (the emulator stopped through its own process group only)
QEMU_PG=
T=$(mktemp -d); trap 'group_stop "$QEMU_PG"; rm -rf "$T"' EXIT
mkdir -p "$SHOTS"

# What runs in the emulated Mac, as the CD's system starts (in place of its init).
cat > "$T/probe" <<'EOF'
#!/bin/sh
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev 2>/dev/null
mkdir -p /dev/pts /dev/shm; mount -t devpts devpts /dev/pts; for d in /tmp /run /var/log /var/lib/xkb; do mount -t tmpfs tmpfs $d; done
echo "== the chip"; for d in /sys/bus/pci/devices/*; do case $(cat $d/class) in 0x03*) echo "$(basename $d) $(cat $d/vendor):$(cat $d/device) driver=$(basename "$(readlink $d/driver)" 2>/dev/null)";; esac; done
[ -n "$(grep -l 0x1002 /sys/bus/pci/devices/*/vendor)" ] && modprobe radeon 2>&1 | head -3
sleep 3
echo "== the kernel's lines"; dmesg | grep -iE 'aty128|offb|radeon|\[drm\]|fb[0-9]:|frame ?buffer|Console: switching|of-display' | head -30
echo "== framebuffers"; for f in /sys/class/graphics/fb*; do echo "$(basename $f) $(cat $f/name) on $(basename "$(readlink $f/device)" 2>/dev/null) $(cat $f/virtual_size 2>/dev/null) bpp $(cat $f/bits_per_pixel 2>/dev/null)"; done
echo "== who holds the chip's memory"; grep -iE -B1 -A3 'offb|aty|radeon|display' /proc/iomem | head -20
echo "== the chip and its kernel driver, now"; for d in /sys/bus/pci/devices/*; do case $(cat $d/class) in 0x03*) echo "$(basename $d) driver=$(basename "$(readlink $d/driver)" 2>/dev/null)";; esac; done
echo "== g4-graphics"; G4_DMESG=dmesg /usr/libexec/g4linux/g4-graphics --show; /usr/libexec/g4linux/g4-graphics
echo "== X"
Xorg :0 -nolisten tcp -noreset -ac vt1 > /tmp/x.out 2>&1 &
for i in $(seq 300); do [ -e /tmp/.X11-unix/X0 ] && xdpyinfo -display :0 >/dev/null 2>&1 && break; sleep 3; done
sleep 5
grep -E '\(II\) (LoadModule|[A-Za-z0-9]+\(0\): (Output|Virtual|Using|Depth|Pixel|Chipset|Video|Mode|Acceleration|EXA|shadow|Setting))|\(EE\)|\(WW\)' /var/log/Xorg.0.log | grep -vE 'font|xkb|evdev|libinput|keyboard|mouse' | head -40
export DISPLAY=:0
xsetroot -solid '#3a5f8a'; xdpyinfo | grep -E 'dimensions|depth of root'
xterm -geometry 70x12+80+80 -bg white -fg black -e sh -c 'echo G4 Linux on this chip, uncomposited; sleep 600' &
xclock -geometry 160x160+560+120 2>/dev/null &
sleep 20
echo "== X-UP"
sleep 600
EOF
chmod 755 "$T/probe"
python3 - "$ROOT/live/initramfs/init" "$T/init" <<'PY'
import sys
s = open(sys.argv[1]).read(); line = 'exec switch_root /mnt/root "$init"'
assert s.count(line) == 1
add = ('cp /g4-graphics /mnt/root/usr/libexec/g4linux/g4-graphics && chmod 755 /mnt/root/usr/libexec/g4linux/g4-graphics\n'
       'cp /probe /mnt/root/probe\n'
       'exec switch_root /mnt/root /probe\n')
open(sys.argv[2], "w").write(s.replace(line, add + line))
PY
chmod 755 "$T/init"
cp "$ROOT/branding/system/g4-graphics" "$T/g4-graphics"
(cd "$T" && printf '%s\n' init g4-graphics probe | cpio -o -H newc 2>/dev/null | xz --check=crc32 > "$T/extra.xz")
cat "$WORK/live/initramfs.xz" "$T/extra.xz" > "$T/initrd.xz"

fail=0
one() {   # MODEL
	local model=$1 log="$T/serial-$1.log" mon="$T/monitor-$1"
	echo "===== ati-vga model=$model"
	: > "$log"
	setsid nice -n 5 qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1280 \
		-vga none -device "ati-vga,model=$model" \
		-drive "file=$ISO,format=raw,if=ide,index=2,media=cdrom,readonly=on" \
		-kernel "${G4_KERNEL:-$ROOT/out/kernel/current/vmlinux}" -initrd "$T/initrd.xz" \
		-append "g4linux.live console=ttyS0 loglevel=${G4_LOGLEVEL:-4}" -display none \
		-serial "file:$log" -monitor "unix:$mon,server,nowait" > "$T/qemu-$model.log" 2>&1 &
	QEMU_PG=$!
	local n=0
	while ! grep -q "== X-UP" "$log" 2>/dev/null && [ $n -lt 300 ]; do sleep 6; n=$((n + 1)); done
	tr -d '\r' < "$log" | sed -n '/^== the chip/,/^== X-UP/p'
	cp "$log" "$ROOT/out/logs/graphics-qemu-$model-serial.log"
	if grep -q "== X-UP" "$log"; then
		echo "screendump $T/$model.ppm" | socat - "UNIX-CONNECT:$mon" >/dev/null 2>&1; sleep 3
		python3 -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])' "$T/$model.ppm" "$SHOTS/$model-x.png" &&
			echo "   picture: out/screens/graphics-qemu/$model-x.png"
	else
		echo "FAIL $model: X didn't come up in 30 minutes; the serial port's last lines:"; tail -20 "$log"; fail=1
	fi
	group_stop "$QEMU_PG"; QEMU_PG=
}
case "$which" in
	both) one rage128p; one rv100 ;;
	*) one "$which" ;;
esac
[ "$fail" = 0 ]
