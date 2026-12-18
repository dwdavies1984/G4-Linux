#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Wi-Fi with the real iwd, in the emulated G4: no emulated Mac has an AirPort, so the
# kernel's simulated radios (mac80211_hwsim) stand in. iwd runs one as an access point
# and joins it with the other, as on a PowerBook: rfkill, the kernel's Wi-Fi layer,
# iwd's crypto and its D-Bus service all for real. (A stand-in for iwd hid that the
# first kernel had no /dev/rfkill, and iwd would not start on a real PowerBook.)
#
#   scripts/tests/wifi-hwsim.sh [ISO]      in the forge VM (default out/g4linux-public.iso)
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK="${G4_WORK:-$HOME/work}"
ISO="${1:-$ROOT/out/g4linux-public.iso}"
T=$(mktemp -d); trap 'pkill -f "qemu-system-ppc.*$T" 2>/dev/null; rm -rf "$T"' EXIT

# The live disc's start-up, plus a root login on the serial port.
python3 - "$ROOT/live/initramfs/init" "$T/init" <<'PY'
import sys
s = open(sys.argv[1]).read(); line = 'exec switch_root /mnt/root "$init"'
assert s.count(line) == 1
add = 'echo "s0:12345:respawn:/sbin/agetty --autologin root -L 115200 ttyS0 vt100" >> /mnt/root/etc/inittab\n'
open(sys.argv[2], "w").write(s.replace(line, add + line))
PY
chmod 755 "$T/init"
(cd "$T" && echo init | cpio -o -H newc 2>/dev/null | xz --check=crc32 > "$T/extra.xz")
cat "$WORK/live/initramfs.xz" "$T/extra.xz" > "$T/initrd.xz"

qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1280 -g 1024x768x32 \
	-netdev user,id=n0 -device sungem,netdev=n0 \
	-drive "file=$ISO,format=raw,if=ide,index=2,media=cdrom,readonly=on" \
	-kernel "$ROOT/out/kernel/current/vmlinux" -initrd "$T/initrd.xz" \
	-append "g4linux.live quiet" -display none \
	-serial "unix:$T/serial,server,nowait" -monitor none >/dev/null 2>&1 &
sleep 3

python3 - "$T/serial" <<'PY'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(1)
buf = b""
def read_until(marker, limit):
    global buf
    end = time.time() + limit
    while time.time() < end:
        try:
            chunk = s.recv(4096)
            if chunk:
                buf += chunk
        except socket.timeout:
            pass
        if marker in buf:
            out, buf = buf.split(marker, 1)
            return out.decode(errors="replace")
    raise SystemExit(f"FAIL  timed out waiting for {marker!r}")
n = 0
def run(cmd, limit=60):
    global n
    n += 1
    mark = f"@@done{n}@@"
    s.send(f"{cmd}; echo; echo {mark[:2]}''{mark[2:]}\n".encode())
    return read_until(mark.encode(), limit)
# The live system takes a few minutes to start in the emulator.
s.send(b"\n"); read_until(b"#", 900)
fail = 0
def check(ok, what, detail=""):
    global fail
    print(("ok    " if ok else "FAIL  ") + what + (f": {detail}" if detail and not ok else ""))
    fail |= not ok
out = run("ls -l /dev/rfkill; rc-service iwd status")
check("/dev/rfkill" in out and "started" in out, "the radio switch is there and iwd runs", out.strip()[-200:])
run("modprobe mac80211_hwsim radios=2; sleep 8")
out = run("iwctl device list")
check(out.count("station") >= 2, "iwd has both simulated radios", out.strip()[-300:])
run("iwctl device wlan1 set-property Mode ap; sleep 3; iwctl ap wlan1 start G4Test g4linuxtest; sleep 5", 120)
run("iwctl station wlan0 scan; sleep 10", 120)
out = run("iwctl station wlan0 get-networks")
check("G4Test" in out, "the station sees the access point", out.strip()[-300:])
run("iwctl --passphrase g4linuxtest station wlan0 connect G4Test; sleep 10", 120)
out = run("iwctl station wlan0 show")
check("connected" in out, "it joins with WPA2", out.strip()[-300:])
sys.exit(fail)
PY
