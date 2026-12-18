#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# branding/system/g4-thermal on pretend Macs: Open Firmware's model, the fan driver's
# sysfs (limit_adjust) and what it loads, for the 12-inch PowerBook (left alone), a
# 15-inch aluminium (5 degrees later) and the Mirrored Drive Doors Power Mac G4
# (therm_windtunnel loaded, nothing else). Runs anywhere: scripts/tests/g4-thermal.sh
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
G="$ROOT/branding/system/g4-thermal"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
fail=0
check() { if [ "$2" = "$3" ]; then echo "ok    $1"; else echo "FAIL  $1: wanted '$2', got '$3'"; fail=1; fi; }
mac() {   # mac MODEL [ARGS]: run it on a pretend Mac; prints what was loaded and set
	local d="$T/$1"
	mkdir -p "$d/dt" "$d/sys"; printf '%s\0' "$1" > "$d/dt/model"
	: > "$d/sys/limit_adjust"; : > "$d/loaded"
	shift
	G4_DT="$d/dt" G4_THERM="$d/sys" G4_FANS="$d/none" G4_MODPROBE="eval echo >> '$d/loaded'" "$G" "$@" > "$d/out" 2>&1
	echo "rc=$? loaded=[$(tr '\n' ' ' < "$d/loaded" | sed 's/ $//')] limit=[$(cat "$d/sys/limit_adjust")]"
}
check "12-inch PowerBook6,2: nothing" "rc=0 loaded=[] limit=[]" "$(mac PowerBook6,2)"
check "15-inch PowerBook5,4: 5 degrees later" "rc=0 loaded=[] limit=[5]" "$(mac PowerBook5,4)"
check "MDD PowerMac3,6: therm_windtunnel" "rc=0 loaded=[-q therm_windtunnel] limit=[]" "$(mac PowerMac3,6)"
check "MDD --show: loads nothing" "rc=0 loaded=[] limit=[]" "$(mac PowerMac3,6 --show)"
check "QuickSilver PowerMac3,5: nothing" "rc=0 loaded=[] limit=[]" "$(mac PowerMac3,5)"
[ "$fail" = 0 ] && echo "g4-thermal: all passed"
exit "$fail"
