#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Makes stations.json, the radio stations Music lists by genre, from radio-browser.info
# (the directory G4 Linux's Radio add-on uses): the most-listened stations of each genre
# that send MP3, AAC, Ogg or Opus, with tidy names. Run from a computer with internet:
#   python3 make-stations.py stations.json
import json, urllib.request, urllib.parse, sys, time
API = "https://all.api.radio-browser.info/json"
GENRES = [
 ("Alternative", ["alternative","indie"]),
 ("Ambient", ["ambient","chillout"]),
 ("Blues", ["blues"]),
 ("Classical", ["classical"]),
 ("Country", ["country"]),
 ("Electronica", ["electronic","dance"]),
 ("Folk", ["folk"]),
 ("Hip Hop/Rap", ["hip hop","rap"]),
 ("Jazz", ["jazz"]),
 ("Latin", ["latin"]),
 ("News/Talk", ["news","talk"]),
 ("60s & 70s", ["60s","70s","oldies"]),
 ("80s & 90s", ["80s","90s"]),
 ("Pop", ["pop"]),
 ("Reggae", ["reggae"]),
 ("Rock", ["rock","classic rock"]),
 ("Soul & R&B", ["soul","rnb"]),
 ("World", ["world"]),
 ("New Zealand", None),
]
def get(path):
    req = urllib.request.Request(API + path, headers={"User-Agent": "G4LinuxMusic/1 ( https://g4linux.com )"})
    return json.load(urllib.request.urlopen(req, timeout=30))
out = []
seen = set()
for name, tags in GENRES:
    cands = []
    if tags is None:
        cands = get("/stations/bycountrycodeexact/NZ?order=clickcount&reverse=true&hidebroken=true&limit=80")
    else:
        for t in tags:
            cands += get("/stations/bytagexact/%s?order=clickcount&reverse=true&hidebroken=true&limit=60" % urllib.parse.quote(t))
            time.sleep(0.3)
    cands.sort(key=lambda s: -s.get("clickcount", 0))
    picked = []
    for s in cands:
        url = s.get("url_resolved") or ""
        codec = (s.get("codec") or "").upper()
        if not url or url.endswith(".m3u8") or s.get("hls"): continue
        if codec not in ("MP3", "AAC", "AAC+", "OGG", "OPUS"): continue
        if s.get("lastcheckok") != 1: continue
        br = s.get("bitrate") or 0
        if br and br < 48: continue
        nm = s["name"].strip()
        # Tidy names only: no "# TOP 100 ... CHARTS ->" shouting, no decorations.
        if not nm or not nm[0].isalnum() or len(nm) > 48 or nm.lower().startswith(("http", "www.")): continue
        if any(x in nm for x in ("||", "->", "#", "TOP 100", "CHARTS", "!!!", "★", "|")): continue
        letters = [c for c in nm if c.isalpha()]
        if letters and sum(c.isupper() for c in letters) / len(letters) > 0.7 and len(letters) > 8: continue
        key = nm.lower()
        if key in seen or s["stationuuid"] in seen: continue
        seen.add(key); seen.add(s["stationuuid"])
        tagsl = [x for x in (s.get("tags") or "").split(",") if x][:3]
        comment = ", ".join(tagsl)
        if s.get("country"): comment = (comment + " · " if comment else "") + s["country"]
        orig = s.get("url") or url
        picked.append({"name": s["name"].strip(), "url": orig, **({"fallback": url} if url != orig else {}), "bitrate": br, "codec": codec, "comment": comment, "uuid": s["stationuuid"]})
        if len(picked) >= 12: break
    out.append({"genre": name, "stations": picked})
    print(name, len(picked), file=sys.stderr)
json.dump({"source": "radio-browser.info (the directory Radio uses)", "genres": out}, open(sys.argv[1], "w"), indent=1, ensure_ascii=False)
