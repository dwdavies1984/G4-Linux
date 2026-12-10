#!/usr/bin/env python3
"""The Doom icon: Freedoom's own marine face (STFST01, BSD licence), taken
from the game file G4 Linux ships, drawn pixel for pixel on a dark tile.

    python3 doom-face.py /usr/share/doom/freedoom2.wad > doom-face.svg-part
Prints SVG <rect>s for make-icons.py to place on its tile.
"""
import struct
import sys

wad = open(sys.argv[1], "rb").read()
kind, count, table = struct.unpack_from("<4sii", wad, 0)
lumps = {}
for i in range(count):
    pos, size, name = struct.unpack_from("<ii8s", wad, table + 16 * i)
    lumps[name.rstrip(b"\0").decode()] = wad[pos:pos + size]
palette = lumps["PLAYPAL"][:768]
pic = lumps[sys.argv[2] if len(sys.argv) > 2 else "STFST01"]
w, h, _, _ = struct.unpack_from("<HHhh", pic, 0)
offsets = struct.unpack_from("<%dI" % w, pic, 8)
pixels = {}
for x, off in enumerate(offsets):
    while pic[off] != 0xFF:
        top, length = pic[off], pic[off + 1]
        for k in range(length):
            pixels[(x, top + k)] = pic[off + 3 + k]
        off += length + 4
print(f"<!-- {w}x{h} -->")
for (x, y), c in sorted(pixels.items()):
    r, g, b = palette[3 * c:3 * c + 3]
    print(f'<rect x="{x}" y="{y}" width="1.02" height="1.02" fill="#{r:02x}{g:02x}{b:02x}"/>')
