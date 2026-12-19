#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Everything after the package build, in order, stopping at the first failure:
# the system image, its check, the CD image, then three runs of the emulated
# G4: the live desktop, an unattended install onto a blank disk, the
# installed disk starting by itself (Open Firmware, GRUB, the login screen),
# and the CD upgrading that installed disk in place, keeping its account.
# Runs inside the forge VM:
#
#   bin/forge run scripts/tests/full-run.sh          the full edition (out/g4linux.iso)
#   bin/forge run scripts/tests/full-run.sh --cd     the CD edition (out/g4linux-cd.iso)
#   bin/forge run scripts/tests/full-run.sh --public the public edition a release carries (out/g4linux-public.iso)
#   ... --from iso|live|install|disk                 start at that step
#
# Screenshots go to out/screens/EDITION-STEP/, logs to out/logs/full-run-*.
# Read whole before it runs, so that editing it during a long build is safe.
{
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "$ROOT/forge/lib.sh"

edition=full; from=image
while [ $# -gt 0 ]; do
  case "$1" in
    --cd) edition=cd ;;
    --public) edition=public ;;
    --from) from="$2"; shift ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
if [ "$edition" = cd ]; then
  export G4_SETS="g4linux/system g4linux/desktop"
  iso="out/g4linux-cd.iso"
elif [ "$edition" = public ]; then
  # What a release carries: nothing that is not G4 Linux's to give away.
  export G4_EDITION=public
  iso="out/g4linux-public.iso"
else
  iso="out/g4linux.iso"
fi
export G4_ISO="$ROOT/$iso"
disk="$WORK/test-disk-$edition.img"
logs="$ROOT/out/logs"; mkdir -p "$logs"
case "$from" in image|iso|live|install|disk) ;; *) echo "--from: one of image iso live install disk" >&2; exit 2 ;; esac
started=0

step() {   # step NAME: true when NAME is to run (from --from on)
  [ "$1" = "$from" ] && started=1
  [ "$started" = 1 ] || { echo "== $1: skipped"; return 1; }
  echo "== $1 ($(date +%H:%M))"
}
keep_screens() {   # keep_screens STEP: move the emulator's screenshots aside
  local d="$ROOT/out/screens/$edition-$1"
  rm -rf "$d"; mkdir -p "$d"
  mv "$ROOT"/out/screens/cd-*.png "$d/" 2>/dev/null
  cp "$logs/qemu-cd.log" "$logs/full-run-$edition-$1-console.log" 2>/dev/null
  echo "   screenshots: out/screens/$edition-$1/ ($(ls "$d" | wc -l))"
}
fail() { echo "FAILED at $1: see $2"; exit 1; }
desktop_up() {   # true when the last picture is X's: it takes the emulator's 1280x800, the start-up screen the firmware's size
  [ "$(identify -format %wx%h "$(ls "$ROOT"/out/screens/cd-*.png | tail -n 1)" 2>/dev/null)" = 1280x800 ]
}

if step image; then
  "$ROOT/forge/image.sh" > "$logs/full-run-$edition-image.log" 2>&1 || fail image "out/logs/full-run-$edition-image.log"
  grep -E "system:|root.sfs" "$logs/full-run-$edition-image.log" | sed 's/^/   /'
  "$ROOT/scripts/tests/check-image.sh" | sed 's/^/   /'
  [ "${PIPESTATUS[0]}" = 0 ] || fail "the image check" "the lines above"
fi

if step iso; then
  "$ROOT/forge/iso.sh" > "$logs/full-run-$edition-iso.log" 2>&1 || fail iso "out/logs/full-run-$edition-iso.log"
  tail -n 2 "$logs/full-run-$edition-iso.log" | sed 's/^/   /'
fi

if step live; then
  # The whole way, as on the PowerBook: Open Firmware, GRUB, the live desktop.
  "$ROOT/scripts/qemu-cd.sh" --check --iso "$iso" --minutes 15 > "$logs/full-run-$edition-live.log" 2>&1
  grep -E "^== " "$logs/full-run-$edition-live.log" | sed 's/^/   /'
  up=no; desktop_up && up=yes
  keep_screens live
  [ "$up" = yes ] || fail live "out/screens/$edition-live: the desktop did not come up"
  grep -qE "^== (FAILED|EXITED)" "$logs/full-run-$edition-live.log" && fail live "out/logs/full-run-$edition-live.log"
fi

if step install; then
  rm -f "$disk"
  "$ROOT/scripts/qemu-cd.sh" --check --iso "$iso" --direct --append "g4linux.install=auto" \
    --disk "$disk" --minutes 120 > "$logs/full-run-$edition-install.log" 2>&1
  grep -E "^== |g4-install" "$logs/full-run-$edition-install.log" | tail -n 8 | sed 's/^/   /'
  keep_screens install
  grep -q "g4-install: finished" "$logs/full-run-$edition-install.log" ||
    fail install "out/logs/full-run-$edition-install.log"
  # What a real Mac's firmware needs, which the emulator's doesn't check.
  "$ROOT/scripts/tests/check-bootstrap.sh" "$disk" | sed 's/^/   /'
  [ "${PIPESTATUS[0]}" = 0 ] || fail install "the boot partition is not as a Mac's firmware needs it"
fi

if step disk; then
  # The installed disk on its own, then logging in as the test account.
  "$ROOT/scripts/qemu-cd.sh" --check --from-disk --disk "$disk" --minutes 15 --login g4linux > "$logs/full-run-$edition-disk.log" 2>&1
  grep -E "^== |login:" "$logs/full-run-$edition-disk.log" | tail -n 4 | sed 's/^/   /'
  up=no; desktop_up && up=yes
  keep_screens disk
  [ "$up" = yes ] || fail disk "out/screens/$edition-disk: the login window did not come up"
  grep -qE "^== (FAILED|EXITED)" "$logs/full-run-$edition-disk.log" && fail disk "out/logs/full-run-$edition-disk.log"
  # Logging in reached a session, not only the login window: g4-dm's own log, on the disk.
  # (In 2026-12 every login there went back to the login window, and the screen alone passed.)
  session=no
  if read -r off size < <(python3 "$ROOT/scripts/tests/apm-partition.py" "$disk" g4linux); then
    lo=$(sudo losetup -f --show -r -o "$off" --sizelimit "$size" "$disk"); m=$(mktemp -d)
    if sudo mount -r -o noload "$lo" "$m" 2>/dev/null; then
      sudo grep -a "g4-dm\[" "$m/var/log/g4-dm.log" 2>/dev/null | tail -n 6 | sed 's/^/   /'
      sudo grep -aq " logged in (session" "$m/var/log/g4-dm.log" 2>/dev/null && session=yes
      sudo umount "$m"
    fi
    rmdir "$m"; sudo losetup -d "$lo"
  fi
  [ "$session" = yes ] || fail disk "logging in didn't reach a session (g4-dm's lines above)"
fi
# (No upgrade step: G4 Linux 27 installs fresh only.)
echo "== done ($(date +%H:%M)): look at the last screenshots of each step"
exit
}
