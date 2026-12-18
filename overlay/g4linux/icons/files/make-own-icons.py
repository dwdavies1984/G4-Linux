#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""G4 Linux's own Files, Browser and Mail icons, in WhiteSur's tile (a 56-pixel rounded
square, radius 13, on a 64-pixel canvas, a soft shadow under it), so they sit with the
rest of the Dock, and Files' and Browser's one-colour (symbolic) glyphs. Written here as SVG:
g4-files.svg, g4-browser.svg, g4-mail.svg, g4-files-symbolic.svg, g4-browser-symbolic.svg.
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


def browser_symbolic():
    # The globe and its orbit: not a compass.
    ring = lambda rx, ry, w: (f'<path fill-rule="evenodd" d="M{8 - rx} 8a{rx} {ry} 0 1 0 {2 * rx} 0a{rx} {ry} 0 1 0 {-2 * rx} 0z'
                              f'M{8 - rx + w} 8a{rx - w} {ry - w} 0 1 0 {2 * (rx - w)} 0a{rx - w} {ry - w} 0 1 0 {-2 * (rx - w)} 0z"/>')
    return symbolic(ring(5, 5, 1.1) + "\n" + ring(2.2, 5, .9) + "\n" + '<rect x="3" y="7.45" width="10" height="1.1"/>' + "\n" +
                    '<g transform="rotate(-22 8 8)">' + ring(7.6, 2.5, .9) + "</g>")


for name, svg in (("g4-files", files()), ("g4-browser", browser()), ("g4-mail", mail()),
                  ("g4-files-symbolic", files_symbolic()), ("g4-browser-symbolic", browser_symbolic())):
    with open(f"{name}.svg", "w") as f:
        f.write(svg)
    print(name)
