#!/usr/bin/env python3
"""rot-watch: what G4 Linux installs that is rotting in Gentoo, from the build root.

Everything the image keeps (the profile's system set, G4 Linux's sets as the tree has
them now, and the kernel, followed through each installed package's RDEPEND, PDEPEND and
IDEPEND, as emerge --depclean keeps them) is checked against the build root's Gentoo tree:
  1. masked in profiles/package.mask: for removal ("last rites"), or for another reason;
     or gone from the tree already;
  2. no ppc or ~ppc keyword, on the version we have or on any version;
  3. no maintainer (maintainer-needed), with open bugs on bugs.gentoo.org.
A short Markdown report, with a suggested action for each, goes to stdout.

It needs Portage, so it runs in the build root; scripts/rot-watch.sh starts it there:
  scripts/rot-watch.sh > docs/park/rot-watch.md
  python3 rot-watch.py [--sets g4linux/system,g4linux/desktop] [--no-bugs]
"""
import json, os, re, sys, time, urllib.parse, urllib.request
import xml.etree.ElementTree as ET
from collections import deque

os.environ.setdefault("PORTAGE_QUIET", "1")
import portage
from portage.dep import Atom, use_reduce
from portage._sets import load_default_config

args = sys.argv[1:]
SETS = ["g4linux/system", "g4linux/desktop", "g4linux/apps", "g4linux/web"]   # (forge/image.sh's)
if "--sets" in args:
    SETS = args[args.index("--sets") + 1].split(",")
ASK_BUGZILLA = "--no-bugs" not in args
KERNEL = "sys-kernel/g4linux-kernel"
DEPKEYS = ["RDEPEND", "PDEPEND", "IDEPEND"]

trees = portage.db[portage.root]
vardb = trees["vartree"].dbapi
portdb = trees["porttree"].dbapi
settings = portage.config(clone=portage.settings)
ARCH = settings["ARCH"]
GENTOO = portdb.repositories["gentoo"].location


def installed(atom):
    try:
        return vardb.match(atom)
    except Exception:
        return []


def follow(depstr, use):
    """The atoms a dependency string asks for: an any-of group by its first installed choice."""
    try:
        tree = use_reduce(depstr, uselist=use, opconvert=True, token_class=Atom)
    except Exception:
        return []

    def met(x):
        if isinstance(x, list):
            if x and x[0] == "||":
                return any(met(y) for y in x[1:])
            return all(met(y) for y in x)
        return x.blocker or bool(installed(x))

    out = []

    def take(x):
        if isinstance(x, list):
            if x and x[0] == "||":
                for y in x[1:]:
                    if met(y):
                        take(y)
                        return
                return
            for y in x:
                take(y)
        elif not x.blocker:
            out.append(x)

    take(tree)
    return out


def own(cp):
    """One of ours as the tree has it now (newest ebuild): its version and what it needs (its
    DEPEND too: the libraries it links)."""
    cpvs = portdb.xmatch("match-all", cp)
    if not cpvs:
        return None, []
    best = portage.best(cpvs)
    s = portage.config(clone=settings)
    s.setcpv(best, mydb=portdb)
    vals = portdb.aux_get(best, DEPKEYS + ["DEPEND"])
    return best, follow(" ".join(vals), s["PORTAGE_USE"].split())


# ---- What the image keeps ----
system = load_default_config(settings, trees).getSets()["system"].getAtoms()
parent = {}                     # cpv -> what pulled it in (a cpv, or "@system")
notbuilt = []
q = deque([(Atom(str(a)), "@system") for a in system] + [(Atom(s), None) for s in SETS + [KERNEL]])
while q:
    atom, frm = q.popleft()
    if atom.cp.startswith("g4linux/") and (atom.cp in SETS or not installed(atom)):
        cpv, deps = own(atom.cp)
        if not cpv or cpv in parent:
            continue
        parent[cpv] = frm
        if not installed(atom):
            notbuilt.append(cpv)
        q.extend((d, cpv) for d in deps)
        continue
    for cpv in installed(atom):
        if cpv in parent:
            continue
        parent[cpv] = frm
        vals = vardb.aux_get(cpv, DEPKEYS + ["USE"])
        q.extend((d, cpv) for d in follow(" ".join(vals[:-1]), vals[-1].split()))

kept = sorted(c for c in parent if vardb.cpv_exists(c))
repo = {c: vardb.aux_get(c, ["repository"])[0] for c in kept}
from_gentoo = [c for c in kept if repo[c] == "gentoo"]
ours = [c for c in kept if repo[c] != "gentoo"]


def cp_of(cpv):
    return portage.cpv_getkey(cpv)


def top(cpv):
    """The set (or @system) a package is there for."""
    seen = set()
    while cpv not in seen:
        seen.add(cpv)
        p = parent.get(cpv)
        if p is None:
            break
        if p == "@system":
            return p
        cpv = p
    return cp_of(cpv)


def needed_by(cpv):
    p = parent.get(cpv)
    if p in (None, "@system"):
        return p or "itself"
    t = top(cpv)
    return cp_of(p) if cp_of(p) == t else f"{cp_of(p)} ({t})"


def dependants(cpvs):
    """Everything in the image that asks for one of CPVS (by its RDEPEND, PDEPEND, IDEPEND)."""
    want = {cp_of(c) for c in cpvs}
    out = set()
    for c in parent:
        if c in cpvs or not vardb.cpv_exists(c):
            continue
        vals = vardb.aux_get(c, DEPKEYS + ["USE"])
        if any(a.cp in want for a in follow(" ".join(vals[:-1]), vals[-1].split())):
            out.add(cp_of(c))
    return sorted(out)


def short(text, n):
    text = re.sub(r"\s+", " ", text).strip()
    return text if len(text) <= n else text[: n - 1].rsplit(" ", 1)[0] + "…"


# ---- 1. Masked, or gone from the tree ----
def mask_blocks(path):
    blocks, comment, atoms = [], [], []
    for line in open(path, encoding="utf-8"):
        line = line.strip()
        if not line or line.startswith("#"):
            if atoms:
                blocks.append((comment, atoms))
                comment, atoms = [], []
            if not line:
                comment = []
            elif not line.startswith("##"):
                comment.append(line.lstrip("#").strip())
        else:
            atoms.append(line)
    if atoms:
        blocks.append((comment, atoms))
    return blocks


masked = []                     # (cpv, removal date or "", reason, bugs, last rites?)
for comment, atoms in mask_blocks(os.path.join(GENTOO, "profiles/package.mask")):
    text = " ".join(comment)
    hit = set()
    for a in atoms:
        try:
            hit.update(c for c in installed(Atom(a)) if c in repo)
        except Exception:
            pass
    if not hit:
        continue
    last = bool(re.search(r"\bremov(al|ed)\b|last[- ]rite", text, re.I))
    when = re.search(r"remov\w*[^0-9]{0,25}(\d{4}-\d{2}-\d{2})", text, re.I)
    bugs = sorted(set(re.findall(r"(?:[Bb]ugs?\s*#?|#)(\d{5,7})\b", text)))
    why = " ".join(l for l in comment[1:] if not re.match(r"(?i)removal\b", l)) if comment else ""
    why = re.sub(r"(?i)\s*removal (on|in)[^.]*\.?", "", why)
    why = re.sub(r"\s*[Bb]ugs?\s*#?\d{5,7}[,.]?", "", why)
    for c in sorted(hit):
        masked.append((c, when.group(1) if when else "", short(why, 150), bugs, last))

gone = [c for c in from_gentoo if not portdb.cp_list(cp_of(c), mytree=GENTOO)]


def mask_action(cpv, last):
    users = dependants({cpv})
    ourselves = [u for u in users if u.startswith("g4linux/")]
    if not last:
        return ("Masked, not for removal: we unmask it knowingly (forge/portage/package.unmask); "
                "check the reason still holds, each release.")
    if repo[cpv] != "gentoo":
        return "We carry our own ebuild: keep it building, and plan for when its users move on."
    if users and users == ourselves:
        return f"Ours alone use it ({', '.join(users)}): take it out, or copy its ebuild into overlay/ before the date."
    return ("Follow its users' move off it with an update before the date; if we still need it then, "
            "copy its ebuild into overlay/.")


# ---- 2. Keywords ----
def has_kw(kws):
    return ARCH in kws or "~" + ARCH in kws


nokw = []                       # (cpv, the version we have, the tree's best, action)
for c in from_gentoo:
    cp = cp_of(c)
    vers = [v for v in portdb.cp_list(cp, mytree=GENTOO) if not v.endswith("-9999")]
    if not vers:
        continue
    kw = {v: portdb.aux_get(v, ["KEYWORDS"], mytree=GENTOO)[0].split() for v in vers}
    good = [v for v in vers if has_kw(kw[v])]
    mine = kw.get(c)
    have = ("gone from the tree" if mine is None else
            " ".join(k for k in mine if k.lstrip("~-") == ARCH) or "none")
    if not good:
        broken = any("-" + ARCH in k for k in kw.values())
        nokw.append((c, have, "no version with ppc" + (" (-ppc: marked broken)" if broken else ""),
                     "Ask Gentoo's ppc team to keyword it (it runs on the G4), keeping our "
                     "package.accept_keywords line until then; or carry it in overlay/."))
    elif mine is not None and not has_kw(mine):
        stable = [v for v in good if ARCH in kw[v]]
        best = portage.best(stable or good)
        nokw.append((c, have, f"{best.split('/')[1]}: {'ppc' if ARCH in kw[best] else '~ppc'}",
                     f"Move to {best.split('/')[1]} at the next build, or ask for this version to be keyworded."))


# ---- 3. No maintainer, with open bugs ----
def no_maintainer(cp):
    try:
        return not ET.parse(os.path.join(GENTOO, cp, "metadata.xml")).getroot().findall("maintainer")
    except (OSError, ET.ParseError):
        return False


orphans = sorted({cp_of(c) for c in kept if not cp_of(c).startswith(("g4linux/", "virtual/", "acct-"))
                  and no_maintainer(cp_of(c))})
bugs = {}
bugzilla_error = ""
if ASK_BUGZILLA and orphans:
    pat = {cp: re.compile(r"(?<![\w/+.-])[<>=~]*" + re.escape(cp) + r"(?:-\d[\w.*+-]*)?(?:[:\[][^\s]*)?(?![\w+/]|-[A-Za-z])")
           for cp in orphans}
    try:
        for i in range(0, len(orphans), 20):
            chunk = orphans[i:i + 20]
            query = urllib.parse.urlencode({
                "resolution": "---", "f1": "short_desc", "o1": "anywordssubstr", "v1": " ".join(chunk),
                "include_fields": "id,summary,severity,product,creation_time", "limit": "1000"})
            req = urllib.request.Request("https://bugs.gentoo.org/rest/bug?" + query,
                                         headers={"User-Agent": "g4linux-rot-watch/1"})
            with urllib.request.urlopen(req, timeout=90) as r:
                for b in json.load(r).get("bugs", []):
                    for cp in chunk:
                        if pat[cp].search(b["summary"]):
                            bugs.setdefault(cp, []).append(b)
            time.sleep(0.5)
    except Exception as e:
        bugzilla_error = str(e)[:200]

SEVERITY = {"blocker": 0, "critical": 1, "major": 2, "normal": 3, "minor": 4, "trivial": 5, "enhancement": 6}


def is_security(b):
    return b.get("product") == "Gentoo Security" or re.search(r"CVE-|vulnerab|security", b["summary"], re.I)


def is_build(b):
    return re.search(r"fails? to (build|compile|link)|build (fail|error)|compil|gcc[- ]?1\d|clang|C23|"
                     r"incompatible[- ]pointer|implicit|modern C|-Werror|lto|ld\.lld", b["summary"], re.I)


def orphan_action(bs):
    if any(is_security(b) for b in bs):
        return "Security bug open: check whether our build is affected, and patch it in forge/portage/patches/ if it is."
    if any(is_build(b) for b in bs):
        return "Fails to build with newer tools: a last-rites mask may follow; keep a fix in forge/portage/patches/ or a replacement in mind."
    if all(re.search(r"version bump|new version|bump", b["summary"], re.I) for b in bs):
        return "Only a version bump asked for: nothing to do unless we need the new release."
    return "No one looks after it in Gentoo: watch it; offer a fix upstream if it bites us."


# ---- The report ----
def when(path):
    try:
        stamp = open(path).read().strip()
        return time.strftime("%-d %B %Y", time.strptime(stamp[:16], "%a, %d %b %Y"))
    except (OSError, ValueError):
        return "unknown date"


setvers = ", ".join(c.split("/")[1] for c in parent if c.startswith("g4linux/") and cp_of(c) in SETS)
print("# Rot watch\n")
print(f"{time.strftime('%-d %B %Y')}. The build root's Gentoo tree of {when(os.path.join(GENTOO, 'metadata/timestamp.chk'))}; "
      f"G4 Linux's sets as the tree has them ({setvers}), the profile's system set and the kernel: "
      f"{len(from_gentoo)} packages from Gentoo and {len(ours)} of our own or our copies"
      + (f" ({len(notbuilt)} of ours not built yet)" if notbuilt else "") + ". "
      "Made by scripts/rot-watch.sh: run it with each release.\n")

print(f"## Masked in Gentoo ({len(masked)}), or gone from its tree ({len(gone)})\n")
if masked or gone:
    print("| Package | Removal | Gentoo's reason | Needed by | Suggested action |")
    print("|---|---|---|---|---|")
    for c, date, why, bs, last in sorted(masked, key=lambda m: (not m[4], m[1] or "9999", m[0])):
        ref = " ".join(f"[#{b}](https://bugs.gentoo.org/{b})" for b in bs)
        print(f"| {c} | {date or ('—' if last else 'not for removal')} | {why} {ref} | {needed_by(c)} | {mask_action(c, last)} |")
    for c in gone:
        print(f"| {c} | gone | Removed from the tree already. | {needed_by(c)} | "
              "Copy its last ebuild into overlay/ if we still need it, or replace it. |")
else:
    print("None.")
print()

print(f"## No ppc keyword ({len(nokw)})\n")
if nokw:
    print("| Package | Its ppc keyword | The tree's best for ppc | Needed by | Suggested action |")
    print("|---|---|---|---|---|")
    for c, have, tree, act in nokw:
        print(f"| {c} | {have} | {tree} | {needed_by(c)} | {act} |")
else:
    print("None.")
print()

with_bugs = sorted(bugs, key=lambda cp: (-len(bugs[cp]), cp))
print(f"## No maintainer, with open bugs ({len(with_bugs)} of the {len(orphans)} with no maintainer)\n")
if not ASK_BUGZILLA:
    print("Not asked (--no-bugs). Without a maintainer: " + ", ".join(orphans) + "\n")
elif bugzilla_error:
    print(f"bugs.gentoo.org didn't answer ({bugzilla_error}). Without a maintainer: " + ", ".join(orphans) + "\n")
elif with_bugs:
    print("| Package | Open bugs | The most pressing | Needed by | Suggested action |")
    print("|---|---|---|---|---|")
    byname = {cp_of(c): c for c in kept}
    for cp in with_bugs:
        bs = sorted(bugs[cp], key=lambda b: (not is_security(b), not is_build(b), SEVERITY.get(b["severity"], 3), -b["id"]))
        worst = "; ".join(f"[#{b['id']}](https://bugs.gentoo.org/{b['id']}) {short(b['summary'], 70)}" for b in bs[:2])
        print(f"| {cp} | {len(bs)} | {worst} | {needed_by(byname[cp])} | {orphan_action(bs)} |")
    print()
    rest = [cp for cp in orphans if cp not in bugs]
    if rest:
        print(f"No maintainer but no open bugs ({len(rest)}): " + ", ".join(rest) + ".\n")
else:
    print("None.\n")
