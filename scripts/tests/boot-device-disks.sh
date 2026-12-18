#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The installer's name for the firmware of each internal disk (g4-install's boot_device),
# on the emulated G4 with three: the first ATA bus's master and slave, and the second
# bus's slave, as a Power Mac G4 with a second (and third) internal disk has them. The
# master must be "hd" (as on every laptop), the others their own Open Firmware paths.
# Runs in the forge VM, on the test disk (bin/forge rootfs) and the current kernel:
#   bin/forge run scripts/tests/boot-device-disks.sh
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
R=$(mktemp -d /var/tmp/g4bd.XXXX); trap 'rm -rf "$R"' EXIT
IMG=${G4_TEST_IMAGE:-$HOME/work/images/velocity-test.ext4}
# The guest's script: g4-install's own functions, then each disk.
{ echo 'note() { :; }'
  for f in of_controller of_unit boot_device; do sed -n "/^$f()/,/^}/p" "$ROOT/installer/g4-install"; done
  echo 'for d in sda sdb sdc; do DISK=/dev/$d BOOTPART=/dev/${d}2; echo "$d: $(boot_device)"; done'
} | expand -t 4 > "$R/guest.sh"
qemu-img create -q -f qcow2 -b "$IMG" -F raw "$R/root.qcow2"
truncate -s 64M "$R/slave.img"; cp "$R/guest.sh" "$R/third.img"; truncate -s 64M "$R/third.img"
qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 512 -display none -no-reboot \
  -kernel "$ROOT/out/kernel/current/vmlinux" -append "root=/dev/sda ro console=ttyS0 init=/bin/sh" \
  -drive file="$R/root.qcow2",format=qcow2,if=ide,index=0 \
  -drive file="$R/slave.img",format=raw,if=ide,index=1 \
  -drive file="$R/third.img",format=raw,if=ide,index=3 \
  -serial unix:"$R/ser",server,nowait -monitor none > /dev/null 2>&1 &
q=$!
sleep 2
# One command, typed slowly (the console drops keys while the kernel talks): the script
# is the third disk's own contents.
c='mount -t proc proc /proc; mount -t sysfs sys /sys; tr -d "\000" < /dev/sdc | bash 2>&1'
( sleep 110; for ((i = 0; i < ${#c}; i++)); do printf '%s' "${c:i:1}"; sleep 0.05; done; printf '\n'; sleep 25 ) |
	socat -t 30 - UNIX-CONNECT:"$R/ser" > "$R/serial.log" 2>&1
kill $q 2>/dev/null; wait $q 2>/dev/null
out=$(tr -d '\r' < "$R/serial.log" | grep -E '^sd[abc]:')
echo "$out"
pass=0; fail=0
check() { if echo "$out" | grep -qF -- "$2"; then echo "ok   $1"; pass=$((pass + 1)); else echo "FAIL $1"; fail=$((fail + 1)); fi; }
check "the master: hd, as on every laptop" 'sda: hd:2,\System\Library\CoreServices\grub.elf'
check "the slave on the same bus: its own path (the firmware's ide1)" 'sdb: /pci@f2000000/mac-io@c/ata-3@20000/disk@1:2,'
check "a disk on the second bus: its own path" 'sdc: /pci@f2000000/mac-io@c/ata-3@21000/disk@1:2,'
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
