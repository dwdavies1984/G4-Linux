#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Boot the G4 Linux CD (out/g4linux.iso) in the emulated G4. Runs inside the
# forge VM: `bin/forge qemu-cd [options]`.
#
#   (no options)     the whole way, as on the PowerBook: Open Firmware, GRUB,
#                    then the live desktop. The screen is a VNC display: on the
#                    Mac, open vnc://localhost:5901 (Finder: Go > Connect to Server).
#   --check          unattended: boot, take screenshots into out/screens/,
#                    and report what the serial console saw
#   --direct         skip Open Firmware and GRUB: boot out/'s kernel and
#                    initramfs straight away (faster; serial console)
#   --append ARGS    extra kernel arguments (with --direct)
#   --disk FILE      also attach FILE as the hard disk (an 8 GB one is made if missing)
#   --from-disk      boot the hard disk instead of the CD (after installing)
#   --minutes N      how long --check waits (default 12)
#   --iso FILE       another CD image (default out/g4linux.iso)
#   --login PASSWORD with --check, after start-up: type PASSWORD into the login
#                    window, then photograph the desktop that follows
#   --after N        ...for N minutes (default 4)
#
# The emulated machine has the PowerBook's 1.25 GB of memory and its
# 1024x768 screen.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${G4_WORK:-$HOME/work}"
ISO="$ROOT/out/g4linux.iso"
KERNEL="$ROOT/out/kernel/current/vmlinux"
INITRD="$WORK/live/initramfs.xz"

check=0; direct=0; append=""; disk=""; from_disk=0; minutes=12; login_pw=""; after=4
while [ $# -gt 0 ]; do
  case "$1" in
    --check) check=1 ;;
    --direct) direct=1 ;;
    --append) append="$2"; shift ;;
    --login) login_pw="$2"; shift ;;
    --after) after="$2"; shift ;;
    --disk) disk="$2"; shift ;;
    --from-disk) from_disk=1 ;;
    --minutes) minutes="$2"; shift ;;
    --iso) case "$2" in /*) ISO="$2" ;; *) ISO="$ROOT/$2" ;; esac; shift ;;
    *) echo "unknown option $1 (see the top of $0)" >&2; exit 2 ;;
  esac
  shift
done

QEMU=(qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1280 -g 1024x768x32
      -netdev user,id=n0 -device sungem,netdev=n0)
if [ "$from_disk" = 0 ]; then
  [ -f "$ISO" ] || { echo "no CD image: run bin/forge iso" >&2; exit 1; }
  QEMU+=(-drive "file=$ISO,format=raw,if=ide,index=2,media=cdrom,readonly=on")
fi
if [ -n "$disk" ]; then
  [ -f "$disk" ] || truncate -s 8G "$disk"
  QEMU+=(-drive "file=$disk,format=raw,if=ide,index=0")
fi
if [ "$direct" = 1 ]; then
  QEMU+=(-kernel "$KERNEL" -initrd "$INITRD"
         -append "g4linux.live console=tty0 console=ttyS0 $append")
elif [ "$from_disk" = 1 ]; then
  # The installer puts GRUB on the disk's HFS bootstrap partition as
  # System/Library/CoreServices/grub.elf, and sets a real Mac's boot-device to
  # it the same way ("hd:2,\\System\\...\\grub.elf"). OpenBIOS has no NVRAM for
  # it to set, so it is given it here. (The blessed folder and BootX, for the
  # Option-key picker, are checked by scripts/tests/check-bootstrap.sh.)
  bootpart=$(parted -sm "$disk" print 2>/dev/null | awk -F: '$6 == "bootstrap" { print $1 }' | tail -n 1)
  QEMU+=(-boot c -prom-env "boot-device=hd:${bootpart:-2},\\System\\Library\\CoreServices\\grub.elf")
else
  # A PowerBook holding C starts BootX from the CD's HFS+ side (checked with
  # macOS: blessed folder, type tbxi), and BootX starts GRUB. The emulator's
  # firmware, OpenBIOS, can't read that HFS+ volume ("mac-parts: Unable to
  # determine filesystem"), and won't run a CHRP script at power-on, so it is
  # pointed at the same GRUB on the ISO 9660 side.
  QEMU+=(-boot d -prom-env 'boot-device=cd:,\boot\grub\powerpc.elf')
fi

if [ "$check" = 0 ]; then
  echo "Emulated G4 starting; its screen is vnc://localhost:5901 (quit: Ctrl-C here)"
  exec "${QEMU[@]}" -display vnc=127.0.0.1:1 -serial mon:stdio
fi

# ---- Unattended check ----
LOG="$ROOT/out/logs/qemu-cd.log"
SHOTS="$ROOT/out/screens"
SOCK="$(mktemp -u /tmp/g4-qemu.XXXXXX)"
mkdir -p "$(dirname "$LOG")" "$SHOTS"; : > "$LOG"
rm -f "$SHOTS"/cd-*.png
"${QEMU[@]}" -display none -serial "file:$LOG" -monitor "unix:$SOCK,server,nowait" \
  2> "$ROOT/out/logs/qemu-cd-stderr.log" &
qpid=$!
trap 'kill $qpid 2>/dev/null || true; rm -f "$SOCK"' EXIT

shot() {   # shot NAME: save the emulated screen as out/screens/NAME.png
  local ppm="$WORK/screen.ppm"
  rm -f "$ppm"
  echo "screendump $ppm" | socat - "UNIX-CONNECT:$SOCK" >/dev/null 2>&1 || return 0
  sleep 2
  [ -s "$ppm" ] && python3 -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])' \
    "$ppm" "$SHOTS/$1.png" && echo "   screenshot: out/screens/$1.png"
}

# type_text TEXT: key by key through QEMU's monitor (letters, digits, - . _ and spaces)
type_text() {
  local s="$1" i c k
  for ((i = 0; i < ${#s}; i++)); do
    c="${s:i:1}"
    case "$c" in
      [a-z0-9]) k="$c" ;;
      [A-Z]) k="shift-$(printf '%s' "$c" | tr 'A-Z' 'a-z')" ;;
      ' ') k=spc ;; '-') k=minus ;; '.') k=dot ;; '_') k=shift-minus ;;
      *) continue ;;
    esac
    echo "sendkey $k" | socat - "UNIX-CONNECT:$SOCK" >/dev/null 2>&1
    sleep 0.3
  done
}

start=$(date +%s); n=0; verdict=TIMEOUT
while :; do
  sleep 30; n=$((n + 1))
  elapsed=$(( $(date +%s) - start ))
  kill -0 "$qpid" 2>/dev/null || { verdict=EXITED; break; }
  shot "cd-$(printf %02d $n)"
  if grep -qE "Kernel panic|rescue shell" "$LOG"; then verdict=FAILED; break; fi
  if grep -q "login:" "$LOG"; then verdict=PASS; shot "cd-$(printf %02d $n)-login"; break; fi
  [ "$elapsed" -ge $((minutes * 60)) ] && break
done
# A quiet start-up shows no login prompt on the serial console: try the login
# window anyway once the time is up, unless the machine stopped.
if { [ "$verdict" = PASS ] || [ "$verdict" = TIMEOUT ]; } && [ -n "$login_pw" ]; then
  # The login window comes up a little after the console's login prompt.
  [ "$verdict" = PASS ] && sleep 150
  shot "cd-login-window"
  # Into the password box first (the login window sits in the middle; the
  # pointer starts there too), so the keys go to it.
  for m in "mouse_move 0 60" "mouse_move 0 60" "mouse_move 0 40" "mouse_button 1" "mouse_button 0"; do
    echo "$m" | socat - "UNIX-CONNECT:$SOCK" >/dev/null 2>&1; sleep 0.5
  done
  sleep 1; shot "cd-login-clicked"
  type_text "$login_pw"; sleep 1; shot "cd-login-typed"
  echo "sendkey ret" | socat - "UNIX-CONNECT:$SOCK" >/dev/null 2>&1
  for t in $(seq 1 "$after"); do sleep 60; shot "cd-desktop-$t"; done
  echo "== logged in: look at out/screens/cd-desktop-*.png =="
fi
echo "== $verdict after $(( $(date +%s) - start ))s (emulated) =="
grep -E "^g4linux|g4-live|g4-install|Welcome to|login:" "$LOG" | tail -20 || true
[ "$verdict" = EXITED ] && { echo "--- QEMU's errors ---"; cat "$ROOT/out/logs/qemu-cd-stderr.log"; }
echo "--- last 15 lines of out/logs/qemu-cd.log ---"; tail -15 "$LOG"
