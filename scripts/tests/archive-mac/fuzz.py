#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Damage the test files at random and feed them to macarc-cli, built with
AddressSanitizer and UBSan: every run must end in OK, a warning or a plain FAILED,
never a sanitizer report, a crash or a hang.

    fuzz.py MACARC_CLI FILES_DIR [ROUNDS_PER_FILE]
"""
import os
import random
import shutil
import subprocess
import sys
import tempfile


def damage(blob, rnd):
    b = bytearray(blob)
    how = rnd.choice(['flip', 'flip', 'flip', 'cut', 'zero', 'grow', 'length'])
    if how == 'flip':
        for _ in range(rnd.randint(1, 12)):
            b[rnd.randrange(len(b))] ^= 1 << rnd.randrange(8)
    elif how == 'cut':
        del b[rnd.randrange(len(b)):]
    elif how == 'zero':
        at = rnd.randrange(len(b))
        b[at:at + rnd.randint(1, 64)] = bytes(min(64, len(b) - at))
    elif how == 'grow':
        at = rnd.randrange(len(b))
        b[at:at] = bytes(rnd.getrandbits(8) for _ in range(rnd.randint(1, 300)))
    else:                       # a length or offset field made huge or odd
        at = rnd.randrange(max(1, len(b) - 4))
        b[at:at + 4] = rnd.choice([b'\xff\xff\xff\xff', b'\x7f\xff\xff\xff', b'\x00\x01\x00\x00',
                                   b'\x00\x00\x00\x01'])
    return bytes(b)


def main():
    cli, files = sys.argv[1], sys.argv[2]
    rounds = int(sys.argv[3]) if len(sys.argv) > 3 else 100
    rnd = random.Random(1984)
    env = dict(os.environ, ASAN_OPTIONS='detect_leaks=1:abort_on_error=0:exitcode=99',
               UBSAN_OPTIONS='print_stacktrace=1:halt_on_error=1:exitcode=98')
    bad = 0
    runs = 0
    outcomes = {}
    for name in sorted(os.listdir(files)):
        if name == 'manifest.json':
            continue
        blob = open(os.path.join(files, name), 'rb').read()
        for i in range(rounds):
            work = tempfile.mkdtemp(prefix='fuzz')
            src = os.path.join(work, name)
            with open(src, 'wb') as f:
                f.write(damage(blob, rnd))
            try:
                p = subprocess.run([cli, src, os.path.join(work, 'out')], capture_output=True, timeout=60,
                                   env=env)
                out = (p.stdout + p.stderr).decode('utf-8', 'replace')
                kind = out.split(':')[0].strip()
                if p.returncode not in (0, 1) or 'Sanitizer' in out or 'runtime error' in out:
                    bad += 1
                    keep = os.path.join(files, '..', 'fuzz-failed-%s-%d' % (name, i))
                    shutil.copy(src, keep)
                    head = [l for l in out.splitlines() if 'ERROR' in l or 'runtime error' in l or 'SUMMARY' in l]
                    frames = [l.strip() for l in out.splitlines() if l.strip().startswith('#')][:4]
                    print('FAILED on %s round %d (kept as %s): %s | %s' % (name, i, keep, ' / '.join(head[:2]),
                                                                       ' < '.join(frames)))
                outcomes[kind] = outcomes.get(kind, 0) + 1
            except subprocess.TimeoutExpired:
                bad += 1
                keep = os.path.join(files, '..', 'fuzz-hang-%s-%d' % (name, i))
                shutil.copy(src, keep)
                print('HANG on %s round %d (kept as %s)' % (name, i, keep))
            runs += 1
            shutil.rmtree(work, ignore_errors=True)
    print('fuzz: %d runs, %d problems; outcomes: %s' % (runs, bad, outcomes))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
