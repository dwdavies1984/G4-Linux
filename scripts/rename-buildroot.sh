#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# After scripts/rename-internal.py --apply: move the build root from the old
# codename's package repository ("velocity") to G4 Linux's ("g4linux"), then
# rebuild our own packages under their new names. Runs inside the forge VM,
# when no build is running:  bin/forge run scripts/rename-buildroot.sh
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
[ -d "$ROOT/overlay/g4linux" ] || { echo "run scripts/rename-internal.py --apply first" >&2; exit 1; }
pgrep -f "emerge" >/dev/null && { echo "an emerge is running: wait for the build to finish" >&2; exit 1; }

old=velocity
# 1. The new repository, profile and settings (buildroot.sh writes and mounts them).
"$ROOT/forge/buildroot.sh"

# 2. The old repository's entry, mount and settings files.
log "Removing the old repository ($old)"
sudo rm -f "$BR/etc/portage/repos.conf/$old.conf" \
  "$BR/etc/portage/package.license/$old" "$BR/etc/portage/package.unmask/$old"
mountpoint -q "$BR/var/db/repos/$old" && sudo umount "$BR/var/db/repos/$old"
sudo rmdir "$BR/var/db/repos/$old" 2>/dev/null || true

# 3. Our packages: the old ones out, the world file pointed at the new names.
installed=$(cd "$BR/var/db/pkg" && ls -d "$old"/* 2>/dev/null | sed 's/-[0-9][^/]*$//' | sort -u || true)
if [ -n "$installed" ]; then
  log "Unmerging $(echo $installed)"
  "$ROOT/forge/buildroot.sh" --run "emerge --unmerge --quiet --color=n $(echo $installed)"
fi
sudo sed -i "s#^$old/#g4linux/#" "$BR/var/lib/portage/world"
sudo rm -rf "$WORK/binpkgs/$old"
"$ROOT/forge/buildroot.sh" --run "emaint binhost --fix" >/dev/null
sudo rm -f "$WORK"/distfiles/"$old"-*.tar.gz
# The tests' stand-in CD keeps its system where the new initramfs looks for it.
[ -d "$WORK/test/cd/$old" ] && mv "$WORK/test/cd/$old" "$WORK/test/cd/g4linux"

log "Done: now bin/forge build (only G4 Linux's own packages are left to build)"
