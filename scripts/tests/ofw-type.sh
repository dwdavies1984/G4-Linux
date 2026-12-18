#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Type at the emulated G4's Open Firmware prompt (through QEMU's keyboard) and
# save a screenshot after each command: for finding out why a CD doesn't
# start. OpenBIOS's prompt is on the screen only. Runs in the VM:
#   scripts/tests/ofw-type.sh ISO OUTDIR 'command 1' 'command 2' ...
set -uo pipefail
iso="$1"; out="$2"; shift 2
mkdir -p "$out"
d=$(mktemp -d /var/tmp/ofw.XXXX)
qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 512 -display none -no-reboot -g 1024x768x32 \
  -drive "file=$iso,format=raw,if=ide,index=2,media=cdrom,readonly=on" -boot d \
  -prom-env 'auto-boot?=false' -monitor "unix:$d/m,server,nowait" &
q=$!; trap 'kill $q 2>/dev/null; rm -rf "$d"' EXIT
mon() { echo "$1" | socat - "UNIX-CONNECT:$d/m" >/dev/null 2>&1; }
key() {   # one character as QEMU key names
  case "$1" in
    [a-z0-9]) echo "$1" ;; [A-Z]) echo "shift-$(echo "$1" | tr A-Z a-z)" ;;
    ' ') echo spc ;; ',') echo comma ;; '.') echo dot ;; '\') echo backslash ;; '/') echo slash ;;
    ':') echo shift-semicolon ;; ';') echo semicolon ;; '-') echo minus ;; '_') echo shift-minus ;;
    '=') echo equal ;; '?') echo shift-slash ;; '"') echo shift-apostrophe ;; "'") echo apostrophe ;;
    '%') echo shift-5 ;; '&') echo shift-7 ;; '(') echo shift-9 ;; ')') echo shift-0 ;;
    '<') echo shift-comma ;; '>') echo shift-dot ;; '@') echo shift-2 ;; '!') echo shift-1 ;;
  esac
}
sleep 15
n=0
for c in "$@"; do
  for ((i = 0; i < ${#c}; i++)); do k=$(key "${c:i:1}"); [ -n "$k" ] && mon "sendkey $k"; done
  mon "sendkey ret"; sleep 8
  n=$((n + 1)); mon "screendump $d/s.ppm"; sleep 2
  python3 -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])' "$d/s.ppm" "$out/ofw-$n.png"
  echo "after '$c': $out/ofw-$n.png"
done
# OFW_WATCH=N: then N more screenshots, 10 s apart (to watch a boot command).
for ((w = 1; w <= ${OFW_WATCH:-0}; w++)); do
  sleep 10; mon "screendump $d/s.ppm"; sleep 2
  python3 -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])' "$d/s.ppm" "$out/watch-$w.png"
  echo "watch $w: $out/watch-$w.png"
done
