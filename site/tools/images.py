#!/usr/bin/env python3
"""Make the website's pictures in site/assets/img from G4 Linux's screenshots
and renders. ImageMagick runs in the forge VM (bin/forge run); the Mac needs
only Python 3.

    python3 site/tools/images.py           the screenshots (data/gallery.json),
                                           the G4 chip, the logo and icons
    python3 site/tools/images.py --hero    also the PowerBook in the hero and the
                                           social-media card, from the last render
                                           (~/work/studio/powerbook.ppm in the VM;
                                           site/update.sh --render makes a new one)

Each screenshot becomes shot-ID-1024.webp, shot-ID-640.webp and, for browsers
without WebP, shot-ID-1024.jpg.
"""
import json
import os
import re
import shlex
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SITE = os.path.dirname(HERE)
REPO = os.path.dirname(SITE)
IMG = os.path.join(SITE, "assets", "img")
FORGE = os.path.join(REPO, "bin", "forge")

WEBP = "-strip -quality %d -define webp:method=6"
JPEG = "-strip -background '#000' -flatten -quality %d -sampling-factor 4:2:0 -interlace Plane"


def rel(path):
    return os.path.relpath(path, REPO)


def shell_commands(hero):
    with open(os.path.join(SITE, "data", "gallery.json"), encoding="utf-8") as f:
        slides = json.load(f)["slides"]
    out = rel(IMG)
    cmds = ["set -e", "mkdir -p " + shlex.quote(out)]
    missing = []
    for s in slides:
        src = s["src"]
        if not os.path.exists(os.path.join(REPO, src)):
            missing.append(src)
            continue
        base = "%s/shot-%s" % (out, s["id"])
        q = shlex.quote(src)
        cmds += [
            "convert %s -resize '1024x768>' %s %s-1024.webp" % (q, WEBP % 82, base),
            "convert %s -resize 640x %s %s-640.webp" % (q, WEBP % 80, base),
            "convert %s -resize '1024x768>' %s %s-1024.jpg" % (q, JPEG % 82, base),
        ]
    chip = "branding/art/wallpapers/g4/AltiVec.jpg"
    cmds += [
        "convert %s %s %s/altivec-1024.webp" % (chip, WEBP % 80, out),
        "convert %s -resize 640x %s %s/altivec-640.webp" % (chip, WEBP % 78, out),
        "convert %s %s %s/altivec-1024.jpg" % (chip, JPEG % 80, out),
        # The home-screen icon: G4 Linux's rainbow G4 on a dark square (the
        # phone rounds the corners itself).
        "convert -size 180x180 xc:'#111116' "
        "\\( branding/art/welcome-g4.png -resize 136x \\) -gravity center -geometry +0+2 -composite "
        "-strip %s/../apple-touch-icon.png" % out,
    ]
    if hero:
        ppm = "$HOME/work/studio/powerbook.ppm"
        cmds += [
            'test -f "%s" || { echo "images: no render at %s (run site/update.sh --render)" >&2; exit 1; }' % (ppm, ppm),
            'convert "%s" %s %s/hero-1600.webp' % (ppm, WEBP % 80, out),
            'convert "%s" -resize 1000x %s %s/hero-1000.webp' % (ppm, WEBP % 80, out),
            'convert "%s" -resize 1000x %s %s/hero-1000.jpg' % (ppm, JPEG % 82, out),
            # The card social sites show: the whole PowerBook, its backdrop
            # stretched and blurred out to 1200x630, the seams feathered.
            'convert \\( "%s" -resize 1200x630^ -gravity center -extent 1200x630 -blur 0x40 \\) '
            '\\( "%s" -resize x630 '
            '\\( \\( -size 160x630 -define gradient:direction=east gradient:black-white \\) '
            '-size 520x630 xc:white '
            '\\( -size 160x630 -define gradient:direction=east gradient:black-white -flop \\) +append \\) '
            '-alpha off -compose copy_opacity -composite \\) '
            '-compose over -gravity center -composite %s %s/../og.jpg'
            % (ppm, ppm, JPEG % 84, out),
        ]
    return cmds, missing


def make_svgs():
    """The logo (G4 Linux's menu-bar G4) and a square favicon made from it."""
    with open(os.path.join(REPO, "branding", "art", "menu-g4.svg"), encoding="utf-8") as f:
        svg = f.read()
    inner = re.search(r"<svg[^>]*>(.*)</svg>", svg, re.S).group(1)
    # Neighbouring slices share a colour: join each colour's rectangles into
    # one path, which makes the file a fraction of the size.
    paths = {}
    for colour, d in re.findall(r'<path fill="(#[0-9a-fA-F]{6})" d="([^"]+)"/>', inner):
        paths.setdefault(colour, []).append(d)
    if paths:
        inner = "".join('<path fill="%s" d="%s"/>' % (c, "".join(ds)) for c, ds in paths.items())
    logo = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 43 24" '
            'shape-rendering="geometricPrecision">%s</svg>\n' % inner)
    favicon = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 48 48">'
               '<rect width="48" height="48" rx="11" fill="#111116"/>'
               '<g transform="translate(5 13.4) scale(.88)">%s</g></svg>\n' % inner)
    with open(os.path.join(IMG, "g4.svg"), "w", encoding="utf-8") as f:
        f.write(logo)
    with open(os.path.join(SITE, "assets", "favicon.svg"), "w", encoding="utf-8") as f:
        f.write(favicon)


def main():
    hero = "--hero" in sys.argv[1:]
    os.makedirs(IMG, exist_ok=True)
    cmds, missing = shell_commands(hero)
    for m in missing:
        print("images: %s is missing: keeping its old pictures" % m, file=sys.stderr)
    subprocess.run([FORGE, "run", "bash", "-c", "\n".join(cmds)], check=True, cwd=REPO)
    make_svgs()
    total = sum(os.path.getsize(os.path.join(IMG, n)) for n in os.listdir(IMG))
    print("images: %d files, %.1f MB in %s" % (len(os.listdir(IMG)), total / 1e6, rel(IMG)))


if __name__ == "__main__":
    main()
