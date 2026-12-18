#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Bluetooth with the real BlueZ and bluez-alsa, big-endian, in the emulated G4: no emulated
# Mac has Bluetooth, so BlueZ's own emulator (btvirt, through the kernel's hci_vhci) makes
# two controllers, hci0 and hci1, which find, pair and play to each other as two Macs would.
#   - the services start as an adapter appears (udev, rc_hotplug), with iwd's stand-in
#     /dev/rfkill (a FIFO) in place, as on every G4 Linux: bluetoothd must not wait on it;
#   - pairing with Secure Simple Pairing's code, through an agent;
#   - Bluetooth off stays off when bluetoothd starts again (G4 Linux's BlueZ patch);
#   - A2DP: a 1 kHz tone played big-endian through ~/.asoundrc's default as System Settings
#     writes it (plug, bluealsa, SBC), heard on the other controller as 1 kHz;
#   - mice and keyboards: a Bluetooth mouse's reports through /dev/uhid, as BlueZ hands them on.
#
#   scripts/tests/bluetooth-vhci.sh ISO VMLINUX PAYLOAD     in the forge VM
# PAYLOAD: from scripts/tests/bluetooth-vhci-payload.sh (the packages, btvirt, modules).
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK="${G4_WORK:-$HOME/work}"
ISO="$1" VMLINUX="$2" PAYLOAD="$3"
T=$(mktemp -d); trap 'pkill -f "qemu-system-ppc.*$T" 2>/dev/null; rm -rf "$T"' EXIT

# The live disc's start-up, plus a root login on the serial port; the payload copied into
# the system, and its modules over the disc's (the kernel is the one with hci_vhci).
python3 - "$ROOT/live/initramfs/init" "$T/init" <<'PY'
import sys
s = open(sys.argv[1]).read(); line = 'exec switch_root /mnt/root "$init"'
assert s.count(line) == 1
add = ('echo "s0:12345:respawn:/sbin/agetty --autologin root -L 115200 ttyS0 vt100" >> /mnt/root/etc/inittab\n'
       'cp -a /g4bt /mnt/root/g4bt && mkdir -p /mnt/root/g4bt/m && tar -C /mnt/root/g4bt/m -xf /g4bt/modules.tar && '
       'mount --bind /mnt/root/g4bt/m/lib/modules /mnt/root/lib/modules\n')
open(sys.argv[2], "w").write(s.replace(line, add + line))
PY
chmod 755 "$T/init"
mkdir -p "$T/x/g4bt" && cp "$T/init" "$T/x/init" && cp -a "$PAYLOAD"/. "$T/x/g4bt/"
(cd "$T/x" && find . | cpio -o -H newc 2>/dev/null | xz --check=crc32 -T0 > "$T/extra.xz")
cat "$WORK/live/initramfs.xz" "$T/extra.xz" > "$T/initrd.xz"

qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1280 -g 1024x768x32 \
	-netdev user,id=n0 -device sungem,netdev=n0 \
	-drive "file=$ISO,format=raw,if=ide,index=2,media=cdrom,readonly=on" \
	-kernel "$VMLINUX" -initrd "$T/initrd.xz" \
	-append "g4linux.live quiet" -display none \
	-serial "unix:$T/serial,server,nowait" -monitor none >/dev/null 2>&1 &
sleep 3

python3 - "$T/serial" <<'PY'
import re, socket, sys, time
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
def run(cmd, limit=90):
    global n
    n += 1
    mark = f"@@done{n}@@"
    s.send(f"{cmd}; echo; echo {mark[:2]}''{mark[2:]}\n".encode())
    return read_until(mark.encode(), limit)
s.send(b"\n"); read_until(b"#", 900)
fail = 0
def check(ok, what, detail=""):
    global fail
    print(("ok    " if ok else "FAIL  ") + what + (f": {detail}" if detail and not ok else ""), flush=True)
    fail |= not ok
B = "/g4bt"
T = f"{B}/bt-test"
run("stty -echo; export PS1='# '")
out = run("uname -r; ls -l /dev/rfkill; rc-service iwd status")
check("prw" in out, "iwd's stand-in /dev/rfkill (a FIFO) is there", out.strip()[-200:])

# ---- Installed as g4-setup would: the packages, the settings, the udev rule, rc_hotplug ----
run(f"depmod -a; tar -C / -xpf {B}/bt-root.tar; ldconfig; mkdir -p /etc/bluetooth /var/lib/bluetooth; chmod 700 /var/lib/bluetooth"
    f"; cp {B}/bluetooth-main.conf /etc/bluetooth/main.conf; sed -i 's/^Name = .*/Name = g4test/' /etc/bluetooth/main.conf"
    f"; cp {B}/bluealsa.confd /etc/conf.d/bluealsa; mkdir -p /etc/udev/rules.d; cp {B}/70-g4-bluetooth.rules /etc/udev/rules.d/"
    "; sed -i '/^rc_hotplug=/d' /etc/rc.conf; echo 'rc_hotplug=\"bluetooth bluealsa !*\"' >> /etc/rc.conf"
    "; udevadm control --reload"
    # (the test's second bluealsa answers as org.bluealsa.sink: bluealsa's own policy names org.bluealsa only)
    "; printf '<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN\" "
    "\"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\\n<busconfig><policy user=\"root\">"
    "<allow send_destination_prefix=\"org.bluealsa\"/></policy></busconfig>\\n' > /etc/dbus-1/system.d/g4bt-test.conf"
    "; pkill -HUP -x dbus-daemon; true", 300)
# (rc-service's words are quiet here, rc_quiet: its exit status says, 0 started and 3 stopped)
out = run("ls /usr/libexec/bluetooth/bluetoothd /usr/bin/bluealsa /etc/init.d/bluetooth /etc/init.d/bluealsa >/dev/null && echo installed; "
          "rc-service bluetooth status >/dev/null 2>&1; echo bt=$?; pgrep -c bluetoothd")
check("installed" in out and "bt=3" in out, "BlueZ and bluez-alsa installed, nothing running without an adapter", out.strip()[-300:])

# ---- Two controllers appear: the services start by themselves ----
out = run(f"modprobe hci_vhci && ls -l /dev/vhci; ({B}/btvirt -l2 > /tmp/btvirt.log 2>&1 &); sleep 12; ls /sys/class/bluetooth")
check("hci0" in out and "hci1" in out, "btvirt makes hci0 and hci1", out.strip()[-300:])
# (OpenRC in the emulator takes a minute or more over the two starts; a real G4, seconds)
out = run("t0=$(date +%s); for i in $(seq 1 90); do rc-service bluetooth status >/dev/null 2>&1 && rc-service bluealsa status >/dev/null 2>&1 && break; "
          "sleep 2; done; echo after $(( $(date +%s) - t0 )) s; for s in bluetooth bluealsa; do rc-service $s status >/dev/null 2>&1; echo $s=$?; done; "
          "pgrep -a bluetoothd; pgrep -a bluealsa", 240)
up = "bluetooth=0" in out and "bluealsa=0" in out
check(up, "bluetoothd and bluealsa start as the adapter appears (udev)", out.strip()[-400:])
if not up:
    # Why not, then started by hand so the rest still runs.
    print(run("grep -E '^rc_hotplug' /etc/rc.conf; ls /etc/udev/rules.d; udevadm info /sys/class/bluetooth/hci0 | grep -E 'DEVTYPE|SUBSYSTEM'; "
              "ls /run/openrc/hotplugged /run/openrc/started 2>&1 | tr '\\n' ' '; echo; "
              "udevadm test /sys/class/bluetooth/hci0 2>&1 | grep -i -E 'RUN|70-g4|error' | tail -6", 120).strip())
    print(run("IN_HOTPLUG=1 /etc/init.d/bluetooth start; echo start=$?; IN_HOTPLUG=1 /etc/init.d/bluealsa start; echo start=$?; sleep 5; "
              "pgrep -a bluetoothd; pgrep -a bluealsa; tail -5 /var/log/messages 2>/dev/null", 120).strip())
out = run(f"for i in $(seq 1 30); do {T} show hci1 2>/dev/null | grep -q Powered=1 && break; sleep 2; done; {T} show hci0; {T} show hci1", 120)
check(out.count("Powered=1") == 2, "bluetoothd registers both adapters and turns them on, iwd's FIFO notwithstanding", out.strip()[-300:])
addr = re.findall(r"Address=([0-9A-F:]{17})", out)
if len(addr) < 2:
    raise SystemExit(f"FAIL  no addresses: {out}")
A0, A1 = addr[0], addr[1]
print(f"      hci0 {A0}, hci1 {A1}")

# ---- Pairing, Secure Simple Pairing: a code to confirm, on both sides ----
run(f"({T} agent > /tmp/agent.log 2>&1 &); sleep 2; {T} discoverable hci1 on")
out = run(f"{T} pair hci0 {A1}; {T} show hci0 {A1}; cat /tmp/agent.log", 120)
check("Paired=1 Trusted=1" in out and "RequestConfirmation" in out, "hci0 pairs with hci1, the agent confirming the code", out.strip()[-500:])
if "Paired=1" not in out:
    print(run(f"{B}/btmgmt --index 0 info | head -8; {B}/btmgmt --index 1 info | head -8; grep -i bluetoothd /var/log/messages | tail -12; tail -5 /tmp/btvirt.log", 120).strip())

# ---- Off stays off across a restart of bluetoothd ----
out = run(f"{T} power hci1 off; sleep 1; cat /var/lib/bluetooth/{A1}/settings; rc-service bluetooth restart; sleep 8; "
          f"{T} show hci0; {T} show hci1", 120)
check("Powered=false" in out and re.search(r"Address=" + A1 + r" Powered=0", out) and re.search(r"Address=" + A0 + r" Powered=1", out),
      "hci1 turned off stays off when bluetoothd starts again; hci0 comes back on", out.strip()[-500:])
out = run(f"{T} power hci1 on; sleep 1; grep -c Powered /var/lib/bluetooth/{A1}/settings; {T} show hci1")
check("Powered=1" in out and "\n0" in out, "turned on again, nothing kept", out.strip()[-200:])
run(f"pkill -f 'bt-test agent'; ({T} agent > /tmp/agent.log 2>&1 &); sleep 2; {T} discoverable hci1 on")

# ---- A2DP: hci1 listens (a second bluealsa, the sink); hci0 plays through ~/.asoundrc ----
run("(bluealsa -B sink -i hci1 -p a2dp-sink > /tmp/sink.log 2>&1 &); sleep 4")
out = run(f"{T} connect hci0 {A1} 0000110b-0000-1000-8000-00805f9b34fb; sleep 4; bluealsa-cli list-pcms; bluealsa-cli -B sink list-pcms", 90)
check("a2dpsrc" in out and "a2dpsnk" in out, "A2DP connects: a playback PCM on hci0's side, a capture PCM on hci1's", out.strip()[-500:])
# ~/.asoundrc exactly as System Settings and g4-settingsd write it (apply.c, bt_asoundrc_text):
# plug in front of bluealsa, held at the link's own rate.
rate = re.search(r"Sampling: (\d+)", run(f"bluealsa-cli info /org/bluealsa/hci0/dev_{A1.replace(':', '_')}/a2dpsrc/sink"))
rate = rate.group(1) if rate else "44100"
rc = ("# The sound output, from System Settings (Sound): Bluetooth, \u201cg4test #2\u201d.\\n# bluetooth %s\\n"
      "pcm.!default {\\n\\ttype plug\\n\\tslave {\\n\\t\\tpcm {\\n\\t\\t\\ttype bluealsa\\n\\t\\t\\tdevice \\\"%s\\\"\\n"
      "\\t\\t\\tprofile \\\"a2dp\\\"\\n\\t\\t}\\n\\t\\trate %s\\n\\t\\tchannels 2\\n\\t\\tformat S16_LE\\n\\t}\\n"
      "\\thint.description \\\"g4test #2 (Bluetooth)\\\"\\n}\\nctl.!default {\\n\\ttype bluealsa\\n\\tdevice \\\"%s\\\"\\n}\\n") % (A1, A1, rate, A1)
print(run(f"printf '{rc}' > /root/.asoundrc; cat /root/.asoundrc").strip())
# A 1 kHz tone, big-endian (the G4's own order: plug turns it into bluealsa's S16_LE).
run("python3 -c \"import math,struct,sys; sys.stdout.buffer.write(b''.join(struct.pack('>hh', v, v) for v in "
    "(int(12000*math.sin(2*math.pi*1000*i/44100)) for i in range(44100*6))))\" > /tmp/tone.raw; ls -l /tmp/tone.raw", 300)
# (heard as raw samples: arecord's own WAV writer swaps them on a big-endian host)
out = run(f"(arecord -q -D bluealsa:DEV={A0},PROFILE=a2dp,SRV=org.bluealsa.sink -f S16_LE -c 2 -r {rate} -t raw -d 8 /tmp/heard.raw &); sleep 1; "
          "aplay -q -D default -f S16_BE -c 2 -r 44100 -t raw /tmp/tone.raw; echo aplay=$?; sleep 4; ls -l /tmp/heard.raw", 240)
check("aplay=0" in out, "aplay plays big-endian sound to ALSA's default, Bluetooth", out.strip()[-300:])
out = run(f"python3 - <<'EOF'\nimport struct, math\nd = open('/tmp/heard.raw', 'rb').read(); r = {rate}\n"
          "v = struct.unpack('<%dh' % (len(d)//2), d[:len(d)//2*2])[0::2]\n"
          "best = max(range(0, len(v) - r, r // 10), key=lambda i: sum(abs(x) for x in v[i:i+r]))\n"
          "seg = v[best:best+r]; z = sum(1 for a, b in zip(seg, seg[1:]) if (a < 0) != (b < 0))\n"
          "rms = math.sqrt(sum(x*x for x in seg) / len(seg))\nprint('freq=%d rms=%d' % (z / 2, rms))\nEOF\ntrue", 300)
m = re.search(r"freq=(\d+) rms=(\d+)", out)
check(m and 950 <= int(m.group(1)) <= 1050 and int(m.group(2)) > 1000,
      "hci1 hears 1 kHz: SBC both ways and the byte order right", out.strip()[-200:])
out = run("amixer -D default scontrols; amixer -D default sget A2DP 2>&1 | tail -3")
check("A2DP" in out, "ALSA's default mixer is the headphones' own (bluealsa's, as the volume keys use it)", out.strip()[-300:])
run(f"{T} disconnect hci0 {A1}; sleep 3")
out = run("bluealsa-cli list-pcms; echo pcms=$(bluealsa-cli list-pcms | wc -l)")
check("pcms=0" in out, "disconnected: bluealsa's PCM goes (g4-settingsd's cue to take ~/.asoundrc away)", out.strip()[-200:])

# (The old PIN pairing isn't tried here: BlueZ's emulator asks for Secure Simple Pairing's
# IO capabilities even with SSP turned off, so it never asks for a PIN. A real Bluetooth 1.2
# module, the 12-inch PowerBook's BCM2035, pairs only that way: the PowerBook checklist.)

# ---- A Bluetooth mouse's reports, as BlueZ's input profile passes them on (UHID) ----
out = run("modprobe uhid; python3 - <<'EOF'\nimport os, struct, time\n"
          "rd = bytes([0x05,0x01,0x09,0x02,0xa1,0x01,0x09,0x01,0xa1,0x00,0x05,0x09,0x19,0x01,0x29,0x03,0x15,0x00,0x25,0x01,"
          "0x95,0x03,0x75,0x01,0x81,0x02,0x95,0x01,0x75,0x05,0x81,0x01,0x05,0x01,0x09,0x30,0x09,0x31,0x15,0x81,0x25,0x7f,"
          "0x75,0x08,0x95,0x02,0x81,0x06,0xc0,0xc0])\n"
          "ev = struct.pack('=I128s64s64sHHIIII4096s', 11, b'G4 Test Bluetooth Mouse', b'', b'', len(rd), 0x05, 0x05ac, 0x030d, 1, 0, rd)\n"
          "fd = os.open('/dev/uhid', os.O_RDWR); os.write(fd, ev); time.sleep(2)\n"
          "print(open('/proc/bus/input/devices').read().count('G4 Test Bluetooth Mouse'))\n"
          "os.write(fd, struct.pack('=I', 1).ljust(4380, b'\\0')); os.close(fd)\nEOF\ndmesg | grep -i -E 'uhid|G4 Test' | tail -3")
check(re.search(r"^1\s*$", out, re.M) is not None, "a Bluetooth mouse through /dev/uhid becomes an input device", out.strip()[-300:])

# What they cost a G4 while idle (memory, from smaps_rollup's PSS, and processor time).
print(run("for p in $(pgrep -x bluetoothd) $(pgrep -x bluealsa); do printf '%s pid %s: ' $(cat /proc/$p/comm) $p; "
          "awk '/^Pss:/ {printf \"PSS %d kB, \", $2}' /proc/$p/smaps_rollup; ps -o rss=,time= -p $p; done").strip())
print(run("dmesg | grep -i -E 'bluetooth|hci|vhci' | tail -8").strip())
sys.exit(fail)
PY
