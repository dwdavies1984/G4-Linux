#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Can the PowerBook read a USB drive formatted on a modern Mac (APFS)? The
# linux-apfs-rw module, built for G4 Linux's kernel, runs in the emulated G4
# (big-endian, as the PowerBook) on a disk image made on the iMac with hdiutil,
# and every file's SHA-256 must match the iMac's. Runs inside the forge VM:
#
#   bin/forge run scripts/tests/apfs-be.sh APFS_KO RAW_IMAGE EXPECTED_SHA256S
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "$ROOT/forge/lib.sh"
ko="$1"; img="$2"; expected="$3"
bb="$WORK/test/busybox"
[ -x "$bb" ] || { echo "no test busybox: run scripts/tests/busybox-cross.sh" >&2; exit 2; }

T=$(mktemp -d /var/tmp/apfs-be.XXXX); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/ird"/{bin,dev,proc,sys,mnt,tmp}
cp "$bb" "$T/ird/bin/busybox"; cp "$ko" "$T/ird/apfs.ko"
cat > "$T/ird/init" <<'EOF'
#!/bin/busybox sh
/bin/busybox --install -s /bin
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev
insmod /apfs.ko && echo "APFS-TEST: module loaded"
sleep 3
for p in /dev/sd?[0-9] /dev/sd?; do
  [ -b "$p" ] || continue
  if mount -t apfs -o ro "$p" /mnt 2>/dev/null; then echo "APFS-TEST: mounted $p"; break; fi
done
grep apfs /proc/mounts
cd /mnt && find . -type f | LC_ALL=C sort | while read -r f; do sha256sum "$f"; done | sed 's/^/APFS-SUM /'
echo "APFS-TEST: link.txt -> $(readlink /mnt/link.txt)"
echo "APFS-TEST: hello says: $(cat /mnt/hello.txt)"
echo "APFS-TEST-END"
poweroff -f
EOF
chmod +x "$T/ird/init"
(cd "$T/ird" && find . | cpio -o -H newc 2>/dev/null | gzip -9) > "$T/initramfs.gz"
cp "$img" "$T/disk.img"   # the emulator may write to it; keep the original

qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 512 -display none -no-reboot \
  -kernel "$ROOT/out/kernel/current/vmlinux" -initrd "$T/initramfs.gz" -append "console=ttyS0 loglevel=1" \
  -drive "file=$T/disk.img,format=raw,if=ide,index=0" -serial "file:$T/serial.log" &
q=$!
for i in $(seq 1 60); do
  sleep 5
  grep -q "APFS-TEST-END" "$T/serial.log" 2>/dev/null && break
  kill -0 $q 2>/dev/null || break
done
kill $q 2>/dev/null; wait $q 2>/dev/null
cp "$T/serial.log" "$ROOT/out/logs/apfs-be-serial.log"
grep -E "APFS-TEST|apfs|APFS" "$T/serial.log" | grep -v "APFS-SUM" | head -20
sed -n 's/^APFS-SUM //p' "$T/serial.log" | tr -d '\r' > "$T/got"
echo "files read: $(wc -l < "$T/got") of $(wc -l < "$expected")"
if diff <(tr -d '\r' < "$expected") "$T/got" > "$T/diff"; then
  echo "PASS: every file matches the iMac's checksums"
else
  echo "FAIL: differences (expected < > got):"; head -20 "$T/diff"; exit 1
fi
