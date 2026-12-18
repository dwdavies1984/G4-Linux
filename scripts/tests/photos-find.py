#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Where something is on a screenshot, for Photos' tests: prints "X Y" (or "0 0").

    photos-find.py IMAGE accent     the chosen photo (its blue frame)
    photos-find.py IMAGE magenta    a tile of pure magenta (Files' thumbnail, made up)
    photos-find.py IMAGE button     the blue (suggested) button below the toolbar
"""
import sys
from PIL import Image

im = Image.open(sys.argv[1]).convert("RGB")
W, H = im.size
px = im.load()
mode = sys.argv[2]


def blue(c):
    return c[2] > 190 and c[0] < 80 and 80 < c[1] < 170


if mode == "magenta":
    test = lambda c: c[0] > 230 and c[1] < 30 and c[2] > 230
    area = (218, 106, W, H)
elif mode == "button":
    test = blue
    area = (218, 106, W, 170)
else:
    test = blue
    area = (218, 106, W - 20, H - 70)
pts = [(x, y) for y in range(area[1], area[3]) for x in range(area[0], area[2]) if test(px[x, y])]
if not pts:
    print(0, 0)
else:
    xs = [p[0] for p in pts]
    ys = [p[1] for p in pts]
    print((min(xs) + max(xs)) // 2, (min(ys) + max(ys)) // 2)
