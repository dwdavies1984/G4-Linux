#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Made-up photos for Photos' tests (scripts/tests/photos-app.sh data): JPEGs with EXIF
as cameras write it, in both byte orders (Canon's and Apple's II, Nikon's MM): the
camera, lens, exposure, when (some with their zone), which way up, and, for the phone's,
where (around New Zealand). Spread over 2019 to now, in bursts, the way people take
them; their files' times are when they were taken, as an import leaves them. Some
screenshots (PNG, no EXIF), a few big 12-megapixel ones, and a camera's card (DCIM),
some of whose pictures are already in the library.

    photos-data.py HOME [COUNT] [BIG]
"""
import datetime as dt
import math
import os
import random
import struct
import sys
from multiprocessing import Pool

from PIL import Image, ImageDraw, ImageFilter

home = sys.argv[1]
COUNT = int(sys.argv[2]) if len(sys.argv) > 2 else 3000
BIG = int(sys.argv[3]) if len(sys.argv) > 3 else 100
pics = os.path.join(home, "Pictures")

CAMERAS = [
    ("Canon", "Canon EOS 5D Mark IV", "EF24-70mm f/2.8L II USM", "<", False),
    ("NIKON CORPORATION", "NIKON D7500", "18.0-140.0 mm f/3.5-5.6", ">", False),
    ("Apple", "iPhone 12", "iPhone 12 back dual wide camera 4.2mm f/1.6", "<", True),
]
PLACES = [(-36.8485, 174.7633, 20), (-41.2865, 174.7762, 15), (-43.5321, 172.6362, 6), (-45.0312, 168.6626, 310),
          (-39.4928, 176.9120, 3), (-38.6857, 176.0702, 360), (-35.2820, 174.0910, 12)]


def tiff(cam, taken, orient, w, h, rnd):
    """A camera's EXIF block, in its byte order."""
    make, model, lens, bo, phone = cam
    entries = {"ifd0": [], "exif": [], "gps": []}
    data = bytearray()

    def ascii(s):
        return (2, len(s) + 1, s.encode() + b"\0")

    def short(v):
        return (3, 1, struct.pack(bo + "H", v))

    def long_(v):
        return (4, 1, struct.pack(bo + "I", v))

    def rats(*vals):
        b = b"".join(struct.pack(bo + "II", n, d) for n, d in vals)
        return (5, len(vals), b)

    exposure = rnd.choice([(1, 60), (1, 125), (1, 250), (1, 500), (1, 1000), (1, 30)])
    f = rnd.choice([(18, 10), (28, 10), (40, 10), (56, 10), (80, 10), (16, 10)])
    focal = rnd.choice([(24, 1), (35, 1), (50, 1), (70, 1), (42, 10)])
    off = "+13:00" if taken.month in (1, 2, 3, 10, 11, 12) else "+12:00"
    entries["ifd0"] += [(0x010F, ascii(make)), (0x0110, ascii(model)), (0x0112, short(orient)),
                        (0x0132, ascii(taken.strftime("%Y:%m:%d %H:%M:%S")))]
    entries["exif"] += [(0x829A, rats(exposure)), (0x829D, rats(f)), (0x8827, short(rnd.choice([100, 200, 400, 800, 1600]))),
                        (0x9003, ascii(taken.strftime("%Y:%m:%d %H:%M:%S"))), (0x920A, rats(focal)),
                        (0xA002, long_(w)), (0xA003, long_(h)), (0xA434, ascii(lens))]
    if phone:
        entries["exif"].append((0x9011, ascii(off)))
        lat, lon, alt = rnd.choice(PLACES)
        lat += rnd.uniform(-0.02, 0.02)
        lon += rnd.uniform(-0.02, 0.02)

        def dms(v):
            v = abs(v)
            d = int(v)
            m = int((v - d) * 60)
            s = round(((v - d) * 60 - m) * 60 * 100)
            return ((d, 1), (m, 1), (s, 100))
        entries["gps"] += [(1, (2, 2, b"S\0" if lat < 0 else b"N\0")), (2, rats(*dms(lat))),
                           (3, (2, 2, b"E\0" if lon > 0 else b"W\0")), (4, rats(*dms(lon))),
                           (5, (1, 1, b"\0")), (6, rats((alt, 1)))]
    # Laid out: header, IFD0, Exif IFD, GPS IFD, then the values that don't fit inline.
    order = ["ifd0", "exif"] + (["gps"] if entries["gps"] else [])
    extra = {"ifd0": 1 + (1 if entries["gps"] else 0)}   # the pointers to the others
    sizes = {k: 2 + 12 * (len(entries[k]) + extra.get(k, 0)) + 4 for k in order}
    offs = {}
    at = 8
    for k in order:
        offs[k] = at
        at += sizes[k]
    data_at = at
    out = bytearray(b"II*\0" if bo == "<" else b"MM\0*") + struct.pack(bo + "I", 8)
    blobs = bytearray()

    def write_ifd(k, more):
        nonlocal blobs
        es = sorted(entries[k] + more, key=lambda e: e[0])
        b = bytearray(struct.pack(bo + "H", len(es)))
        for tag, (typ, cnt, val) in es:
            b += struct.pack(bo + "HHI", tag, typ, cnt)
            if len(val) <= 4:
                b += val + b"\0" * (4 - len(val))
            else:
                b += struct.pack(bo + "I", data_at + len(blobs))
                blobs += val
                if len(blobs) % 2:
                    blobs += b"\0"
        b += struct.pack(bo + "I", 0)
        return b
    more0 = [(0x8769, long_(offs["exif"]))]
    if entries["gps"]:
        more0.append((0x8825, long_(offs["gps"])))
    out += write_ifd("ifd0", more0)
    out += write_ifd("exif", [])
    if entries["gps"]:
        out += write_ifd("gps", [])
    return bytes(out + blobs)


def scene(w, h, rnd):
    """A landscape of sorts: sky, hills, a sun, grain."""
    sky = (rnd.randint(40, 140), rnd.randint(110, 200), rnd.randint(170, 255))
    ground = (rnd.randint(30, 120), rnd.randint(70, 160), rnd.randint(20, 90))
    im = Image.new("RGB", (w, h), sky)
    d = ImageDraw.Draw(im)
    for y in range(0, h // 2, 8):
        k = y / (h / 2)
        d.rectangle([0, y, w, y + 8], fill=tuple(int(c * (0.75 + 0.25 * k)) for c in sky))
    sx, sy, r = rnd.randint(0, w), rnd.randint(h // 10, h // 3), rnd.randint(h // 20, h // 8)
    d.ellipse([sx - r, sy - r, sx + r, sy + r], fill=(255, rnd.randint(200, 250), rnd.randint(120, 200)))
    for layer in range(3):
        base = h * (0.45 + 0.12 * layer)
        amp = h * rnd.uniform(0.05, 0.15)
        ph = rnd.uniform(0, 6.28)
        col = tuple(max(0, min(255, int(c * (1.1 - 0.25 * layer)))) for c in ground)
        pts = [(x, base + amp * math.sin(x / w * rnd.uniform(2, 6) + ph)) for x in range(0, w + 40, 40)]
        d.polygon(pts + [(w, h), (0, h)], fill=col)
    noise = Image.effect_noise((w, h), 24).convert("RGB")
    return Image.blend(im, noise, 0.10).filter(ImageFilter.SMOOTH)


def make(job):
    i, path, taken, cam_i, orient, w, h, seed = job
    rnd = random.Random(seed)
    cam = CAMERAS[cam_i]
    # Stored as the sensor sees it: a portrait one (orientation 6: shown turned a quarter
    # right) is stored on its side, turned a quarter left.
    if orient == 6:
        im = scene(h, w, rnd).rotate(90, expand=True)
    else:
        im = scene(w, h, rnd)
    sw, sh = im.size
    exif = b"Exif\0\0" + tiff(cam, taken, orient, sw, sh, rnd)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    im.save(path, "JPEG", quality=88, exif=exif)
    t = taken.timestamp()
    os.utime(path, (t, t))
    return path


def plan(n, seed, start, end):
    """When each was taken: bursts on chosen days."""
    rnd = random.Random(seed)
    out = []
    span = (end - start).days
    while len(out) < n:
        day = start + dt.timedelta(days=rnd.randint(0, span))
        burst = rnd.choice([1, 2, 3, 5, 8, 12, 20, 30])
        t = day.replace(hour=rnd.randint(7, 19), minute=rnd.randint(0, 59))
        for _ in range(burst):
            t += dt.timedelta(seconds=rnd.randint(5, 900))
            out.append(t)
    return sorted(out[:n])


def main():
    now = dt.datetime.now().replace(microsecond=0)
    jobs = []
    times = plan(COUNT - 8, 7, dt.datetime(2019, 1, 1, 9), now - dt.timedelta(days=2))
    # (and a few this morning: the newest are photos, not screenshots)
    times += [now.replace(hour=8, minute=10) - dt.timedelta(days=1) + dt.timedelta(minutes=7 * k) for k in range(8)]
    seq = 1000
    for i, t in enumerate(times):
        cam_i = random.Random(i).choice([0, 0, 1, 2, 2, 2])
        orient = 6 if random.Random(i * 7).random() < 0.12 else 1
        seq += 1
        name = ("IMG_%04d.JPG" if cam_i != 1 else "DSC_%04d.JPG") % (seq % 10000)
        path = os.path.join(pics, "Photos", "%04d" % t.year, "%02d" % t.month, name)
        if os.path.exists(path) or any(j[1] == path for j in jobs[-50:]):
            path = path.replace(".JPG", "_%d.JPG" % i)
        jobs.append((i, path, t, cam_i, orient, 1024, 768, i))
    for k in range(BIG):
        t = now - dt.timedelta(days=random.Random(k).randint(1, 600), hours=random.Random(k + 1).randint(0, 12))
        jobs.append((COUNT + k, os.path.join(pics, "Big", "big_%03d.jpg" % k), t, 0, 1, 4000, 3000, 9000 + k))
    with Pool() as pool:
        done = 0
        for _ in pool.imap_unordered(make, jobs, chunksize=8):
            done += 1
            if done % 500 == 0:
                print("  %d of %d" % (done, len(jobs)), flush=True)
    # Screenshots: PNG, no EXIF; their time is their file's.
    shots = os.path.join(pics, "Screenshots")
    os.makedirs(shots, exist_ok=True)
    for k in range(30):
        rnd = random.Random(500 + k)
        im = Image.new("RGB", (1024, 768), (rnd.randint(40, 90), rnd.randint(90, 150), rnd.randint(160, 220)))
        d = ImageDraw.Draw(im)
        d.rectangle([0, 0, 1024, 24], fill=(246, 246, 248))
        d.rectangle([140, 90, 880, 640], fill=(255, 255, 255), outline=(170, 170, 175))
        d.rectangle([140, 90, 880, 128], fill=(232, 232, 236))
        d.rectangle([140, 128, 320, 640], fill=(238, 238, 242))
        for r in range(8):
            d.rectangle([340, 150 + r * 50, 340 + rnd.randint(200, 500), 170 + r * 50],
                        fill=(rnd.randint(60, 220), rnd.randint(60, 200), rnd.randint(60, 220)))
        d.text((160, 102), "Screenshot %d" % (k + 1), fill=(20, 20, 20))
        p = os.path.join(shots, "Screenshot %02d.png" % (k + 1))
        im.save(p)
        t = (now - dt.timedelta(days=k * 37 + 4)).timestamp()
        os.utime(p, (t, t))
    # A camera's card: 30 new, and 10 already in the library (the same bytes).
    card = os.path.join(home, "card", "EOS_DIGITAL", "DCIM", "100CANON")
    os.makedirs(card, exist_ok=True)
    new = [(5000 + k, os.path.join(card, "IMG_%04d.JPG" % (8000 + k)), now - dt.timedelta(hours=1, minutes=40 - k), 0, 1, 1024, 768, 77000 + k)
           for k in range(30)]
    with Pool() as pool:
        list(pool.imap_unordered(make, new))
    import shutil
    lib = [j[1] for j in jobs[:COUNT]]
    for k, src in enumerate(lib[-20:-10]):
        dst = os.path.join(card, "IMG_%04d.JPG" % (9000 + k))
        shutil.copy2(src, dst)
    print("%d photos, %d big ones, 30 screenshots; a card of 40 (10 already in the library)" % (COUNT, BIG))


main()
