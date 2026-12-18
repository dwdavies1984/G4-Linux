#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Software Update, end to end: a copy of the public image plays an installed
# G4 Linux one release behind, and a local web server plays GitHub's releases.
# It passes when:
#   1. g4-update checks update.json's signature, installs the release's package
#      settings, brings the machine up to the release and reapplies its settings;
#   2. a program taken off the machine comes back from the release, signed;
#   3. an update.json signed with another key is refused;
#   4. a package that is unsigned, or signed with another key, is refused.
# Runs in the forge VM, after a public image, its CD and a release:
#   bin/forge image --public && bin/forge iso && bin/forge run forge/release.sh VERSION
#   bin/forge run scripts/tests/update-e2e.sh VERSION
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "$ROOT/forge/lib.sh"
V="${1:?the release version}"
REL="$ROOT/out/release/$V"
T="$WORK/update-test"            # the stand-in PowerBook
SRV="$WORK/update-server"        # what GitHub would serve
TB="$BR/tmp/update-test-binhosts"
PORT=8099
BASE="http://127.0.0.1:$PORT/releases"
KEYHOME="$WORK/release-gnupg"
PKG=app-misc/tmux                # the program taken off and brought back
LOG="$ROOT/out/logs/update-e2e.log"
: > "$LOG"
pass=0; fail=0
ok()  { echo "PASS $*" | tee -a "$LOG"; pass=$((pass + 1)); }
bad() { echo "FAIL $*" | tee -a "$LOG"; fail=$((fail + 1)); }
run() { echo "---- $*" >> "$LOG"; in_chroot "$T" "$*" >> "$LOG" 2>&1; }
[ -f "$REL/update.json.sig" ] || { echo "no release in $REL: bin/forge run forge/release.sh $V" >&2; exit 2; }
[ "$(cat "$WORK/image-root/etc/g4linux-edition" 2>/dev/null)" = public ] || { echo "the image is not the public edition" >&2; exit 2; }
installed() { compgen -G "$T/var/db/pkg/$PKG-[0-9]*" >/dev/null; }

# ---- The server, laid out as GitHub's releases are ----
log "Serving release $V at $BASE"
rm -rf "$SRV"; mkdir -p "$SRV/releases/latest/download" "$SRV/releases/download/packages-$V" "$SRV/releases/download/v$V"
ln -s "$REL"/packages/* "$SRV/releases/download/packages-$V/"
# The index's header names GitHub as where its packages are (Portage's URI): here, this server.
rm -f "$SRV/releases/download/packages-$V/Packages"
sed "s|^URI: .*|URI: $BASE/download|" "$REL/packages/Packages" > "$SRV/releases/download/packages-$V/Packages"
ln -s "$REL/repos-$V.tar.xz" "$REL/repos-$V.tar.xz.sig" "$SRV/releases/download/v$V/"
# A package update's index points its unchanged packages at the releases before it, as
# GitHub keeps them: serve those too.
for d in "$ROOT"/out/release/*/; do
  n=$(basename "$d"); [ "$n" = "$V" ] && continue; [ -d "$d/packages" ] || continue
  mkdir -p "$SRV/releases/download/packages-$n" && ln -sf "$d"packages/* "$SRV/releases/download/packages-$n/"
done
python3 - "$SRV/releases/latest/download/update.json" "$V" "$BASE" <<'PY'
import json, sys
out, v, base = sys.argv[1:]
json.dump({"version": v, "binhost": f"{base}/download/packages-{v}",
           "repos": f"{base}/download/v{v}/repos-{v}.tar.xz", "notes": "A test release."}, open(out, "w"))
PY
GNUPGHOME="$KEYHOME" gpg --batch --yes --detach-sign --output "$SRV/releases/latest/download/update.json.sig" \
  "$SRV/releases/latest/download/update.json"
python3 -m http.server --bind 127.0.0.1 --directory "$SRV" "$PORT" > "$ROOT/out/logs/update-e2e-server.log" 2>&1 &
server=$!
cleanup() { kill "$server" 2>/dev/null; chroot_umount "$T"; sudo rm -rf "$TB" "$BR/tmp/other-gnupg"; }
trap cleanup EXIT
sleep 2

# ---- The machine: the public image, one release behind, without $PKG ----
log "Making the stand-in machine in $T"
sudo rsync -aHAX --delete "$WORK/image-root/" "$T/"
sudo sed -i 's/^VERSION_ID=.*/VERSION_ID="2026.11.0"/' "$T/etc/os-release"
chroot_mount "$T"
run "emerge --unmerge --quiet $PKG"
installed && bad "could not take $PKG off the machine"

# ---- 1 and 2: the update ----
log "Updating (emulated, so this takes a while)"
run "G4_UPDATE_BASE=$BASE g4-update --yes"; rc=$?
# (A package update, V.N, keeps its release's version: G4 Linux is still V.)
if [ $rc = 0 ] && grep -q "G4 Linux is now $(echo "$V" | cut -d. -f1-3)" "$LOG"; then ok "g4-update brought the machine to G4 Linux $V"; else bad "g4-update exited $rc (see $LOG)"; fi
installed && ok "$PKG came back from the release, signed" || bad "$PKG was not reinstalled"
grep -q '^verify-signature = true' "$T/etc/portage/binrepos.conf/g4linux.conf" && ok "the release's packages are fetched with signatures required" ||
  bad "binrepos.conf does not require signatures"

# ---- 3: an update.json signed with another key ----
other="$BR/tmp/other-gnupg"
sudo rm -rf "$other"; mkdir -p -m 700 "$other"; sudo chown "$(id -u)" "$other"
GNUPGHOME="$other" gpg --batch --pinentry-mode loopback --passphrase '' --quick-generate-key "Not G4 Linux" ed25519 sign never 2>/dev/null
cp "$SRV/releases/latest/download/update.json.sig" "$SRV/real.sig"
GNUPGHOME="$other" gpg --batch --yes --detach-sign --output "$SRV/releases/latest/download/update.json.sig" \
  "$SRV/releases/latest/download/update.json"
sudo sed -i 's/^VERSION_ID=.*/VERSION_ID="2026.11.0"/' "$T/etc/os-release"
run "G4_UPDATE_BASE=$BASE g4-update --check"; rc=$?
[ $rc = 3 ] && ok "an update.json signed with another key is refused" || bad "a wrongly signed update.json gave exit $rc, not 3"
mv "$SRV/real.sig" "$SRV/releases/latest/download/update.json.sig"

# ---- 4: packages unsigned, or signed with another key ----
pkgfile=$(ls "$BR"/var/cache/binpkgs/$PKG/*.gpkg.tar | sort -V | tail -n 1)
for kind in unsigned other-key; do
  sudo rm -rf "$TB/$kind"; sudo mkdir -p "$TB/$kind/$PKG"
  sudo cp "$pkgfile" "$TB/$kind/$PKG/"
  if [ "$kind" = other-key ]; then
    fpr=$(GNUPGHOME="$other" gpg --batch --with-colons --list-secret-keys | awk -F: '/^fpr/ { print $10; exit }')
    in_chroot "$BR" "mkdir -p /run/lock; FEATURES=binpkg-signing BINPKG_GPG_SIGNING_GPG_HOME=/tmp/other-gnupg \
      BINPKG_GPG_SIGNING_KEY=$fpr gpkg-sign /tmp/update-test-binhosts/$kind/$PKG/$(basename "$pkgfile")" >> "$LOG" 2>&1
  fi
  # (Into the index even so: it is the machine that must refuse it.)
  in_chroot "$BR" "PKGDIR=/tmp/update-test-binhosts/$kind FEATURES=binpkg-ignore-signature emaint binhost --fix" >> "$LOG" 2>&1
  ln -sfn "$TB/$kind" "$SRV/$kind"
  sudo tee "$T/etc/portage/binrepos.conf/g4linux.conf" >/dev/null <<CONF
[g4linux]
priority = 10
sync-uri = http://127.0.0.1:$PORT/$kind
verify-signature = true
CONF
  run "emerge --unmerge --quiet $PKG"
  sudo rm -rf "$T/var/cache/binpkgs/"* "$T/var/cache/binhost/"*; mark=$(wc -l < "$LOG")
  run "BINPKG_GPG_VERIFY_GPG_HOME=/etc/portage/g4linux-gnupg PORTAGE_TRUST_HELPER= FEATURES=binpkg-request-signature \
    emerge --oneshot --getbinpkgonly --ask=n --color=n $PKG"
  if installed; then bad "a package $kind was installed"
  elif tail -n +$((mark + 1)) "$LOG" | grep -q "not usable (verification failed)"; then ok "a package $kind is refused"
  else bad "a package $kind was never offered, so never refused (see $LOG)"; fi
done

log "Software Update: $pass passed, $fail failed (log: out/logs/update-e2e.log)"
[ "$fail" = 0 ]
