#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""ppmdiff.py REF_DIR TEST_DIR: per scene, the share of pixels that differ by more than
a small tolerance (8 in any channel). Exit 1 if any scene differs by more than 1%."""
import os, sys
def read(p):
    with open(p, 'rb') as f:
        data = f.read()
    parts, i = [], 0
    while len(parts) < 4:
        while data[i:i+1].isspace(): i += 1
        j = i
        while not data[j:j+1].isspace(): j += 1
        parts.append(data[i:j]); i = j
    i += 1
    w, h = int(parts[1]), int(parts[2])
    return w, h, data[i:i + w * h * 3]
ref, test = sys.argv[1], sys.argv[2]
bad = 0
for name in sorted(os.listdir(ref)):
    if not name.endswith('.ppm'): continue
    t = os.path.join(test, name)
    if not os.path.exists(t):
        print(f"{name[:-4]:18} MISSING"); bad = 1; continue
    w, h, a = read(os.path.join(ref, name)); _, _, b = read(t)
    n = w * h; diff = 0
    for k in range(n):
        o = 3 * k
        if abs(a[o] - b[o]) > 8 or abs(a[o+1] - b[o+1]) > 8 or abs(a[o+2] - b[o+2]) > 8: diff += 1
    pct = 100.0 * diff / n
    print(f"{name[:-4]:18} {pct:6.2f}% of pixels differ  {'OK' if pct <= 1 else 'WRONG'}")
    if pct > 1: bad = 1
sys.exit(bad)
