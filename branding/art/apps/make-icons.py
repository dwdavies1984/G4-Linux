#!/usr/bin/env python3
"""Draw G4 Linux's program icons: one SVG each, next to this file.

    python3 make-icons.py && bin/forge run branding/art/apps/make-icons.sh

make-icons.sh turns them into the PNGs the Dock and the menus use. Each tile
is a 116-unit "squircle" in a 128-unit box, with a soft shadow and a lit rim.
"""
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
RAINBOW = ["#61bb46", "#fdb827", "#f5821f", "#e03a3e", "#963d97", "#009ddc"]


def squircle(cx=64, cy=62, r=58, n=5.0, steps=160):
    pts = []
    for i in range(steps):
        a = 2 * math.pi * i / steps
        c, s = math.cos(a), math.sin(a)
        pts.append((cx + r * math.copysign(abs(c) ** (2 / n), c), cy + r * math.copysign(abs(s) ** (2 / n), s)))
    return "M" + " L".join(f"{x:.2f} {y:.2f}" for x, y in pts) + "Z"


TILE = squircle()


def tile(top, bottom, glyph, defs="", middle=None, rim=.55):
    mid = f'<stop offset=".5" stop-color="{middle}"/>' if middle else ""
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
<defs>
<linearGradient id="t" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="{top}"/>{mid}<stop offset="1" stop-color="{bottom}"/></linearGradient>
<linearGradient id="rim" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff" stop-opacity="{rim}"/><stop offset=".35" stop-color="#fff" stop-opacity=".08"/><stop offset="1" stop-color="#000" stop-opacity=".16"/></linearGradient>
<filter id="soft" x="-20%" y="-20%" width="140%" height="140%"><feGaussianBlur stdDeviation="2.2"/></filter>
<filter id="gs" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="1.8"/></filter>
<clipPath id="in"><path d="{TILE}"/></clipPath>
{defs}</defs>
<path d="{TILE}" transform="translate(0 3)" fill="#000" opacity=".42" filter="url(#soft)"/>
<path d="{TILE}" fill="url(#t)"/>
<g clip-path="url(#in)">{glyph}</g>
<path d="{squircle(r=57.2)}" fill="none" stroke="url(#rim)" stroke-width="1.8"/>
</svg>
'''


def shadowed(shape, dy=2.2, opacity=.25):
    """A shape with a soft shadow under it. shape has no fill of its own."""
    return f'<g transform="translate(0 {dy})" opacity="{opacity}" filter="url(#gs)" fill="#000" stroke="none">{shape}</g>'


ICONS = {}

# ---- Files: a white folder on sky blue ----
back = '<path d="M27 43a6 6 0 0 1 6-6h17.5a6 6 0 0 1 4.2 1.8l5.6 5.6a6 6 0 0 0 4.2 1.8H95a6 6 0 0 1 6 6V56H27z"/>'
front = '<path d="M25.4 58.2A5.5 5.5 0 0 1 30.9 52h66.2a5.5 5.5 0 0 1 5.5 6.2l-3.1 26.1A7 7 0 0 1 92.5 90.5H35.5a7 7 0 0 1-7-6.2z"/>'
ICONS["files"] = tile("#74d4ff", "#1173ea",
    shadowed(back + front, 3, .3) + f'<g fill="#d3ecff">{back}</g><g fill="url(#f)">{front}</g>',
    '<linearGradient id="f" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff"/><stop offset="1" stop-color="#e3f2ff"/></linearGradient>', middle="#36a3f7")

# ---- Browser: a globe with a rainbow ring ----
def ring(half):
    out = []
    for i, c in enumerate(RAINBOW):
        rx, ry = 51 - i * 1.9, 15.5 - i * .75
        sweep = 1 if half == "back" else 0
        out.append(f'<path d="M{64 - rx} 62A{rx} {ry} 0 0 {sweep} {64 + rx} 62" fill="none" stroke="{c}" stroke-width="2.2"/>')
    return f'<g transform="rotate(-24 64 62)">{"".join(out)}</g>'
meridians = ('<g fill="none" stroke="#fff" stroke-opacity=".5" stroke-width="1.6">'
             '<ellipse cx="64" cy="62" rx="12" ry="33"/><ellipse cx="64" cy="62" rx="25" ry="33"/>'
             '<path d="M31 62h66M36 46q28 8 56 0M36 78q28-8 56 0"/></g>')
ICONS["browser"] = tile("#ffffff", "#d5dfec",
    ring("back") + '<circle cx="64" cy="64.5" r="33" fill="#000" opacity=".28" filter="url(#gs)"/>'
    '<circle cx="64" cy="62" r="33" fill="url(#gl)"/>' + meridians
    + '<circle cx="64" cy="62" r="33" fill="url(#sh)"/>' + ring("front"),
    '<radialGradient id="gl" cx=".36" cy=".28" r=".85"><stop offset="0" stop-color="#8fe0ff"/><stop offset=".45" stop-color="#1c8cf5"/><stop offset="1" stop-color="#0a3fae"/></radialGradient>'
    '<radialGradient id="sh" cx=".35" cy=".2" r=".5"><stop offset="0" stop-color="#fff" stop-opacity=".55"/><stop offset="1" stop-color="#fff" stop-opacity="0"/></radialGradient>', rim=.9)

# ---- Terminal ----
prompt = '<path d="M34 44l20 18-20 18" fill="none" stroke="#fff" stroke-width="8.5" stroke-linecap="round" stroke-linejoin="round"/><path d="M62 81h30" stroke="#fff" stroke-width="8.5" stroke-linecap="round"/>'
ICONS["terminal"] = tile("#5a5f6b", "#121317", prompt, middle="#2a2d34", rim=.5)

# ---- Claude: a burst on terracotta ----
rays = []
for i, long in enumerate([35, 31, 36, 30, 34, 32, 36, 30, 35, 31, 34, 32]):
    a = math.radians(i * 30 - 90 + (2.5 if i % 2 else -2))
    w = math.radians(6)
    x, y = math.cos(a), math.sin(a)
    # A ray that widens outward and ends rounded.
    px, py = -y, x
    rays.append(f'<path d="M64 62L{64 + x * long + px * 3.1:.2f} {62 + y * long + py * 3.1:.2f}'
                f'A3.1 3.1 0 0 0 {64 + x * long - px * 3.1:.2f} {62 + y * long - py * 3.1:.2f}Z"/>')
ICONS["claude"] = tile("#e68d6c", "#bf5232",
    f'<g fill="#fff3e8" stroke="#fff3e8" stroke-width="1.6" stroke-linejoin="round">{"".join(rays)}<circle cx="64" cy="62" r="6"/></g>', middle="#d8714e")

# ---- Chat ----
bubble = '<path d="M64 31c21.5 0 38 12.6 38 28.5S85.5 88 64 88c-3.9 0-7.7-.4-11.2-1.2C48.6 90.4 42 94 34.5 94.3c3.2-3.8 5.2-7.5 5.5-11.6C31.4 77.5 26 69 26 59.5 26 43.6 42.5 31 64 31z"/>'
ICONS["chat"] = tile("#86f394", "#0eb03a", shadowed(bubble, 2.5, .28) + f'<g fill="#fff">{bubble}</g>'
    + '<g fill="#15b441"><circle cx="48" cy="59.5" r="4.6"/><circle cx="64" cy="59.5" r="4.6"/><circle cx="80" cy="59.5" r="4.6"/></g>', middle="#3fd45c")

# ---- Music ----
note = ('<path d="M50 39.5L90 31v10.5L50 50z"/><path d="M50 39.5h6v42h-6zM84 33h6v41.5h-6z"/>'
        '<ellipse cx="45.5" cy="82.5" rx="11" ry="8.6" transform="rotate(-18 45.5 82.5)"/>'
        '<ellipse cx="79.5" cy="75" rx="11" ry="8.6" transform="rotate(-18 79.5 75)"/>')
ICONS["music"] = tile("#ff7fa0", "#e9123f", shadowed(note, 2.5, .28) + f'<g fill="#fff">{note}</g>', middle="#fb4268")

# ---- VLC: a traffic cone ----
cone = '<path d="M57.5 26.5Q64 22.5 70.5 26.5L86 86H42z"/>'
ICONS["vlc"] = tile("#ffffff", "#d9dde5",
    '<ellipse cx="64" cy="96" rx="38" ry="5" fill="#000" opacity=".25" filter="url(#gs)"/>'
    '<path d="M36 84h56l7 9.5a3 3 0 0 1-2.5 4.5h-65a3 3 0 0 1-2.5-4.5z" fill="url(#base)"/>'
    f'<g fill="url(#cone)">{cone}</g>'
    '<clipPath id="cc">' + cone + '</clipPath><g clip-path="url(#cc)"><path d="M40 40.5q24 8 48 0v13q-24 9-48 0z" fill="url(#w)"/><path d="M36 67q28 10 56 0v12q-28 10-56 0z" fill="url(#w)"/></g>',
    '<linearGradient id="cone"><stop offset="0" stop-color="#ffb04a"/><stop offset=".45" stop-color="#ff8a12"/><stop offset="1" stop-color="#d85c00"/></linearGradient>'
    '<linearGradient id="base" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ff9a26"/><stop offset="1" stop-color="#e06400"/></linearGradient>'
    '<linearGradient id="w"><stop offset="0" stop-color="#fff"/><stop offset=".6" stop-color="#f5f5f5"/><stop offset="1" stop-color="#c9c9cf"/></linearGradient>', rim=.9)

# ---- Install: a drive and an arrow ----
arrow = '<path d="M58 24h12v26h13L64 71 45 50h13z"/>'
ICONS["install"] = tile("#f7f8fa", "#b4bac5",
    '<path d="M30 77a6 6 0 0 1 6-6h56a6 6 0 0 1 6 6v14a7 7 0 0 1-7 7H37a7 7 0 0 1-7-7z" fill="#000" opacity=".3" filter="url(#gs)" transform="translate(0 2)"/>'
    '<path d="M28 77a7 7 0 0 1 7-7h58a7 7 0 0 1 7 7v12a8 8 0 0 1-8 8H36a8 8 0 0 1-8-8z" fill="url(#dr)"/>'
    '<circle cx="89" cy="84" r="3" fill="#61bb46"/><path d="M36 84h30" stroke="#8d95a3" stroke-width="2.5" stroke-linecap="round"/>'
    + shadowed(arrow, 2, .3) + f'<g fill="url(#ar)" stroke="url(#ar)" stroke-width="3" stroke-linejoin="round">{arrow}</g>',
    '<linearGradient id="dr" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ffffff"/><stop offset="1" stop-color="#cfd4dd"/></linearGradient>'
    '<linearGradient id="ar" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#4db2ff"/><stop offset="1" stop-color="#0a66e0"/></linearGradient>', rim=.9)

# ---- Settings: a gear ----
def gear(cx, cy, teeth, r, depth, inner):
    pts = []
    for i in range(teeth * 4):
        a = 2 * math.pi * (i + .5) / (teeth * 4)
        rr = r if i % 4 in (0, 1) else r - depth
        pts.append(f"{cx + rr * math.cos(a):.2f} {cy + rr * math.sin(a):.2f}")
    return (f'<path fill-rule="evenodd" stroke-linejoin="round" d="M{" L".join(pts)}Z'
            f'M{cx + inner} {cy}a{inner} {inner} 0 1 0 {-2 * inner} 0a{inner} {inner} 0 1 0 {2 * inner} 0Z"/>')
g = gear(64, 62, 12, 41, 8, 14)
ICONS["settings"] = tile("#a9b0bc", "#4b515c", shadowed(g, 2.5, .4) + f'<g fill="url(#ge)" stroke="url(#ge)" stroke-width="2.5">{g}</g>'
    '<circle cx="64" cy="62" r="24" fill="none" stroke="#8f96a3" stroke-width="2"/>',
    '<linearGradient id="ge" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff"/><stop offset="1" stop-color="#ccd2dc"/></linearGradient>', middle="#757c89")

# ---- Text editor ----
lines = "".join(f'<path d="M42 {y}h{w}" stroke="#b9c0cb" stroke-width="3" stroke-linecap="round"/>' for y, w in [(44, 44), (54, 44), (64, 36), (74, 42), (84, 22)])
pencil = '<g transform="rotate(38 84 74)"><path d="M79 34h10v44l-5 12-5-12z" fill="#fdb827"/><path d="M79 78h10l-5 12z" fill="#f2d7ae"/><path d="M82.3 86h3.4l-1.7 4z" fill="#333"/><path d="M79 34h10v-4a3 3 0 0 0-3-3h-4a3 3 0 0 0-3 3z" fill="#e0606a"/><path d="M79 34h10v4h-10z" fill="#b9bec8"/><path d="M84 38h5v40h-5z" fill="#000" opacity=".1"/></g>'
ICONS["editor"] = tile("#ffffff", "#e3e6ec", '<path d="M4 4h120v24H4z" fill="url(#hd)"/>' + lines + shadowed(pencil, 2, .25) + pencil,
    '<linearGradient id="hd" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ffd65c"/><stop offset="1" stop-color="#f6b91f"/></linearGradient>', rim=.9)

# ---- Pictures: hills and a sun ----
ICONS["pictures"] = tile("#7fd0ff", "#e9f6ff",
    '<circle cx="84" cy="40" r="11" fill="#ffd23c"/><path d="M4 96L40 52l26 34 14-16 44 40v20H4z" fill="#2f9e57"/><path d="M4 110l34-34 40 44H4z" fill="#1f7f46"/>', rim=.9)

# ---- Calculator ----
keys = "".join(f'<rect x="{33 + c * 16.5}" y="{56 + r * 14.5}" width="13" height="11" rx="3" fill="{"#f5821f" if c == 3 else "#6b717d"}"/>' for r in range(3) for c in range(4))
ICONS["calculator"] = tile("#50545e", "#1b1d22", '<rect x="33" y="30" width="62.5" height="20" rx="4" fill="#cfe3c4"/><path d="M84 34.5v11" stroke="#22301c" stroke-width="3" stroke-linecap="round"/>' + keys, rim=.5)

# ---- Calendar: a page of days, today in red ----
days = "".join(
    f'<circle cx="{26 + c * 12.7:.1f}" cy="{52 + r * 13.5:.1f}" r="6.4" fill="#ff3b30"/>' if (r, c) == (2, 4) else
    f'<rect x="{21 + c * 12.7:.1f}" y="{47 + r * 13.5:.1f}" width="10" height="10" rx="2.6" fill="{"#c9ced8" if c >= 5 else "#dde1e8"}"/>'
    for r in range(5) for c in range(7))
rings = "".join(f'<rect x="{x}" y="10" width="5" height="16" rx="2.5" fill="#fff" opacity=".9"/>' for x in (38, 61.5, 85))
ICONS["calendar"] = tile("#ffffff", "#e3e6ec", '<path d="M4 4h120v30H4z" fill="url(#cr)"/>' + rings + days,
    '<linearGradient id="cr" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ff6b5f"/><stop offset="1" stop-color="#e2322a"/></linearGradient>', rim=.9)

# ---- Contacts: a card with a person on it, on warm leather ----
card = '<rect x="20" y="36" width="88" height="58" rx="9"/>'
person = '<circle cx="45" cy="57" r="9.5" fill="#9aa3b2"/><path d="M28.5 85a16.5 14 0 0 1 33 0z" fill="#9aa3b2"/>'
rules = "".join(f'<path d="M70 {y}h{w}" stroke="#c3c9d3" stroke-width="4" stroke-linecap="round"/>' for y, w in [(54, 26), (65, 22), (76, 16)])
ICONS["contacts"] = tile("#f5c983", "#c47c2e", shadowed(card, 3, .3) + f'<g fill="url(#cw)">{card}</g>' + person + rules,
    '<linearGradient id="cw" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff"/><stop offset="1" stop-color="#eceff4"/></linearGradient>', middle="#e2a454")

# ---- Any other program ----
sq = "".join(f'<rect x="{38 + (i % 2) * 28}" y="{36 + (i // 2) * 28}" width="24" height="24" rx="6" fill="{c}"/>' for i, c in enumerate(["#61bb46", "#fdb827", "#e03a3e", "#009ddc"]))
ICONS["program"] = tile("#ffffff", "#d3d8e0", sq, rim=.9)

# ---- The Trash: a silver bin, not a tile ----
slats = "".join(f'<path d="M{64 + (x - 64) * 1.0:.1f} 37L{64 + (x - 64) * .78:.1f} 113" stroke="#fff" stroke-opacity=".55" stroke-width="2.2"/>' for x in range(38, 92, 6))
ICONS["trash"] = f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
<defs><linearGradient id="b"><stop offset="0" stop-color="#8d949f"/><stop offset=".25" stop-color="#eef1f5"/><stop offset=".6" stop-color="#c3c9d2"/><stop offset="1" stop-color="#7b828d"/></linearGradient>
<linearGradient id="r"><stop offset="0" stop-color="#aab0ba"/><stop offset=".3" stop-color="#ffffff"/><stop offset="1" stop-color="#9aa1ac"/></linearGradient>
<filter id="soft" x="-20%" y="-20%" width="140%" height="140%"><feGaussianBlur stdDeviation="2.4"/></filter>
<clipPath id="body"><path d="M30 28L40 114Q64 121 88 114L98 28z"/></clipPath></defs>
<path d="M30 30L40 116Q64 123 88 116L98 30z" fill="#000" opacity=".4" filter="url(#soft)" transform="translate(0 2)"/>
<path d="M30 28L40 114Q64 121 88 114L98 28z" fill="url(#b)" fill-opacity=".93"/>
<g clip-path="url(#body)">{slats}<path d="M34 62q30 7 60 0M36 88q28 7 56 0" stroke="#5f6671" stroke-opacity=".55" stroke-width="2" fill="none"/></g>
<ellipse cx="64" cy="28" rx="36" ry="9.5" fill="url(#r)"/><ellipse cx="64" cy="28.6" rx="31.5" ry="7" fill="#4b515b"/><ellipse cx="64" cy="31" rx="29" ry="5.2" fill="#6b727d"/>
<path d="M28 28a36 9.5 0 0 0 72 0" fill="none" stroke="#fff" stroke-opacity=".7" stroke-width="1.5"/>
</svg>
'''

# ---- Activity: a heartbeat line on graphite ----
grid = "".join(f'<path d="M20 {y}h88" stroke="#3a4a3a" stroke-width="1.2"/>' for y in (40, 56, 72, 88))
beat = '<path d="M20 72h18l7-22 9 40 9-52 9 46 6-12h30" fill="none" stroke="#39e26a" stroke-width="5" stroke-linecap="round" stroke-linejoin="round"/>'
ICONS["activity"] = tile("#3b3f47", "#101215", grid + '<g filter="url(#gs)" opacity=".7">' + beat + '</g>' + beat, middle="#22252b", rim=.5)

# ---- Archives: a parcel with a zip ----
box = '<path d="M26 48l38-16 38 16v40L64 104 26 88z"/>'
ICONS["archives"] = tile("#f5e7c8", "#d9bf8c",
    shadowed(box, 2.5, .3) + '<path d="M26 48l38-16 38 16-38 16z" fill="#e7c98f"/><path d="M26 48l38 16v40L26 88z" fill="#c9a061"/><path d="M64 64l38-16v40L64 104z" fill="#b68a4c"/>'
    + '<path d="M45 40l38 16v14" fill="none" stroke="#7d5a2c" stroke-width="5"/>'
    + "".join(f'<path d="M{60 + (i % 2) * 6} {66 + i * 5}h4" stroke="#4a3a24" stroke-width="2.4"/>' for i in range(7)), middle="#ead6ad", rim=.9)

# ---- Get More Programs: a bag on blue ----
bag = '<path d="M34 50h60l-5 46a7 7 0 0 1-7 6H46a7 7 0 0 1-7-6z"/>'
ICONS["store"] = tile("#5ec2ff", "#0a5fd8", shadowed(bag, 2.5, .3) + f'<g fill="#fff">{bag}</g>'
    + '<path d="M50 54V44a14 14 0 0 1 28 0v10" fill="none" stroke="#fff" stroke-width="5" stroke-linecap="round"/>'
    + '<path d="M64 66v22M54 79l10 10 10-10" fill="none" stroke="#1e7ef0" stroke-width="5.5" stroke-linecap="round" stroke-linejoin="round"/>', middle="#2f91f5")

# ---- Software Update: a circular arrow on blue ----
ICONS["update"] = tile("#7fd3ff", "#1173ea",
    '<g fill="none" stroke="#000" stroke-opacity=".25" stroke-width="10" stroke-linecap="round" transform="translate(0 2.5)" filter="url(#gs)"><path d="M88 52a28 28 0 1 0 4 22"/></g>'
    + '<path d="M88 52a28 28 0 1 0 4 22" fill="none" stroke="#fff" stroke-width="10" stroke-linecap="round"/><path d="M97 33l-2 27-26-6z" fill="#fff"/>', middle="#36a3f7")

# ---- Applications: the folder, with four tiles on it ----
tiles4 = "".join(f'<rect x="{51 + (i % 2) * 14}" y="{60 + (i // 2) * 14}" width="11" height="11" rx="3" fill="{c}"/>' for i, c in enumerate(["#61bb46", "#fdb827", "#e03a3e", "#009ddc"]))
ICONS["applications"] = ICONS["files"].replace("</svg>", "") .rstrip() + tiles4 + "\n</svg>\n"

# ---- Torrents: a magnet over the G4's six colours ----
stripes = "".join(f'<path d="M4 {20 + i * 16}h120v16H4z" fill="{c}"/>' for i, c in enumerate(RAINBOW))
magnet = '<path d="M38 36h16v30a10 10 0 0 0 20 0V36h16v30a26 26 0 0 1-52 0z"/>'
ICONS["torrents"] = tile("#2b2f37", "#0d0f12", f'<g opacity=".22">{stripes}</g>' + shadowed(magnet, 3, .45)
    + f'<g fill="url(#mg)">{magnet}</g><path d="M38 36h16v12H38zM74 36h16v12H74z" fill="#e8ecf2"/>'
    + '<path d="M64 104v-12M56 98l8 8 8-8" stroke="#61bb46" stroke-width="5" fill="none" stroke-linecap="round" stroke-linejoin="round"/>',
    '<linearGradient id="mg" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#ff5a52"/><stop offset="1" stop-color="#c3141a"/></linearGradient>', middle="#1a1d23", rim=.5)

# ---- Notes: a page with a checklist, on warm yellow ----
page = '<path d="M32 30a7 7 0 0 1 7-7h50a7 7 0 0 1 7 7v62a7 7 0 0 1-7 7H39a7 7 0 0 1-7-7z"/>'
ring = lambda y: f'<circle cx="46" cy="{y}" r="5.2" fill="none" stroke="#c9ccd3" stroke-width="2.4"/>'
ICONS["notes"] = tile("#ffe680", "#f3b511",
    '<g transform="rotate(-4 64 62)">' + shadowed(page, 3, .28) + f'<g fill="url(#pg)">{page}</g>'
    + '<circle cx="46" cy="44" r="6.4" fill="#f3a712"/><path d="M42.8 44.2l2.3 2.4 4.3-4.8" fill="none" stroke="#fff" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"/>'
    + ring(60) + ring(76)
    + '<g stroke="#b9c0cb" stroke-width="3.2" stroke-linecap="round"><path d="M58 44h26M58 60h22M58 76h25"/></g>'
    + '<path d="M44 89h36" stroke="#dde1e7" stroke-width="3" stroke-linecap="round"/></g>',
    '<linearGradient id="pg" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ffffff"/><stop offset="1" stop-color="#f4f5f7"/></linearGradient>',
    middle="#fccf3c")

# ---- Reminders: a card of rows, each with a ring in a colour of the rainbow ----
rows = ""
for i, c in enumerate(["#009ddc", "#e03a3e", "#fdb827"]):
    y = 42 + i * 20
    fill = c if i == 0 else "none"
    rows += f'<circle cx="43" cy="{y}" r="6.3" fill="{fill}" stroke="{c}" stroke-width="2.6"/>'
    rows += f'<path d="M56 {y}h{30 - i * 5}" stroke="#aeb5c0" stroke-width="3.2" stroke-linecap="round"/>'
rows += '<path d="M39.8 42.2l2.3 2.4 4.3-4.8" fill="none" stroke="#fff" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"/>'
card = '<rect x="28" y="26" width="72" height="76" rx="9"/>'
ICONS["reminders"] = tile("#f4f6fa", "#c9d1de",
    shadowed(card, 2.5, .22) + f'<g fill="#fff">{card}</g>' + rows
    + '<path d="M28 92h72" stroke="#eef0f4" stroke-width="1.5"/>'
    + '<g fill="#61bb46"><circle cx="86" cy="92" r="9"/></g><path d="M86 87v10M81 92h10" stroke="#fff" stroke-width="2.8" stroke-linecap="round"/>',
    rim=.9)

# ---- Stickies: two notes, one over the other, a corner turned up ----
back_note = '<path d="M30 34l52-9 8 50-52 9z"/>'
front_note = '<path d="M42 44h50v38l-12 12H42z"/>'
ICONS["stickies"] = tile("#7fd8d0", "#1c8f96",
    shadowed(back_note, 2.5, .3) + f'<g fill="#ff9fc1">{back_note}</g>'
    + shadowed(front_note, 3, .32) + f'<g fill="url(#sy)">{front_note}</g>'
    + '<path d="M80 94l12-12H82a2 2 0 0 0-2 2z" fill="#e8c23a"/>'
    + '<g stroke="#c9a21c" stroke-width="2.6" stroke-linecap="round" opacity=".7"><path d="M50 58h32M50 68h26M50 78h18"/></g>',
    '<linearGradient id="sy" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff59a"/><stop offset="1" stop-color="#ffe35a"/></linearGradient>',
    middle="#3cb4b2")

# ---- Voice Memos: a waveform on red ----
heights = [8, 14, 26, 18, 40, 52, 34, 46, 28, 16, 30, 12, 6]
bars = "".join(f'<rect x="{25 + i * 6.3:.1f}" y="{62 - h / 2:.1f}" width="3.6" height="{h}" rx="1.8"/>' for i, h in enumerate(heights))
ICONS["voicememos"] = tile("#ff7a68", "#c4161c", shadowed(bars, 2, .25) + f'<g fill="#fff">{bars}</g>', middle="#ec3b33")

# ---- Books: an open book, white, on orange ----
open_book = '<path d="M64 42c-9-7-22-9-34-6v54c12-3 25-1 34 6 9-7 22-9 34-6V36c-12-3-25-1-34 6z"/>'
ICONS["books"] = tile("#ffb648", "#ee6a0a",
    shadowed(open_book, 2.6, .3) + f'<g fill="#fff">{open_book}</g>'
    + '<path d="M64 43v52" stroke="#f3b780" stroke-width="2.2"/>'
    + '<g stroke="#f7cfa8" stroke-width="2.2" stroke-linecap="round" fill="none">'
    + "".join(f'<path d="M38 {52 + i * 9}c8-1.6 14-.6 20 1.8M90 {52 + i * 9}c-8-1.6-14-.6-20 1.8"/>' for i in range(4))
    + '</g>', middle="#f98c1f")

# ---- Dictionary: a book bound in red, "Aa" on its cover ----
cover = '<rect x="33" y="24" width="62" height="78" rx="6"/>'
ICONS["dictionary"] = tile("#f3f4f7", "#c9ced8",
    shadowed(cover, 2.6, .3) + '<g fill="url(#dc)">' + cover + '</g>'
    + '<rect x="33" y="24" width="9" height="78" rx="4" fill="#000" opacity=".18"/>'
    + '<path d="M95 30v66" stroke="#fff" stroke-width="2" opacity=".25"/>'
    + '<text x="68" y="74" text-anchor="middle" font-family="DejaVu Serif, serif" font-weight="bold" font-size="30" fill="#f7e7c2">Aa</text>',
    '<linearGradient id="dc" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#c2382f"/><stop offset="1" stop-color="#8e1f19"/></linearGradient>',
    rim=.9)

# ---- Font Book: a dark bound book, a gilt "F" on it ----
fb = '<rect x="33" y="24" width="62" height="78" rx="6"/>'
ICONS["fontbook"] = tile("#f3f4f7", "#c9ced8",
    shadowed(fb, 2.6, .3) + '<g fill="url(#fbk)">' + fb + '</g>'
    + '<rect x="33" y="24" width="9" height="78" rx="4" fill="#000" opacity=".25"/>'
    + '<text x="68" y="80" text-anchor="middle" font-family="DejaVu Serif, serif" font-size="46" fill="url(#fgold)">F</text>',
    '<linearGradient id="fbk" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#4b4f58"/><stop offset="1" stop-color="#25272c"/></linearGradient>'
    '<linearGradient id="fgold" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#f6dc8e"/><stop offset="1" stop-color="#c9963c"/></linearGradient>',
    rim=.9)

# ---- Console: a dark screen of log lines, a warning in yellow ----
scr = '<rect x="24" y="30" width="80" height="62" rx="7"/>'
lines = "".join(f'<path d="M33 {47 + i * 9}h{w}" />' for i, w in enumerate([38, 50, 26, 44]))
ICONS["console"] = tile("#f3f4f7", "#c9ced8",
    shadowed(scr, 2.6, .3) + '<g fill="#2b2d31">' + scr + '</g>'
    + '<text x="33" y="42" font-family="DejaVu Sans Mono, monospace" font-weight="bold" font-size="9" fill="#ffd60a">WARNING:</text>'
    + '<g stroke="#e6e8ec" stroke-width="3" stroke-linecap="round" opacity=".85">' + lines + '</g>',
    rim=.9)

for name, svg in ICONS.items():
    with open(os.path.join(HERE, name + ".svg"), "w") as f:
        f.write(svg)

# ---- The menu bar's G4 (drawn from the same shapes as the fetch's) ----
sys.path.insert(0, os.path.join(HERE, ".."))
from g4shape import H, WIDTH, inside, stripe  # noqa: E402


def g4_svg(height, pad=0):
    """The rainbow G4 as horizontal runs, four per unit, so it stays crisp."""
    n = 8
    out = []
    for j in range(H * n):
        y = (j + .5) / n
        x, start = 0, None
        for i in range(WIDTH * n + 1):
            on = i < WIDTH * n and inside((i + .5) / n, y)
            if on and start is None:
                start = i
            elif not on and start is not None:
                out.append(f'<path fill="{RAINBOW[stripe(y)]}" d="M{start / n} {j / n}h{(i - start) / n}v{1 / n + .01}h-{(i - start) / n}z"/>')
                start = None
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{-pad} {-pad} {WIDTH + 2 * pad} {H + 2 * pad}" '
            f'height="{height}" shape-rendering="geometricPrecision">{"".join(out)}</svg>\n')


with open(os.path.join(HERE, "..", "menu-g4.svg"), "w") as f:
    f.write(g4_svg(14))
print(len(ICONS), "icons")
