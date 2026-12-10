#!/usr/bin/env python3
"""Draw G4 Linux's artwork from the rainbow G4's shapes (g4shape.py).

    python3 make-art.py            # writes the PNGs next to this file

Needs Pillow (python3-pil). The results are kept in the source tree, so
building the packages doesn't need it.

  wallpaper.png         1024x768, the 12-inch PowerBook's screen
  login-logo.png        the G4 for the login panel
  icons/velocity.png    the dock's top tile
  icons/install.png     the live CD's "Install" tile
  icons/claude.png      the Claude client's tile
"""
import math
import os

from PIL import Image, ImageDraw, ImageFilter

from g4shape import H, STRIPES, WIDTH, inside, stripe

HERE = os.path.dirname(os.path.abspath(__file__))
SS = 4   # samples per pixel along each axis


def g4(height, grey=None):
    """The rainbow G4, height pixels tall, on a transparent background."""
    scale = height / H
    w = int(math.ceil(WIDTH * scale))
    img = Image.new("RGBA", (w, height))
    px = img.load()
    for py in range(height):
        for qx in range(w):
            hits = 0
            for i in range(SS):
                for j in range(SS):
                    if inside((qx + (i + 0.5) / SS) / scale, (py + (j + 0.5) / SS) / scale):
                        hits += 1
            if hits:
                r, g, b = grey or STRIPES[stripe((py + 0.5) / scale)]
                px[qx, py] = (r, g, b, round(255 * hits / (SS * SS)))
    return img


def vertical_gradient(size, top, bottom):
    w, h = size
    img = Image.new("RGB", size)
    d = ImageDraw.Draw(img)
    for y in range(h):
        t = y / (h - 1)
        d.line([(0, y), (w, y)], fill=tuple(round(a + (b - a) * t) for a, b in zip(top, bottom)))
    return img


def wallpaper():
    w, h = 1024, 768
    img = vertical_gradient((w, h), (26, 29, 36), (9, 10, 13)).convert("RGBA")
    logo = g4(232)
    x, y = (w - logo.width) // 2, (h - logo.height) // 2 - 40
    # A soft glow of the stripes behind the letters.
    glow = Image.new("RGBA", (w, h))
    glow.paste(logo, (x, y), logo)
    glow = glow.filter(ImageFilter.GaussianBlur(28))
    glow.putalpha(glow.getchannel("A").point(lambda a: a * 0.55))
    img = Image.alpha_composite(img, glow)
    img.alpha_composite(logo, (x, y))
    # The six stripes again, as a thin rule along the bottom edge.
    d = ImageDraw.Draw(img)
    band = w / 6
    for i, colour in enumerate(STRIPES):
        d.rectangle([round(i * band), h - 4, round((i + 1) * band) - 1, h - 1], fill=colour + (255,))
    img.convert("RGB").save(os.path.join(HERE, "wallpaper.png"), optimize=True)


def icon_tile(draw_fn, name):
    img = Image.new("RGBA", (64, 64))
    draw_fn(img)
    os.makedirs(os.path.join(HERE, "icons"), exist_ok=True)
    img.save(os.path.join(HERE, "icons", name), optimize=True)


def velocity_icon(img):
    logo = g4(26)
    img.alpha_composite(logo, ((64 - logo.width) // 2, (64 - logo.height) // 2))


def install_icon(img):
    big = Image.new("RGBA", (256, 256))
    d = ImageDraw.Draw(big)
    # A hard disk...
    d.rounded_rectangle([36, 150, 220, 222], radius=18, fill=(200, 204, 212, 255), outline=(90, 94, 102, 255), width=6)
    d.ellipse([178, 178, 196, 196], fill=(97, 187, 70, 255))
    # ...and an arrow going into it, in the stripes' colours.
    shaft = [(108, 24), (148, 24), (148, 92), (184, 92), (128, 146), (72, 92), (108, 92)]
    d.polygon(shaft, fill=STRIPES[5] + (255,))
    img.alpha_composite(big.resize((64, 64), Image.LANCZOS))


def claude_icon(img):
    big = Image.new("RGBA", (256, 256))
    d = ImageDraw.Draw(big)
    # A speech bubble with a prompt in it.
    d.rounded_rectangle([20, 34, 236, 184], radius=36, fill=(236, 228, 214, 255), outline=(120, 90, 70, 255), width=6)
    d.polygon([(70, 178), (60, 232), (122, 180)], fill=(236, 228, 214, 255))
    d.line([(70, 84), (106, 110), (70, 136)], fill=(204, 120, 92, 255), width=16, joint="curve")
    d.line([(124, 138), (180, 138)], fill=(204, 120, 92, 255), width=16)
    img.alpha_composite(big.resize((64, 64), Image.LANCZOS))


if __name__ == "__main__":
    wallpaper()
    g4(108).save(os.path.join(HERE, "login-logo.png"), optimize=True)   # fits WDM's 206x136 frame
    icon_tile(velocity_icon, "velocity.png")
    icon_tile(install_icon, "install.png")
    icon_tile(claude_icon, "claude.png")
    print("artwork written to", HERE)
