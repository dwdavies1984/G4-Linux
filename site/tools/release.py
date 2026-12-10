#!/usr/bin/env python3
"""Look up G4 Linux's latest GitHub release and write site/data/release.json.

    python3 site/tools/release.py            (site/update.sh runs it)

Uses the GitHub CLI (gh). With no release yet, it records "latest": null and
the page says the first release is coming. If gh is missing or GitHub can't
be reached, it leaves release.json as it was.
"""
import datetime
import json
import os
import subprocess
import sys

REPO = "dwdavies1984/G4-Linux"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "release.json")


def main():
    try:
        p = subprocess.run(
            ["gh", "release", "view", "-R", REPO, "--json",
             "tagName,name,publishedAt,url,assets,isPrerelease"],
            capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.TimeoutExpired) as e:
        print("release: can't run gh (%s); keeping release.json" % e, file=sys.stderr)
        return
    if p.returncode != 0:
        if "release not found" in p.stderr.lower():
            latest = None
        else:
            print("release: gh failed (%s); keeping release.json" % p.stderr.strip(), file=sys.stderr)
            return
    else:
        r = json.loads(p.stdout)
        isos = [a for a in r.get("assets", []) if a.get("name", "").lower().endswith(".iso")]
        iso = max(isos, key=lambda a: a.get("size", 0)) if isos else None
        latest = {
            "tag": r.get("tagName"),
            "name": r.get("name") or r.get("tagName"),
            "published": (r.get("publishedAt") or "")[:10],
            "url": r.get("url"),
            "prerelease": bool(r.get("isPrerelease")),
            "iso": {"name": iso["name"], "size": iso.get("size", 0), "url": iso.get("url")} if iso else None,
        }
    data = {"checked": datetime.date.today().isoformat(), "latest": latest}
    with open(OUT, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=1)
        f.write("\n")
    print("release: %s" % (latest["name"] if latest else "none yet"))


if __name__ == "__main__":
    main()
