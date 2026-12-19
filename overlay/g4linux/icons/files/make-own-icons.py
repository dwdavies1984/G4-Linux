#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""G4 Linux's own Files, Browser and Mail icons, in WhiteSur's tile (a 56-pixel rounded
square, radius 13, on a 64-pixel canvas, a soft shadow under it), so they sit with the
rest of the Dock, and Files' and Browser's one-colour (symbolic) glyphs; and Photos (a stack
of photographs). Written here as SVG: g4-files.svg, g4-browser.svg, g4-mail.svg,
g4-files-symbolic.svg, g4-browser-symbolic.svg, g4-photos.svg; and Passwords (a padlock with
the G4 rainbow along it, and a key as its one-colour glyph) and Sound Mixer (faders): g4-passwords.svg,
g4-passwords-symbolic.svg, g4-mixer.svg. (App Store is G4 Linux's own already:
branding/art/apps/store.svg, copied here as g4-store.svg.)
The G4 rainbow is G4 Linux's mark's (branding/art/menu-g4.svg)."""
import math

RAINBOW = ["#61bb46", "#fdb827", "#f5821f", "#e03a3e", "#963d97", "#009ddc"]


def tile(top, bottom, body, defs=""):
    return f'''<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64" viewBox="0 0 64 64">
<defs>
<filter id="shadow" x="-25%" y="-25%" width="150%" height="150%"><feGaussianBlur stdDeviation="1.2"/></filter>
<linearGradient id="tile" x1="0" y1="4" x2="0" y2="60" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="{top}"/><stop offset="1" stop-color="{bottom}"/></linearGradient>
{defs}
</defs>
<rect x="4" y="5.2" width="56" height="56" rx="13" fill="#000" opacity=".28" filter="url(#shadow)"/>
<rect x="4" y="4" width="56" height="56" rx="13" fill="url(#tile)"/>
{body}
<rect x="4.4" y="4.4" width="55.2" height="55.2" rx="12.6" fill="none" stroke="#fff" stroke-opacity=".38" stroke-width=".8"/>
</svg>
'''


def files():
    # A folder seen from the front, the G4 rainbow along its tab: ours, plainly.
    stripes = "".join(
        f'<rect x="{16 + i * 3.2:.1f}" y="17.2" width="3.2" height="2.6" fill="{c}"/>' for i, c in enumerate(RAINBOW))
    defs = '''<linearGradient id="back" x1="0" y1="16" x2="0" y2="46" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#4b9de8"/><stop offset="1" stop-color="#2a74cf"/></linearGradient>
<linearGradient id="front" x1="0" y1="25" x2="0" y2="48" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#7cc0f7"/><stop offset="1" stop-color="#3f93e4"/></linearGradient>'''
    body = f'''<path d="M15 19.5a3 3 0 0 1 3-3h8.6c1 0 1.7.4 2.3 1.1l1.6 1.9h15.5a3 3 0 0 1 3 3v21.5a3 3 0 0 1-3 3H18a3 3 0 0 1-3-3z" fill="url(#back)"/>
{stripes}
<rect x="18" y="23" width="28" height="9" rx="1.4" fill="#fff" opacity=".92"/>
<path d="M13.6 27.4a2.8 2.8 0 0 1 2.8-2.8h31.2a2.8 2.8 0 0 1 2.8 2.8l-1.2 16.8a3 3 0 0 1-3 2.8H17.8a3 3 0 0 1-3-2.8z" fill="url(#front)"/>
<path d="M14.2 28.6h35.6" stroke="#fff" stroke-opacity=".55" stroke-width=".9"/>
<rect x="27" y="31.4" width="10" height="2.2" rx="1.1" fill="#fff" opacity=".75"/>'''
    return tile("#fbfcfe", "#e3e9f1", body, defs)


def browser():
    # A globe of the Tasman blues, its lines of latitude and longitude, and the G4 rainbow
    # around it, an orbit rather than a compass.
    cx, cy, r = 32, 32.5, 15.5
    lines = []
    for lat in (-0.55, 0, 0.55):
        y = cy + lat * r
        w = r * math.sqrt(1 - lat * lat)
        lines.append(f'<ellipse cx="{cx}" cy="{y:.2f}" rx="{w:.2f}" ry="{w * 0.22:.2f}" fill="none"/>')
    for k in (0.35, 0.75):
        lines.append(f'<ellipse cx="{cx}" cy="{cy}" rx="{r * k:.2f}" ry="{r:.2f}" fill="none"/>')
    lines.append(f'<line x1="{cx}" y1="{cy - r}" x2="{cx}" y2="{cy + r}"/>')
    arcs = []
    rx, ry, tilt = 23.0, 7.4, -22
    for i, c in enumerate(RAINBOW):
        d = (i - 2.5) * 0.95
        arcs.append(f'<ellipse cx="{cx}" cy="{cy}" rx="{rx + d:.2f}" ry="{ry + d * 0.32:.2f}" fill="none" stroke="{c}" stroke-width="1.05"/>')
    ring = "".join(arcs)
    defs = f'''<radialGradient id="globe" cx="26" cy="25" r="22" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#8fd3ff"/><stop offset=".55" stop-color="#3a8fe0"/><stop offset="1" stop-color="#1d4f9e"/></radialGradient>
<clipPath id="front"><rect x="0" y="{cy}" width="64" height="40" transform="rotate({tilt} {cx} {cy})"/></clipPath>
<clipPath id="behind"><rect x="0" y="{cy - 40}" width="64" height="40" transform="rotate({tilt} {cx} {cy})"/></clipPath>'''
    body = f'''<g transform="rotate({tilt} {cx} {cy})" clip-path="url(#behind)" opacity=".55">{ring}</g>
<circle cx="{cx}" cy="{cy}" r="{r}" fill="url(#globe)"/>
<g stroke="#fff" stroke-opacity=".55" stroke-width=".7">{"".join(lines)}</g>
<ellipse cx="{cx - 5}" cy="{cy - 8}" rx="7" ry="4" fill="#fff" opacity=".22"/>
<g transform="rotate({tilt} {cx} {cy})" clip-path="url(#front)">{ring}</g>'''
    return tile("#1f3f73", "#0d1f40", body, defs)


def mail():
    # A clean white envelope on a calm blue: the theme's accent, quietened, as its neighbours are.
    defs = '''<linearGradient id="paper" x1="0" y1="20" x2="0" y2="45" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#ffffff"/><stop offset="1" stop-color="#e9eef5"/></linearGradient>
<filter id="lift" x="-20%" y="-20%" width="140%" height="140%"><feGaussianBlur stdDeviation=".8"/></filter>'''
    body = '''<rect x="13.5" y="21.6" width="37" height="25" rx="3" fill="#0b2a55" opacity=".35" filter="url(#lift)"/>
<rect x="13.5" y="20" width="37" height="25" rx="3" fill="url(#paper)"/>
<path d="M14.6 21.6 32 34.2l17.4-12.6" fill="none" stroke="#9fb5d1" stroke-width="1.5" stroke-linejoin="round"/>
<path d="M14.6 43.6 27.4 31.2M49.4 43.6 36.6 31.2" fill="none" stroke="#c6d4e6" stroke-width="1.1"/>'''
    return tile("#5ea7ee", "#2f74cf", body, defs)


def photos():
    # A stack of photographs, fanned, Aoraki at dusk on the top one: G4 Linux's Photos.
    defs = '''<linearGradient id="sky" x1="0" y1="22" x2="0" y2="40" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#f6a65a"/><stop offset=".55" stop-color="#f3c98b"/><stop offset="1" stop-color="#9cc4e8"/></linearGradient>
<linearGradient id="peak" x1="0" y1="24" x2="0" y2="44" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#5d6f8f"/><stop offset="1" stop-color="#2f3e5c"/></linearGradient>
<filter id="card" x="-20%" y="-20%" width="140%" height="140%"><feGaussianBlur stdDeviation=".7"/></filter>'''
    def card(angle, dx, dy, inner):
        return (f'<g transform="rotate({angle} 32 33) translate({dx} {dy})">'
                f'<rect x="14.5" y="18.8" width="35" height="27" rx="1.6" fill="#000" opacity=".22" filter="url(#card)"/>'
                f'<rect x="14.5" y="17.6" width="35" height="27" rx="1.6" fill="#fff"/>{inner}</g>')
    faded = '<rect x="16.6" y="19.7" width="30.8" height="19.6" rx=".6" fill="#c9d6e3"/>'
    top = ('<rect x="16.6" y="19.7" width="30.8" height="19.6" rx=".6" fill="url(#sky)"/>'
           '<path d="M16.6 39.3 25 29.5l3 2.6 6.4-8.6 5.2 6.3 2.3-1.8 5.5 11.3z" fill="url(#peak)"/>'
           '<path d="m34.4 23.5 2.6 3.1-1.5-.5-1.3 1.6-.8-1.4-1.4.8z" fill="#fff" opacity=".9"/>'
           '<circle cx="21.5" cy="24.2" r="1.7" fill="#fff4dc" opacity=".9"/>')
    body = card(-11, -1.2, .6, faded) + card(7, 1.4, -.4, faded) + card(-1.5, 0, 0, top)
    return tile("#eaf4fd", "#c7def3", body, defs)


def passwords():
    # A padlock, the G4 rainbow along the top of its body, on deep teal: G4 Linux's Passwords
    # (the login passwords, kept locked until the login password opens them). Ours: no key,
    # keyring or keyhole tile, and it reads at 16 pixels as a white lock on teal.
    stripes = "".join(
        f'<rect x="{16 + i * 32 / 6:.3f}" y="28" width="{32 / 6 + .05:.3f}" height="3.4" fill="{c}"/>' for i, c in enumerate(RAINBOW))
    defs = '''<linearGradient id="shackle" x1="0" y1="12" x2="0" y2="30" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#f6f8fa"/><stop offset="1" stop-color="#aeb8c2"/></linearGradient>
<linearGradient id="body" x1="0" y1="28" x2="0" y2="51" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#ffffff"/><stop offset="1" stop-color="#dce3e9"/></linearGradient>
<filter id="lockshadow" x="-20%" y="-20%" width="140%" height="140%"><feGaussianBlur stdDeviation="1"/></filter>
<clipPath id="lockbody"><rect x="16" y="28" width="32" height="23" rx="5"/></clipPath>'''
    body = (f'<path d="M23.2 30v-6.4a8.8 8.8 0 0 1 17.6 0V30" fill="none" stroke="#000" stroke-opacity=".3" stroke-width="4.8" transform="translate(0 1.2)" filter="url(#lockshadow)"/>'
            f'<path d="M23.2 30v-6.4a8.8 8.8 0 0 1 17.6 0V30" fill="none" stroke="url(#shackle)" stroke-width="4.8"/>'
            f'<rect x="16" y="29.4" width="32" height="23" rx="5" fill="#000" opacity=".35" filter="url(#lockshadow)"/>'
            f'<rect x="16" y="28" width="32" height="23" rx="5" fill="url(#body)"/>'
            f'<g clip-path="url(#lockbody)">{stripes}</g>'
            f'<path fill="#0f5c56" d="M32 35.4a3.3 3.3 0 0 1 1.7 6.1l.9 5.3h-5.2l.9-5.3A3.3 3.3 0 0 1 32 35.4z"/>')
    return tile("#22a093", "#0b5d55", body, defs)


def mixer():
    # Three faders, each set differently, their marks in the G4 rainbow: G4 Linux's Sound Mixer.
    defs = '''<linearGradient id="knob" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ffffff"/><stop offset="1" stop-color="#c9ced6"/></linearGradient>
<filter id="knobshadow" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation=".6"/></filter>'''
    body = []
    for i, (x, y, c) in enumerate(((20.5, 37.5, "#61bb46"), (32, 24.5, "#f5821f"), (43.5, 31, "#009ddc"))):
        body.append(f'<rect x="{x - 1.7}" y="15" width="3.4" height="34" rx="1.7" fill="#131519"/>')
        body.append(f'<rect x="{x - .6}" y="15.6" width="1.2" height="32.8" rx=".6" fill="#fff" opacity=".07"/>')
        for t in range(6):
            body.append(f'<rect x="{x + 3.6}" y="{17.5 + t * 6:.1f}" width="2.4" height=".7" fill="#fff" opacity=".22"/>')
        body.append(f'<rect x="{x - 6}" y="{y - 2.6}" width="12" height="7" rx="1.8" fill="#000" opacity=".45" filter="url(#knobshadow)"/>')
        body.append(f'<rect x="{x - 6}" y="{y - 3.5}" width="12" height="7" rx="1.8" fill="url(#knob)"/>')
        body.append(f'<rect x="{x - 4.4}" y="{y - .6}" width="8.8" height="1.2" rx=".6" fill="{c}"/>')
    return tile("#4d525c", "#212429", "".join(body), defs)


def symbolic(body):
    # One colour, filled shapes only (GTK colours symbolic icons by filling their paths).
    return f'''<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" viewBox="0 0 16 16">
<g fill="#bebebe">
{body}
</g>
</svg>
'''


def files_symbolic():
    # The folder, its tab and the label's slot: G4 Linux's Files, not a face.
    return symbolic('''<path fill-rule="evenodd" d="M3 2h3.6c.4 0 .8.2 1.1.5L9 4h4a1.5 1.5 0 0 1 1.5 1.5v6.5A1.5 1.5 0 0 1 13 13.5H3A1.5 1.5 0 0 1 1.5 12V3.5A1.5 1.5 0 0 1 3 2zm0 4.5V12h10V6.5z"/>
<rect x="6" y="8.2" width="4" height="1.3" rx=".65"/>''')


def passwords_symbolic():
    # A key, its bow open: in place of a password manager's keyhole-in-a-ring mark.
    return symbolic('''<g transform="rotate(-45 8 8)">
<path fill-rule="evenodd" d="M4.7 3.8a4.2 4.2 0 1 1 0 8.4 4.2 4.2 0 0 1 0-8.4zm0 2.5a1.7 1.7 0 1 0 0 3.4 1.7 1.7 0 0 0 0-3.4z"/>
<path d="M8.4 6.9h7.1v2.2h-1.1v2.5h-1.8V9.1h-.9v1.7h-1.8V9.1H8.4z"/>
</g>''')


def browser_symbolic():
    # The globe and its orbit: not a compass.
    ring = lambda rx, ry, w: (f'<path fill-rule="evenodd" d="M{8 - rx} 8a{rx} {ry} 0 1 0 {2 * rx} 0a{rx} {ry} 0 1 0 {-2 * rx} 0z'
                              f'M{8 - rx + w} 8a{rx - w} {ry - w} 0 1 0 {2 * (rx - w)} 0a{rx - w} {ry - w} 0 1 0 {-2 * (rx - w)} 0z"/>')
    return symbolic(ring(5, 5, 1.1) + "\n" + ring(2.2, 5, .9) + "\n" + '<rect x="3" y="7.45" width="10" height="1.1"/>' + "\n" +
                    '<g transform="rotate(-22 8 8)">' + ring(7.6, 2.5, .9) + "</g>")


for name, svg in (("g4-files", files()), ("g4-browser", browser()), ("g4-mail", mail()),
                  ("g4-files-symbolic", files_symbolic()), ("g4-browser-symbolic", browser_symbolic()),
                  ("g4-photos", photos()), ("g4-passwords", passwords()), ("g4-mixer", mixer()),
                  ("g4-passwords-symbolic", passwords_symbolic())):
    with open(f"{name}.svg", "w") as f:
        f.write(svg)
    print(name)
