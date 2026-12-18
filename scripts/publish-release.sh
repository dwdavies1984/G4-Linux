#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Put a release made by forge/release.sh on GitHub (needs gh, signed in):
# its packages as a pre-release named packages-VERSION, then the release
# itself, vVERSION, which becomes "latest" for Software Update and the website.
#   scripts/publish-release.sh VERSION
#   scripts/publish-release.sh VERSION --hold    all of it, but vVERSION as a pre-release:
#        its CD and packages are there (a Mac installed from it finds its own packages),
#        while Software Update still offers the last release. Then, once it's been
#        tried on a real Mac:  scripts/publish-release.sh VERSION --go
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
V="${1:?a version}"; D="out/release/$V"; REPO="${G4_REPO:-dwdavies1984/G4-Linux}"

# A package update (forge/release.sh VERSION --update N): its packages as the pre-release
# packages-VERSION.N, then vVERSION's update.json replaced by its own, which points
# Software Update there. In that order, so no Mac reads of packages not yet uploaded.
if [ "${2:-}" = --update ]; then
  N="${3:?--update needs a number}"; D="out/release/$V.$N"; T="packages-$V.$N"
  [ -f "$D/update.json.sig" ] || { echo "no update in $D: bin/forge run forge/release.sh $V --update $N" >&2; exit 1; }
  # Its notes: release-notes/VERSION.N.md when written, else a line saying what it is.
  un="release-notes/$V.$N.md"
  if [ -f "$un" ]; then set -- --notes-file "$un"
  else set -- --notes "Updated packages for G4 Linux $V, signed with G4 Linux's release key: Software Update and g4 install them."; fi
  gh release view "$T" -R "$REPO" >/dev/null 2>&1 ||
    gh release create "$T" -R "$REPO" --prerelease --title "G4 Linux $V: update $N" "$@"
  (cd "$D/packages" && ls | xargs -n 40 gh release upload "$T" -R "$REPO" --clobber)
  gh release upload "$T" -R "$REPO" --clobber "$D/repos-$V.$N.tar.xz" "$D/repos-$V.$N.tar.xz.sig"
  gh release upload "v$V" -R "$REPO" --clobber "$D/update.json" "$D/update.json.sig"
  # Macs read update.json from whichever release is "latest": after Tasman, a 2026.12.5
  # hotfix's file (which lists every line) goes there too.
  latest=$(gh release view -R "$REPO" --json tagName -q .tagName 2>/dev/null || true)
  if [ -n "$latest" ] && [ "$latest" != "v$V" ]; then
    gh release upload "$latest" -R "$REPO" --clobber "$D/update.json" "$D/update.json.sig"
  fi
  echo "Published: https://github.com/$REPO/releases/tag/$T (Software Update now offers it)"
  exit 0
fi
# A held release, tried and good: it becomes "latest", and Software Update offers it.
if [ "${2:-}" = --go ]; then
  gh release edit "v$V" -R "$REPO" --prerelease=false --latest
  echo "Released: https://github.com/$REPO/releases/tag/v$V (Software Update now offers it)"
  exit 0
fi
hold=""; [ "${2:-}" = --hold ] && hold=1
[ -f "$D/update.json.sig" ] || { echo "no release in $D: bin/forge run forge/release.sh $V" >&2; exit 1; }
gh release view "packages-$V" -R "$REPO" >/dev/null 2>&1 ||
  gh release create "packages-$V" -R "$REPO" --prerelease --title "G4 Linux $V: packages" \
    --notes "Ready-built packages for Software Update (g4-update), signed with G4 Linux's release key. Not for downloading by hand: get the CD from the G4 Linux $V release."
(cd "$D/packages" && ls | xargs -n 40 gh release upload "packages-$V" -R "$REPO" --clobber)
notes="release-notes/$V.md"; [ -f "$notes" ] || notes=/dev/null
gh release create "v$V" -R "$REPO" --title "G4 Linux $V" --notes-file "$notes" \
  $([ -n "$hold" ] && echo --prerelease || echo --latest) \
  "$D/g4linux-$V.iso" "$D/SHA256SUMS" "$D/SHA256SUMS.sig" "$D/update.json" "$D/update.json.sig" \
  "$D/repos-$V.tar.xz" "$D/repos-$V.tar.xz.sig"
echo "Published: https://github.com/$REPO/releases/tag/v$V${hold:+ (held: a pre-release until --go)}"
