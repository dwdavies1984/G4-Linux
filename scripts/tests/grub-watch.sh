#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Watch the emulated G4 start a CD: every 15 s, how much it has read from the
# CD, where the processor is, and the screen. For finding out where a CD boot
# stalls (firmware, GRUB loading the kernel, or the kernel). Runs in the VM:
#
#   scripts/tests/grub-watch.sh ISO OUTDIR SAMPLES [STEP...]
#
# Before the samples, the STEPs run in order: "@N" waits N seconds, "key:NAME"
# presses one key (QEMU names: ret, esc, c, down...), anything else is typed
# and followed by Return. For example, to boot by hand from GRUB's command
# line with its loader's messages on:
#   ... 12 @9 key:c @2 'set debug=loader' 'linux /boot/vmlinux' ...
set -uo pipefail
iso="$1"; out="$2"; samples="$3"; shift 3
mkdir -p "$out"; rm -f "$out"/watch-*.png "$out"/step-*.png
d=$(mktemp -d /var/tmp/gwatch.XXXX)
qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1280 -display none -no-reboot -g 1024x768x32 \
  -drive "file=$iso,format=raw,if=ide,index=2,media=cdrom,readonly=on" -boot d \
  -prom-env 'boot-device=cd:,\boot\grub\powerpc.elf' \
  -serial "file:$out/serial.log" -monitor "unix:$d/m,server,nowait" &
q=$!; trap 'kill $q 2>/dev/null; rm -rf "$d"' EXIT
mon() { echo "$1" | socat -t 2 - "UNIX-CONNECT:$d/m" 2>/dev/null | tr -d '\r'; }
shot() {
  mon "screendump $d/s.ppm" >/dev/null; sleep 1
  python3 -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])' \
    "$d/s.ppm" "$out/$1.png" 2>/dev/null
}
key() {   # one character as a QEMU key name
  case "$1" in
    [a-z0-9]) echo "$1" ;; [A-Z]) echo "shift-$(echo "$1" | tr A-Z a-z)" ;;
    ' ') echo spc ;; ',') echo comma ;; '.') echo dot ;; '\') echo backslash ;; '/') echo slash ;;
    ':') echo shift-semicolon ;; ';') echo semicolon ;; '-') echo minus ;; '_') echo shift-minus ;;
    '=') echo equal ;; '?') echo shift-slash ;; '"') echo shift-apostrophe ;; "'") echo apostrophe ;;
    '(') echo shift-9 ;; ')') echo shift-0 ;; '$') echo shift-4 ;; '{') echo shift-bracket_left ;;
    '}') echo shift-bracket_right ;;
  esac
}
s=0
for step in "$@"; do
  case "$step" in
    @*) sleep "${step#@}" ;;
    key:*) mon "sendkey ${step#key:}" >/dev/null; sleep 0.5 ;;
    *) for ((i = 0; i < ${#step}; i++)); do
         k=$(key "${step:i:1}"); [ -n "$k" ] && mon "sendkey $k" >/dev/null
         sleep 0.15   # GRUB drops keys that come faster than it polls
       done
       mon "sendkey ret" >/dev/null; sleep 3
       s=$((s + 1)); shot "step-$(printf %02d $s)"
       echo "typed '$step': step-$(printf %02d $s).png" ;;
  esac
done
for ((n = 1; n <= samples; n++)); do
  sleep 15
  kill -0 $q 2>/dev/null || { echo "QEMU exited"; break; }
  rd=$(mon "info blockstats" | grep -o 'rd_bytes=[0-9]*' | head -1)
  nip=$(mon "info registers" | grep -o 'NIP [0-9a-f]*' | head -1)
  shot "watch-$(printf %02d $n)"
  echo "+$((n * 15))s  ${rd:-rd_bytes=?}  ${nip:-NIP ?}  watch-$(printf %02d $n).png"
done
