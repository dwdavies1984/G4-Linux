#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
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
# (An "if": under set -e, update 1's false test would end the script without a word.)
if [ -n "$UPDATE" ]; then
  PREV="packages-$VERSION"
  if [ "$UPDATE" -gt 1 ]; then PREV="$PREV.$((UPDATE - 1))"; fi
fi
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
pretty="$(. "$IMG/etc/os-release"; echo "$PRETTY_NAME")"
# As people see it: 27 for VERSION_ID 2027 ("G4 Linux 27 Tasman"); 2026.12.x as it was.
shown="$(. "$IMG/etc/os-release"; echo "${VERSION:-$VERSION_ID}")"
case "$pretty" in
  "G4 Linux $VERSION"|"G4 Linux $shown"|"G4 Linux $shown "*) ;;
  *) echo "PRETTY_NAME is \"$pretty\", not \"G4 Linux $shown ...\": set it in branding/system/os-release" >&2; exit 1 ;;
esac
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
sudo python3 - "$BR/var/cache/binpkgs" "$IMG/var/db/pkg" "$stage" "$ROOT/shell/store.conf" <<'PY'
import os, re, shutil, sys
pkgdir, vdb, stage, storeconf = sys.argv[1:5]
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
# The App Store's add-ons: every package in its catalogue (shell/store.conf) that isn't
# on the CD, and everything each needs that the CD doesn't have, as installed in the
# build root (where build-addons.sh built them). Without their libraries an add-on
# would not install. (Radio's stream plugin too: the disc's GStreamer has no HTTP source.)
VER = re.compile(r"-[0-9][0-9.]*[a-z]?(_(alpha|beta|pre|rc|p)[0-9]*)*(-r[0-9]+)?\*?$")
def cp_of(cat, pf):
    return f"{cat}/{VER.sub('', pf)}"
def installed(d):
    m = {}
    for cat in os.listdir(d):
        if not os.path.isdir(os.path.join(d, cat)): continue
        for pf in os.listdir(os.path.join(d, cat)):
            m.setdefault(cp_of(cat, pf), []).append(f"{cat}/{pf}")
    return m
brvdb = os.path.join(pkgdir[: -len("/var/cache/binpkgs")], "var/db/pkg")
on_disc, in_br = installed(vdb), installed(brvdb)
def atom_cp(tok):
    had_op = bool(re.match(r"^[<>=~]", tok))
    a = re.sub(r"^[<>=~]+", "", tok)
    a = re.sub(r"\[.*\]$", "", a).split(":")[0]
    return VER.sub("", a) if had_op else a
def dep_cps(text):
    """The packages a dependency string asks for (any USE condition's too). Of an
    either-of group, the first already there (built or on the CD), else the first."""
    toks = text.split()
    def group(i):           # toks[i] is "(": the members up to its ")", and where it ends
        members, i = [], i + 1
        while i < len(toks) and toks[i] != ")":
            if toks[i] == "(":
                sub, i = group(i); members.append(sub)
            elif toks[i] == "||":
                sub, i = group(i + 1); members.append(("any", sub))
            else:
                members.append(toks[i]); i += 1
        return members, i + 1
    def walk(items, out):
        for it in items:
            if isinstance(it, tuple):           # || ( ... ): one of them
                alts = []
                for alt in it[1]:
                    got = set(); walk([alt] if not isinstance(alt, list) else alt, got); alts.append(got)
                pick = next((a for a in alts if a and all(c in in_br or c in on_disc for c in a)), alts[0] if alts else set())
                out |= pick
            elif isinstance(it, list):
                walk(it, out)
            elif not (it.endswith("?") or it.startswith("!")):
                cp = atom_cp(it)
                if "/" in cp: out.add(cp)
    out, i, top = set(), 0, []
    while i < len(toks):
        if toks[i] == "(":
            sub, i = group(i); top.append(sub)
        elif toks[i] == "||":
            sub, i = group(i + 1); top.append(("any", sub))
        else:
            top.append(toks[i]); i += 1
    walk(top, out)
    return out
def needs(cpv):
    out = set()
    for f in ("RDEPEND", "PDEPEND"):
        path = os.path.join(brvdb, cpv, f)
        if os.path.exists(path): out |= dep_cps(open(path).read())
    return out
def take(cpv, why):
    global taken
    built = open(os.path.join(brvdb, cpv, "BUILD_TIME")).read().strip() if os.path.exists(os.path.join(brvdb, cpv, "BUILD_TIME")) else ""
    cands = [b for b in by_cpv.get(cpv, []) if "bindist" not in b.get("RESTRICT", "")]
    exact = [b for b in cands if b.get("BUILD_TIME", "") == built] or cands
    if not exact:
        print(f"   NOTE: no ready-built {cpv} ({why}): the App Store can't install what needs it")
        return False
    b = max(exact, key=lambda b: (int(b.get("BUILD_TIME", "0") or 0), int(b.get("BUILD_ID", "0") or 0)))
    dst = os.path.join(stage, b["PATH"])
    if os.path.exists(dst): return True
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(os.path.join(pkgdir, b["PATH"]), dst)
    open(os.path.join(stage, "CHOSEN"), "a").write(f"{b['CPV']}\t{b.get('BUILD_TIME', '')}\t{b['PATH']}\n")
    taken += 1
    return True
addons = ["media-plugins/gst-plugins-soup"] + [l.split("=", 1)[1].strip() for l in open(storeconf) if l.startswith("package=")]
seen, extra = set(), 0
queue = [(cp, cp) for cp in addons if cp not in on_disc]
while queue:
    cp, why = queue.pop(0)
    if cp in seen or cp in on_disc: continue
    seen.add(cp)
    if cp not in in_br:
        # Not installed in the build root (as G4 Linux's own add-ons may not be): its
        # newest ready-built package, and what its index entry says it needs.
        cands = [b for cpv, bs in by_cpv.items() if cpv and cpv.startswith(cp + "-") and cpv[len(cp) + 1:][:1].isdigit() for b in bs]
        if not cands:
            print(f"   NOTE: no ready-built {cp} ({why}): the App Store can't install it")
            continue
        b = max(cands, key=lambda b: (int(b.get("BUILD_TIME", "0") or 0), int(b.get("BUILD_ID", "0") or 0)))
        dst = os.path.join(stage, b["PATH"])
        if not os.path.exists(dst):
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(os.path.join(pkgdir, b["PATH"]), dst)
            open(os.path.join(stage, "CHOSEN"), "a").write(f"{b['CPV']}\t{b.get('BUILD_TIME', '')}\t{b['PATH']}\n")
            taken += 1
            if cp not in addons: extra += 1
        queue += [(d, why) for d in dep_cps(b.get("RDEPEND", "") + " " + b.get("PDEPEND", "")) if d not in seen and d not in on_disc]
        continue
    for cpv in in_br[cp]:
        if take(cpv, why):
            if cp not in addons: extra += 1
            queue += [(d, why) for d in needs(cpv) if d not in seen and d not in on_disc]
print(f"   App Store add-ons: {len([a for a in addons if a not in on_disc])}, with {extra} packages they need that the CD hasn't")
print(f"   {taken} packages; {len(missing)} without a ready-built package")
if missing:
    open(os.path.join(stage, "MISSING"), "w").write("\n".join(missing) + "\n")
PY
[ ! -s "$stage/MISSING" ] || { echo "these have no ready-built package (rebuild them with --buildpkg):" >&2; sudo cat "$stage/MISSING" >&2; exit 1; }

# An update: the packages the last release has, as built, stay where they are.
if [ -n "$UPDATE" ]; then
  log "Comparing with $PREV"
  curl -fsSL --retry 2 -o "$OUT/previous-Packages" "$BASE/$PREV/Packages" || { echo "could not fetch $PREV's index" >&2; exit 1; }
  sudo python3 "$ROOT/forge/release-index.py" same "$OUT/previous-Packages" "$stage" || exit 1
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
sudo python3 - "$stage" <<'PY'
import os, sys, tarfile
stage = sys.argv[1]
lines = open(os.path.join(stage, "Packages")).read().split("\n")
files = [os.path.join(d, f) for d, _, fs in os.walk(stage) for f in fs if f.endswith(".gpkg.tar")]
unsigned = [f for f in files if not any(n.endswith(".sig") for n in tarfile.open(f).getnames())]
listed = sum(line.startswith("PATH: ") for line in lines)
if unsigned or listed != len(files):
    sys.exit(f"of {len(files)} packages, {len(unsigned)} are not signed and {listed} are in the index")
print(f"   all {len(files)} packages are signed and in the index")
PY
sudo python3 "$ROOT/forge/release-index.py" write "$stage" "$OUT/packages" "$TAG" "$BASE" ${PREV:+"$PREV" "$OUT/previous-Packages"}
sudo rm -rf "$stage"; sudo chown -R "$(id -u):$(id -g)" "$OUT"
n=$(ls "$OUT/packages" | wc -l)
[ "$n" -le 1000 ] || { echo "$n files: more than one GitHub release can hold (1000)" >&2; exit 1; }

# ---- 3. The package settings they were built with ----
log "Packing the package settings"
REPOS="repos-$VERSION${UPDATE:+.$UPDATE}.tar.xz"
# (Not the forge's scratch folders in G4 Linux's repository: overlay/.shchk and the like.)
sudo tar -C "$BR/var/db/repos" --exclude=.git --exclude=distfiles --exclude='g4linux/.*' -cf - gentoo g4linux | xz -T0 -6 > "$OUT/$REPOS"
sign "$OUT/$REPOS"

# ---- 4. What Software Update reads ----
notes="$ROOT/release-notes/$VERSION.md"
[ -n "$UPDATE" ] && notes="$ROOT/release-notes/$VERSION.$UPDATE.md"
text="$(python3 -c 'import os, sys; p = sys.argv[1]; print(open(p).read().strip().split("\n\n")[0] if os.path.exists(p) else "")' "$notes")"
where="v$VERSION"; [ -n "$UPDATE" ] && where="$TAG"
# Each line's newest release (forge/update-meta.py, forge/update-policy.conf): this one, and
# the others' from the update.json published now. Its top stays the 2026.12 line's, the
# only part Software Update as 2026.12.x reads, so those Macs are never offered another
# year's release in place; 27 onward read which versions may come to each ("from").
previous="$OUT/published-update.json"
if [ -n "${G4_PUBLISHED_UPDATE_JSON:-}" ]; then cp "$G4_PUBLISHED_UPDATE_JSON" "$previous"
else curl -fsSL --retry 2 -o "$previous" "${BASE%/download}/latest/download/update.json" ||
  { echo "could not fetch the update.json published now (${BASE%/download}/latest/download/update.json)" >&2; exit 1; }
fi
# The space a Mac needs: the system's packages (the download; not the App Store's add-ons,
# which only the Macs that have them fetch), and the system installed (vdb SIZEs).
download=$(python3 - "$OUT/packages/Packages" "$IMG/var/db/pkg" <<'PY'
import os, sys
index, vdb = sys.argv[1:]
total = 0
for block in open(index).read().split("\n\n"):
    f = dict(l.split(": ", 1) for l in block.splitlines() if ": " in l)
    if f.get("CPV") and os.path.isdir(os.path.join(vdb, f["CPV"])):
        total += int(f.get("SIZE", 0) or 0)
print(total)
PY
)
installed=$(cat "$IMG"/var/db/pkg/*/*/SIZE 2>/dev/null | awk '{ s += $1 } END { printf "%.0f", s }')
python3 "$ROOT/forge/update-meta.py" "$OUT/update.json" "$ROOT/forge/update-policy.conf" "$previous" \
  "$VERSION" "${UPDATE:-0}" "$BASE/$TAG" "$BASE/$where/$REPOS" "$text" "$pretty" "$shown" "$download" "$installed" ||
  { echo "update.json was not written (see above)" >&2; exit 1; }
sign "$OUT/update.json"

# What this release ships that is rotting in Gentoo, for us (not published): masked for
# removal, no ppc keyword, or no maintainer and open bugs. Copy it to docs/park/rot-watch.md.
log "Rot watch (out/release/${VERSION}${UPDATE:+.$UPDATE}/rot-watch.md)"
"$ROOT/scripts/rot-watch.sh" > "$OUT/rot-watch.md" 2> /dev/null ||
  echo "   the rot watch didn't finish (not fatal): run scripts/rot-watch.sh by hand"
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
