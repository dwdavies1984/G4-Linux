#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The package index of an update (forge/release-index.py), against the real 2026.12.0
release: two updates in a row, each with one package rebuilt. Each index must send a
Mac to the release each package is really in, and GitHub must serve it there.

    python3 scripts/tests/release-index-test.py      (on the Mac: needs the internet)
"""
import importlib.util, os, pathlib, re, shutil, sys, tempfile, urllib.request

ROOT = pathlib.Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("release_index", ROOT / "forge/release-index.py")
ri = importlib.util.module_from_spec(spec); spec.loader.exec_module(ri)
BASE = "https://github.com/dwdavies1984/G4-Linux/releases/download"
fail = 0
def check(ok, what, detail=""):
    global fail
    print(("ok    " if ok else "FAIL  ") + what + ("" if ok or not detail else f": {detail}"))
    fail |= not ok

def head(url):
    """GitHub answers a release file's address with a redirect to its storage."""
    req = urllib.request.Request(url, method="HEAD")
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status
    except Exception as e:
        return getattr(e, "code", str(e))

def update(work, previous_tag, previous_index, tag, rebuilt):
    """Stage three packages as the image has them, one of them rebuilt; then do
    what forge/release.sh does: set aside the unchanged, index the rest, merge."""
    stage, out = work / f"stage-{tag}", work / f"out-{tag}"
    stage.mkdir(); out.mkdir()
    _, old = ri.blocks_of(open(previous_index).read())
    olds = {ri.fields(b)["CPV"]: b for b in old}
    chosen, new_entries = [], []
    for cpv, block in olds.items():
        if not any(cpv.startswith(p) for p in ("media-video/mpv-", "app-editors/nano-", "sys-apps/sed-")):
            continue
        f = ri.fields(block)
        built = f["BUILD_TIME"]
        path = f"{cpv}-1.gpkg.tar"
        if cpv.startswith(rebuilt):
            built = str(int(built) + 1000)           # built again since
            path = f"{cpv}-2.gpkg.tar"
            new_entries.append(re.sub(r"^BUILD_TIME: .*$", f"BUILD_TIME: {built}",
                                      re.sub(r"^PATH: .*$", f"PATH: {path}", block, flags=re.M), flags=re.M))
        (stage / path).parent.mkdir(parents=True, exist_ok=True)
        (stage / path).write_bytes(b"package")
        chosen.append(f"{cpv}\t{built}\t{path}\n")
    (stage / "CHOSEN").write_text("".join(chosen))
    kept, unchanged = ri.same(previous_index, stage)
    # Signing and emaint binhost --fix index what is left: here, the rebuilt one.
    header, _ = ri.blocks_of(open(previous_index).read())
    (stage / "Packages").write_text("\n\n".join([header] + new_entries) + "\n")
    entries, moved = ri.write(stage, out, tag, BASE, previous_tag, previous_index)
    return out / "Packages", {ri.fields(b)["CPV"]: ri.fields(b) for b in entries}, len(kept), len(unchanged)

work = pathlib.Path(tempfile.mkdtemp())
try:
    # The real index: three of its packages stand for the whole release (the others
    # are what an update leaves out of SAME, and so out of the merged index too).
    full = work / "Packages-2026.12.0"
    urllib.request.urlretrieve(f"{BASE}/packages-2026.12.0/Packages", full)
    _, blocks = ri.blocks_of(full.read_text())
    keep = [b for b in blocks if any(ri.fields(b)["CPV"].startswith(p) for p in ("media-video/mpv-", "app-editors/nano-", "sys-apps/sed-"))]
    small = work / "Packages-small"
    small.write_text("\n\n".join([ri.blocks_of(full.read_text())[0]] + keep) + "\n")
    check(len(keep) == 3, "the 2026.12.0 index has mpv, nano and sed")

    # Update 1, from 2026.12.0's index (whose PATHs name no release): mpv rebuilt.
    idx1, e1, kept, same_n = update(work, "packages-2026.12.0", small, "packages-2026.12.0.1", "media-video/mpv-")
    hdr1 = ri.fields(ri.blocks_of(idx1.read_text())[0])
    check(kept == 1 and same_n == 2, "update 1 keeps mpv, sets aside nano and sed", f"{kept} kept, {same_n} set aside")
    check(hdr1.get("URI") == BASE and hdr1.get("PACKAGES") == "3", "its header: GitHub's address, three packages", str(hdr1.get("URI")))
    mpv1 = next(v for k, v in e1.items() if k.startswith("media-video/mpv-"))
    nano1 = next(v for k, v in e1.items() if k.startswith("app-editors/nano-"))
    check(mpv1["PATH"].startswith("packages-2026.12.0.1/"), "mpv is in update 1", mpv1["PATH"])
    check(nano1["PATH"].startswith("packages-2026.12.0/"), "nano is still in 2026.12.0", nano1["PATH"])
    status = head(f"{hdr1['URI']}/{nano1['PATH']}")
    check(status in (200, 302), "GitHub serves nano at the address the index gives", str(status))

    # Update 2, from update 1's index (whose PATHs name their releases): sed rebuilt.
    idx2, e2, kept, same_n = update(work, "packages-2026.12.0.1", idx1, "packages-2026.12.0.2", "sys-apps/sed-")
    mpv2 = next(v for k, v in e2.items() if k.startswith("media-video/mpv-"))
    nano2 = next(v for k, v in e2.items() if k.startswith("app-editors/nano-"))
    sed2 = next(v for k, v in e2.items() if k.startswith("sys-apps/sed-"))
    check(kept == 1 and same_n == 2, "update 2 keeps sed, sets aside mpv and nano", f"{kept} kept, {same_n} set aside")
    check(sed2["PATH"].startswith("packages-2026.12.0.2/"), "sed is in update 2", sed2["PATH"])
    check(mpv2["PATH"].startswith("packages-2026.12.0.1/"), "mpv is still in update 1", mpv2["PATH"])
    check(nano2["PATH"].startswith("packages-2026.12.0/"), "nano is still in 2026.12.0", nano2["PATH"])
    shutil.copy(idx2, ROOT / "out/wm/release-index-test-Packages")
finally:
    shutil.rmtree(work)
sys.exit(fail)
