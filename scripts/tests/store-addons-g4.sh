#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# App Store add-ons in the emulated G4, on the live disc's own desktop: the add-on unpacked
# from a plain tar of its packages (as a Mac would have them), started as the live account,
# its window photographed through QEMU's monitor, in Light and in Dark.
#
#   store-addons-g4.sh boot ISO [VMLINUX]   start the emulated G4 and wait for the desktop
#                                           (G4_EXTRA_CD=FILE: a second drive, that disc in it)
#   store-addons-g4.sh serve DIR            serve DIR's add-on tars to it (http://10.0.2.2:18766/)
#   store-addons-g4.sh install NAME         unpack NAME.tar from DIR into /
#   store-addons-g4.sh run CMD [SECONDS]    a command as root on its serial console
#   store-addons-g4.sh user CMD [SECONDS]   a command as the live account, on its screen
#   store-addons-g4.sh shot FILE.png        the screen
#   store-addons-g4.sh appearance light|dark
#   store-addons-g4.sh keys KEY...          keys on its keyboard (QEMU's names: ctrl-s, ret, tab...)
#   store-addons-g4.sh type TEXT            text typed on it
#   store-addons-g4.sh stop
# In the forge VM. Its QEMU and web server run in process groups of their own (setsid),
# stopped through the IDs saved as they start: nothing is signalled by name or pattern.
# One emulated Mac at a time, with 1 GB, and only with 6 GB of the VM's memory free; it is
# stopped if that falls under 4 GB (store-addons-user.sh tries add-ons with far less).
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK="${G4_WORK:-$HOME/work}"
V=$WORK/store/g4; PORT=18766
mkdir -p $V

ser() {   # ser CMD [SECONDS]: run CMD in the root shell on the serial console, print its output
	python3 - "$V/serial" "$1" "${2:-120}" <<'PY'
import base64, random, socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(1)
buf = b""
def until(m, lim):
    global buf
    end = time.time() + lim
    while time.time() < end:
        try:
            c = s.recv(65536)
            if c: buf += c
        except socket.timeout:
            pass
        if m in buf:
            out, buf = buf.split(m, 1); return out
    raise SystemExit("timed out")
m = "@@%d@@" % random.randint(10**6, 10**7)
# The command travels as base64 and runs from a file: no quoting survives two shells and su.
b = base64.b64encode(sys.argv[2].encode()).decode()
s.send(("echo %s | base64 -d > /tmp/ser.sh; sh /tmp/ser.sh 2>&1; echo; echo %s''%s\n" % (b, m[:2], m[2:])).encode())
print(until(m.encode(), float(sys.argv[3])).decode(errors="replace").replace("\r", "")
      .replace("\x1b[?2004h", "").replace("\x1b[?2004l", "").strip())
PY
}

case "${1:-}" in
boot)
	ISO=$2
	"$0" stop >/dev/null 2>&1
	free=$(awk '/^MemAvailable:/ {print int($2 / 1048576)}' /proc/meminfo)
	[ "$free" -ge 6 ] || { echo "only $free GB of memory free: no emulated Mac now (it needs 6)"; exit 1; }
	rm -rf $V/x; mkdir -p $V/x
	# The disc's own kernel and start-up program, so they match its system.
	isoinfo -R -i "$ISO" -x /boot/vmlinux > $V/vmlinux
	isoinfo -R -i "$ISO" -x /boot/initramfs.xz > $V/initramfs.xz
	VMLINUX=${3:-$V/vmlinux}
	# The live disc's start-up, plus a root login on the serial port.
	python3 - "$ROOT/live/initramfs/init" "$V/x/init" <<'PY'
import sys
s = open(sys.argv[1]).read(); line = 'exec switch_root /mnt/root "$init"'
assert s.count(line) == 1
add = 'echo "s0:12345:respawn:/sbin/agetty --autologin root -L 115200 ttyS0 vt100" >> /mnt/root/etc/inittab\n'
open(sys.argv[2], "w").write(s.replace(line, add + line))
PY
	chmod 755 $V/x/init
	(cd $V/x && echo init | cpio -o -H newc 2>/dev/null | xz --check=crc32 > $V/extra.xz)
	cat $V/initramfs.xz $V/extra.xz > $V/initrd.xz
	rm -f $V/serial $V/monitor
	# (G4_EXTRA_CD=FILE: a second drive with that disc in it)
	extra=(); [ -n "${G4_EXTRA_CD:-}" ] && extra=(-drive "file=$G4_EXTRA_CD,format=raw,if=ide,index=3,media=cdrom,readonly=on")
	setsid qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1024 -g 1024x768x32 \
		-netdev user,id=n0 -device sungem,netdev=n0 \
		-drive "file=$ISO,format=raw,if=ide,index=2,media=cdrom,readonly=on" "${extra[@]}" \
		-kernel "$VMLINUX" -initrd $V/initrd.xz -append "g4linux.live quiet" \
		-display none -serial "unix:$V/serial,server,nowait" -monitor "unix:$V/monitor,server,nowait" \
		> $V/qemu.log 2>&1 &
	echo $! > $V/qemu.pid
	# A guard: the emulated G4 is stopped if the VM's available memory falls under 4 GB.
	setsid bash -c 'q=$1; while kill -0 "$q" 2> /dev/null; do
		a=$(awk "/^MemAvailable:/ {print int(\$2 / 1048576)}" /proc/meminfo)
		[ "$a" -ge 4 ] || { echo "$(date +%T) only $a GB available: stopping the emulated G4" >&2; kill -- -"$q"; exit; }
		sleep 10; done' guard "$(cat $V/qemu.pid)" 2>> $V/guard.log < /dev/null &
	echo $! > $V/guard.pid
	sleep 3
	python3 - "$V/serial" <<'PY'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(1)
buf = b""; end = time.time() + 1500; poke = 0
while time.time() < end and b"#" not in buf:
    if time.time() > poke:
        try: s.send(b"\n")
        except (socket.timeout, BlockingIOError): pass
        poke = time.time() + 20
    try: buf += s.recv(4096)
    except socket.timeout: pass
s.settimeout(30); s.send(b"stty -echo; export PS1='# '\n"); time.sleep(2)
PY
	"$0" wait ;;
wait)
	# The live account's desktop: up once its menu bar is.
	ser "for i in \$(seq 1 120); do pgrep -u live -x g4-shell >/dev/null && break; sleep 5; done; sleep 30; pgrep -u live -a g4-shell" 900
	# No blanking or locking while the tests look at it.
	"$0" user "xset s off -dpms; mkdir -p ~/.config/g4linux; echo display-sleep=0 > ~/.config/g4linux/lock; echo screen-saver=0 >> ~/.config/g4linux/lock" 60 ;;
serve)
	DIR=$2
	[ -f $V/http.pid ] && kill -- -"$(cat $V/http.pid)" 2>/dev/null
	(cd "$DIR" && setsid python3 -m http.server $PORT --bind 0.0.0.0 > $V/http.log 2>&1 & echo $! > $V/http.pid)
	sleep 1; echo "serving $DIR on $PORT" ;;
install)
	ser "t0=\$(date +%s); curl -fsS http://10.0.2.2:$PORT/$2.tar | tar -x -C / && ldconfig && echo installed $2 in \$((\$(date +%s) - t0)) s" 900 ;;
run) ser "$2" "${3:-120}" ;;
user)
	# As the live account, with its session's display and bus (the command from a file it can read).
	ser "cat > /tmp/user.sh <<'G4EOF'
$2
G4EOF
chmod 755 /tmp/user.sh
P=\$(pgrep -u live -x g4-shell | head -1)
E=\$(tr '\\0' '\\n' < /proc/\$P/environ | grep -E '^(DISPLAY|XAUTHORITY|DBUS_SESSION_BUS_ADDRESS|XDG_RUNTIME_DIR)=' | tr '\\n' ' ')
cd /tmp; su live -s /bin/sh -c \"env HOME=/home/live \$E sh /tmp/user.sh\"" "${3:-120}" ;;
shot)
	# (the screen woken first: a live session left alone blanks it)
	"$0" user "xset s reset; xset dpms force on" 60 > /dev/null; sleep 3
	echo "screendump $V/shot.ppm" | socat - "UNIX-CONNECT:$V/monitor" > /dev/null 2>&1; sleep 2
	convert $V/shot.ppm "$2" && echo "$2" ;;
appearance)
	"$0" user "mkdir -p ~/.config/g4linux && echo mode=$2 > ~/.config/g4linux/appearance && cat ~/.config/g4linux/appearance"; sleep 8 ;;
keys)
	# Keys pressed on the emulated keyboard (QEMU's names: ctrl-s, ret, tab, esc, alt-f4...).
	shift; for k in "$@"; do echo "sendkey $k" | socat - "UNIX-CONNECT:$V/monitor" > /dev/null 2>&1; sleep 0.6; done ;;
type)
	# Text typed on it, key by key (letters, digits, space and - . _ / :).
	t=$2
	for ((i = 0; i < ${#t}; i++)); do
		c=${t:i:1}
		case "$c" in
		[a-z0-9]) k=$c ;; [A-Z]) k="shift-$(printf %s "$c" | tr A-Z a-z)" ;;
		' ') k=spc ;; '-') k=minus ;; '.') k=dot ;; '_') k=shift-minus ;; '/') k=slash ;; ':') k=shift-semicolon ;;
		*) continue ;;
		esac
		echo "sendkey $k" | socat - "UNIX-CONNECT:$V/monitor" > /dev/null 2>&1; sleep 0.4
	done ;;
stop)
	for f in guard qemu http; do [ -f $V/$f.pid ] && { kill -- -"$(cat $V/$f.pid)" 2>/dev/null; rm -f $V/$f.pid; }; done
	echo stopped ;;
*) sed -n 3,20p "$0" ;;
esac
