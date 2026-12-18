#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The restarts of a year's release on an emulated G4: Open Firmware, GRUB (its menu
# written on the Mac by 45_g4linux_update), OpenRC's g4-update-boot service at start-up,
# the new system's start-up check against its real login window, a power cut during the
# new system's first start (killing the emulator), and putting the previous system back at
# a real start-up, then the real reboot into it.
#
# The download and the installation itself are done first in a chroot of the disk (as
# scripts/tests/major-update-e2e.sh does them): Portage working out a whole system under
# full emulation takes hours a pass; the restarts take minutes.
#
# Needs make-world.sh's world, and an installed disk to start from (a copy of an installed
# G4 Linux, ~/work/major/disks/installed-*.img: its partitions, GRUB and fstab are kept, its
# system replaced by the Tasman stand-in).
#
#   bin/forge run scripts/tests/major-update/boot-test.sh [--cut]
#     --cut   kill the emulator during the new system's first start, then start it again
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
. "$ROOT/forge/lib.sh"
W="$WORK/major"
FX="$ROOT/scripts/tests/major-update"
SRC_IMG="${G4_MAJOR_DISK:-$(ls "$W"/disks/installed-*.img | tail -n 1)}"
IMG="$W/disks/t27-installed.img"
MNT="$W/mnt"
SER="$W/serial"
LOG="$ROOT/out/logs/major-boot.log"
PORT=8102      # (its own: the chroot tests use 8097 and up)
cut=0; [ "${1:-}" = --cut ] && cut=1
: > "$LOG"; rm -f "$SER".*
say() { echo "$*" | tee -a "$LOG"; }
pass=0; fail=0
ok()  { say "PASS $*"; pass=$((pass + 1)); }
bad() { say "FAIL $*"; fail=$((fail + 1)); }
server=""; qpid=""
cleanup() {
  [ -n "$qpid" ] && kill "$qpid" 2>/dev/null; [ -n "$server" ] && kill "$server" 2>/dev/null
  chroot_umount "$MNT" 2>/dev/null; mountpoint -q "$MNT" && sudo umount "$MNT"
  [ -n "${LOOP:-}" ] && sudo losetup -d "$LOOP"
}
trap cleanup EXIT

OFF=$(parted -sm "$SRC_IMG" unit B print | awk -F: '$6 == "g4linux" { sub("B", "", $2); print $2 }')
[ -n "$OFF" ] || { echo "no G4 Linux partition on $SRC_IMG" >&2; exit 2; }
# (Always a loop device of its own, detached after: mount -o loop would take up one left
# attached to the same file, whose cache doesn't see what the emulator wrote since. Its
# journal replayed first, as the emulated Mac may have stopped without unmounting.)
LOOP=""
mount_disk() {
  mkdir -p "$MNT"
  LOOP=$(sudo losetup -f --show -o "$OFF" "$IMG") || return 1
  sudo e2fsck -py "$LOOP" >> "$LOG" 2>&1
  sudo mount "$LOOP" "$MNT"
}
umount_disk() { sync; chroot_umount "$MNT" 2>/dev/null; sudo umount "$MNT"; [ -n "$LOOP" ] && sudo losetup -d "$LOOP"; LOOP=""; }
stage() { sudo sed -n 's/^state=//p' "$MNT/var/lib/g4linux/major/state" 2>/dev/null || echo none; }
fingerprint() { sudo sh -c "cd '$MNT' && { ls -d var/db/pkg/*/*; cat var/db/pkg/*/*/BUILD_TIME; cat var/lib/portage/world; } | md5sum"; }
homes() { sudo sh -c "cd '$MNT/home' && find . -type f -exec md5sum {} + | sort | md5sum"; }

# ---- The disk: the installed one, larger, with the Tasman stand-in in it ----
say "== Making $IMG from $SRC_IMG"
# (A new file, never one a loop device left over from a stopped run still holds.)
mountpoint -q "$MNT" 2>/dev/null && { chroot_umount "$MNT"; sudo umount "$MNT" || sudo umount -l "$MNT"; }
for l in $(losetup -j "$IMG" 2>/dev/null | cut -d: -f1); do sudo losetup -d "$l"; done
rm -f "$IMG"
cp --sparse=always "$SRC_IMG" "$IMG"
truncate -s 16G "$IMG"
parted -s "$IMG" resizepart 3 100% 2>>"$LOG" || say "(could not grow the partition: staying at its size)"
END=$(parted -sm "$IMG" unit B print | awk -F: '$6 == "g4linux" { sub("B", "", $3); print $3 }')
L=$(sudo losetup -f --show -o "$OFF" --sizelimit "$((END - OFF + 1))" "$IMG")
sudo e2fsck -fy "$L" >> "$LOG" 2>&1; sudo resize2fs "$L" >> "$LOG" 2>&1; sudo losetup -d "$L"
mount_disk
sudo cp "$MNT/etc/fstab" "$W/fstab.installed"; sudo rm -rf "$W/grub.installed"; sudo cp -a "$MNT/boot/grub" "$W/grub.installed"
# (Its own fstab and GRUB settings, as the installer wrote them, stay.)
sudo rsync -aHAX --delete --exclude=/boot/NWBB/ --exclude=/boot/grub/ --exclude=/swapfile --exclude=/lost+found \
  --exclude=/etc/fstab --exclude=/etc/default/grub "$W/t27-ready/" "$MNT/"
sudo rm -f "$MNT/swapfile"
grep -v swapfile "$W/fstab.installed" | sudo tee "$MNT/etc/fstab" >/dev/null
sudo install -m 755 "$ROOT/installer/g4-update" "$MNT/usr/bin/g4-update"
sudo install -m 755 "$ROOT/installer/g4-update-pick" "$ROOT/installer/g4-major" "$ROOT/installer/g4-migrate" "$MNT/usr/libexec/g4linux/"
sudo install -m 644 "$ROOT/installer/migrate-lib.sh" "$MNT/usr/libexec/g4linux/"
sudo install -m 755 "$ROOT/installer/g4-update-boot.initd" "$MNT/etc/init.d/g4-update-boot"
sudo install -m 755 "$ROOT/installer/45_g4linux_update" "$MNT/etc/grub.d/45_g4linux_update"
sudo ln -sfn /etc/init.d/g4-update-boot "$MNT/etc/runlevels/boot/g4-update-boot"
printf 'BASE=http://127.0.0.1:%s/releases\nAUTO_UPDATE=yes\nWATCH_SECONDS=3000\nSTEADY_SECONDS=60\n' "$PORT" | sudo tee "$MNT/etc/g4linux/update.conf" >/dev/null
printf '[g4linux]\npriority = 10\nsync-uri = http://127.0.0.1:%s/releases/download/packages-2027\nverify-signature = true\n' "$PORT" |
  sudo tee "$MNT/etc/portage/binrepos.conf/g4linux.conf" >/dev/null
# GRUB: the installed menu, with this system's kernel, and the console on the serial port
# too (so this script can follow the start-ups); g4-major's grub-mkconfig keeps it.
kv=$(ls "$MNT/boot" | sed -n 's/^vmlinux-//p' | sort -V | tail -n 1)
sudo cp -a "$W/grub.installed/." "$MNT/boot/grub/"
sudo sed -i -E "s/vmlinux-[0-9][^ ]*/vmlinux-$kv/; s/Linux [0-9][0-9.]*-g4linux[^ ']*/Linux $kv/; s|(linux\t/boot/vmlinux-[^ ]* .*)$|\1 console=tty0 console=ttyS0|" "$MNT/boot/grub/grub.cfg"
sudo sed -i 's/^GRUB_CMDLINE_LINUX_DEFAULT=.*/GRUB_CMDLINE_LINUX_DEFAULT="splash logo.nologo console=tty0 console=ttyS0"/' "$MNT/etc/default/grub"
# The test's own steps, at the end of each start (as root): say where it is on the serial
# port; once the new system is kept, ask for the previous one back and restart; when the
# previous one is back, say so and power off.
sudo tee "$MNT/etc/local.d/zz-major-test.start" >/dev/null <<'EOF'
#!/bin/sh
S=/root/major-test; mkdir -p $S
n=$(( $(cat $S/boots 2>/dev/null || echo 0) + 1 )); echo $n > $S/boots
st() { /usr/libexec/g4linux/g4-major status | sed -n 's/^stage=//p'; }
v=$(. /etc/os-release; echo $VERSION_ID)
echo "MAJORTEST boot $n version=$v kernel=$(uname -r) stage=$(st)" > /dev/ttyS0
(
	case "$(st)" in
	trial|confirmed)
		for i in $(seq 360); do [ "$(st)" = confirmed ] && break; sleep 10; done
		echo "MAJORTEST kept stage=$(st) $(grep -o 'start-up [0-9] of the new system' /var/log/g4-update.log | tail -n 1)" > /dev/ttyS0
		[ "$(st)" = confirmed ] || exit 0
		g4-update --restore-previous > $S/restore.log 2>&1
		echo "MAJORTEST restore asked rc=$? stage=$(st)" > /dev/ttyS0
		sleep 5; reboot ;;
	rolled-back|restored)
		echo "MAJORTEST finished version=$v stage=$(st)" > /dev/ttyS0
		sleep 5; poweroff ;;
	esac
) >/dev/null 2>&1 &
EOF
sudo chmod +x "$MNT/etc/local.d/zz-major-test.start"
f0=$(fingerprint); h0=$(homes)

# ---- As the Mac runs: download, then the installation (in a chroot of the disk) ----
say "== Prepared and installed in a chroot of the disk (as e2e does)"
rm -rf "$W/srv-$PORT"; cp -as "$W/srv" "$W/srv-$PORT"
for f in releases/latest/download/update.json releases/download/packages-2026.12.5/Packages \
         releases/download/packages-2027/Packages releases/download/packages-2028/Packages; do
  rm -f "$W/srv-$PORT/$f"; sed "s|127.0.0.1:8097|127.0.0.1:$PORT|g" "$W/srv/$f" > "$W/srv-$PORT/$f"
done
FPR=$(GNUPGHOME="$W/keys/gnupg" gpg --batch --with-colons --list-secret-keys | awk -F: '/^fpr/ { print $10; exit }')
rm -f "$W/srv-$PORT/releases/latest/download/update.json.sig"
GNUPGHOME="$W/keys/gnupg" gpg --batch --yes --local-user "$FPR" --detach-sign \
  --output "$W/srv-$PORT/releases/latest/download/update.json.sig" "$W/srv-$PORT/releases/latest/download/update.json"
python3 "$FX/serve.py" "$W/srv-$PORT" "$PORT" > "$W/server-$PORT.log" 2>&1 &
server=$!
sleep 2
chroot_mount "$MNT"
in_chroot "$MNT" "g4-update --yes" >> "$LOG" 2>&1
[ "$(stage)" = ready ] && ok "prepared (stage ready)" || { bad "prepare: stage $(stage)"; exit 1; }
kill "$server"; server=""
in_chroot "$MNT" "G4_MAJOR_NO_REBOOT=1 /usr/libexec/g4linux/g4-major boot" >> "$LOG" 2>&1
[ "$(stage)" = trial ] && ok "installed, the new system on trial" || { bad "install: stage $(stage)"; exit 1; }
umount_disk

# ---- The restarts, on the emulated G4 ----
boot() {   # boot N: start it, its serial console to $SER.N
  local bootpart
  bootpart=$(parted -sm "$IMG" print 2>/dev/null | awk -F: '$6 == "bootstrap" { print $1 }' | tail -n 1)
  nice -n 10 qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1280 -g 1024x768x32 \
    -netdev user,id=n0 -device sungem,netdev=n0 \
    -drive "file=$IMG,format=raw,if=ide,index=0" -boot c \
    -prom-env "boot-device=hd:${bootpart:-2},\\System\\Library\\CoreServices\\grub.elf" \
    -display none -serial "file:$SER.$1" -monitor none >> "$LOG" 2>&1 &
  qpid=$!
}
follow() {   # follow PATTERN MINUTES: until a serial console says PATTERN (or the Mac stops)
  local start=$SECONDS
  while [ $((SECONDS - start)) -lt $(($2 * 60)) ]; do
    cat "$SER".* 2>/dev/null | tr -d '\r' | grep -qaE "$1" && return 0
    kill -0 "$qpid" 2>/dev/null || { cat "$SER".* 2>/dev/null | tr -d '\r' | grep -qaE "$1"; return; }
    sleep 10
  done
  return 1
}
said() { cat "$SER".* 2>/dev/null | tr -d '\r' | grep -aoE "$1" | tail -n 1; }
t=$SECONDS
n=1
say "== Start $n: the new system's first start"
boot $n
if [ "$cut" = 1 ]; then
  follow "MAJORTEST boot 1 " 60 || bad "the first start never got going"
  kill -9 "$qpid"; wait "$qpid" 2>/dev/null; qpid=""
  ok "the power cut during the new system's first start ($(said 'MAJORTEST boot 1 .*'))"
  n=2; say "== Start $n: power back"; boot $n
fi
follow "MAJORTEST kept" 120 && grep -qa "MAJORTEST kept stage=confirmed" "$SER".* &&
  ok "the start-up check kept the new system once its login window had stayed up ($(said 'start-up [0-9] of the new system'))" ||
  bad "not kept: $(said 'MAJORTEST .*')"
follow "MAJORTEST restore asked" 10 || bad "the restore wasn't asked for"
say "== The restore at the next start, then the previous system"
wait "$qpid" 2>/dev/null; qpid=""
n=$((n + 1)); boot $n
follow "MAJORTEST finished" 120 && grep -qa "MAJORTEST finished version=2027" "$SER".* &&
  ok "put back at a real start-up, then restarted into 27 ($(said 'MAJORTEST finished.*'))" ||
  bad "not put back: $(said 'MAJORTEST .*')"
wait "$qpid" 2>/dev/null; qpid=""
say "   (the restarts: $(( (SECONDS - t) / 60 )) minutes, emulated)"
mount_disk
[ "$(fingerprint)" = "$f0" ] && ok "the package database and the wanted list are as before" || bad "the package database differs"
[ "$(homes)" = "$h0" ] && ok "every file in /home is as it was" || bad "/home changed"
sudo grep -a "start-up\|kept\|restore\|previous system" "$MNT/var/log/g4-update.log" | tail -n 12 >> "$LOG"
sudo cp "$MNT/var/log/g4-update.log" "$ROOT/out/logs/major-boot-g4-update.log" 2>/dev/null
cat "$SER".* > "$ROOT/out/logs/major-boot-serial.log" 2>/dev/null
umount_disk
say "Emulated G4: $pass passed, $fail failed (log $LOG; serial out/logs/major-boot-serial.log)"
[ "$fail" = 0 ]
