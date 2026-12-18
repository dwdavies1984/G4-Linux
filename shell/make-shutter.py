#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Make shutter.wav: the camera-shutter sound g4-shell plays for a screenshot.

Made from nothing but noise and a sine: a quick "click" as the blades open, a
softer "clack" as they close 85 ms later, each a burst of filtered noise with a
low thump under it. 22050 Hz, mono, 16-bit, about a quarter of a second.

    python3 make-shutter.py [OUT.wav]
"""
import math
import random
import struct
import sys
import wave

RATE = 22050


def burst(at, length, loud, bright, thump_hz, seed):
    """A burst of noise, high-passed by `bright` (0-1), with a decaying low thump."""
    rnd = random.Random(seed)
    out = []
    prev_in = prev_out = 0.0
    for i in range(int(length * RATE)):
        t = i / RATE
        env = math.exp(-t * 90) * (1 - math.exp(-t * 4000))     # sharp attack, fast decay
        n = rnd.uniform(-1, 1)
        # A one-pole high-pass: the brighter, the more of the hiss is kept.
        hp = bright * (prev_out + n - prev_in)
        prev_in, prev_out = n, hp
        thump = math.sin(2 * math.pi * thump_hz * t) * math.exp(-t * 60) * 0.55
        out.append((at, i, loud * env * (0.75 * hp + thump)))
    return out


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "shutter.wav"
    total = int(0.26 * RATE)
    buf = [0.0] * total
    for at, i, v in burst(0.000, 0.10, 0.85, 0.96, 180, 1) + burst(0.085, 0.16, 0.6, 0.90, 120, 2):
        j = int(at * RATE) + i
        if j < total:
            buf[j] += v
    # Fade the last few milliseconds, so it ends without a click of its own.
    fade = int(0.02 * RATE)
    for k in range(fade):
        buf[total - 1 - k] *= k / fade
    peak = max(abs(v) for v in buf) or 1
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b"".join(struct.pack("<h", int(v / peak * 0.8 * 32767)) for v in buf))


if __name__ == "__main__":
    main()
