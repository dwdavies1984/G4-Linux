#!/usr/bin/env bash
# Rebuild every package that was not compiled for the G4: those that came
# ready-made in Gentoo's stage3 (glibc, bash, perl, binutils...) and so carry
# its generic flags. Each installed package records its CFLAGS, so they are
# easy to find. Runs inside the forge VM:
#
#   bin/forge run forge/rebuild-generic.sh [--pretend]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"

generic=()
for d in "$BR"/var/db/pkg/*/*/; do
  [ -f "$d/CFLAGS" ] || continue            # data-only packages build nothing
  grep -q -- '-mcpu=7450' "$d/CFLAGS" && continue
  pf=$(basename "$d"); cat=$(basename "$(dirname "$d")")
  [ "$cat" = virtual ] || [ "$cat" = acct-user ] || [ "$cat" = acct-group ] && continue
  generic+=("=$cat/$pf")
done
log "${#generic[@]} packages carry generic flags"
printf '%s\n' "${generic[@]}" > "$ROOT/out/logs/generic-packages.txt"
[ "${1:-}" = --pretend ] && { head -40 "$ROOT/out/logs/generic-packages.txt"; exit 0; }
# --usepkg=n: their ready-made packages are the generic ones. Toolchain first.
in_chroot "$BR" "emerge --oneshot --usepkg=n --keep-going --quiet-build=y --color=n ${generic[*]}" \
  > "$ROOT/out/logs/rebuild-generic.log" 2>&1
echo "exit=$?" >> "$ROOT/out/logs/rebuild-generic.log"
