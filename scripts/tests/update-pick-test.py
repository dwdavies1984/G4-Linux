#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Software Update's choice of release (installer/g4-update-pick), and what Software Update
as 2026.12.x has it reads from the same file. Runs anywhere with Python 3:

    python3 scripts/tests/update-pick-test.py
"""
import json
import os
import shlex
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PICK = os.path.join(ROOT, "installer", "g4-update-pick")
GH = "https://github.com/dwdavies1984/G4-Linux/releases/download"


def rel(version, revision=0, frm=None, name=None, **more):
    e = {"version": version, "revision": revision, "binhost": f"{GH}/packages-{version}",
         "repos": f"{GH}/v{version}/repos-{version}.tar.xz", "notes": f"notes of {version}"}
    if frm is not None:
        e["from"] = frm
    if name:
        e["name"] = name
    e.update(more)
    return e


def v2(legacy, releases, install=None):
    d = dict(legacy)
    d["format"] = 2
    d["releases"] = releases
    if install:
        d["install"] = install
    return d


def pick(doc, version, revision=0):
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as f:
        json.dump(doc, f)
    try:
        out = subprocess.run([sys.executable, PICK, f.name, version, str(revision)],
                             capture_output=True, text=True, check=True).stdout
    finally:
        os.unlink(f.name)
    got = {}
    for line in out.splitlines():
        k, _, v = line.partition("=")
        got[k[2:]] = shlex.split(v)[0] if v else ""
    return got


def old_client(doc, version, revision=0):
    """2026.12.5's g4-update: top-level fields only, sort -V, then the revision."""
    v, r = str(doc.get("version", "")), int(doc.get("revision", 0))
    s = sorted([v, version], key=lambda x: [int(p) for p in x.split(".")])
    newer = v != version and s[-1] == v
    return newer or (v == version and r > revision)


fails = 0


def check(what, cond):
    global fails
    print(("PASS " if cond else "FAIL ") + what)
    fails += not cond


legacy = rel("2026.12.5", frm="0")
tasman = rel("2027", frm="2027", name="G4 Linux 27 Tasman", shown="27")
central = rel("2028", frm="2027", name="G4 Linux 28 Central", shown="28",
              size={"download": 612000000, "installed": 2400000000})
install27 = {"version": "2027", "name": "G4 Linux 27 Tasman", "url": "https://g4linux.com/download"}
install28 = {"version": "2028", "name": "G4 Linux 28 Central", "url": "https://g4linux.com/download"}

# Tasman's update.json: the 2026.12 line's newest at the top, Tasman listed with from=2027.
doc27 = v2(legacy, [tasman, legacy], install27)
check("2026.12.5's own Software Update (format 1) is not offered Tasman", not old_client(doc27, "2026.12.5"))
check("...nor is 2026.12.4's: it is offered 2026.12.5, its own line", old_client(doc27, "2026.12.4"))
g = pick(doc27, "2026.12.5")
check("a 2026.12.5 Mac with today's g4-update: Tasman as a new install, with the page",
      g["STATE"] == "new-install" and g["INSTALL_VERSION"] == "2027" and g["INSTALL_URL"].endswith("/download")
      and g["INSTALL_NAME"] == "G4 Linux 27 Tasman")
g = pick(doc27, "2026.12.4")
check("a 2026.12.4 Mac: 2026.12.5 in place, and Tasman as a new install besides",
      g["STATE"] == "available" and g["VERSION"] == "2026.12.5" and g["KIND"] == "feature" and g["OFFLINE"] == "0"
      and g["INSTALL_VERSION"] == "2027")
g = pick(doc27, "2027")
check("a Tasman Mac with Tasman's file: up to date", g["STATE"] == "current" and g["INSTALL_VERSION"] == "")

# A 2026.12.5 hotfix after Tasman: only the 2026.12 line moves.
doc27h = v2(rel("2026.12.5", 1, frm="0"), [tasman, rel("2026.12.5", 1, frm="0")], install27)
check("2026.12.5's own Software Update takes the 2026.12.5 hotfix", old_client(doc27h, "2026.12.5", 0))
g = pick(doc27h, "2026.12.5", 0)
check("...and so does today's: packages in place, and Tasman shown as a new install",
      g["STATE"] == "available" and g["KIND"] == "packages" and g["REVISION"] == "1" and g["INSTALL_VERSION"] == "2027")

# Central: 27's Macs in place, as a major, at a restart.
doc28 = v2(legacy, [central, tasman, legacy], install28)
check("2026.12.5's own Software Update is still not offered 27 or 28", not old_client(doc28, "2026.12.5"))
g = pick(doc28, "2027")
check("a Tasman Mac: 28 Central in place, a major, installed at a restart",
      g["STATE"] == "available" and g["VERSION"] == "2028" and g["KIND"] == "major" and g["OFFLINE"] == "1"
      and g["NAME"] == "G4 Linux 28 Central" and g["SHOWN"] == "28" and g["DOWNLOAD"] == "612000000"
      and g["INSTALL_VERSION"] == "")
g = pick(doc28, "2027.3.1")
check("a 27.3.1 Mac: 28 too", g["VERSION"] == "2028" and g["KIND"] == "major" and g["THIS_SHOWN"] == "27.3.1")
g = pick(doc28, "2026.12.5")
check("a 2026.12.5 Mac with today's g4-update: 28 as a new install, never in place",
      g["STATE"] == "new-install" and g["INSTALL_VERSION"] == "2028")

# 29 takes only 28's Macs: a Tasman Mac goes to 28 first, and isn't told to reinstall.
doc29 = v2(legacy, [rel("2029", frm="2028"), central, tasman, legacy], {"version": "2029", "url": "https://g4linux.com/download"})
g = pick(doc29, "2027")
check("a Tasman Mac when 29 takes only 28: 28 first, no new-install notice",
      g["VERSION"] == "2028" and g["INSTALL_VERSION"] == "")
g = pick(doc29, "2028")
check("...then 29", g["VERSION"] == "2029" and g["KIND"] == "major")
g = pick(v2(legacy, [rel("2029", frm="2028")]), "2027")
check("a Tasman Mac with no way to 29 in place: a new install", g["STATE"] == "new-install" and g["INSTALL_VERSION"] == "2029")

# Within a year.
g = pick(v2(legacy, [rel("2027", 2, frm="2027"), legacy]), "2027", 1)
check("a package update (same version, higher revision): in place, as it runs",
      g["KIND"] == "packages" and g["OFFLINE"] == "0" and g["REVISION"] == "2")
g = pick(v2(legacy, [rel("2027.1.1", frm="2027")]), "2027.1")
check("27.1 to 27.1.1 is a fix", g["KIND"] == "fix" and g["SHOWN"] == "27.1.1")
g = pick(v2(legacy, [rel("2027.2", frm="2027")]), "2027.1")
check("27.1 to 27.2 is a feature release", g["KIND"] == "feature")
g = pick(v2(legacy, [rel("2027.2", frm="2027", offline=True)]), "2027.1")
check("a release can ask to be installed at a restart even within a year", g["OFFLINE"] == "1")

# Safety: crossing a year needs a format-2 entry that says so.
g = pick(rel("2028"), "2027")
check("a format-1 file never takes a Mac across years", g["STATE"] == "new-install" and g["VERSION"] == "")
g = pick(v2(legacy, [rel("2028"), legacy]), "2027")
check("nor does a format-2 entry without \"from\"", g["STATE"] == "new-install")
g = pick(v2(legacy, [rel("2028", frm="2027.2"), legacy]), "2027.1")
check("nor one whose \"from\" this Mac hasn't reached", g["STATE"] == "new-install")
g = pick(rel("2026.12.5"), "2026.12.4")
check("a format-1 file still works within its line (today's releases)", g["STATE"] == "available")

# ---- forge/update-meta.py: the file release.sh writes, from the one published now ----
META = os.path.join(ROOT, "forge", "update-meta.py")
tmp = tempfile.mkdtemp()


def meta(previous, version, revision, policy_lines, name="", shown=""):
    pol = os.path.join(tmp, "policy.conf")
    open(pol, "w").write("\n".join(policy_lines) + "\n")
    prev = ""
    if previous is not None:
        prev = os.path.join(tmp, "prev.json")
        json.dump(previous, open(prev, "w"))
    out = os.path.join(tmp, "out.json")
    r = subprocess.run([sys.executable, META, out, pol, prev, version, str(revision), f"{GH}/packages-{version}",
                        f"{GH}/v{version}/repos-{version}.tar.xz", f"notes of {version}", name, shown, "1000", "2000"],
                       capture_output=True, text=True)
    return (json.load(open(out)) if r.returncode == 0 else None), r


POLICY = ["legacy 2026", "from 2026 0", "from 2027 2027", "install https://g4linux.com/#download"]
published_now = rel("2026.12.5")          # what GitHub's latest/download/update.json is today (format 1)
d27, _ = meta(published_now, "2027", 0, POLICY, "G4 Linux 27 Tasman", "27")
check("release.sh's Tasman file keeps 2026.12.5 at the top", d27 and d27["version"] == "2026.12.5" and d27["format"] == 2)
check("...lists Tasman from 2027 and 2026.12.5 from 0",
      d27 and {(e["version"], e["from"]) for e in d27["releases"]} == {("2027", "2027"), ("2026.12.5", "0")})
check("...and 2026.12.5's own Software Update isn't offered anything by it", d27 and not old_client(d27, "2026.12.5"))
g = pick(d27, "2026.12.5")
check("...while today's shows it as a new install", g["STATE"] == "new-install" and g["INSTALL_NAME"] == "G4 Linux 27 Tasman")
dh, _ = meta(d27, "2026.12.5", 1, POLICY)
check("a 2026.12.5 hotfix after Tasman moves only the top (and its line)", dh and dh["version"] == "2026.12.5"
      and dh["revision"] == 1 and any(e["version"] == "2027" for e in dh["releases"]))
check("...which 2026.12.5's own Software Update takes", dh and old_client(dh, "2026.12.5", 0))
d271, _ = meta(dh, "2027.1", 0, POLICY)
check("27.1 replaces 27 in its line, keeping the hotfix at the top",
      d271 and [e["version"] for e in d271["releases"]] == ["2027.1", "2026.12.5"] and d271["revision"] == 1)
d28, r = meta(d271, "2028", 0, POLICY)
check("28 can't be published until the policy says which Macs may take it", d28 is None and "from 2028" in r.stderr)
d28, _ = meta(d271, "2028", 0, POLICY + ["from 2028 2027"], "G4 Linux 28 Central", "28")
g = pick(d28, "2027.1")
check("with 'from 2028 2027': a 27.1 Mac is offered 28 in place", g["VERSION"] == "2028" and g["KIND"] == "major")
check("...and the top is still 2026.12.5", d28["version"] == "2026.12.5" and not old_client(d28, "2026.12.5", 1))
check("the download page keeps its #download", d28["install"]["url"] == "https://g4linux.com/#download")

print("update-pick: %d failed" % fails)
sys.exit(1 if fails else 0)
