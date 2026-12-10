"""The rainbow G4's shapes, shared by every piece of G4 Linux's artwork.

The letters live in a box 24 units tall (about 43 wide): letter_g(x, y) and
letter_4(x, y) say whether a point is inside them, so they can be drawn at
any size. The six stripes run top to bottom, 4 units each.
"""
import math

H = 24                       # pixel rows; 12 terminal rows
T = 4                        # stroke thickness in pixels
STRIPES = [(97, 187, 70), (253, 184, 39), (245, 130, 31),
           (224, 58, 62), (150, 61, 151), (0, 157, 220)]


def in_round_rect(x, y, x0, y0, x1, y1, r):
    """Is the point inside the rectangle [x0,x1]x[y0,y1] with corner radius r?"""
    if not (x0 <= x <= x1 and y0 <= y <= y1):
        return False
    cx = min(max(x, x0 + r), x1 - r)
    cy = min(max(y, y0 + r), y1 - r)
    return math.hypot(x - cx, y - cy) <= r


def letter_g(x, y):
    w = 19
    outer = in_round_rect(x, y, 0, 0, w, H, 8.5)
    inner = in_round_rect(x, y, T, T, w - T, H - T, 4.5)
    ring = outer and not inner
    mouth = x > w / 2 and T + 2 <= y < H / 2 + 0.5        # the gap on the right
    bar = w / 2 + 0.5 <= x <= w and H / 2 + 0.5 <= y <= H / 2 + T   # the crossbar
    return (ring and not mouth) or bar


def letter_4(x, y):
    w = 18
    stem = w - T - 2 <= x <= w - 2                           # the upright
    bar = H - 9.5 <= y < H - 9.5 + T and x <= w - 0.5       # the crossbar
    # The diagonal from the top of the upright down to the bar's left end.
    ax, ay, bx, by = w - T - 0.5, 0.5, 1.0, H - 9.5 + T / 2
    t = max(0.0, min(1.0, ((x - ax) * (bx - ax) + (y - ay) * (by - ay)) /
                     ((bx - ax) ** 2 + (by - ay) ** 2)))
    diag = math.hypot(x - (ax + t * (bx - ax)), y - (ay + t * (by - ay))) <= T * 0.47
    return stem or bar or (diag and y < H - 9.5 + T and x <= w - 2)


GLYPHS = [(letter_g, 20), (letter_4, 19)]
GAP = 4
WIDTH = sum(w for _, w in GLYPHS) + GAP     # 43 units


def inside(x, y):
    """Is the point (in units, origin top left) inside the "G4"?"""
    if x < 20:
        return letter_g(x, y)
    if x >= 20 + GAP:
        return letter_4(x - 20 - GAP, y)
    return False


def stripe(y):
    """Which of the six stripes (0-5) the height y falls in."""
    return min(5, max(0, int(y // (H / 6))))
