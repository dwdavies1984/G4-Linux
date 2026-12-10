#!/usr/bin/env bash
# Put a release made by forge/release.sh on GitHub (needs gh, signed in):
# its packages as a pre-release named packages-VERSION, then the release
# itself, vVERSION, which becomes "latest" for Software Update and the website.
#   scripts/publish-release.sh VERSION
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
V="${1:?a version}"; D="out/release/$V"; REPO="${G4_REPO:-dwdavies1984/G4-Linux}"
[ -f "$D/update.json.sig" ] || { echo "no release in $D: bin/forge run forge/release.sh $V" >&2; exit 1; }
gh release view "packages-$V" -R "$REPO" >/dev/null 2>&1 ||
  gh release create "packages-$V" -R "$REPO" --prerelease --title "G4 Linux $V: packages" \
    --notes "Ready-built packages for Software Update (velocity-update), signed with G4 Linux's release key. Not for downloading by hand: get the CD from the G4 Linux $V release."
(cd "$D/packages" && ls | xargs -n 40 gh release upload "packages-$V" -R "$REPO" --clobber)
notes="release-notes/$V.md"; [ -f "$notes" ] || notes=/dev/null
gh release create "v$V" -R "$REPO" --title "G4 Linux $V" --notes-file "$notes" --latest \
  "$D/g4linux-$V.iso" "$D/SHA256SUMS" "$D/SHA256SUMS.sig" "$D/update.json" "$D/update.json.sig" \
  "$D/repos-$V.tar.xz" "$D/repos-$V.tar.xz.sig"
echo "Published: https://github.com/$REPO/releases/tag/v$V"
