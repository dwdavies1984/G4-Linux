#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# g4-sound on pretend Macs: which driver each G4's sound chip gets (snd-aoa by udev, or
# snd-powermac loaded here, or none), and the first start's levels, with stand-ins for
# modprobe and amixer that note what they're asked. (QEMU's mac99 here has no sound
# chip to try them on.)
#   scripts/tests/sound-models.sh
set -u
cd "$(dirname "$0")/../.."
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/bin"
printf '#!/bin/sh\necho "modprobe $*" >> %s/calls\n' "$T" > "$T/bin/modprobe"
printf '#!/bin/sh\necho "amixer $*" >> %s/calls\n' "$T" > "$T/bin/amixer"
printf '#!/bin/sh\nexit 0\n' > "$T/bin/udevadm"
chmod +x "$T/bin/"*
pass=0; fail=0
ok() { echo "ok   $*"; pass=$((pass + 1)); }
no() { echo "FAIL $*"; fail=$((fail + 1)); }
# mac MODEL [sound node: none | layout N | device N | plain] [a sound card?]
mac() {
	rm -rf "$T/dt" "$T/asound" "$T/alsa" "$T/calls"; mkdir -p "$T/dt" "$T/alsa"
	printf '%s\0' "$1" > "$T/dt/model"
	local s="$T/dt/pci@f2000000/mac-io@17/i2s@10000/i2s-a@10000/sound"
	case "$2" in
		layout) mkdir -p "$s"; printf "\\x00\\x00\\x00\\x$(printf %02x "$3")" > "$s/layout-id" ;;
		device) mkdir -p "$s"; printf "\\x00\\x00\\x00\\x$(printf %02x "$3")" > "$s/device-id" ;;
		plain) mkdir -p "$s" ;;
	esac
	[ "${4:-card}" = card ] && mkdir -p "$T/asound/card0"
	( PATH="$T/bin:$PATH" G4_DT="$T/dt" G4_ASOUND="$T/asound" G4_ALSA="$T/alsa"
	  ebegin() { :; }; eend() { :; }
	  . branding/system/g4-sound.initd; start )
	touch "$T/calls"
}
has() { grep -q -- "$1" "$T/calls"; }
mac PowerBook6,2 device 40
has "modprobe -q snd-powermac" && ! has "Line" && ok "12-inch 2003 (Snapper, device-id 40): snd-powermac, no line out touched" || no "12-inch: $(tr '\n' ';' < $T/calls)"
mac PowerBook5,4 layout 51
! has modprobe && ok "15-inch 2004 (layout-id 51): snd-aoa, by udev" || no "15-inch: $(tr '\n' ';' < $T/calls)"
mac PowerBook6,5 device 44
! has modprobe && ok "iBook G4 2004 (device-id 44): snd-aoa" || no "iBook: $(tr '\n' ';' < $T/calls)"
mac PowerBook3,2 plain
has "modprobe -q snd-powermac" && ! has "Line" && ok "Titanium 2001 (Tumbler): snd-powermac" || no "Titanium: $(tr '\n' ';' < $T/calls)"
mac PowerMac3,1 plain
has "modprobe -q snd-powermac" && has "sset Line out unmute" && has "sset Headphone unmute" && ok "Power Mac G4 AGP (Screamer): snd-powermac; line out and headphones on" || no "Sawtooth: $(tr '\n' ';' < $T/calls)"
mac PowerMac3,6 device 22
! has modprobe && has "sset Line-Out unmute" && ok "Mirrored Drive Doors (device-id 22): snd-aoa; line out on" || no "MDD: $(tr '\n' ';' < $T/calls)"
mac PowerMac10,1 layout 58
! has modprobe && has "sset Headphone unmute" && ok "Mac mini (Toonie, layout-id 58): snd-aoa; headphones on" || no "mini: $(tr '\n' ';' < $T/calls)"
mac PowerMac5,1 none 0
! has modprobe && has "sset Master 70% unmute" && ok "Cube (no sound node, USB speakers): nothing loaded, the USB card's levels set" || no "Cube: $(tr '\n' ';' < $T/calls)"
mac "" none 0 nocard
[ ! -s "$T/calls" ] && ok "the emulator (no model, no sound node, no card): nothing at all" || no "emulator: $(tr '\n' ';' < $T/calls)"
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
