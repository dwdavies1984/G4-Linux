#!/usr/bin/env python3
"""Draw the fetch logo: a "G4" in the six retro rainbow stripes.

The letters are drawn as a 24-pixel-tall bitmap and printed with half-block
characters, two pixels per terminal row, so curves stay smooth in 12 rows.
Each pair of rows takes one stripe colour through fastfetch's $1..$6.

    python3 make-logo.py > g4-logo.txt                  # the logo fastfetch reads
    python3 make-logo.py --narrow > g4-logo-narrow.txt  # for 80-column terminals
    python3 make-logo.py --preview                      # in colour, in this terminal
"""
import math
import sys

sys.path.insert(0, __import__('os').path.join(__import__('os').path.dirname(__file__), '..', 'art'))
from g4shape import H, T, STRIPES, in_round_rect, letter_g, letter_4  # noqa: E402


# How many columns each unit of the letters takes.
SCALE = 0.68 if "--narrow" in sys.argv else 1.0


def bitmap():
    gap = round(4 * SCALE)
    glyphs = [(letter_g, round(20 * SCALE)), (letter_4, round(19 * SCALE))]
    width = sum(w for _, w in glyphs) + gap
    rows = []
    for py in range(H):
        row, ox = [], 0
        for draw, w in glyphs:
            row += [draw((px + 0.5) / SCALE, py + 0.5) for px in range(w)]
            ox += w
            if len(row) < width:
                row += [False] * gap
        rows.append(row[:width])
    return rows


def text_rows(px):
    out = []
    for k in range(0, H, 2):
        top, bottom = px[k], px[k + 1]
        out.append("".join("█" if a and b else "▀" if a else "▄" if b else " "
                           for a, b in zip(top, bottom)).rstrip())
    return out


rows = text_rows(bitmap())
for i, line in enumerate(rows):
    stripe = i // 2
    if "--preview" in sys.argv:
        r, g, b = STRIPES[stripe]
        print(f"\x1b[38;2;{r};{g};{b}m{line}\x1b[0m")
    else:
        print((f"${stripe + 1}" if i % 2 == 0 else "") + line)
