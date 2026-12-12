#!/usr/bin/env bash
# Make a G4 Linux release in out/release/VERSION, ready for GitHub: the public
# CD and its checksums, every package in the public image ready-built and
# signed (Software Update installs only these), the package settings they
# were built with, and update.json, which tells Software Update where they are.
# Everything is signed with G4 Linux's release key (forge/release-key.sh).
# Runs in the forge VM, after a public image and its CD:
#   bin/forge image --public && bin/forge iso
#   bin/forge run forge/release.sh VERSION
# Then, on the Mac: scripts/publish-release.sh VERSION
#
# Package updates between CDs (no CD; only what changed since the last):
#   bin/forge image --public
#   bin/forge run forge/release.sh VERSION --update N      (N = 1, 2, ...)
#   scripts/publish-release.sh VERSION --update N
# Each update is its own GitHub release, packages-VERSION.N, with the packages that
# changed and an index of them all: the index's header gives GitHub's download address
# (Portage's URI) and each package's PATH names the release it is in, so unchanged
# packages are fetched from where they already are.
# Read whole before it runs, so that editing it during a long build is safe.
{
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
VERSION="${1:?a version, such as 2026.12.0}"
UPDATE=""
[ "${2:-}" = --update ] && UPDATE="${3:?--update needs a number: 1 for the first}"
REPO="${G4_REPO:-dwdavies1984/G4-Linux}"
BASE="${G4_RELEASE_BASE:-https://github.com/$REPO/releases/download}"
TAG="packages-$VERSION${UPDATE:+.$UPDATE}"
PREV=""
[ -n "$UPDATE" ] && PREV="packages-$VERSION$( [ "$UPDATE" -gt 1 ] && echo ".$((UPDATE - 1))")"
IMG="$WORK/image-root"
OUT="$ROOT/out/release/$VERSION${UPDATE:+.$UPDATE}"
KEYHOME="$WORK/release-gnupg"
ISO="$ROOT/out/g4linux-public.iso"

[ "$(cat "$IMG/etc/g4linux-edition" 2>/dev/null)" = public ] ||
  { echo "the image is not the public edition: bin/forge image --public" >&2; exit 1; }
if [ -z "$UPDATE" ]; then
  [ -f "$ISO" ] && [ "$ISO" -nt "$IMG/etc/g4linux-edition" ] || { echo "make its CD first: bin/forge iso" >&2; exit 1; }
fi
[ -d "$KEYHOME" ] || { echo "no release key: bin/forge run forge/release-key.sh" >&2; exit 1; }
have="$(. "$IMG/etc/os-release"; echo "$VERSION_ID")"
[ "$have" = "$VERSION" ] || { echo "the image is G4 Linux $have, not $VERSION: set VERSION_ID in branding/system/os-release" >&2; exit 1; }
fpr="$(GNUPGHOME="$KEYHOME" gpg --batch --with-colons --list-secret-keys | awk -F: '/^fpr/ {print $10; exit}')"
sign() { GNUPGHOME="$KEYHOME" gpg --batch --yes --local-user "$fpr" --detach-sign --output "$1.sig" "$1"; }
rm -rf "$OUT"; mkdir -p "$OUT/packages"

# ---- 1. The packages: those the public image has, as it has them ----
# Some came ready-made in Gentoo's base system and were never built here
# (accounts, virtual packages, GCC): pack those from the installed files,
# with the configuration files as their packages installed them.
missing=$(python3 - "$BR/var/cache/binpkgs" "$IMG/var/db/pkg" <<'PY'
import os, sys
pkgdir, vdb = sys.argv[1:]
# A ready-built package counts only if it is this very build: the same version may
# have been built before, without a fix.
have, cpv, built = set(), "", ""
for line in list(open(os.path.join(pkgdir, "Packages"))) + ["\n"]:
    key, _, value = line.strip().partition(": ")
    if key == "CPV": cpv = value
    elif key == "BUILD_TIME": built = value
    elif not line.strip():
        have.add((cpv, built)); cpv = built = ""
def time_of(path):
    return open(path).read().strip() if os.path.exists(path) else ""
for cat in sorted(os.listdir(vdb)):
    for pf in sorted(os.listdir(os.path.join(vdb, cat))):
        if (f"{cat}/{pf}", time_of(os.path.join(vdb, cat, pf, "BUILD_TIME"))) not in have and not (cat == "g4linux" and pf.startswith("personal-")) \
           and not pf.startswith("b43-firmware-"):
            print(f"={cat}/{pf}")
PY
)
if [ -n "$missing" ]; then
  log "Packing $(echo $missing | wc -w) packages from their installed files"
  in_chroot "$BR" "quickpkg --include-unmodified-config=y $(echo $missing) >/dev/null && emaint binhost --fix >/dev/null" ||
    { echo "quickpkg failed" >&2; exit 1; }
fi
log "Collecting the public image's packages"
stage="$BR/tmp/release-$VERSION"
sudo rm -rf "$stage"; sudo mkdir -p "$stage"
sudo python3 - "$BR/var/cache/binpkgs" "$IMG/var/db/pkg" "$stage" <<'PY'
import os, shutil, sys
pkgdir, vdb, stage = sys.argv[1:]
# Portage's index: one block per package, the header block first.
blocks, cur = [], {}
for line in open(os.path.join(pkgdir, "Packages")):
    line = line.rstrip("\n")
    if not line:
        if cur: blocks.append(cur)
        cur = {}
        continue
    k, _, v = line.partition(": ")
    cur[k] = v
if cur: blocks.append(cur)
by_cpv = {}
for b in blocks[1:]:
    by_cpv.setdefault(b.get("CPV"), []).append(b)
missing, taken = [], 0
never = {"g4linux/personal", "sys-firmware/b43-firmware"}     # not ours to give away
for cat in sorted(os.listdir(vdb)):
    for pf in sorted(os.listdir(os.path.join(vdb, cat))):
        cpv = f"{cat}/{pf}"
        if cat.startswith("virtual") and False: continue
        cp = cpv.rsplit("-", 2 if pf.split("-")[-1].startswith("r") else 1)[0]
        if any(cpv.startswith(n + "-") for n in never):
            continue
        built = open(os.path.join(vdb, cat, pf, "BUILD_TIME")).read().strip() if os.path.exists(os.path.join(vdb, cat, pf, "BUILD_TIME")) else ""
        cands = [b for b in by_cpv.get(cpv, []) if "bindist" not in b.get("RESTRICT", "")]
        exact = [b for b in cands if b.get("BUILD_TIME", "") == built]
        if not exact:
            missing.append(cpv); continue
        b = max(exact, key=lambda b: int(b.get("BUILD_ID", "0")))
        src = os.path.join(pkgdir, b["PATH"])
        dst = os.path.join(stage, b["PATH"])
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(src, dst)
        open(os.path.join(stage, "CHOSEN"), "a").write(f"{cpv}\t{built}\t{b['PATH']}\n")
        taken += 1
print(f"   {taken} packages; {len(missing)} without a ready-built package")
if missing:
    open(os.path.join(stage, "MISSING"), "w").write("\n".join(missing) + "\n")
PY
[ ! -s "$stage/MISSING" ] || { echo "these have no ready-built package (rebuild them with --buildpkg):" >&2; sudo cat "$stage/MISSING" >&2; exit 1; }

# An update: the packages the last release has, as built, stay where they are.
if [ -n "$UPDATE" ]; then
  log "Comparing with $PREV"
  curl -fsSL --retry 2 -o "$OUT/previous-Packages" "$BASE/$PREV/Packages" || { echo "could not fetch $PREV's index" >&2; exit 1; }
  sudo python3 - "$OUT/previous-Packages" "$stage" <<'PY'
import os, sys
prev, stage = sys.argv[1:]
had = set()
for block in open(prev).read().split("\n\n"):
    f = dict(l.split(": ", 1) for l in block.splitlines() if ": " in l)
    if "CPV" in f:
        had.add((f["CPV"], f.get("BUILD_TIME", "")))
kept, same = [], []
for line in open(os.path.join(stage, "CHOSEN")):
    cpv, built, path = line.rstrip("\n").split("\t")
    if (cpv, built) in had:
        os.remove(os.path.join(stage, path)); same.append(cpv)
    else:
        kept.append(cpv)
open(os.path.join(stage, "SAME"), "w").write("\n".join(same) + "\n")
print(f"   {len(kept)} new or rebuilt, {len(same)} as they were")
if not kept:
    sys.exit("nothing has changed since the last release")
PY
fi

# ---- 2. Signed, indexed, and flattened (GitHub's release files have no folders) ----
log "Signing them"
sudo cp -a "$KEYHOME" "$BR/tmp/release-gnupg"
trap 'sudo rm -rf "$BR/tmp/release-gnupg" "$BR/tmp/release-sign.py"' EXIT
# (gpkg-sign signs the first package it is given and passes over the others without a
# word. This does what it does, for them all.)
sudo tee "$BR/tmp/release-sign.py" >/dev/null <<'PY'
import multiprocessing, os, sys
import portage
portage._internal_caller = True
from portage import gpkg
def sign(path):
    package = gpkg.gpkg(settings=portage.settings, gpkg_file=path)
    package._verify_binpkg()
    package.update_signature(keep_current_signature=False)
    return 1
if __name__ == "__main__":
    files = sorted(os.path.join(d, f) for d, _, fs in os.walk(sys.argv[1]) for f in fs if f.endswith(".gpkg.tar"))
    with multiprocessing.get_context("fork").Pool(int(sys.argv[2])) as pool:
        print(f"   {sum(pool.imap_unordered(sign, files))} signed")
PY
in_chroot "$BR" "export FEATURES=binpkg-signing BINPKG_GPG_SIGNING_GPG_HOME=/tmp/release-gnupg BINPKG_GPG_SIGNING_KEY=$fpr \
  BINPKG_GPG_SIGNING_BASE_COMMAND='/usr/bin/gpg --sign --armor [PORTAGE_CONFIG]'; python3 /tmp/release-sign.py /tmp/release-$VERSION $(nproc)"
sudo rm -rf "$BR/tmp/release-gnupg" "$BR/tmp/release-sign.py"; trap - EXIT
# The index. (The build root has no reason to know the release key, and would leave out
# each package it cannot check: what is signed is checked below, and by the update test.)
in_chroot "$BR" "PKGDIR=/tmp/release-$VERSION FEATURES=binpkg-ignore-signature emaint binhost --fix >/dev/null"
sudo python3 - "$stage" "$OUT/packages" "$TAG" "$BASE" "$PREV" "$OUT/previous-Packages" <<'PY'
import os, re, shutil, sys, tarfile
stage, out, tag, base, prev, prev_index = sys.argv[1:]
lines = open(os.path.join(stage, "Packages")).read().split("\n")
files = [os.path.join(d, f) for d, _, fs in os.walk(stage) for f in fs if f.endswith(".gpkg.tar")]
unsigned = [f for f in files if not any(n.endswith(".sig") for n in tarfile.open(f).getnames())]
listed = sum(line.startswith("PATH: ") for line in lines)
if unsigned or listed != len(files):
    sys.exit(f"of {len(files)} packages, {len(unsigned)} are not signed and {listed} are in the index")
print(f"   all {len(files)} packages are signed and in the index")
for i, line in enumerate(lines):
    if line.startswith("PATH: "):
        path = line[6:]
        flat = re.sub(r"[^A-Za-z0-9._-]", "_", path.replace("/", "--"))
        shutil.move(os.path.join(stage, path), os.path.join(out, flat))
        lines[i] = f"PATH: {tag}/{flat}"
blocks = "\n".join(lines).strip("\n").split("\n\n")
header, entries = blocks[0], blocks[1:]
if prev:
    # The packages that haven't changed, from the last release's index: their PATH
    # names the release they are in (2026.12.0's index predates that, and names none).
    old = open(prev_index).read().strip("\n").split("\n\n")
    old_header = dict(l.split(": ", 1) for l in old[0].splitlines() if ": " in l)
    same = set(open(os.path.join(stage, "SAME")).read().split())
    for block in old[1:]:
        f = dict(l.split(": ", 1) for l in block.splitlines() if ": " in l)
        if f.get("CPV") not in same:
            continue
        if "URI" not in old_header:
            block = re.sub(r"^PATH: ", f"PATH: {prev}/", block, flags=re.M)
        entries.append(block)
    entries.sort(key=lambda b: re.search(r"^CPV: (.*)$", b, re.M).group(1))
header = re.sub(r"^PACKAGES: .*$", f"PACKAGES: {len(entries)}", header, flags=re.M)
header = re.sub(r"^URI: .*\n?", "", header, flags=re.M).rstrip("\n") + f"\nURI: {base}"
open(os.path.join(out, "Packages"), "w").write("\n\n".join([header] + entries) + "\n")
print(f"   the index lists {len(entries)} packages")
PY
sudo rm -rf "$stage"; sudo chown -R "$(id -u):$(id -g)" "$OUT"
n=$(ls "$OUT/packages" | wc -l)
[ "$n" -le 1000 ] || { echo "$n files: more than one GitHub release can hold (1000)" >&2; exit 1; }

# ---- 3. The package settings they were built with ----
log "Packing the package settings"
REPOS="repos-$VERSION${UPDATE:+.$UPDATE}.tar.xz"
sudo tar -C "$BR/var/db/repos" --exclude=.git --exclude=distfiles -cf - gentoo g4linux | xz -T0 -6 > "$OUT/$REPOS"
sign "$OUT/$REPOS"

# ---- 4. What Software Update reads ----
notes="$ROOT/release-notes/$VERSION.md"
[ -n "$UPDATE" ] && notes="$ROOT/release-notes/$VERSION.$UPDATE.md"
python3 - "$OUT/update.json" "$VERSION" "$BASE" "$notes" "$TAG" "$REPOS" "${UPDATE:-0}" <<'PY'
import json, os, sys
out, version, base, notes, tag, repos, revision = sys.argv[1:]
text = open(notes).read().strip().split("\n\n")[0] if os.path.exists(notes) else ""
where = tag if revision != "0" else f"v{version}"
json.dump({"version": version, "revision": int(revision), "binhost": f"{base}/{tag}",
           "repos": f"{base}/{where}/{repos}", "notes": text}, open(out, "w"), indent=1)
PY
sign "$OUT/update.json"
if [ -n "$UPDATE" ]; then
  log "Update $VERSION.$UPDATE is ready in out/release/$VERSION.$UPDATE ($n package files). Next, on the Mac: scripts/publish-release.sh $VERSION --update $UPDATE"
  exit
fi

# ---- 5. The CD ----
log "The CD"
cp "$ISO" "$OUT/g4linux-$VERSION.iso"
(cd "$OUT" && sha256sum "g4linux-$VERSION.iso" "repos-$VERSION.tar.xz" > SHA256SUMS)
sign "$OUT/SHA256SUMS"
log "Release $VERSION is ready in out/release/$VERSION ($n package files). Next, on the Mac: scripts/publish-release.sh $VERSION"
exit
}
