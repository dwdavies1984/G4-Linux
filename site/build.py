#!/usr/bin/env python3
"""Build the G4 Linux website: site/data/*.json + site/assets -> site/public.

    python3 site/build.py

Standard library only; nothing is fetched. site/update.sh rescans the build
for package versions first, then runs this, then deploys site/public.
To look at the result:  python3 -m http.server -d site/public 8000

The words are in data/site.json and data/tech.json, the featured packages in
data/catalog.json, the screenshots in data/gallery.json, the Macs in
data/machines.json. packages.json and release.json are generated.
"""
import datetime
import hashlib
import html
import json
import os
import re
import shutil
import sys

SITE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(SITE, "data")
ASSETS = os.path.join(SITE, "assets")
OUT = os.path.join(SITE, "public")
# Files served under their own names; everything else gets a content hash in
# its name, so browsers may cache it for good (see vercel.json).
FIXED = {"favicon.svg", "apple-touch-icon.png", "og.jpg"}
MONTHS = ["January", "February", "March", "April", "May", "June", "July",
          "August", "September", "October", "November", "December"]
COMING = "Coming in the first release"


def load(name, default=None):
    path = os.path.join(DATA, name)
    if not os.path.exists(path):
        if default is not None:
            return default
        sys.exit("build: %s is missing" % os.path.relpath(path))
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def esc(text):
    return html.escape(str(text), quote=True)


def attr(text):
    """Text for an attribute: no tags, quotes escaped."""
    return esc(re.sub(r"<[^>]+>", "", str(text)))


def nice_date(iso):
    try:
        d = datetime.date.fromisoformat(iso[:10])
    except (TypeError, ValueError):
        return iso or ""
    return "%d %s %d" % (d.day, MONTHS[d.month - 1], d.year)


def human_size(n):
    for unit in ("bytes", "KB", "MB", "GB"):
        if n < 1000 or unit == "GB":
            return ("%d %s" if unit == "bytes" else "%.0f %s") % (n, unit)
        n /= 1000.0


def display_version(ver):
    """A Gentoo version as people write it: 16.2.1_p20260926 -> 16.2.1,
    8.1.3-r1 -> 8.1.3, 10.6_p2 -> 10.6, 1.0_rc2 -> 1.0-rc2."""
    if not ver:
        return ""
    v = re.sub(r"-r\d+$", "", ver)
    v = re.sub(r"_(alpha|beta|pre|rc)(\d*)", r"-\1\2", v)
    return re.sub(r"_p\d*", "", v)


def major_minor(ver):
    v = display_version(ver)
    m = re.match(r"(\d+)(?:\.(\d+))?", v)
    if not m:
        return v
    return m.group(1) + ("." + m.group(2) if m.group(2) else "")


PLACEHOLDER = re.compile(
    r"\{(v|mm|maj):([A-Za-z0-9+_.-]+/[A-Za-z0-9+_.-]+|kernel)\}"
    r"|\{(kernel|kernel_mm|kernel_compiler|cflags|g4_tuned|updated|iso)\}")


def md_inline(t):
    """`code`, **bold**, [text](url) and bare https:// links, on escaped text."""
    t = esc(t)
    codes = []
    def keep(m):
        codes.append("<code>%s</code>" % m.group(1)); return "\x00%d\x00" % (len(codes) - 1)
    t = re.sub(r"`([^`]+)`", keep, t)
    t = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", t)
    t = re.sub(r"\[([^\]]+)\]\((https?://[^)\s]+)\)", r'<a href="\2">\1</a>', t)
    t = re.sub(r'(?<!href=")(?<!">)(https?://[^\s<]+[^\s<.,;:)])', r'<a href="\1">\1</a>', t)
    return re.sub(r"\x00(\d+)\x00", lambda m: codes[int(m.group(1))], t)


def md_html(text, skip_sections=(), skip_paras=()):
    """The release notes' Markdown: paragraphs, ## headings, - lists (nested by indent).
    Sections whose heading is in skip_sections, and paragraphs starting with one of
    skip_paras, are left out (they repeat on every release)."""
    out, para, stack, skipping = [], [], [], False
    def flush_para():
        if para:
            t = " ".join(para)
            if not any(t.startswith(x) for x in skip_paras):
                out.append("<p>%s</p>" % md_inline(t))
            para.clear()
    def close_lists(depth=0):
        while len(stack) > depth:
            out.append("</li></ul>"); stack.pop()
    for raw in text.replace("\r", "").split("\n"):
        line = raw.rstrip()
        h = re.match(r"^#{1,6}\s+(.*)", line)
        if h:
            flush_para(); close_lists()
            skipping = h.group(1).strip() in skip_sections
            if not skipping:
                out.append("<h3>%s</h3>" % md_inline(h.group(1).strip()))
            continue
        if skipping:
            continue
        li = re.match(r"^(\s*)[-*]\s+(.*)", line)
        if li:
            flush_para()
            depth = len(li.group(1).expandtabs(2)) // 2 + 1
            if depth > len(stack):
                while len(stack) < depth:
                    out.append("<ul><li>"); stack.append(1)
            else:
                close_lists(depth); out.append("</li><li>")
            out.append(md_inline(li.group(2)))
            continue
        if not line.strip():
            flush_para(); close_lists(); continue
        if stack:                          # a list item's continuation line
            out.append(" " + md_inline(line.strip())); continue
        para.append(line.strip())
    flush_para(); close_lists()
    return "\n".join(out).replace("<ul><li></li><li>", "<ul><li>")


def store_tested(text):
    """The App Store's catalogue without the apps marked "untested = true"
    (not tried on a real Mac yet): the website serves only the tried ones."""
    parts = re.split(r"(?m)^(?=\[)", text)
    keep = [p for p in parts if not re.search(r"(?m)^untested\s*=\s*true\s*$", p)]
    return "".join(keep)


class Page:
    def __init__(self):
        self.site = load("site.json")
        self.tech = load("tech.json")
        self.catalog = load("catalog.json")
        self.gallery = load("gallery.json")
        self.machines = load("machines.json")
        self.pk = load("packages.json")
        self.release = load("release.json", {"latest": None})
        # Package updates staged on GitHub but never offered on their own (their changes
        # went out in the next update, whose notes include them): left off the site.
        never = set(self.site.get("releases", {}).get("never_out", []))
        if self.release.get("history"):
            self.release["history"] = [h for h in self.release["history"] if not (
                h["kind"] == "update" and "%s.%d" % (h["version"], h["update"]) in never)]
        self.urls = {}
        self.warnings = []

    # ------------------------------------------------------------ data

    def pkg(self, atom):
        """(version, status) of a package, or of "kernel"; (None, None) if unknown."""
        if atom == "kernel":
            k = self.pk.get("kernel", {})
            return k.get("version"), ("built" if k.get("built") else "coming")
        p = self.pk.get("packages", {}).get(atom)
        if not p or not p.get("version"):
            return None, None
        return p["version"], p["status"]

    def fill(self, text):
        """Put versions and counts into a piece of text."""
        def sub(m):
            if m.group(1):
                ver, _ = self.pkg(m.group(2))
                if not ver:
                    sys.exit("build: no version for %s: add it to data/catalog.json or "
                             "data/tech.json and run site/update.sh" % m.group(2))
                if m.group(1) == "maj":
                    return major_minor(ver).split(".")[0]
                return display_version(ver) if m.group(1) == "v" else major_minor(ver)
            k = self.pk.get("kernel", {})
            return {
                "kernel": display_version(k.get("version", "")),
                "kernel_mm": major_minor(k.get("version", "")),
                "kernel_compiler": re.sub(r"^GCC (\d+\.\d+)\.\d+$", r"GCC \1", k.get("compiler") or "GCC"),
                "cflags": self.pk.get("cflags", ""),
                "g4_tuned": "{:,}".format(self.pk.get("counts", {}).get("g4_tuned", 0)),
                "updated": nice_date(self.pk.get("generated", "")),
                "iso": esc(((self.release.get("latest") or {}).get("iso") or {}).get("name") or "g4linux.iso"),
            }[m.group(3)]
        out = PLACEHOLDER.sub(sub, text or "")
        left = re.findall(r"\{[a-z_]+(?::[^}]*)?\}", out)
        if left:
            self.warnings.append("unknown placeholder(s) %s in: %s" % (", ".join(left), text[:60]))
        return out

    # ---------------------------------------------------------- assets

    def publish_assets(self):
        if os.path.isdir(OUT):
            shutil.rmtree(OUT)
        os.makedirs(OUT)
        for root, _, files in os.walk(ASSETS):
            for name in sorted(files):
                if name.startswith("."):
                    continue
                src = os.path.join(root, name)
                rel = os.path.relpath(src, ASSETS).replace(os.sep, "/")
                if rel in FIXED:
                    dst = rel
                else:
                    with open(src, "rb") as f:
                        digest = hashlib.sha256(f.read()).hexdigest()[:10]
                    stem, ext = os.path.splitext(rel)
                    dst = "a/%s.%s%s" % (stem, digest, ext)
                os.makedirs(os.path.dirname(os.path.join(OUT, dst)) or OUT, exist_ok=True)
                shutil.copyfile(src, os.path.join(OUT, dst))
                self.urls[rel] = "/" + dst
        # The App Store's shelves, at a fixed address: Macs fetch the latest from here.
        with open(os.path.join(SITE, "..", "shell", "store.conf")) as f:
            open(os.path.join(OUT, "store.conf"), "w").write(store_tested(f.read()))

    def url(self, rel):
        if rel not in self.urls:
            sys.exit("build: site/assets/%s is missing (python3 site/tools/images.py makes the pictures)" % rel)
        return self.urls[rel]

    def has(self, rel):
        return rel in self.urls

    def picture(self, base, widths, sizes, alt, size, fallback, eager=False, cls=""):
        """<picture> with WebP at several widths and a JPEG for older browsers."""
        srcset = ", ".join("%s %dw" % (self.url("%s-%d.webp" % (base, w)), w)
                           for w in widths if self.has("%s-%d.webp" % (base, w)))
        how = 'fetchpriority="high"' if eager else 'loading="lazy" decoding="async"'
        return ('<picture%s><source type="image/webp" srcset="%s" sizes="%s">'
                '<img src="%s" width="%d" height="%d" alt="%s" %s></picture>'
                % (' class="%s"' % cls if cls else "", srcset, sizes,
                   self.url("%s-%d.jpg" % (base, fallback)), size[0], size[1], attr(alt), how))

    # -------------------------------------------------------- sections

    def head_html(self):
        s = self.site
        title = esc(s["title"])
        desc = attr(self.fill(s["description"]))
        url = s["url"].rstrip("/")
        return """<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>%(title)s</title>
<meta name="description" content="%(desc)s">
<meta name="color-scheme" content="light dark">
<meta name="theme-color" content="#0b0b0f">
<link rel="canonical" href="%(url)s/">
<link rel="icon" href="/favicon.svg" type="image/svg+xml">
<link rel="apple-touch-icon" href="/apple-touch-icon.png">
<meta property="og:type" content="website">
<meta property="og:site_name" content="G4 Linux">
<meta property="og:title" content="%(title)s">
<meta property="og:description" content="%(desc)s">
<meta property="og:url" content="%(url)s/">
<meta property="og:image" content="%(url)s/og.jpg">
<meta property="og:image:width" content="1200">
<meta property="og:image:height" content="630">
<meta property="og:image:alt" content="A 12-inch PowerBook G4 running G4 Linux">
<meta name="twitter:card" content="summary_large_image">
<link rel="stylesheet" href="%(css)s">
<script src="%(js)s" defer></script>
</head>
""" % {"title": title, "desc": desc, "url": url,
       "css": self.url("style.css"), "js": self.url("site.js")}

    def header_html(self, home=""):
        """home="" on the home page; "/" on another page, so the anchors lead back to it."""
        s = self.site
        # An anchor on the home page, a page of the site (/releases), or a full address (the guide).
        def href(i):
            return i if ("://" in i or i.startswith("/")) else home + "#" + i
        links = "".join('<a href="%s">%s</a>' % (esc(href(i)), esc(t)) for i, t in s["nav"])
        return """<a class="skip" href="#main">Skip to the content</a>
<header class="site-header">
  <div class="wrap bar">
    <a class="brand" href="%s#top"><img src="%s" alt="" width="38" height="21"><span>G4 Linux</span></a>
    <nav class="nav" aria-label="On this page">%s</nav>
    <a class="button small primary" href="%s#download">Download</a>
  </div>
</header>
""" % (home, self.url("img/g4.svg"), links, home)

    def local_date(self, iso):
        """A GitHub time as the date in New Zealand, where G4 Linux is made."""
        try:
            from zoneinfo import ZoneInfo
            t = datetime.datetime.fromisoformat(iso.replace("Z", "+00:00"))
            t = t.astimezone(ZoneInfo(self.site["releases"].get("timezone", "Pacific/Auckland")))
            return "%d %s %d" % (t.day, MONTHS[t.month - 1], t.year)
        except Exception:
            return nice_date(iso)

    def release_note(self, pending):
        latest = self.release.get("latest")
        if not latest:
            return '<p class="release-note"><span class="dot" aria-hidden="true"></span>%s</p>' % pending
        bits = [esc(latest.get("name") or latest.get("tag") or "Latest release")]
        if latest.get("published"):
            bits.append(esc(nice_date(latest["published"])))
        # The newest Software Update for this release, if it has had one: a link to its notes.
        ups = [h for h in self.release.get("history") or []
               if h["kind"] == "update" and "v" + h["version"] == latest.get("tag")]
        if ups:
            u = max(ups, key=lambda h: h["update"])
            bits.append('<a href="/releases#v%s-%d">%s</a>' % (
                esc(u["version"]), u["update"], esc(self.site["releases"]["latest_update"].format(
                    n=u["update"], date=self.local_date(u["published"])))))
        iso = latest.get("iso")
        if iso and iso.get("size"):
            bits.append("ISO, " + human_size(iso["size"]))
        allrel = (' · <a href="/releases">%s</a>' % esc(self.site["releases"]["all_link"])
                  if self.release.get("history") else "")
        return ('<p class="release-note is-out"><span class="dot" aria-hidden="true"></span><span>%s'
                '<span class="downloads" data-downloads hidden></span>%s</span></p>' % (" · ".join(bits), allrel))

    def figure_version(self, f, full=False):
        ver, status = self.pkg(f["atom"])
        if not ver:
            sys.exit("build: no version for %s (run site/update.sh)" % f["atom"])
        return (display_version(ver) if full or f.get("show") == "full" else major_minor(ver)), status

    def hero_html(self):
        s, h = self.site, self.site["hero"]
        specs = []
        for f in self.tech["figures"]:
            ver, _ = self.figure_version(f, full=True)
            specs.append("<li><span>%s</span> %s</li>" % (esc(f["name"]), esc(ver)))
        art = ""
        if self.has("img/hero-1000.webp"):
            art = self.picture("img/hero", [1000, 1600], "(min-width: 960px) 58vw, 100vw",
                               h["image_alt"], (1600, 1200), 1000, eager=True)
        return """<section class="hero band-dark" id="top">
  <div class="wrap hero-grid">
    <div class="hero-head">
      <p class="eyebrow">%(eyebrow)s</p>
      <h1>%(headline)s</h1>
    </div>
    <div class="hero-text">
      <p class="lede">%(lede)s</p>
      <div class="actions">
        %(dlink)s
        <a class="button ghost large" href="%(repo)s">%(src)s <span aria-hidden="true">→</span></a>
      </div>
      %(note)s
    </div>
    <figure class="hero-art">%(art)s</figure>
  </div>
  <div class="spec-strip"><ul class="wrap" aria-label="Versions">%(specs)s</ul></div>
</section>
""" % {"eyebrow": h["eyebrow"], "headline": h["headline"], "lede": self.fill(h["lede"]),
       "download": esc(s["download"]), "dl": h["download"], "repo": esc(s["repo"]),
       "dlink": self.download_link(h["download"], "button primary large"),
       "src": h["source"], "note": self.release_note(h["pending"]), "art": art,
       "specs": "".join(specs)}

    def video_frame(self, v):
        return """<div class="video-frame"><iframe src="https://www.youtube-nocookie.com/embed/%s?rel=0" title="%s" loading="lazy"
      allow="accelerometer; encrypted-media; gyroscope; picture-in-picture; fullscreen" allowfullscreen></iframe></div>""" % (
            esc(v["youtube"]), esc(v.get("title", "G4 Linux")))

    def video_html(self):
        v = self.site.get("video") or {}
        if not v.get("youtube"):
            return ""
        return """<section class="section video" id="video">
  <div class="wrap">
    %s
    <p class="video-caption">%s</p>
  </div>
</section>
""" % (self.video_frame(v), esc(v.get("caption", "")))

    def whatsnew_html(self):
        """The newest release: its film (YouTube, or the MP4 from site/assets until it's there)
        and the sections of its notes that say what's new."""
        w = self.site.get("whatsnew") or {}
        if not w.get("version"):
            return ""
        if w.get("youtube"):
            film = self.video_frame({"youtube": w["youtube"], "title": w.get("film_title", "")})
        elif w.get("film") and self.has(w["film"]):
            poster = ' poster="%s"' % self.url(w["poster"]) if w.get("poster") and self.has(w["poster"]) else ""
            film = ('<div class="video-frame"><video controls playsinline preload="none"%s title="%s">'
                    '<source src="%s" type="video/mp4"></video></div>') % (
                poster, esc(w.get("film_title", "")), self.url(w["film"]))
        else:
            film = ""
        notes = ""
        path = os.path.join(SITE, "..", w.get("notes", ""))
        if w.get("notes") and os.path.isfile(path):
            text, keep, out = open(path).read(), set(w.get("sections", [])), []
            take = False
            for line in text.split("\n"):
                if line.startswith("## "):
                    take = line[3:].strip() in keep
                if take:
                    out.append(line)
            notes = md_html("\n".join(out))
        return """<section class="section whatsnew" id="new">
  <div class="wrap">
    <p class="eyebrow">%s</p>
    <h2>%s</h2>
    <p class="lede">%s</p>
    %s
    <p class="video-caption">%s</p>
    <div class="whatsnew-notes">%s</div>
    <p class="whatsnew-more"><a href="/releases#v%s">%s</a></p>
  </div>
</section>
""" % (esc(w.get("eyebrow", "")), esc(w.get("headline", "")), esc(w.get("intro", "")), film,
       esc(w.get("caption", "")), notes, esc(w["version"]), esc(w.get("more", "")))

    def section_head(self, part, tag="h2"):
        p = self.site[part]
        intro = '<p class="intro">%s</p>' % self.fill(p["intro"]) if p.get("intro") else ""
        return ('<header class="section-head"><p class="eyebrow">%s</p><%s>%s</%s>%s</header>'
                % (p["eyebrow"], tag, self.fill(p["headline"]), tag, intro))

    def tech_html(self):
        cards = []
        for f in self.tech["figures"]:
            ver, status = self.figure_version(f)
            badge = '<p class="badge">%s</p>' % COMING if status == "coming" else ""
            cards.append("""<article class="figure c-%s">
  <p class="figure-name">%s</p>
  <p class="figure-num">%s</p>
  <h3>%s</h3>
  <p>%s</p>%s
</article>""" % (esc(f.get("colour", "blue")), esc(f["name"]), esc(ver),
                 self.fill(f["title"]), self.fill(f["text"]), badge))
        stats = "".join('<li><strong>%s</strong><span>%s</span></li>'
                        % (self.fill(x["value"]), self.fill(x["label"])) for x in self.tech.get("stats", []))
        return """<section class="section" id="tech">
  <div class="wrap">
    %s
    <div class="figures">%s</div>
    <ul class="stats">%s</ul>
  </div>
</section>
""" % (self.section_head("tech"), "".join(cards), stats)

    def security_html(self):
        t = self.tech["transcript"]
        lines = []
        for line in t["lines"]:
            text = esc(line)
            for word in t.get("highlight", []):
                text = text.replace(esc(word), "<mark>%s</mark>" % esc(word))
            lines.append(text)
        code = '<span class="prompt">$</span> %s\n%s' % (esc(t["command"]), "\n".join(lines))
        cards = "".join('<article class="card"><h3>%s</h3><p>%s</p></article>'
                        % (self.fill(c["title"]), self.fill(c["text"])) for c in self.tech["security"])
        return """<section class="section band-dark" id="security">
  <div class="wrap split">
    %s
    <figure class="terminal">
      <div class="terminal-bar" aria-hidden="true"><i></i><i></i><i></i><span>Terminal</span></div>
      <pre><code>%s</code></pre>
      <figcaption>%s</figcaption>
    </figure>
  </div>
  <div class="wrap cards">%s</div>
</section>
""" % (self.section_head("security"), code, self.fill(t["caption"]), cards)

    def tuned_html(self):
        p = self.site["tuned"]
        chip = ""
        if self.has("img/altivec-1024.webp"):
            chip = self.picture("img/altivec", [640, 1024], "(min-width: 960px) 44vw, 100vw",
                                p["image_alt"], (1024, 768), 1024)
        points = "".join("<li><strong>%s</strong> %s</li>" % (self.fill(x["title"]), self.fill(x["text"]))
                         for x in self.tech["tuned"])
        return """<section class="section alt" id="tuned">
  <div class="wrap split tuned">
    <figure class="chip">%s</figure>
    <div>
      %s
      <pre class="flags"><code><span class="k">CFLAGS</span>="%s"</code></pre>
      <ul class="points">%s</ul>
    </div>
  </div>
</section>
""" % (chip, self.section_head("tuned"), esc(self.pk.get("cflags", "")), points)

    def desktop_html(self):
        p = self.site["desktop"]
        slides = self.gallery["slides"]
        n = len(slides)
        figs = []
        for i, s in enumerate(slides):
            base = "img/shot-%s" % s["id"]
            if not self.has(base + "-1024.webp"):
                self.warnings.append("no pictures for screenshot %r (run python3 site/tools/images.py)" % s["id"])
                continue
            pic = self.picture(base, [640, 1024], "(min-width: 1100px) 1024px, 88vw",
                               "%s: %s" % (s["title"], s["text"]), (1024, 768), 1024)
            figs.append("""<figure class="slide" id="shot-%s" role="group" aria-roledescription="slide" aria-label="%d of %d: %s">
  %s
  <figcaption><strong>%s</strong> %s</figcaption>
</figure>""" % (esc(s["id"]), i + 1, n, attr(s["title"]), pic, s["title"], s["text"]))
        return """<section class="section" id="desktop">
  <div class="wrap">%s</div>
  <div class="gallery" data-gallery>
    <div class="gallery-track" tabindex="0" role="region" aria-roledescription="carousel" aria-label="Screenshots of G4 Linux">
      %s
    </div>
    <div class="wrap gallery-controls">
      <button class="round" type="button" data-prev aria-label="Previous screenshot"><span aria-hidden="true">←</span></button>
      <p class="gallery-count" aria-live="polite"><span data-index>1</span> / %d</p>
      <button class="round" type="button" data-next aria-label="Next screenshot"><span aria-hidden="true">→</span></button>
    </div>
  </div>
  <div class="wrap notes">
    <p>%s</p>
    <p>%s</p>
  </div>%s
</section>
""" % (self.section_head("desktop"), "\n".join(figs), len(figs), p["look_note"], p["honest_note"], self.desktop_video(p))

    def desktop_video(self, p):
        v = p.get("video") or {}
        if not v.get("youtube"):
            return ""
        return """
  <div class="wrap desktop-video" id="effects">
    <h3>%s</h3>
    <p>%s</p>
    %s
  </div>""" % (self.fill(v["headline"]), self.fill(v["text"]), self.video_frame(v))

    def source_url(self, path):
        kind = "tree" if path.endswith("/") else "blob"
        return "%s/%s/main/%s" % (self.site["repo"].rstrip("/"), kind, path.rstrip("/"))

    def engineering_html(self):
        p = self.site["engineering"]
        notes = []
        for i, e in enumerate(self.tech["engineering"]):
            links = []
            for path in e.get("sources", []):
                name = path.rstrip("/").split("/")[-1] + ("/" if path.endswith("/") else "")
                links.append('<a href="%s" title="%s"><code>%s</code></a>'
                             % (esc(self.source_url(path)), attr(path), esc(name)))
            src = ('<p class="sources"><span>%s</span> %s</p>' % (p["source_label"], " ".join(links))
                   if links else "")
            notes.append("""<article class="note">
  <p class="note-num">%02d</p>
  <h3>%s</h3>
  <p>%s</p>
  %s
</article>""" % (i + 1, self.fill(e["title"]), self.fill(e["text"]), src))
        return """<section class="section band-dark" id="under-the-hood">
  <div class="wrap">
    %s
    <div class="notes-grid">%s</div>
  </div>
</section>
""" % (self.section_head("engineering"), "".join(notes))

    def roadmap_html(self):
        p = self.site["roadmap"]
        steps = "".join('<li><h3>%s</h3><p>%s</p></li>' % (self.fill(s["title"]), self.fill(s["text"]))
                        for s in p["steps"])
        return """<section class="section" id="roadmap">
  <div class="wrap">
    <header class="section-head"><p class="eyebrow">%s</p><h2>%s</h2></header>
    <ol class="roadmap">%s</ol>
  </div>
</section>
""" % (p["eyebrow"], self.fill(p["headline"]), steps)

    def community_html(self):
        p, s = self.site["community"], self.site
        cards = "".join('<article class="card"><h3>%s</h3><p>%s</p></article>'
                        % (self.fill(c["title"]), self.fill(c["text"])) for c in p["cards"])
        return """<section class="section" id="community">
  <div class="wrap">
    %s
    <div class="cards community-cards">%s</div>
    <div class="actions">
      <a class="button primary large" href="%s">%s <span aria-hidden="true">→</span></a>
      <a class="button large" href="%s">%s</a>
    </div>
  </div>
</section>
""" % (self.section_head("community"), cards, esc(s["discussions"]), p["discussions_button"],
       esc(s["issues"]), p["issues_button"])

    def package_item(self, item):
        atom = item.get("atom")
        ver, status = self.pkg(atom) if atom else (None, None)
        if atom and not ver:
            self.warnings.append("no version for %s (run site/update.sh)" % atom)
        if item.get("own"):
            tag = '<span class="pkg-ver own">G4 Linux</span>'
        elif ver:
            tag = '<span class="pkg-ver">%s</span>' % esc(display_version(ver))
        else:
            tag = ""
        text = self.fill(item.get("text", ""))
        badge = '<span class="badge">%s</span>' % COMING if status == "coming" else ""
        return '<li class="pkg%s"><span class="pkg-name">%s</span>%s%s%s</li>' % (
            " is-coming" if status == "coming" else "", item["name"], tag,
            '<span class="pkg-text">%s</span>' % text if text else "", badge)

    def packages_html(self):
        p = self.site["packages"]
        groups = []
        for g in self.catalog["groups"]:
            groups.append('<section class="group" id="pkg-%s"><h3>%s</h3><ul class="pkg-list">%s</ul></section>'
                          % (esc(g["id"]), g["title"], "".join(self.package_item(i) for i in g["items"])))
        sets, total = [], 0
        for s in self.pk.get("sets", []):
            rows = []
            for atom in s["packages"]:
                ver, status = self.pkg(atom)
                rows.append('<li%s><code>%s</code><span>%s%s</span></li>' % (
                    ' class="is-coming"' if status == "coming" else "", esc(atom),
                    esc(display_version(ver)) if ver else "",
                    ' <em>coming</em>' if status == "coming" else ""))
            total += len(rows)
            sets.append('<section class="set"><h4><code>%s</code> <span>%s</span></h4><ul>%s</ul></section>'
                        % (esc(s["set"]), esc(s.get("description", "")), "".join(rows)))
        return """<section class="section" id="packages">
  <div class="wrap">
    %s
    <div class="groups">%s</div>
    <details class="all-sets">
      <summary><span>%s</span> <small>%d packages</small></summary>
      <p>%s</p>
      <div class="sets">%s</div>
    </details>
  </div>
</section>
""" % (self.section_head("packages"), "".join(groups), p["all_title"], total,
       self.fill(p["all_intro"]), "".join(sets))

    def macs_html(self):
        """Every G4 laptop, one row per graphics chip: its 3D and whether the team has
        run it (Tested) or owners' reports are wanted (Help us test)."""
        p = self.site["macs"]
        gl, st = p["gl_labels"], p["status_labels"]
        rows = []
        for m in self.machines["models"]:
            note = '<span class="model-note">%s</span>' % m["note"] if m.get("note") else ""
            rows.append("""<tr class="is-%s">
  <th scope="row"><span class="model">%s</span>%s</th>
  <td class="yrs">%s</td>
  <td>%s</td>
  <td><span class="gl gl-%s">%s</span></td>
  <td><span class="status st-%s">%s</span></td>
</tr>""" % (m["status"], m["name"], note, m["years"], m["graphics"], m["gl"], gl[m["gl"]], m["status"], st[m["status"]]))
        heads = "".join('<th scope="col">%s</th>' % c for c in p["columns"])
        return """<section class="section alt" id="macs">
  <div class="wrap">
    %s
    <div class="models-wrap"><table class="models">
      <thead><tr>%s</tr></thead>
      <tbody>%s</tbody>
    </table></div>
    <p class="models-help">%s</p>
    <p class="fine">%s</p>
    <p class="fine">%s</p>
  </div>
</section>
""" % (self.section_head("macs"), heads, "".join(rows), self.fill(p["help"]), self.fill(p["gl_note"]), self.fill(p["note"]))

    def dream_html(self):
        d = self.site["dream"]
        paras = "".join("<p>%s</p>" % self.fill(x) for x in d["paragraphs"])
        return """<section class="section band-dark dream" id="dream">
  <div class="wrap narrow">
    <p class="eyebrow">%s</p>
    <h2>%s</h2>
    <p class="statement">%s</p>
    %s
  </div>
</section>
""" % (d["eyebrow"], d["headline"], self.fill(d["statement"]), paras)

    def made_html(self):
        m = self.site.get("made")
        if not m:
            return ""
        paras = "".join("<p>%s</p>" % self.fill(x) for x in m["paragraphs"])
        items = "".join(
            '<li><strong>%s</strong> %s <a href="%s">Read the fix</a></li>' % (esc(t), esc(body), esc(self.source_url(path)))
            for t, body, path in m.get("examples", []))
        return """<section class="section made" id="made">
  <div class="wrap narrow">
    <p class="eyebrow">%s</p>
    <h2>%s</h2>
    <p class="statement">%s</p>
    %s
    <h3>%s</h3>
    <ul class="made-list">%s</ul>
  </div>
</section>
""" % (m["eyebrow"], m["headline"], self.fill(m["statement"]), paras, esc(m.get("examples_title", "")), items)

    def download_link(self, label, cls, in_get=False):
        """The disc's download button, or, while download_paused is set, a pointer to the
        message in #download (and the message itself there)."""
        p = self.site.get("download_paused")
        if not p:
            return '<a class="%s" href="%s">%s</a>' % (cls, esc(self.site["download"]), label)
        if in_get:
            return '<p class="download-paused"><strong>%s.</strong> %s</p>' % (esc(p["button"]), esc(p["text"]))
        return '<a class="%s" href="#download">%s</a>' % (cls, esc(p["button"]))

    def get_html(self):
        g, s = self.site["get"], self.site
        cmds = "\n".join('<span class="prompt">$</span> %s' % esc(c) for c in g["source_commands"])
        return """<section class="section alt" id="download">
  <div class="wrap">
    <header class="section-head"><p class="eyebrow">%(eyebrow)s</p><h2>%(headline)s</h2></header>
    <div class="get">
      <article class="get-card download">
        <h3>%(dt)s</h3>
        <p>%(dtext)s</p>
        %(dlink)s
        %(note)s
      </article>
      <article class="get-card">
        <h3>%(st)s</h3>
        <p>%(stext)s</p>
        <pre class="commands"><code>%(cmds)s</code></pre>
        <a class="button large" href="%(repo)s">%(sbutton)s <span aria-hidden="true">→</span></a>
      </article>
    </div>
    %(guide)s
  </div>
</section>
""" % {"eyebrow": g["eyebrow"], "headline": g["headline"], "dt": g["download_title"],
       "dtext": self.fill(g["download_text"]), "download": esc(s["download"]),
       "dbutton": g["download_button"], "note": self.release_note(g["pending"]),
       "dlink": self.download_link(g["download_button"], "button primary large", in_get=True),
       "st": g["source_title"], "stext": self.fill(g["source_text"]), "cmds": cmds,
       "repo": esc(s["repo"]), "sbutton": g["source_button"], "guide": self.guide_html(g)}

    def guide_html(self, g):
        """The ways to start G4 Linux (a CD, a USB stick), each as numbered steps.
        A step is text, or {"text": ..., "commands": [...]} with Terminal commands under it."""
        if not g.get("methods"):
            return ""
        cards = []
        for m in g["methods"]:
            steps = []
            for st in m["steps"]:
                if isinstance(st, str):
                    st = {"text": st}
                cmds = ""
                if st.get("commands"):
                    cmds = '<pre class="commands"><code>%s</code></pre>' % "\n".join(
                        '<span class="prompt">$</span> %s' % self.fill(esc(c)) for c in st["commands"])
                steps.append("<li><p>%s</p>%s</li>" % (self.fill(st["text"]), cmds))
            note = '<p class="method-note">%s</p>' % self.fill(m["note"]) if m.get("note") else ""
            cards.append('<article class="get-card method" id="%s">\n        <h3>%s</h3>\n'
                         '        <ol class="steps">%s</ol>\n        %s\n      </article>'
                         % (esc(m["id"]), m["title"], "".join(steps), note))
        after = '<p class="guide-after">%s</p>' % self.fill(g["guide_after"]) if g.get("guide_after") else ""
        return """<div class="get get-guide">
      <header class="guide-head"><h3>%s</h3><p>%s</p></header>
      %s
      %s
    </div>""" % (g["guide_title"], self.fill(g["guide_text"]), "\n      ".join(cards), after)

    def footer_html(self):
        f, s = self.site["footer"], self.site
        return """<footer class="site-footer band-dark">
  <div class="wrap">
    <div class="footer-top">
      <a class="brand" href="#top"><img src="%s" alt="" width="38" height="21"><span>G4 Linux</span></a>
      <p>%s<br>%s</p>
    </div>
    <p>%s</p>
    <p>%s</p>
    <p>%s</p>
    <p class="meta">Packages updated %s · <a href="/releases">Releases</a> · <a href="%s">G4 Linux on GitHub</a> · <a href="%s">Discussions</a> · <a href="%s">Report a bug</a></p>
  </div>
</footer>
""" % (self.url("img/g4.svg"), f["tagline"], esc(f.get("made_by", "")), f["licence"], f["trademarks"], f["privacy"],
       esc(nice_date(self.pk.get("generated", ""))), esc(s["repo"]), esc(s["discussions"]),
       esc(s["issues"]))

    # ----------------------------------------------------------- pages

    def index(self):
        return "".join([
            self.head_html(), "<body>\n", self.header_html(), '<main id="main">\n',
            self.hero_html(), self.whatsnew_html(), self.video_html(), self.made_html(), self.tech_html(), self.security_html(), self.desktop_html(),
            self.tuned_html(), self.engineering_html(), self.packages_html(), self.macs_html(),
            self.dream_html(), self.roadmap_html(), self.get_html(), self.community_html(),
            "</main>\n", self.footer_html(), "</body>\n</html>\n"])

    def releases_page(self):
        """Every release and update as it went out, newest first, with its notes:
        from GitHub (data/release.json's history, written by tools/release.py)."""
        r = self.site["releases"]
        hist = self.release.get("history") or []
        try:
            from zoneinfo import ZoneInfo
            tz = ZoneInfo(r.get("timezone", "Pacific/Auckland"))
        except Exception:
            tz = datetime.timezone.utc
        def when(iso):
            t = datetime.datetime.fromisoformat(iso.replace("Z", "+00:00")).astimezone(tz)
            hour = t.strftime("%I").lstrip("0")
            return t, "%s %d %s %d, %s:%s %s" % (t.strftime("%A"), t.day, t.strftime("%B"), t.year,
                                               hour, t.strftime("%M"), t.strftime("%p").lower())
        items = []
        for h in hist:
            t, shown = when(h["published"])
            if h["kind"] == "update":
                title = "%s, update %d" % (h["version"], h["update"])
                badge = '<span class="rel-kind upd">%s</span>' % esc(r["update_label"])
            else:
                title = "G4 Linux %s" % h["version"]
                badge = '<span class="rel-kind">%s</span>' % esc(r["release_label"])
            notes = md_html(h.get("notes", ""), skip_sections=tuple(r.get("skip_sections", [])),
                            skip_paras=tuple(r.get("skip_paras", [])))
            items.append("""<article class="rel" id="v%(id)s">
  <header><h2>%(title)s</h2>%(badge)s
    <p class="rel-when"><time datetime="%(iso)s">%(shown)s</time> %(tzname)s</p></header>
  <div class="rel-notes">%(notes)s</div>
  <p class="rel-link"><a href="%(url)s">%(more)s <span aria-hidden="true">→</span></a></p>
</article>""" % {"id": esc(h["version"] + ("-%d" % h["update"] if h["update"] else "")), "title": esc(title),
                  "badge": badge, "iso": esc(h["published"]), "shown": esc(shown), "tzname": esc(t.strftime("%Z")),
                  "notes": notes, "url": esc(h.get("url") or self.site["repo"]), "more": esc(r["github_link"])})
        rels = [h for h in hist if h["kind"] == "release"]
        ups = [h for h in hist if h["kind"] == "update"]
        pace = ""
        if len(hist) >= 2:
            first, _ = when(hist[-1]["published"]); last, _ = when(hist[0]["published"])
            hours = (last - first).total_seconds() / 3600
            every = hours / (len(hist) - 1)
            gap = ("%d hours" % round(every)) if every < 48 else ("%d days" % round(every / 24))
            pace = r["pace"].format(releases=len(rels), updates=len(ups),
                                    s_r="" if len(rels) == 1 else "s", s_u="" if len(ups) == 1 else "s",
                                    since="%d %s %d" % (first.day, first.strftime("%B"), first.year), every=gap)
        body = """<body>
%(header)s<main id="main">
<section class="section releases-page">
  <div class="wrap narrow">
    <header class="section-head"><p class="eyebrow">%(eyebrow)s</p><h1>%(headline)s</h1>
      <p class="intro">%(pace)s %(intro)s</p></header>
    <div class="rels">%(items)s</div>
  </div>
</section>
</main>
%(footer)s</body>
</html>
""" % {"header": self.header_html("/"), "eyebrow": r["eyebrow"], "headline": r["headline"],
       "pace": esc(pace), "intro": self.fill(r["intro"]), "items": "\n".join(items),
       "footer": self.footer_html()}
        head = self.head_html().replace("<title>", "<title>%s · " % esc(r["title"]), 1)
        url = self.site["url"].rstrip("/")
        head = head.replace('href="%s/"' % url, 'href="%s/releases"' % url).replace(
            'content="%s/"' % url, 'content="%s/releases"' % url)
        return head + body

    def not_found(self):
        return (self.head_html().replace("<title>", "<title>Not found · ", 1)
                + """<body class="lost">
<main class="section band-dark lost-main">
  <div class="wrap narrow">
    <p class="eyebrow">404</p>
    <h1>This page isn’t here.</h1>
    <p class="lede">Everything about G4 Linux is on one page.</p>
    <p><a class="button primary large" href="/">Go to G4 Linux</a></p>
  </div>
</main>
</body>
</html>
""")

    def build(self):
        self.publish_assets()
        pages = {"index.html": self.index(), "404.html": self.not_found()}
        if self.release.get("history"):
            pages["releases.html"] = self.releases_page()
        url = self.site["url"].rstrip("/")
        pages["robots.txt"] = "User-agent: *\nAllow: /\nSitemap: %s/sitemap.xml\n" % url
        pages["sitemap.xml"] = ('<?xml version="1.0" encoding="UTF-8"?>\n'
                                '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">'
                                '<url><loc>%s/</loc><lastmod>%s</lastmod></url>'
                                '<url><loc>%s/releases</loc></url></urlset>\n'
                                % (esc(url), esc(self.pk.get("generated", "")), esc(url)))
        for name, text in pages.items():
            with open(os.path.join(OUT, name), "w", encoding="utf-8") as f:
                f.write(text)
        for w in self.warnings:
            print("build: warning: " + w, file=sys.stderr)
        size = sum(os.path.getsize(os.path.join(r, n)) for r, _, fs in os.walk(OUT) for n in fs)
        print("build: site/public is ready (%d KB; page %d KB)"
              % (size // 1024, len(pages["index.html"].encode()) // 1024))


if __name__ == "__main__":
    Page().build()
