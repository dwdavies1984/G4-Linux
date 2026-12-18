#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Disk Utility's root helper through real pkexec and polkit, in the forge VM, on image
# files only: what it must refuse (the VM's own disk, anyone else's loop devices, bad
# names and arguments, mounted volumes, a "system" mount, too big an image), and what it
# does to the test sticks (erase with each map and format, restore and verify, First Aid,
# burn and verify into a disc file, blank, disc-info, stopping when Disk Utility goes).
# First: scripts/tests/diskutil-app.sh build && ... polkit-on && ... sticks
#   bin/forge run scripts/tests/diskutil-helper.sh
set -u
T=/tmp/g4du
S=$T/sticks
H=/usr/libexec/g4-diskutil-helper
PROD=$T/build/g4-diskutil-helper
ISO=$T/images/g4linux-27-test.iso
ok=0; bad=0
pass() { echo "PASS  $*"; ok=$((ok + 1)); }
fail() { echo "FAIL  $*"; bad=$((bad + 1)); }
# run ARGS...: pkexec the helper (input from $IN); exit status in $st, stdout in $out, stderr in $msg
run() { out=$(pkexec --disable-internal-agent $H "$@" 2>$T/err < "${IN:-/dev/null}"); st=$?; msg=$(tail -1 $T/err); }
# prod ARGS...: the helper as installed (not the test build), as pkexec would start it
prod() { msg=$(sudo env -i PKEXEC_UID=$(id -u) $PROD "$@" 2>&1 < "${IN:-/dev/null}" >/dev/null); st=$?; }
asked() { sleep .3; sudo journalctl -t g4du-test --since "-60s" --no-pager -o cat 2>/dev/null | grep diskutil | tail -1; }
loopof() { losetup -j "$S/$1.img" | cut -d: -f1 | head -1; }
L2=$(loopof "SanDisk Cruzer Blade"); L3=$(loopof "Kingston DataTraveler"); L4=$(loopof "SD Card")
echo "sticks: $L2 $L3 $L4"
[ -n "$L2" ] && [ -n "$L3" ] && [ -n "$L4" ] || { echo "no sticks: run diskutil-app.sh sticks"; exit 1; }
settle() { sudo udevadm settle; sleep .5; }
label() { sudo blkid -p -o value -s LABEL "$1"; }
fstype() { sudo blkid -p -o value -s TYPE "$1"; }
ptable() { sudo blkid -p -o value -s PTTYPE "$1"; }

echo "== refusals: the VM's own disk"
run erase /dev/vda mbr fat32 X;  [ $st = 1 ] && pass "erase /dev/vda refused: $msg" || fail "erase vda: $st $msg"
run erase /dev/vda1 - fat32 X;  [ $st = 1 ] && pass "erase /dev/vda1 refused: $msg" || fail "erase vda1: $st $msg"
IN=$ISO run restore /dev/vda verify; [ $st = 1 ] && pass "restore /dev/vda refused" || fail "restore vda: $st $msg"
run first-aid /dev/vda1 check;  [ $st = 1 ] && pass "first-aid /dev/vda1 refused" || fail "first-aid vda1: $st $msg"
run disc-info /dev/vda;         [ $st = 1 ] && pass "disc-info /dev/vda refused" || fail "disc-info vda: $st $msg"
IN=$ISO run burn /dev/vda 0;    [ $st = 1 ] && pass "burn /dev/vda refused" || fail "burn vda: $st $msg"

echo "== refusals: loop devices that aren't the test's"
other=$(losetup -a | grep -v "$S" | cut -d: -f1 | head -1)
if [ -n "$other" ]; then
	run erase $other mbr fat32 X; [ $st = 1 ] && pass "erase $other (someone else's) refused: $msg" || fail "erase $other: $st $msg"
else
	echo "skip  (no other loop device in the VM now)"
fi

echo "== refusals: names and arguments"
for d in /dev/../dev/$(basename $L4) "$L4;id" "../../etc/passwd" "$L4 " /dev/mapper/x /dev/sda/../vda /dev/nvme0n1 /dev/null; do
	run erase "$d" mbr fat32 X; [ $st != 0 ] && pass "erase '$d' refused ($msg)" || fail "erase took '$d'"
done
run erase $L4 zfs fat32 X;   [ $st = 2 ] && pass "unknown scheme refused (usage)" || fail "scheme: $st"
run erase $L4 mbr ntfs X;    [ $st = 2 ] && pass "unknown format refused (usage)" || fail "format: $st"
for n in -rf 'a/b' "$(printf 'x\ny')" "$(printf '\xc0\xaf')" ' lead'; do
	run erase $L4 mbr fat32 "$n"; [ $st = 1 ] && pass "name '$(printf %q "$n")' refused" || fail "name '$n': $st"
done
run burn $S/Combo.cdr.disc 9999; [ $st = 2 ] && pass "speed 9999 refused" || fail "speed: $st"
run burn $S/Combo.cdr.disc 1e3;  [ $st = 2 ] && pass "speed 1e3 refused" || fail "speed 1e3: $st"
IN=$ISO run burn $L4 0;          [ $st = 1 ] && [[ $msg == *"isn't a disc drive"* ]] && pass "burn to a stick refused: $msg" || fail "burn stick: $st $msg"
run restore $L4 verify;          [ $st = 1 ] && [[ $msg == *"standard input"* ]] && pass "restore without an image refused: $msg" || fail "restore no input: $st $msg"
IN=$T run restore $L4 verify;    [ $st = 1 ] && pass "restore from a directory refused" || fail "restore dir: $st $msg"
head -c 100000000 /dev/zero > $T/images/big.img
IN=$T/images/big.img run restore $L4 verify; [ $st = 1 ] && [[ $msg == *"bigger than"* ]] && pass "too big an image refused: $msg" || fail "big: $st $msg"
rm -f $T/images/big.img
run erase ${L2} mbr fat32 X;     [ $st = 1 ] && [[ $msg == *"mounted at /media"* ]] && pass "erase a stick with a mounted volume refused: $msg" || fail "mounted: $st $msg"
run first-aid ${L2}p1 check;     [ $st = 1 ] && [[ $msg == *"mounted"* ]] && pass "first-aid on a mounted volume refused" || fail "fa mounted: $st $msg"

echo "== refusals: a stick G4 Linux is (pretending to be) running from"
sudo mkdir -p $S/system/root && sudo mount -o ro ${L3}p1 $S/system/root
run erase ${L3}p2 - fat32 X;     [ $st = 1 ] && [[ $msg == *"G4 Linux is running from"* ]] && pass "erase beside a system mount refused: $msg" || fail "system p2: $st $msg"
run erase ${L3} mbr fat32 X;     [ $st = 1 ] && [[ $msg == *"G4 Linux is running from"* ]] && pass "erase the system stick refused" || fail "system disk: $st $msg"
IN=$ISO run restore ${L3} verify; [ $st = 1 ] && pass "restore over the system stick refused" || fail "system restore: $st $msg"
run first-aid ${L3}p2 repair;    [ $st = 1 ] && pass "first-aid beside a system mount refused" || fail "system fa: $st $msg"
sudo umount $S/system/root

echo "== the installed helper (not the test build): loop devices are never removable disks"
prod erase $L4 mbr fat32 X;      [ $st = 1 ] && [[ $msg == *"isn't a disk Disk Utility can change"* ]] && pass "installed helper refuses $L4: $msg" || fail "prod loop: $st $msg"
IN=$ISO prod restore $L4 verify; [ $st = 1 ] && pass "installed helper refuses restore to $L4" || fail "prod restore: $st $msg"
IN=$ISO prod burn $S/Combo.cdr.disc 0; [ $st = 1 ] && pass "installed helper refuses a file as a disc drive: $msg" || fail "prod disc: $st $msg"
prod erase /dev/vda gpt ext4 X;  [ $st = 1 ] && pass "installed helper refuses /dev/vda" || fail "prod vda: $st $msg"
msg=$($PROD erase $L4 mbr fat32 X 2>&1); st=$?
[ $st = 1 ] && [[ $msg == *"pkexec"* ]] && pass "refuses to run except as root through pkexec" || fail "no pkexec: $st $msg"

echo "== erase"
run erase $L4 apm fat32 "Card";  settle
if grep -q "CONFIG_MAC_PARTITION=y" /boot/config-$(uname -r); then
	[ $st = 0 ] && [ "$(ptable $L4)" = mac ] && p=$(ls ${L4}p* | tail -1) && [ "$(fstype $p)" = vfat ] && [ "$(label $p)" = CARD ] &&
		pass "erase apm fat32: Apple Partition Map, $p vfat CARD" || fail "apm fat32: $st $msg $(ptable $L4)"
else
	# This VM's kernel (Debian's x86-64 cloud kernel) reads no Apple Partition Maps, so
	# the partition's device never appears; G4 Linux's kernel does. The map itself:
	[ "$(sudo parted -sm $L4 print 2>/dev/null | sed -n 2p | cut -d: -f6)" = mac ] && [[ $msg == *"didn't appear"* ]] &&
		pass "erase apm: parted wrote an Apple Partition Map (this VM's kernel can't show its partitions)" || fail "apm: $st $msg"
fi
[ "$(asked)" = org.g4linux.diskutil.erase ] && pass "pkexec asked polkit about org.g4linux.diskutil.erase" || fail "action: $(asked)"
run erase $L4 mbr fat32 "Card"; settle
grep -q "^P " <<<"$out" && grep -q "I volume ${L4}p1" <<<"$out" && [ "$(label ${L4}p1)" = CARD ] && pass "erase mbr fat32: progress, and the new volume reported" || fail "output: $out"
run erase $L4 gpt ext4 "Linux Stuff"; settle
[ $st = 0 ] && [ "$(ptable $L4)" = gpt ] && [ "$(fstype ${L4}p1)" = ext4 ] && [ "$(label ${L4}p1)" = "Linux Stuff" ] &&
	pass "erase gpt ext4: GUID map, ext4 'Linux Stuff'" || fail "gpt ext4: $st $msg"
owner=$(sudo debugfs -R "stat /" ${L4}p1 2>/dev/null | sed -n 's/.*User: *\([0-9]*\).*/\1/p')
[ "$owner" = "$(id -u)" ] && pass "ext4's top folder belongs to the person who erased it" || fail "owner: $owner"
run erase $L4 mbr exfat "BigFiles"; settle
[ $st = 0 ] && [ "$(ptable $L4)" = dos ] && [ "$(fstype ${L4}p1)" = exfat ] && [ "$(label ${L4}p1)" = BigFiles ] &&
	pass "erase mbr exfat: MBR, exFAT 'BigFiles'" || fail "mbr exfat: $st $msg"
run erase ${L4}p1 - fat32 "renamed card"; settle
[ $st = 0 ] && [ "$(fstype ${L4}p1)" = vfat ] && [ "$(label ${L4}p1)" = "RENAMED CAR" ] && pass "erase a volume: vfat 'RENAMED CAR' (FAT's 11 capitals)" || fail "volume: $st $msg $(label ${L4}p1)"
run erase $L4 mbr hfsplus "Mac"; [ $st = 1 ] && [[ $msg == *"mkfs.hfsplus isn't installed"* ]] && pass "Mac OS Extended without mkfs.hfsplus: says so" || fail "hfsplus: $st $msg"

echo "== restore"
IN=$ISO run restore $L4 verify; settle
size=$(stat -c %s $ISO)
[ $st = 0 ] && sudo cmp -n $size $ISO $L4 && pass "restore + verify: the stick holds the ISO byte for byte" || fail "restore: $st $msg"
grep -q "Verifying" <<<"$out" && grep -q "Every byte matches" <<<"$out" && pass "it read the stick back and compared" || fail "verify output"
[ "$(asked)" = org.g4linux.diskutil.restore ] && pass "action org.g4linux.diskutil.restore" || fail "action: $(asked)"
[ "$(fstype $L4)" = iso9660 ] && pass "udev sees the ISO on the stick now" || fail "after restore: $(fstype $L4)"

echo "== first aid"
run first-aid ${L3}p2 check;  [ $st = 0 ] && grep -q "I result ok" <<<"$out" && pass "first-aid check on a clean FAT: ok" || fail "fa clean: $st $msg $out"
# Make the FAT's two copies differ (sector 33 is in the first copy of this small FAT)
off=$(( $(sudo blkid -p -o value -s PART_ENTRY_OFFSET ${L3}p2) * 512 ))
reserved=$(sudo dd if=${L3}p2 bs=1 skip=14 count=2 2>/dev/null | od -An -tu2 | tr -d ' ')
sudo dd if=/dev/urandom of=${L3}p2 bs=512 seek=$((reserved + 1)) count=1 conv=notrunc 2>/dev/null; sync
run first-aid ${L3}p2 check;  [ $st = 0 ] && grep -q "I result problems" <<<"$out" && pass "first-aid check finds the damage" || fail "fa damage: $st $msg $(grep result <<<"$out")"
run first-aid ${L3}p2 repair; [ $st = 0 ] && grep -q "I result repaired" <<<"$out" && pass "first-aid repair: repaired" || fail "fa repair: $st $msg $(grep result <<<"$out")"
run first-aid ${L3}p2 check;  [ $st = 0 ] && grep -q "I result ok" <<<"$out" && pass "and clean after" || fail "fa after: $st $(grep result <<<"$out")"
run first-aid ${L3}p1 repair; [ $st = 0 ] && grep -q "I result ok" <<<"$out" && pass "first-aid on ext4: ok" || fail "fa ext4: $st $msg"
[ "$(asked)" = org.g4linux.diskutil.first-aid ] && pass "action org.g4linux.diskutil.first-aid" || fail "action: $(asked)"

echo "== discs (a file stands in for the drive)"
rm -f $S/Combo.cdr.disc && touch $S/Combo.cdr.disc
run disc-info $S/Combo.cdr.disc
[ $st = 0 ] && grep -q "I media CD-R" <<<"$out" && grep -q "I status blank" <<<"$out" && [ "$(grep -c '^I speed' <<<"$out")" = 4 ] &&
	pass "disc-info: a blank CD-R, four speeds, slowest first ($(grep '^I speed' <<<"$out" | head -1))" || fail "disc-info: $st $msg $out"
[ "$(asked)" = org.g4linux.diskutil.disc-info ] && pass "action org.g4linux.diskutil.disc-info" || fail "action: $(asked)"
IN=$ISO run burn $S/Combo.cdr.disc 4 verify
[ $st = 0 ] && cmp -n $size $ISO $S/Combo.cdr.disc && pass "burn at 4x + verify: the disc holds the ISO" || fail "burn: $st $msg"
grep -q "speed=4\|at 4" <<<"$out" && grep -q "Every byte matches" <<<"$out" && pass "burned at the speed asked, and read back" || fail "burn output: $(grep -E 'L ' <<<"$out" | tail -3)"
[ "$(asked)" = org.g4linux.diskutil.burn ] && pass "action org.g4linux.diskutil.burn" || fail "action: $(asked)"
ls $T/sticks/scratch/ 2>/dev/null | grep -q verify && fail "scratch file left behind" || pass "no scratch file left behind"
IN=$ISO run burn $S/Combo.cdr.disc 0; [ $st = 1 ] && [[ $msg == *"isn't blank"* ]] && pass "a burned CD-R refused: $msg" || fail "reburn: $st $msg"
rm -f $S/Disc.cdrw.disc && touch $S/Disc.cdrw.disc
IN=$ISO run burn $S/Disc.cdrw.disc 0 verify; [ $st = 0 ] && pass "burn a CD-RW" || fail "cdrw: $st $msg"
IN=$ISO run burn $S/Disc.cdrw.disc 0 verify; [ $st = 1 ] && [[ $msg == *"erase it first"* ]] && pass "a used CD-RW needs blank: $msg" || fail "cdrw used: $st $msg"
IN=$ISO run burn $S/Disc.cdrw.disc 0 blank verify; [ $st = 0 ] && grep -q "Erasing the disc" <<<"$out" && pass "burn with blank: erased, then burned and verified" || fail "cdrw blank: $st $msg"
run blank $S/Disc.cdrw.disc; [ $st = 0 ] && pass "blank a CD-RW" || fail "blank: $st $msg"
rm -f $S/Sim.cdr.disc && touch $S/Sim.cdr.disc
IN=$ISO run burn $S/Sim.cdr.disc 0 simulate; [ $st = 0 ] && [ "$(stat -c %s $S/Sim.cdr.disc)" -lt 1000 ] && pass "simulate (laser off): nothing written" || fail "simulate: $st $msg size=$(stat -c %s $S/Sim.cdr.disc)"
rm -f $S/Disc.cdrw.disc $S/Sim.cdr.disc

echo "== stopping when Disk Utility goes"
head -c 60000000 /dev/urandom > $T/images/sixty.img
set -o pipefail
pkexec --disable-internal-agent $H restore $L4 verify < $T/images/sixty.img 2>/dev/null | head -c 20 > /dev/null; st=${PIPESTATUS[0]}
set +o pipefail
sleep 1
[ "$st" = 3 ] && pass "restore stops (exit 3) when its listener goes" || fail "stop: $st"
sudo tail -1 $S/helper.log | grep -q "stopped" && pass "and the log says so" || fail "log: $(sudo tail -1 $S/helper.log)"
pgrep -f "^/usr/libexec/g4-diskutil-helper" >/dev/null && fail "helper still running" || pass "nothing left running"
rm -f $T/images/sixty.img

echo "== the log"
sudo grep -c "asked by $(id -un)" $S/helper.log | xargs -I{} echo "log lines naming who asked: {}"
sudo grep -q "erase .*started" $S/helper.log && sudo grep -q "restore .*done" $S/helper.log && pass "the log has each task's start and end" || fail "log"
echo "== $ok passed, $bad failed"
