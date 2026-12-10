#!/usr/bin/env python3
"""The lettering studio.cpp puts on things: the keyboard's legends, the words
under the PowerBook's screen, and the processor's markings.

    python3 studio-art.py FONTDIR OUTDIR     # needs Pillow and the Inter fonts
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
from g4shape import H, STRIPES, WIDTH, inside, stripe  # noqa: E402

FONTS, OUT = sys.argv[1], sys.argv[2]


def font(name, size):
    return ImageFont.truetype(os.path.join(FONTS, name + ".ttf"), size)


# ---- The keyboard: 26.2 x 9.95 cm, 64 pixels to the centimetre ----
S = 64
KW, KH = 26.2, 9.95
img = Image.new("RGB", (round(KW * S), round(KH * S)))
d = ImageDraw.Draw(img)
U = KW / 14.5
rows = [
    [("esc", 14.5 / 14)] + [(f"F{i}", 14.5 / 14) for i in range(1, 13)] + [("eject", 14.5 / 14)],
    [(c, 1) for c in "`1234567890-="] + [("delete", 1.5)],
    [("tab", 1.5)] + [(c, 1) for c in "QWERTYUIOP[]\\"],
    [("caps lock", 1.75)] + [(c, 1) for c in "ASDFGHJKL;'"] + [("return", 1.75)],
    [("shift", 2.25)] + [(c, 1) for c in "ZXCVBNM,./"] + [("shift", 2.25)],
    [("fn", 1), ("control", 1), ("option", 1), ("cmd", 1.25), ("", 5), ("cmd", 1.25), ("enter", 1), ("left", 1), ("updown", 1), ("right", 1)],
]
big, small, tiny = font("Inter-Medium", 46), font("Inter-Medium", 24), font("Inter-Medium", 22)
for r, row in enumerate(rows):
    y0, y1 = (0, .95) if r == 0 else (.95 + (r - 1) * 1.8, .95 + r * 1.8)
    x = 0
    for i, (t, w) in enumerate(row):
        x0, x1 = x * U, (x + w) * U
        x += w
        cx, cy = (x0 + x1) / 2 * S, (y0 + y1) / 2 * S
        if t in ("left", "right"):
            k = 12 if t == "right" else -12
            d.polygon([(cx - k, cy - 13), (cx + k, cy), (cx - k, cy + 13)], fill="white")
        elif t == "updown":
            d.polygon([(cx - 12, cy - 22), (cx + 12, cy - 22), (cx, cy - 40)], fill="white")
            d.polygon([(cx - 12, cy + 22), (cx + 12, cy + 22), (cx, cy + 40)], fill="white")
        elif t == "eject":
            d.polygon([(cx - 12, cy + 2), (cx + 12, cy + 2), (cx, cy - 14)], fill="white")
            d.rectangle([cx - 12, cy + 7, cx + 12, cy + 11], fill="white")
        elif t == "cmd":
            for sx in (-1, 1):
                for sy in (-1, 1):
                    d.ellipse([cx + sx * 10 - 7, cy + sy * 10 - 7, cx + sx * 10 + 7, cy + sy * 10 + 7], outline="white", width=4)
            d.rectangle([cx - 7, cy - 7, cx + 7, cy + 7], outline="white", width=4)
        elif len(t) > 1:
            f = small if r else tiny
            if r and i == 0 and w > 1:
                d.text((x0 * S + 18, y1 * S - 22), t, font=f, fill="white", anchor="ls")
            elif r and i == len(row) - 1 and w > 1:
                d.text((x1 * S - 18, y1 * S - 22), t, font=f, fill="white", anchor="rs")
            else:
                d.text((cx, cy), t, font=f, fill="white", anchor="mm")
        elif t:
            d.text((cx, cy), t, font=big, fill="white", anchor="mm")
img.save(os.path.join(OUT, "keys.ppm"))

# ---- "PowerBook G4" under the screen: 4.8 x 0.8 cm ----
img = Image.new("RGB", (960, 160))
ImageDraw.Draw(img).text((480, 80), "PowerBook G4", font=font("Inter-Medium", 104), fill="white", anchor="mm")
img.save(os.path.join(OUT, "label.ppm"))

# ---- The processor's lid: 1200 pixels square ----
N = 1200
img = Image.new("RGB", (N, N))
px = img.load()
scale = 15.6
ox, oy = (N - WIDTH * scale) / 2 + 8, 300
for y in range(int(oy), int(oy + H * scale) + 1):
    for x in range(int(ox), int(ox + WIDTH * scale) + 1):
        hits = sum(inside((x + (i + .5) / 3 - ox) / scale, (y + (j + .5) / 3 - oy) / scale) for i in range(3) for j in range(3))
        if hits:
            c = STRIPES[stripe(max(0, (y + .5 - oy) / scale))]
            px[x, y] = tuple(round(v * hits / 9) for v in c)
d = ImageDraw.Draw(img)
grey = (158, 162, 172)
d.text((N / 2, 212), "PowerPC", font=font("InterDisplay-Medium", 92), fill=grey, anchor="mm")
d.text((N / 2, 790), "Powered by AltiVec", font=font("InterDisplay-Medium", 78), fill=grey, anchor="mm")
d.text((N / 2, 900), "MPC7447  ·  1 GHz  ·  128-bit Velocity Engine", font=font("Inter-Regular", 36), fill=(104, 108, 118), anchor="mm")
d.text((N / 2, 965), "12-inch PowerBook G4", font=font("Inter-Regular", 36), fill=(104, 108, 118), anchor="mm")
# The mark that says which corner is pin 1.
d.ellipse([118, N - 152, 152, N - 118], fill=(120, 124, 134))
img.save(os.path.join(OUT, "chip.ppm"))
