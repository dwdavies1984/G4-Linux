#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Type commands at the emulated G4's Open Firmware (OpenBIOS) prompt and show
# what it prints: for finding out why a CD doesn't start. Runs in the VM:
#   scripts/tests/ofw-probe.sh ISO 'command 1' 'command 2' ...
set -uo pipefail
iso="$1"; shift
d=$(mktemp -d /var/tmp/ofw.XXXX); trap 'kill $q 2>/dev/null; rm -rf "$d"' EXIT
qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 512 -display none -no-reboot \
  -drive "file=$iso,format=raw,if=ide,index=2,media=cdrom,readonly=on" -boot d \
  -prom-env 'auto-boot?=false' -prom-env 'input-device=ttya' -prom-env 'output-device=ttya' -serial "unix:$d/s,server,nowait" -monitor none &
q=$!
sleep 2
{
  sleep 12
  for c in "$@"; do printf '%s\r' "$c"; sleep 6; done
  sleep 4
} | socat -t 20 - "UNIX-CONNECT:$d/s" | tr -d '\r' | sed 's/\x1b\[[0-9;]*[a-zA-Z]//g'
