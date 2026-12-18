#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Boot the emulated G4 (QEMU "mac99" with a PMU, like a PowerBook) with our
# kernel and the test disk. Runs inside the forge VM: `bin/forge qemu`.
#
#   bin/forge qemu            interactive: serial console in this terminal
#                             (log in as root / velocity; quit with Ctrl-A X)
#   bin/forge qemu --check    unattended: boot, wait for the login prompt,
#                             print the first-light report, shut down
#
# Memory is 1280 MB, the PowerBook's 1.25 GB, so the low-memory layout is
# exercised exactly as on the real machine.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${VELOCITY_WORK:-$HOME/work}"
KERNEL="$ROOT/out/kernel/current/vmlinux"
IMG="$WORK/images/velocity-test.ext4"
[ -f "$KERNEL" ] || { echo "no kernel: run bin/forge kernel" >&2; exit 1; }
[ -f "$IMG" ]    || { echo "no test disk: run bin/forge rootfs" >&2; exit 1; }

QEMU=(qemu-system-ppc -M mac99,via=pmu -cpu 7450 -m 1280
      -kernel "$KERNEL"
      -append "root=/dev/sda rw console=ttyS0 loglevel=6"
      -drive "file=$IMG,format=raw,if=ide,index=0"
      -netdev user,id=n0 -device sungem,netdev=n0
      -monitor none)

if [ "${1:-}" != "--check" ]; then
  exec "${QEMU[@]}" -nographic
fi

# ---- Unattended check ----
LOG="$ROOT/out/logs/qemu-check.log"
ERR="$ROOT/out/logs/qemu-stderr.log"
TIMEOUT="${VELOCITY_QEMU_TIMEOUT:-900}"
mkdir -p "$(dirname "$LOG")"; : > "$LOG"
"${QEMU[@]}" -display none -serial "file:$LOG" 2> "$ERR" &
qpid=$!
trap 'kill $qpid 2>/dev/null || true' EXIT
start=$(date +%s); verdict=TIMEOUT
while :; do
  if grep -q "login:" "$LOG"; then verdict=BOOTED; break; fi
  if grep -q -E "Kernel panic|Oops|Unable to mount root" "$LOG"; then verdict=FAILED; break; fi
  kill -0 "$qpid" 2>/dev/null || { verdict=EXITED; break; }
  [ $(( $(date +%s) - start )) -ge "$TIMEOUT" ] && break
  sleep 5
done
elapsed=$(( $(date +%s) - start ))
echo "== $verdict after ${elapsed}s (emulated) =="
if [ "$verdict" = EXITED ]; then
  echo "--- QEMU stopped before the system came up; its errors: ---"; cat "$ERR"
fi
sed -n '/=== VELOCITY FIRST LIGHT ===/,/=== END FIRST LIGHT ===/p' "$LOG"
[ "$verdict" = BOOTED ] || { echo "--- last 40 lines of $LOG ---"; tail -40 "$LOG"; exit 1; }
