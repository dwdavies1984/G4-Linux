#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The package index of a G4 Linux release, as Portage reads it from GitHub.

GitHub's release files have no folders, and an update releases only what changed: so the
index's header gives GitHub's download address (Portage's URI), each package is a flat
file, and each PATH names the GitHub release the file is in. A Mac fetches each package
from URI + "/" + PATH.

  release-index.py same PREVIOUS-INDEX STAGE
      Of the packages staged (STAGE/CHOSEN: cpv, build time, path), set aside those the
      previous release already has, as built: their files are removed from STAGE and
      their names listed in STAGE/SAME.

  release-index.py write STAGE OUT TAG BASE [PREVIOUS-TAG PREVIOUS-INDEX]
      Move STAGE's packages (indexed in STAGE/Packages) into OUT as flat files under
      TAG, and write OUT/Packages: these, and in an update the ones set aside, from the
      previous index (whose PATHs, before 2026.12.1, named no release).
"""
import os
import re
import shutil
import sys


def blocks_of(text):
    """The header block and the package blocks of an index."""
    blocks = [b for b in text.strip("\n").split("\n\n") if b.strip()]
    return blocks[0], blocks[1:]


def fields(block):
    return dict(line.split(": ", 1) for line in block.splitlines() if ": " in line)


def flat_name(path):
    return re.sub(r"[^A-Za-z0-9._-]", "_", path.replace("/", "--"))


def same(previous_index, stage):
    _, old = blocks_of(open(previous_index).read())
    had = {(f.get("CPV"), f.get("BUILD_TIME", "")) for f in map(fields, old)}
    kept, unchanged = [], []
    for line in open(os.path.join(stage, "CHOSEN")):
        cpv, built, path = line.rstrip("\n").split("\t")
        if (cpv, built) in had:
            os.remove(os.path.join(stage, path))
            unchanged.append(cpv)
        else:
            kept.append(cpv)
    with open(os.path.join(stage, "SAME"), "w") as f:
        f.write("".join(c + "\n" for c in unchanged))
    print(f"   {len(kept)} new or rebuilt, {len(unchanged)} as they were")
    return kept, unchanged


def write(stage, out, tag, base, previous_tag="", previous_index=""):
    header, entries = blocks_of(open(os.path.join(stage, "Packages")).read())
    moved = []
    for i, block in enumerate(entries):
        path = fields(block)["PATH"]
        flat = flat_name(path)
        shutil.move(os.path.join(stage, path), os.path.join(out, flat))
        entries[i] = re.sub(r"^PATH: .*$", f"PATH: {tag}/{flat}", block, flags=re.M)
        moved.append(flat)
    if previous_tag:
        old_header, old = blocks_of(open(previous_index).read())
        unchanged = set(open(os.path.join(stage, "SAME")).read().split())
        for block in old:
            if fields(block).get("CPV") not in unchanged:
                continue
            if "URI" not in fields(old_header):
                block = re.sub(r"^PATH: ", f"PATH: {previous_tag}/", block, flags=re.M)
            entries.append(block)
    entries.sort(key=lambda b: fields(b)["CPV"])
    header = re.sub(r"^PACKAGES: .*$", f"PACKAGES: {len(entries)}", header, flags=re.M)
    header = re.sub(r"^URI: .*\n?", "", header, flags=re.M).rstrip("\n") + f"\nURI: {base}"
    with open(os.path.join(out, "Packages"), "w") as f:
        f.write("\n\n".join([header] + entries) + "\n")
    print(f"   the index lists {len(entries)} packages, {len(moved)} of them in {tag}")
    return entries, moved


if __name__ == "__main__":
    if len(sys.argv) >= 4 and sys.argv[1] == "same":
        kept, _ = same(sys.argv[2], sys.argv[3])
        sys.exit(0 if kept else "nothing has changed since the last release")
    elif len(sys.argv) in (6, 8) and sys.argv[1] == "write":
        write(*sys.argv[2:])
    else:
        sys.exit(__doc__)
