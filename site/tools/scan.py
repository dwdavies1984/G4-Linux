#!/usr/bin/env python3
"""Scan G4 Linux's package sets and the build root, and print the website's
package data (site/data/packages.json) as JSON.

It runs inside the forge VM, where the build root lives:

    bin/forge run python3 site/tools/scan.py > site/data/packages.json

(site/update.sh does this for you.) Standard library only.

What it reads:
  overlay/velocity/{system,desktop,apps,media,web}/*.ebuild
      the package sets: the RDEPEND list of the highest-numbered ebuild of each
  site/data/catalog.json, site/data/tech.json, site/data/site.json
      any further packages the page names (every "atom" key, and every
      {v:...}, {mm:...} or {maj:...} placeholder)
  ~/work/buildroot-ppc/var/db/pkg
      what is installed in the build root: those are "built"
  ~/work/buildroot-ppc/var/db/repos/gentoo, overlay/
      for a package that is not built yet ("coming"), the version Portage
      would most likely pick: the highest one whose KEYWORDS our profile
      accepts (stable ppc, or package.accept_keywords), live ebuilds excluded
  out/kernel/current/release, kernel/kernel.env, forge/portage/make.conf
      the kernel, its compiler, and the flags every package is built with
"""
import datetime
import glob
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SITE = os.path.join(REPO, "site")
WORK = os.environ.get("VELOCITY_WORK", os.path.expanduser("~/work"))
ROOT = os.environ.get("VELOCITY_BUILDROOT", os.path.join(WORK, "buildroot-ppc"))
VDB = os.path.join(ROOT, "var/db/pkg")
TREE = os.path.join(ROOT, "var/db/repos/gentoo")
OVERLAY = os.path.join(REPO, "overlay")
PROFILE = os.path.join(OVERLAY, "profiles/velocity/powerbook-g4")
SETS = ["system", "desktop", "apps", "media", "web"]
ARCH = "ppc"

# ---------------------------------------------------------------- versions

VERSION = r"\d+(?:\.\d+)*[a-z]?(?:_(?:alpha|beta|pre|rc|p)\d*)*"
VERSION_RE = re.compile(r"^(" + VERSION + r")(?:-r(\d+))?$")
PARTS_RE = re.compile(r"^(\d+(?:\.\d+)*)([a-z]?)((?:_(?:alpha|beta|pre|rc|p)\d*)*)$")
SUFFIX_RANK = {"alpha": 0, "beta": 1, "pre": 2, "rc": 3, "p": 5}  # none = 4


def split_pf(pf):
    """'gtk+-3.24.52-r1' -> ('gtk+', '3.24.52-r1'); None if it has no version."""
    parts = pf.split("-")
    for i in range(1, len(parts)):
        ver = "-".join(parts[i:])
        if VERSION_RE.match(ver):
            return "-".join(parts[:i]), ver
    return None


def version_key(ver):
    """A sort key that orders versions the way Portage does (closely enough)."""
    m = VERSION_RE.match(ver)
    if not m:
        return ((), "", (), 0)
    base, rev = m.group(1), int(m.group(2) or 0)
    p = PARTS_RE.match(base)
    nums = tuple(int(x) for x in p.group(1).split("."))
    suffixes = []
    for s in re.findall(r"_(alpha|beta|pre|rc|p)(\d*)", p.group(3)):
        suffixes.append((SUFFIX_RANK[s[0]], int(s[1] or 0)))
    suffixes.append((4, 0))  # "no more suffixes" sorts between _rc and _p
    return (nums, p.group(2), tuple(suffixes), rev)


def is_live(ver):
    return "9999" in ver


# ------------------------------------------------------------------- atoms

ATOM_RE = re.compile(
    r"^(?P<op>[<>=~]=?|=)?(?P<cp>[A-Za-z0-9+_.-]+/[A-Za-z0-9+_.-]+?)"
    r"(?:-(?P<ver>" + VERSION + r"(?:-r\d+)?)(?P<star>\*)?)?"
    r"(?::(?P<slot>[A-Za-z0-9+_.*-]+)(?:/[A-Za-z0-9+_.-]*)?=?)?"
    r"(?:\[[^\]]*\])?$")


def parse_atom(text):
    """'>=media-video/vlc-3.0.24[gui]' -> dict(op, cp, ver, star, slot)."""
    text = text.strip()
    if text.startswith("!"):
        return None  # blockers are not packages
    m = ATOM_RE.match(text)
    if not m:
        return None
    d = m.groupdict()
    if not d["op"]:
        # Without an operator there is no version: 'cat/pkg-name' is all name.
        d["cp"] = text.split("[")[0].split(":")[0]
        d["ver"] = None
    return d


def atom_matches(atom, cp, ver):
    """Does an accept_keywords atom (with = or =...* only) match cp-ver?"""
    if atom["cp"] != cp:
        return False
    if not atom["ver"]:
        return True
    if atom["op"] == "=":
        if atom["star"]:
            return ver.startswith(atom["ver"])
        return ver == atom["ver"] or ver.split("-r")[0] == atom["ver"]
    key = version_key(ver)
    want = version_key(atom["ver"])
    return {">=": key >= want, "<=": key <= want, ">": key > want,
            "<": key < want, "~": ver.split("-r")[0] == atom["ver"]}.get(atom["op"], False)


# ---------------------------------------------------------------- ebuilds

def read(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def ebuild_var(text, name):
    """The value of NAME="..." in an ebuild (may span lines)."""
    m = re.search(r"^" + name + r'="(.*?)"', text, re.S | re.M)
    return m.group(1) if m else ""


def ebuild_keywords(text):
    """All the KEYWORDS an ebuild sets. Many set them inside an if/else that
    leaves live (9999) versions without any, so take every assignment."""
    words = []
    for m in re.finditer(r'^\s*KEYWORDS="(.*?)"', text, re.S | re.M):
        words.extend(m.group(1).split())
    return " ".join(words)


def ebuild_slot(text):
    m = re.search(r'^\s*SLOT="([^"/]*)', text, re.M)
    return m.group(1) if m else ""


def highest_ebuild(directory):
    best = None
    for path in glob.glob(os.path.join(directory, "*.ebuild")):
        split = split_pf(os.path.basename(path)[:-len(".ebuild")])
        if split and not is_live(split[1]):
            if best is None or version_key(split[1]) > version_key(best[1]):
                best = (path, split[1])
    return best


def read_sets():
    sets = []
    for name in SETS:
        found = highest_ebuild(os.path.join(OVERLAY, "velocity", name))
        if not found:
            continue
        path, ver = found
        text = read(path)
        atoms, seen = [], set()
        for word in ebuild_var(text, "RDEPEND").split():
            a = parse_atom(word)
            if not a:
                continue
            cp = a["cp"]
            if cp in ("velocity/" + s for s in SETS):
                continue  # another set: listed on its own
            if cp not in seen:
                seen.add(cp)
                atoms.append({"atom": cp, "slot": a.get("slot")})
        sets.append({
            "id": name,
            "set": "velocity/" + name,
            "ebuild": os.path.relpath(path, REPO),
            "version": ver,
            "description": ebuild_var(text, "DESCRIPTION"),
            "packages": [x["atom"] for x in atoms],
            "slots": {x["atom"]: x["slot"] for x in atoms if x["slot"]},
        })
    return sets


PLACEHOLDER_ATOM = re.compile(r"\{(?:v|mm|maj):([A-Za-z0-9+_.-]+/[A-Za-z0-9+_.-]+)\}")


def collect_atoms(node, out):
    """Every value of an "atom" key, and every package named in a version
    placeholder such as {v:dev-libs/openssl}, anywhere in a JSON document."""
    if isinstance(node, dict):
        for k, v in node.items():
            if k == "atom" and isinstance(v, str) and "/" in v:
                out.append(v)
            else:
                collect_atoms(v, out)
    elif isinstance(node, list):
        for v in node:
            collect_atoms(v, out)
    elif isinstance(node, str):
        out.extend(PLACEHOLDER_ATOM.findall(node))


# --------------------------------------------------------------- the build

def installed_index():
    """{cat/pn: [(version, slot, cflags)]} from the build root's package db."""
    index = {}
    for path in glob.glob(os.path.join(VDB, "*", "*")):
        cat, pf = path.split(os.sep)[-2:]
        split = split_pf(pf)
        if not split:
            continue
        slot = read(os.path.join(path, "SLOT")).strip().split("/")[0]
        cflags = read(os.path.join(path, "CFLAGS")).strip()
        index.setdefault(cat + "/" + split[0], []).append((split[1], slot, cflags))
    return index


def accept_keywords():
    """[(atom, [keywords])] from our profile's package.accept_keywords."""
    rules = []
    for line in read(os.path.join(PROFILE, "package.accept_keywords")).splitlines():
        line = line.split("#")[0].strip()
        if not line:
            continue
        words = line.split()
        atom = parse_atom(words[0])
        if atom:
            rules.append((atom, words[1:] or ["~" + ARCH]))
    return rules


def accepted(cp, ver, keywords, rules):
    kws = set(keywords.split())
    if ARCH in kws:
        return True
    for atom, allow in rules:
        if not atom_matches(atom, cp, ver):
            continue
        for k in allow:
            if k == "**" or k in kws:
                return True
            if k == "~" + ARCH and ("~" + ARCH) in kws:
                return True
            if k == "*" and any(not w.startswith(("~", "-")) for w in kws):
                return True
            if k == "~*" and any(w.startswith("~") for w in kws):
                return True
    return False


def best_available(cp, rules, slot=None):
    """The version Portage would most likely install (in SLOT, if given)."""
    candidates = []
    for repo in (TREE, OVERLAY):
        for path in glob.glob(os.path.join(repo, cp, "*.ebuild")):
            split = split_pf(os.path.basename(path)[:-len(".ebuild")])
            if not split or is_live(split[1]):
                continue
            text = read(path)
            if slot and ebuild_slot(text) not in (slot, ""):
                continue
            candidates.append((split[1], ebuild_keywords(text)))
    if not candidates:
        return None
    visible = [v for v, kw in candidates if accepted(cp, v, kw, rules)]
    pool = visible or [v for v, _ in candidates]
    return max(pool, key=version_key)


def kernel_info():
    release = read(os.path.join(REPO, "out/kernel/current/release")).strip()
    env = dict(re.findall(r"^([A-Z_]+)=(\S+)", read(os.path.join(REPO, "kernel/kernel.env")), re.M))
    version = release.split("-")[0] if release else env.get("KERNEL_VERSION", "")
    return {
        "version": version,
        "release": release or version,
        "built": bool(release),
        "compiler": "GCC " + env["GCC_VERSION"] if "GCC_VERSION" in env else "",
    }


def build_flags():
    text = read(os.path.join(REPO, "forge/portage/make.conf"))
    m = re.search(r'^COMMON_FLAGS="([^"]*)"', text, re.M)
    return m.group(1) if m else ""


def main():
    if not os.path.isdir(VDB):
        sys.exit("scan: no build root at %s (set VELOCITY_BUILDROOT)" % ROOT)
    sets = read_sets()
    wanted = []
    for s in sets:
        wanted.extend(s["packages"])
    for name in ("catalog.json", "tech.json", "site.json"):
        path = os.path.join(SITE, "data", name)
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                collect_atoms(json.load(f), wanted)

    slots = {}
    for s in sets:
        slots.update(s.pop("slots"))
    index = installed_index()
    rules = accept_keywords()
    packages = {}
    for cp in sorted(set(wanted)):
        entries = index.get(cp, [])
        if cp in slots:
            entries = [e for e in entries if e[1] == slots[cp]] or entries
        if entries:
            ver = max((e[0] for e in entries), key=version_key)
            packages[cp] = {"version": ver, "status": "built"}
        else:
            ver = best_available(cp, rules, slots.get(cp))
            packages[cp] = {"version": ver, "status": "coming"}

    g4 = sum(1 for es in index.values() for e in es if "-mcpu=7450" in e[2])
    data = {
        "generated": datetime.date.today().isoformat(),
        "note": "Generated by site/tools/scan.py (site/update.sh). Do not edit by hand.",
        "kernel": kernel_info(),
        "cflags": build_flags(),
        "counts": {
            "installed": sum(len(es) for es in index.values()),
            "g4_tuned": g4,
        },
        "sets": sets,
        "packages": packages,
    }
    json.dump(data, sys.stdout, indent=1, ensure_ascii=False)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
