#!/usr/bin/env python3
"""webkit-watch: what's new in WebKit security since docs/park/webkit-security.md was last updated.

G4 Linux ships WebKitGTK 2.52.6 with its own patches, and 2.52 is the last line that runs on a G4,
so nobody else will tell us when it needs a fix. This checks the public sources and prints only what
the inventory (docs/park/webkit-security.md) doesn't list yet:

  1. WebKitGTK/WPE security advisories (webkitgtk.org/security.html): new WSA-YYYY-NNNN and their CVEs.
  2. Apple's security releases (support.apple.com/en-us/100100): Safari, iOS, iPadOS, macOS, visionOS
     notes newer than the inventory's date, and their WebKit/JavaScriptCore/Safari/libxslt CVEs
     with WebKit Bugzilla numbers.
  3. NVD (services.nvd.nist.gov): CVEs whose text names WebKitGTK, WPE WebKit or WebKit, published in
     the last --days days (Red Hat assigns the GTK/WPE-only ones there first).
  4. GitHub (api.github.com): new commits on webkitglib/2.52 and webkitglib/2.54 after the heads the
     inventory recorded. WebKitGTK cherry-picks Apple's security fixes to 2.54 weeks before an
     advisory names them, so this is the earliest public signal.

Read-only: plain HTTP GETs of public pages with a generic User-Agent; it never posts anything.
Python standard library only. Exit status: 0 nothing new, 1 something new, 2 a source failed.

  python3 scripts/security/webkit-watch.py               # what's new, as text
  python3 scripts/security/webkit-watch.py --json        # the same as JSON
  options: --doc PATH (inventory), --days N (NVD window, default 45), --no-nvd, --no-github, --no-apple
"""
import datetime as dt
import html
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

UA = "Mozilla/5.0 (compatible; webkit-watch/1.0)"
HERE = os.path.dirname(os.path.abspath(__file__))
DOC = os.path.normpath(os.path.join(HERE, "..", "..", "docs", "park", "webkit-security.md"))
WEBKIT_COMPONENTS = re.compile(r"^(WebKit.*|Safari|Safari Downloads|JavaScriptCore|libxslt|libxml2|ANGLE|WebGPU)$")
APPLE_PRODUCTS = re.compile(r"^(Safari|iOS|iPadOS|macOS|visionOS)\b")


def get(url, accept=None, tries=3):
    headers = {"User-Agent": UA}
    if accept:
        headers["Accept"] = accept
    last = None
    for i in range(tries):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=60) as r:
                return r.read().decode("utf-8", "replace")
        except urllib.error.HTTPError as e:
            last = e
            if e.code in (403, 404):
                break
        except Exception as e:  # network trouble: try again
            last = e
        time.sleep(3 * (i + 1))
    raise RuntimeError(f"GET {url}: {last}")


def lines_of(page):
    page = re.sub(r"<script.*?</script>|<style.*?</style>", "", page, flags=re.S)
    page = re.sub(r"<(br|p|li|dt|dd|h[1-6]|div|tr)[^>]*>", "\n", page)
    page = html.unescape(re.sub(r"<[^>]+>", "", page))
    return [re.sub(r"\s+", " ", l).strip() for l in page.split("\n") if l.strip()]


def inventory(path):
    """CVEs, advisories, Apple notes and branch heads the inventory already covers."""
    text = open(path, encoding="utf-8").read() if os.path.exists(path) else ""
    inv = {
        "cves": set(re.findall(r"CVE-\d{4}-\d{4,}", text)),
        "wsa": set(re.findall(r"WSA-\d{4}-\d{4}", text)),
        "bugs": set(re.findall(r"(?:bug|Bugzilla)[ :#]*(\d{6})", text)),
        "heads": dict(re.findall(r"webkit-watch: (webkitglib/[\d.]+) ([0-9a-f]{12,40})", text)),
        "apple_since": None,
    }
    m = re.search(r"webkit-watch: apple-notes-through (\d{4}-\d{2}-\d{2})", text)
    if m:
        inv["apple_since"] = dt.date.fromisoformat(m.group(1))
    return inv


def check_wsa(inv, out):
    index = get("https://webkitgtk.org/security.html")
    for wsa in sorted(set(re.findall(r"WSA-\d{4}-\d{4}", index))):
        if wsa in inv["wsa"] or wsa < "WSA-2025-0001":
            continue
        L = lines_of(get(f"https://webkitgtk.org/security/{wsa}.html"))
        date = next((l.split(":", 1)[1].strip() for l in L if l.startswith("Date Reported")), "")
        cves = []
        for i, l in enumerate(L):
            if re.fullmatch(r"CVE-\d{4}-\d+", l):
                block = " ".join(L[i + 1:i + 8])
                fixed = re.search(r"before (\d+(?:\.\d+)*)", block)
                bug = re.search(r"WebKit Bugzilla: ([\d, ]+)", block)
                cves.append({"cve": l, "fixed_in": fixed.group(1) if fixed else "",
                             "bug": bug.group(1).strip() if bug else "",
                             "new": l not in inv["cves"]})
        out["advisories"].append({"id": wsa, "date": date, "cves": cves})


def parse_apple_note(page):
    L = lines_of(page)
    start = next((i for i, l in enumerate(L) if l.startswith("Released ")), None)
    if start is None:
        return []
    found, comp, impact, bugs = [], None, "", []
    for i in range(start + 1, len(L)):
        l = L[i]
        if l.startswith(("Additional recognition", "Information about products not manufactured")):
            break
        if i + 1 < len(L) and L[i + 1].startswith("Available for:"):
            comp, impact, bugs = l, "", []
            continue
        if l.startswith("Impact:"):
            impact = l[7:].strip()
        elif l.startswith("WebKit Bugzilla:"):
            bugs = re.findall(r"\d+", l)
        else:
            m = re.match(r"(CVE-\d{4}-\d+)", l)
            if m and comp and WEBKIT_COMPONENTS.match(comp):
                found.append({"cve": m.group(1), "component": comp, "impact": impact, "bugs": bugs})
                bugs = []
    return found


def check_apple(inv, out, days):
    index = get("https://support.apple.com/en-us/100100")
    since = inv["apple_since"] or (dt.date.today() - dt.timedelta(days=days))
    seen = set()
    for row in re.findall(r"<tr>(.*?)</tr>", index, re.S):
        cells = [re.sub(r"\s+", " ", html.unescape(re.sub(r"<[^>]+>", "", c))).strip()
                 for c in re.findall(r"<td[^>]*>(.*?)</td>", row, re.S)]
        link = re.search(r'href="(https://support\.apple\.com/[^"]+)"', row)
        if len(cells) < 3 or not link or not APPLE_PRODUCTS.match(cells[0]):
            continue
        try:
            released = dt.datetime.strptime(cells[-1], "%d %b %Y").date()
        except ValueError:
            continue
        if released <= since or link.group(1) in seen:
            continue
        seen.add(link.group(1))
        entries = parse_apple_note(get(link.group(1)))
        new = [e for e in entries if e["cve"] not in inv["cves"]]
        out["apple"].append({"title": cells[0], "released": released.isoformat(), "url": link.group(1),
                             "webkit_cves": len(entries), "new": new})
        time.sleep(1)


def check_nvd(inv, out, days):
    end = dt.datetime.now(dt.timezone.utc)
    start = end - dt.timedelta(days=min(days, 119))
    seen = set()
    for kw in ("WebKitGTK", "WPE WebKit", "WebKit"):
        q = urllib.parse.urlencode({
            "keywordSearch": kw, "resultsPerPage": 2000,
            "pubStartDate": start.strftime("%Y-%m-%dT%H:%M:%S.000"),
            "pubEndDate": end.strftime("%Y-%m-%dT%H:%M:%S.000")})
        data = json.loads(get("https://services.nvd.nist.gov/rest/json/cves/2.0?" + q, accept="application/json"))
        for v in data.get("vulnerabilities", []):
            c = v["cve"]
            if c["id"] in seen or c["id"] in inv["cves"]:
                continue
            desc = next((d["value"] for d in c.get("descriptions", []) if d["lang"] == "en"), "")
            if not re.search(r"WebKitGTK|WPE WebKit|\bWebKit\b", desc) or re.search(r"WordPress|Wails|Loofah|plugin", desc):
                continue
            seen.add(c["id"])
            refs = [r["url"] for r in c.get("references", []) if re.search(r"bugs\.webkit\.org|github\.com/WebKit", r["url"])]
            out["nvd"].append({"cve": c["id"], "published": c["published"][:10], "source": c.get("sourceIdentifier", ""),
                               "summary": desc[:240], "webkit_refs": refs})
        time.sleep(7)  # NVD asks unauthenticated clients for at most 5 requests in 30 s


def check_github(inv, out):
    api = "https://api.github.com/repos/WebKit/WebKit"
    for branch in ("webkitglib/2.52", "webkitglib/2.54"):
        head = json.loads(get(f"{api}/branches/{urllib.parse.quote(branch, safe='')}",
                              accept="application/vnd.github+json"))["commit"]["sha"]
        base = inv["heads"].get(branch)
        entry = {"branch": branch, "head": head[:12], "recorded": (base or "")[:12], "commits": []}
        if base and not head.startswith(base) and not base.startswith(head[:len(base)]):
            cmp = json.loads(get(f"{api}/compare/{base}...{head}", accept="application/vnd.github+json"))
            for c in cmp.get("commits", []):
                msg = c["commit"]["message"].split("\n")
                inner = [l.strip() for l in msg[1:] if l.strip()]
                title = inner[0] if msg[0].startswith("Cherry-pick") and inner else msg[0]
                entry["commits"].append({"sha": c["sha"][:12], "date": c["commit"]["committer"]["date"][:10],
                                         "title": title[:140], "apple": "@safari-" in c["commit"]["message"],
                                         "rdar": "rdar://" in c["commit"]["message"]})
            if cmp.get("total_commits", 0) > len(entry["commits"]):
                entry["more"] = cmp["total_commits"] - len(entry["commits"])
        out["github"].append(entry)


def report(out):
    p = print
    p(f"webkit-watch {out['when']} (inventory: {out['doc']})")
    for a in out["advisories"]:
        new = [c for c in a["cves"] if c["new"]]
        p(f"\nNEW ADVISORY {a['id']} ({a['date']}): {len(a['cves'])} CVEs, {len(new)} not in the inventory")
        for c in new:
            p(f"  {c['cve']}  fixed in {c['fixed_in'] or '?'}  bug {c['bug'] or '-'}")
    for n in out["apple"]:
        if n["new"]:
            p(f"\nAPPLE {n['title']} ({n['released']}): {len(n['new'])} new WebKit CVEs  {n['url']}")
            for e in n["new"]:
                p(f"  {e['cve']}  {e['component']}  bug {','.join(e['bugs']) or '-'}  {e['impact'][:90]}")
    if out["nvd"]:
        p("\nNVD (names WebKit, not in the inventory):")
        for e in out["nvd"]:
            p(f"  {e['cve']}  {e['published']}  {e['source']}  {e['summary'][:150]}")
            for r in e["webkit_refs"]:
                p(f"      {r}")
    for g in out["github"]:
        if g["commits"] or not g["recorded"]:
            p(f"\nGITHUB {g['branch']}: head {g['head']} (inventory recorded {g['recorded'] or 'nothing'})")
            for c in g["commits"]:
                flag = "SECURITY? " if c["apple"] or c["rdar"] else ""
                p(f"  {c['sha']} {c['date']} {flag}{c['title']}")
            if g.get("more"):
                p(f"  ... and {g['more']} more")
    for e in out["errors"]:
        p(f"\nERROR {e}")
    if not out["new"]:
        p("\nNothing new.")


def main(argv):
    doc = DOC
    if "--doc" in argv:
        doc = argv[argv.index("--doc") + 1]
    days = int(argv[argv.index("--days") + 1]) if "--days" in argv else 45
    inv = inventory(doc)
    out = {"when": dt.datetime.now().strftime("%Y-%m-%d %H:%M"), "doc": doc,
           "advisories": [], "apple": [], "nvd": [], "github": [], "errors": []}
    checks = [("advisories", check_wsa, ())]
    if "--no-apple" not in argv:
        checks.append(("apple", check_apple, (days,)))
    if "--no-nvd" not in argv:
        checks.append(("nvd", check_nvd, (days,)))
    if "--no-github" not in argv:
        checks.append(("github", check_github, ()))
    for name, fn, extra in checks:
        try:
            fn(inv, out, *extra)
        except Exception as e:
            out["errors"].append(f"{name}: {e}")
    out["new"] = bool(
        any(any(c["new"] for c in a["cves"]) or not a["cves"] for a in out["advisories"])
        or any(n["new"] for n in out["apple"]) or out["nvd"]
        or any(g["commits"] or not g["recorded"] for g in out["github"]))
    if "--json" in argv:
        json.dump(out, sys.stdout, indent=1)
        print()
    else:
        report(out)
    return 2 if out["errors"] else (1 if out["new"] else 0)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
