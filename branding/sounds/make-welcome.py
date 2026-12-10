#!/usr/bin/env python3
"""G4 Linux's welcome chime: six notes rising, one for each stripe of the
rainbow G4, settling into a warm chord. An original piece, synthesised here.

    python3 make-welcome.py welcome.wav        # needs numpy
"""
import sys
import wave

import numpy as np

RATE = 44100
LENGTH = 4.6                       # seconds
t = np.arange(int(RATE * LENGTH)) / RATE
out = np.zeros((2, t.size))


def note(freq):
    """A soft bell: a few partials, each fading at its own pace."""
    partials = [(1.0, 1.0, 1.6), (2.0, 0.32, 2.6), (3.01, 0.14, 4.0), (4.2, 0.06, 6.5), (0.5, 0.18, 1.1)]
    sig = np.zeros(t.size)
    for mult, amp, decay in partials:
        sig += amp * np.sin(2 * np.pi * freq * mult * t) * np.exp(-decay * t)
    attack = np.clip(t / 0.012, 0, 1)
    return sig * attack


def place(sig, start, gain, pan):
    i = int(start * RATE)
    n = t.size - i
    left, right = np.cos(pan * np.pi / 2), np.sin(pan * np.pi / 2)
    out[0, i:] += gain * left * sig[:n]
    out[1, i:] += gain * right * sig[:n]


# D major add 6/9, rising: D4 F#4 A4 B4 D5 F#5, the six stripes left to right.
notes = [293.66, 369.99, 440.00, 493.88, 587.33, 739.99]
for k, f in enumerate(notes):
    place(note(f), 0.08 + k * 0.095, 0.22 - k * 0.012, 0.25 + k * 0.1)

# Underneath, a warm pad (D3 and A3, gently detuned) that swells and settles.
swell = np.clip((t - 0.35) / 0.9, 0, 1) ** 1.6 * np.exp(-np.clip(t - 1.6, 0, None) * 0.9)
for f, g in [(146.83, 0.16), (220.0, 0.11), (293.66, 0.06)]:
    pad = sum(np.sin(2 * np.pi * f * (1 + d) * t + p) for d, p in [(-0.0015, 0.0), (0.0013, 1.3), (0.0, 2.2)]) / 3
    out[0] += g * pad * swell
    out[1] += g * pad * swell * 0.96

# A little room: a few diffuse echoes, each fainter and darker.
wet = np.zeros_like(out)
rng = np.random.default_rng(4)
for k in range(18):
    delay = int(RATE * (0.021 + 0.037 * k + rng.uniform(0, 0.01)))
    gain = 0.42 * (0.80 ** k)
    for ch in range(2):
        d = delay + (k * 17 if ch else 0)
        wet[ch, d:] += gain * out[ch, :-d]
kernel = np.ones(9) / 9
for ch in range(2):
    wet[ch] = np.convolve(wet[ch], kernel, mode="same")
mix = out + 0.35 * wet

# Fade the very end, then set the level at -7 dBFS.
mix *= np.clip((LENGTH - t) / 0.6, 0, 1)
mix *= 10 ** (-7 / 20) / np.max(np.abs(mix))
data = (mix.T * 32767).astype("<i2").tobytes()
with wave.open(sys.argv[1] if len(sys.argv) > 1 else "welcome.wav", "wb") as w:
    w.setnchannels(2)
    w.setsampwidth(2)
    w.setframerate(RATE)
    w.writeframes(data)
