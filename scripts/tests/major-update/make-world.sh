#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The world scripts/tests/major-update-e2e.sh tests in, in the forge VM (~/work/major):
#
#   base/      a copy of a released system image (2026.12.5's, relabelled 27 below)
#   keys/      a throwaway TEST signing key: never G4 Linux's release key, so nothing made
#              here could ever be taken by a real Mac
#   forge28/   a copy of base where the fake "28"'s packages are built
#   srv/       a local mirror laid out as GitHub's releases are, on 127.0.0.1:8097 only:
#                releases/latest/download/update.json(.sig)   format 2: 2026.12.5, 27, 28
#                releases/download/packages-2026.12.5/         the real 2026.12.5 packages
#                releases/download/packages-2027/Packages      "27": the same, relabelled
#                releases/download/v2027/repos-2027.tar.xz     its package settings
#                releases/download/packages-2028/              "28": what changed
#                releases/download/v2028/repos-2028.tar.xz
#   t27-ready/ the "Tasman" stand-in: base as 27, with this tree's Software Update, a
#              person (kiwi) with files and settings, pointing at the mirror
#
# The fake 28, from today's tree, has what a year's release brings:
#   - a renamed set: g4linux/desktop is g4linux/minerale (profiles/updates "move")
#   - a program removed (x11-misc/picom, dropped from the set: depclean) and one replaced
#     (app-arch/xarchiver, blocked by the new set; retired from the list of wanted
#     programs by g4linux-major.conf, as the person had asked for it themselves)
#   - settings moved: a system migration (update.conf's AUTO_UPDATE) and a person's (the
#     Dock's size, and a new default magnification that leaves a choice alone)
#   - VERSION_ID 2028 ("G4 Linux 28 Central"), from a rebuilt g4linux/branding
#   - rebuilt binaries of core packages (bash, coreutils, Python, Portage, GTK, Mesa, X...),
#     so the installation really replaces the files the running system uses
#
#   bin/forge run scripts/tests/major-update/make-world.sh [--fresh] [--keep-standin]
#     --fresh          build the fake 28's packages again
#     --keep-standin   keep the 27 stand-in as it is (only the release and the mirror again)
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
. "$ROOT/forge/lib.sh"
W="$WORK/major"
FX="$ROOT/scripts/tests/major-update"
REL="${G4_MAJOR_RELEASE:-$ROOT/out/release/2026.12.5}"
OLD=$(basename "$REL")                       # 2026.12.5
PORT=8097
URL="http://127.0.0.1:$PORT/releases"
SRV="$W/srv/releases"
KEYS="$W/keys"
F="$W/forge28"
REBUILT="app-shells/bash sys-apps/coreutils dev-lang/python sys-apps/portage dev-libs/glib x11-libs/gtk+
         x11-libs/cairo x11-libs/pango media-libs/harfbuzz x11-base/xorg-server media-libs/mesa sys-apps/util-linux
         net-misc/curl g4linux/shell g4linux/files"
fresh=0 keep_standin=0
for a in "$@"; do case "$a" in --fresh) fresh=1 ;; --keep-standin) keep_standin=1 ;; esac; done
[ -d "$W/base/usr" ] || { echo "no $W/base: copy a system image there first (rsync -aHAX ~/work/image-root/ $W/base/)" >&2; exit 1; }
[ -f "$REL/packages/Packages" ] || { echo "no release in $REL" >&2; exit 1; }
cleanup() { chroot_umount "$F" 2>/dev/null || true; }
trap cleanup EXIT

# ---- 1. A throwaway test key ----
if [ ! -f "$KEYS/test.gpg" ]; then
  log "A test signing key (never a release key)"
  mkdir -p -m 700 "$KEYS/gnupg"
  GNUPGHOME="$KEYS/gnupg" gpg --batch --pinentry-mode loopback --passphrase '' \
    --quick-generate-key "G4 Linux TEST key (major-update tests, never a release)" ed25519 sign never
  GNUPGHOME="$KEYS/gnupg" gpg --batch --export > "$KEYS/test.gpg"
fi
FPR=$(GNUPGHOME="$KEYS/gnupg" gpg --batch --with-colons --list-secret-keys | awk -F: '/^fpr/ { print $10; exit }')
tsign() { GNUPGHOME="$KEYS/gnupg" gpg --batch --yes --local-user "$FPR" --detach-sign --output "$1.sig" "$1"; }

# ---- 2. The fake 28's package settings: 27's (the release's), changed ----
log "The fake 28's package settings"
rm -rf "$W/repos28" && mkdir -p "$W/repos28"
tar -xJf "$REL/repos-$OLD.tar.xz" -C "$W/repos28"
O="$W/repos28/g4linux"
desk=$(ls "$O"/g4linux/desktop/desktop-*.ebuild | sort -V | tail -n 1)
dv=$(basename "$desk" .ebuild); dv=${dv#desktop-}
mkdir -p "$O/g4linux/minerale"
sed -e 's/^DESCRIPTION=.*/DESCRIPTION="Minerale: G4 Linux'"'"'s desktop (the fake 28: the desktop set renamed)"/' \
    -e '/^\tx11-misc\/picom$/d' -e '/^\tapp-arch\/xarchiver$/d' \
    -e 's|^\tg4linux/system$|\tg4linux/system\n\t!app-arch/xarchiver|' "$desk" > "$O/g4linux/minerale/minerale-$((dv + 1)).ebuild"
grep -q '!app-arch/xarchiver' "$O/g4linux/minerale/minerale-$((dv + 1)).ebuild"
rm -rf "$O/g4linux/desktop"
# Every set that names the renamed one is rebuilt in the release, naming the new one (as a
# real year's release does: its packages are built from its own tree).
dependents=""
for e in $(grep -l 'g4linux/desktop' "$O"/g4linux/*/*.ebuild); do
  [ "$e" = "$(ls "$(dirname "$e")"/*.ebuild | sort -V | tail -n 1)" ] || continue
  sed 's|g4linux/desktop$|g4linux/minerale|' "$e" > "${e%.ebuild}-r28.ebuild"
  dependents="$dependents $(basename "$(dirname "$e")")/$(basename "${e%.ebuild}")-r28"
done
mkdir -p "$O/profiles/updates"
echo "move g4linux/desktop g4linux/minerale" > "$O/profiles/updates/4Q-2027"
mkdir -p "$O/metadata"
cp "$FX/g4linux-major.conf" "$O/metadata/g4linux-major.conf"
# The core packages 28 rebuilds (step 3), with no newer ebuild in sight: a release's tree
# holds exactly what its packages were built from, but this one is 2026.12.5's, where
# some have newer (or live) ebuilds, which would stop Portage taking the rebuilt binaries.
for cp in $REBUILT; do
  v=$(ls -d "$W"/base/var/db/pkg/$cp-[0-9]* 2>/dev/null | sort -V | tail -n 1)
  [ -n "$v" ] && echo ">${cp%/*}/$(basename "$v")" >> "$O/profiles/g4linux/powerbook-g4/package.mask"
done
# Branding: VERSION_ID 2028, and the test key in G4 Linux's keyring beside the real one.
br=$(ls "$O"/g4linux/branding/branding-*.ebuild | sort -V | tail -n 1)
bv=$(basename "$br" .ebuild)
python3 - "$br" "$O/g4linux/branding/$bv-r28.ebuild" <<'PY'
import sys
src, dst = sys.argv[1:]
prepare = """src_prepare() {
	default
	sed -i -e 's/^VERSION_ID=.*/VERSION_ID="2028"/' -e 's/^PRETTY_NAME=.*/PRETTY_NAME="G4 Linux 28 Central"/' system/os-release
	if grep -q '^VERSION=' system/os-release; then sed -i 's/^VERSION=.*/VERSION="28"/' system/os-release; else echo 'VERSION="28"' >> system/os-release; fi
	if grep -q '^VERSION_CODENAME=' system/os-release; then sed -i 's/^VERSION_CODENAME=.*/VERSION_CODENAME=central/' system/os-release; else echo VERSION_CODENAME=central >> system/os-release; fi
	cat "${FILESDIR}/test.gpg" >> system/g4linux-release.gpg || die
}

"""
s = open(src).read()
i = s.index("src_install() {")
open(dst, "w").write(s[:i] + prepare + s[i:])
PY
mkdir -p "$O/g4linux/branding/files" && cp "$KEYS/test.gpg" "$O/g4linux/branding/files/test.gpg"
# The installer: this tree's (Software Update as it is now), with the fake 28's migrations.
inst=$(ls "$O"/g4linux/installer/installer-*.ebuild | sort -V | tail -n 1)
iv=$(basename "$inst" .ebuild)
cp "$ROOT/overlay/g4linux/installer/installer-9.ebuild" "$O/g4linux/installer/$iv-r28.ebuild"

# ---- 3. Its packages, built in a copy of the system ----
if [ "$fresh" = 1 ] || [ ! -f "$W/fake28/Packages" ]; then
  log "Building the fake 28's packages in $F"
  sudo rsync -aHAX --delete "$W/base/" "$F/"
  chroot_mount "$F"
  sudo rm -rf "$F/var/db/repos/gentoo" "$F/var/db/repos/g4linux"
  sudo cp -a "$W/repos28/gentoo" "$W/repos28/g4linux" "$F/var/db/repos/"
  sudo mkdir -p "$F/var/cache/distfiles" "$F/var/cache/fake28"
  # The sources: the released branding's, and this tree's installer with the migrations.
  bpv=${bv#branding-}
  sudo cp "$WORK/distfiles/g4-branding-$bpv.tar.gz" "$F/var/cache/distfiles/"
  ipv=${iv#installer-}
  tmp=$(mktemp -d); cp -a "$ROOT/installer" "$tmp/installer"; rm -rf "$tmp/installer/__pycache__"
  cp -a "$FX/migrate.d" "$tmp/installer/migrate.d"
  tar -C "$tmp" -czf "$tmp/g4-installer-$ipv.tar.gz" installer
  sudo cp "$tmp/g4-installer-$ipv.tar.gz" "$F/var/cache/distfiles/"; rm -rf "$tmp"
  E="FEATURES='-sandbox -usersandbox -ipc-sandbox -network-sandbox -pid-sandbox buildpkg' PKGDIR=/var/cache/fake28 DISTDIR=/var/cache/distfiles"
  for e in g4linux/branding/$bv-r28 g4linux/installer/$iv-r28 g4linux/minerale/minerale-$((dv + 1)) \
           $(for d in $dependents; do echo "g4linux/${d%%/*}/${d#*/}"; done); do
    in_chroot "$F" "$E ebuild --force /var/db/repos/g4linux/$e.ebuild manifest >/dev/null && $E ebuild /var/db/repos/g4linux/$e.ebuild clean package" \
      > "$W/build-$(basename "$e").log" 2>&1 || { echo "building $e failed: $W/build-$(basename "$e").log" >&2; exit 1; }
  done
  # (The Manifests made for the fake packages go into the fake 28's settings too.)
  for d in branding installer; do sudo cp "$F/var/db/repos/g4linux/g4linux/$d/Manifest" "$O/g4linux/$d/Manifest"; done
  # Rebuilt binaries: core packages as a new year's release rebuilds them.
  log "Rebuilt core packages (quickpkg)"
  rebuilt=""
  for cp in $REBUILT; do
    for d in "$F"/var/db/pkg/$cp-[0-9]*; do [ -d "$d" ] && rebuilt="$rebuilt =${cp%/*}/$(basename "$d")"; done
  done
  in_chroot "$F" "PKGDIR=/var/cache/fake28 quickpkg --include-unmodified-config=y $rebuilt" > "$W/quickpkg.log" 2>&1 ||
    { echo "quickpkg failed: $W/quickpkg.log" >&2; exit 1; }
  # Signed with the test key, as release.sh signs with the release key.
  log "Signing them with the test key"
  sudo rm -rf "$F/tmp/test-gnupg"; sudo cp -a "$KEYS/gnupg" "$F/tmp/test-gnupg"
  sudo tee "$F/tmp/sign.py" >/dev/null <<'PY'
import os, sys
import portage
portage._internal_caller = True
from portage import gpkg
n = 0
for d, _, fs in os.walk(sys.argv[1]):
    for f in fs:
        if f.endswith(".gpkg.tar"):
            p = gpkg.gpkg(settings=portage.settings, gpkg_file=os.path.join(d, f))
            p._verify_binpkg()
            p.update_signature(keep_current_signature=False)
            n += 1
print(n, "signed")
PY
  in_chroot "$F" "export FEATURES=binpkg-signing BINPKG_GPG_SIGNING_GPG_HOME=/tmp/test-gnupg BINPKG_GPG_SIGNING_KEY=$FPR \
    BINPKG_GPG_SIGNING_BASE_COMMAND='/usr/bin/gpg --sign --armor [PORTAGE_CONFIG]'; python3 /tmp/sign.py /var/cache/fake28 &&
    PKGDIR=/var/cache/fake28 FEATURES=binpkg-ignore-signature emaint binhost --fix >/dev/null"
  sudo rm -rf "$W/fake28"; sudo cp -a "$F/var/cache/fake28" "$W/fake28"; sudo chown -R "$(id -u):$(id -g)" "$W/fake28"
  chroot_umount "$F"
fi

# ---- 4. The mirror ----
log "The mirror in $W/srv"
rm -rf "$W/srv"; mkdir -p "$SRV/latest/download" "$SRV/download/packages-$OLD" "$SRV/download/packages-2027" \
  "$SRV/download/v2027" "$SRV/download/packages-2028" "$SRV/download/v2028" "$SRV/download/v$OLD"
ln -s "$REL"/packages/*.gpkg.tar "$SRV/download/packages-$OLD/"
sed "s|^URI: .*|URI: $URL/download|" "$REL/packages/Packages" > "$SRV/download/packages-$OLD/Packages"
cp "$SRV/download/packages-$OLD/Packages" "$SRV/download/packages-2027/Packages"
ln -s "$REL/repos-$OLD.tar.xz" "$REL/repos-$OLD.tar.xz.sig" "$SRV/download/v$OLD/"
cp "$REL/repos-$OLD.tar.xz" "$SRV/download/v2027/repos-2027.tar.xz"; tsign "$SRV/download/v2027/repos-2027.tar.xz"
tar -C "$W/repos28" --exclude=.git -cf - gentoo g4linux | xz -T0 -1 > "$SRV/download/v2028/repos-2028.tar.xz"
tsign "$SRV/download/v2028/repos-2028.tar.xz"
# 28's index: 27's, less what 28 replaced or dropped, and 28's own packages.
python3 - "$SRV/download/packages-2027/Packages" "$W/fake28" "$SRV/download/packages-2028" "$URL/download" <<'PY'
import os, re, shutil, sys
old_index, fake, out, uri = sys.argv[1:]
def blocks(text):
    b = [x for x in text.strip("\n").split("\n\n") if x.strip()]
    return b[0], b[1:]
def fields(b):
    return dict(l.split(": ", 1) for l in b.splitlines() if ": " in l)
header, old = blocks(open(old_index).read())
_, new = blocks(open(os.path.join(fake, "Packages")).read())
dropped = ("g4linux/desktop-", "x11-misc/picom-", "app-arch/xarchiver-")
mine = {fields(b)["CPV"] for b in new}
entries = [b for b in old if fields(b)["CPV"] not in mine and not fields(b)["CPV"].startswith(dropped)]
for b in new:
    path = fields(b)["PATH"]
    flat = re.sub(r"[^A-Za-z0-9._-]", "_", path.replace("/", "--"))
    shutil.copy2(os.path.join(fake, path), os.path.join(out, flat))
    entries.append(re.sub(r"^PATH: .*$", f"PATH: packages-2028/{flat}", b, flags=re.M))
entries.sort(key=lambda b: fields(b)["CPV"])
header = re.sub(r"^PACKAGES: .*$", f"PACKAGES: {len(entries)}", header, flags=re.M)
header = re.sub(r"^URI: .*$", f"URI: {uri}", header, flags=re.M)
open(os.path.join(out, "Packages"), "w").write("\n\n".join([header] + entries) + "\n")
print(f"   28's index: {len(entries)} packages, {len(new)} of them new or rebuilt")
PY
# update.json: as release.sh would write 27's, then 28's (forge/update-meta.py), test-signed.
size() {   # (as release.sh: the system's packages only, not the add-ons)
  sudo python3 - "$1" "$W/base/var/db/pkg" <<'PY'
import os, sys
index, vdb = sys.argv[1:]
total = 0
for block in open(index).read().split("\n\n"):
    f = dict(l.split(": ", 1) for l in block.splitlines() if ": " in l)
    if f.get("CPV") and os.path.isdir(os.path.join(vdb, f["CPV"])):
        total += int(f.get("SIZE", 0) or 0)
print(total)
PY
}
inst=$(sudo sh -c "cat $W/base/var/db/pkg/*/*/SIZE" | awk '{ s += $1 } END { printf "%.0f", s }')
python3 - "$W/old.json" "$OLD" "$URL" <<'PY'
import json, sys
out, v, url = sys.argv[1:]
json.dump({"version": v, "revision": 0, "binhost": f"{url}/download/packages-{v}",
           "repos": f"{url}/download/v{v}/repos-{v}.tar.xz", "notes": f"G4 Linux {v}."}, open(out, "w"))
PY
python3 "$ROOT/forge/update-meta.py" "$W/u27.json" "$FX/policy.conf" "$W/old.json" 2027 0 "$URL/download/packages-2027" \
  "$URL/download/v2027/repos-2027.tar.xz" "Tasman (a test release)." "G4 Linux 27 Tasman" 27 \
  "$(size "$SRV/download/packages-2027/Packages")" "$inst"
python3 "$ROOT/forge/update-meta.py" "$SRV/latest/download/update.json" "$FX/policy.conf" "$W/u27.json" 2028 0 \
  "$URL/download/packages-2028" "$URL/download/v2028/repos-2028.tar.xz" "Central (a fake release, for the tests)." \
  "G4 Linux 28 Central" 28 "$(size "$SRV/download/packages-2028/Packages")" "$inst"
tsign "$SRV/latest/download/update.json"

# ---- 5. The Tasman stand-in, ready to copy for each test ----
T="$W/t27-ready"
if [ "$keep_standin" = 1 ] && [ -d "$T/usr" ]; then log "Ready: $W (the 27 stand-in kept as it was)"; exit 0; fi
log "The 27 stand-in, $W/t27-ready"
sudo rsync -aHAX --delete "$W/base/" "$T/"
for f in "$T/etc/os-release" "$T/usr/share/g4linux/system/os-release"; do
  sudo sed -i -e 's/^VERSION_ID=.*/VERSION_ID="2027"/' -e 's/^PRETTY_NAME=.*/PRETTY_NAME="G4 Linux 27 Tasman"/' "$f"
  sudo grep -q '^VERSION=' "$f" && sudo sed -i 's/^VERSION=.*/VERSION="27"/' "$f" || echo 'VERSION="27"' | sudo tee -a "$f" >/dev/null
done
# This tree's Software Update, as Tasman's installer package installs it.
sudo install -m 755 "$ROOT/installer/g4-update" "$T/usr/bin/g4-update"
sudo install -d "$T/usr/libexec/g4linux/migrate.d/user"
sudo install -m 755 "$ROOT/installer/g4-update-pick" "$ROOT/installer/g4-major" "$ROOT/installer/g4-migrate" "$T/usr/libexec/g4linux/"
sudo install -m 644 "$ROOT/installer/migrate-lib.sh" "$T/usr/libexec/g4linux/"
sudo install -m 755 "$ROOT/installer/g4-update-boot.initd" "$T/etc/init.d/g4-update-boot"
sudo install -m 755 "$ROOT/installer/45_g4linux_update" "$T/etc/grub.d/45_g4linux_update"
sudo ln -sfn /etc/init.d/g4-update-boot "$T/etc/runlevels/boot/g4-update-boot"
# 2026.12.5's own Software Update, kept to test what it makes of the new update.json.
sudo install -m 755 "$W/base/usr/bin/g4-update" "$T/usr/local/bin/g4-update-$OLD"
# The test key beside the release key, trusted as g4-setup trusts G4 Linux's.
sudo sh -c "cat '$KEYS/test.gpg' >> '$T/usr/share/g4linux/keys/g4linux-release.gpg'"
sudo cp "$KEYS/test.gpg" "$T/tmp/test.gpg"
sudo chroot "$T" /usr/bin/env -i QEMU_CPU=7447a PATH=/usr/bin:/usr/sbin sh -c "G=/etc/portage/g4linux-gnupg
  gpg --homedir \$G --batch --quiet --import /tmp/test.gpg && echo $FPR:6: | gpg --homedir \$G --batch --quiet --import-ownertrust &&
  gpg --homedir \$G --batch --quiet --check-trustdb; chmod go+r \$G/pubring.kbx \$G/trustdb.gpg; gpgconf --homedir \$G --kill all; rm -rf \$G/S.* /tmp/test.gpg"
# Software Update points at the mirror; the 27 packages are its binhost.
sudo mkdir -p "$T/etc/g4linux"
printf 'BASE=%s\nAUTO_UPDATE=yes\n' "$URL" | sudo tee "$T/etc/g4linux/update.conf" >/dev/null
printf '[g4linux]\npriority = 10\nsync-uri = %s/download/packages-2027\nverify-signature = true\n' "$URL" |
  sudo tee "$T/etc/portage/binrepos.conf/g4linux.conf" >/dev/null
# 27's builds a little older than the fake 28's rebuilt ones (quickpkg keeps a package's
# build time), as a year's release rebuilds them: --rebuilt-binaries then installs 28's.
sudo python3 - "$T" "$W/fake28/Packages" <<'PY'
import os, sys
root, index = sys.argv[1:]
n = 0
for block in open(index).read().split("\n\n"):
    f = dict(l.split(": ", 1) for l in block.splitlines() if ": " in l)
    cpv, built = f.get("CPV"), f.get("BUILD_TIME")
    p = os.path.join(root, "var/db/pkg", cpv or "-", "BUILD_TIME")
    if cpv and built and os.path.exists(p) and open(p).read().strip() == built:
        open(p, "w").write(str(int(built) - 86400) + "\n")
        n += 1
print(f"   {n} of 27's packages made a day older than 28's rebuilds")
PY
# The person asked for Xarchiver themselves (the App Store), which 28 replaces.
echo app-arch/xarchiver | sudo tee -a "$T/var/lib/portage/world" >/dev/null
# A person, kiwi, with files and settings.
sudo chroot "$T" /usr/bin/env -i QEMU_CPU=7447a PATH=/usr/bin:/usr/sbin sh -c \
  'id kiwi >/dev/null 2>&1 || useradd -m -u 1000 -G users,wheel -s /bin/bash kiwi'
H="$T/home/kiwi"
sudo mkdir -p "$H/Documents" "$H/Pictures" "$H/.config/g4linux" "$H/.cache/g4linux"
echo "Kia ora. A letter that must come through every update untouched." | sudo tee "$H/Documents/letter.txt" >/dev/null
sudo dd if=/dev/urandom of="$H/Pictures/aoraki.jpg" bs=1k count=300 status=none
printf '[Dock]\nSize=48\nMagnify=75\n' | sudo tee "$H/.config/g4linux/dock-size" >/dev/null
printf '[Check]\nstate=available\n' | sudo tee "$H/.cache/g4linux/software-update" >/dev/null
sudo chroot "$T" chown -R kiwi:kiwi /home/kiwi
log "Ready: $W (mirror: python3 -m http.server --bind 127.0.0.1 --directory $W/srv $PORT)"
