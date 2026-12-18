#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build G4 Linux's packages in the PowerPC build root, in stages, so the core
# desktop is ready first. Compiling goes over distcc to the native
# cross-compiler; finished packages land in $WORK/binpkgs. Runs inside the
# forge VM:
#
#   bin/forge build                  every stage: desktop apps media web finish
#   bin/forge build apps web         just those stages
#
# The finish stage rebuilds whatever still links to a library an upgrade
# replaced (OpenSSL 3 -> 4, for one), from source rather than from a package
# built against the old library, and builds the static busybox that the boot
# CD's start-up program is made from.
#
# Each stage logs to out/logs/build-STAGE.log; a package that fails is
# skipped (with whatever needs it) and the rest carries on.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"

stages=("$@")
[ ${#stages[@]} -gt 0 ] || stages=(desktop apps media web finish)

"$ROOT/forge/overlay.sh"     # fresh tarballs and Manifests for our own packages
"$ROOT/forge/buildroot.sh"   # the build root's settings, mounts and distcc, refreshed

for stage in "${stages[@]}"; do
  case "$stage" in
    desktop) targets="@world g4linux/system g4linux/desktop" ;;
    apps)    targets="g4linux/apps" ;;
    media)   targets="g4linux/media" ;;
    web)     targets="g4linux/web" ;;
    finish)  targets="finish" ;;
    *) echo "unknown stage: $stage" >&2; exit 2 ;;
  esac
  logf="$ROOT/out/logs/build-$stage.log"
  log "Stage $stage: $targets (log: out/logs/build-$stage.log)"
  start=$(date +%s)
  if [ "$stage" = finish ]; then
    "$ROOT/forge/buildroot.sh" --run \
      "emerge --keep-going --usepkg=n --quiet-build=y --color=n @preserved-rebuild && emerge --oneshot --update --quiet-build=y --color=n sys-apps/busybox" > "$logf" 2>&1
  else
    "$ROOT/forge/buildroot.sh" --run \
      "emerge --update --deep --newuse --keep-going --quiet-build=y --color=n $targets" > "$logf" 2>&1
  fi
  rc=$?
  echo "exit=$rc after $(( ($(date +%s) - start) / 60 )) minutes" >> "$logf"
  log "Stage $stage finished: exit $rc"
done
