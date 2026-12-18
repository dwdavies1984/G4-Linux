#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Make G4 Linux's release signing key, once. Its secret half stays in the
# forge VM ($WORK/release-gnupg: back it up, every future release needs it);
# its public half goes in the source tree (branding/system/g4linux-release.*),
# so every image trusts it, and only it, for Software Update.
#   bin/forge run forge/release-key.sh
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
export GNUPGHOME="$WORK/release-gnupg"
NAME="G4 Linux releases (https://github.com/dwdavies1984/G4-Linux)"
mkdir -p -m 700 "$GNUPGHOME"
if ! gpg --batch --list-secret-keys "$NAME" >/dev/null 2>&1; then
  log "Making the release key"
  gpg --batch --pinentry-mode loopback --passphrase '' --quick-generate-key "$NAME" ed25519 sign never
fi
gpg --batch --armor --export "$NAME" > "$ROOT/branding/system/g4linux-release.asc"
gpg --batch --export "$NAME" > "$ROOT/branding/system/g4linux-release.gpg"
gpg --batch --fingerprint "$NAME" | sed -n '2p' | tr -s ' ' | sed 's/^ //'
