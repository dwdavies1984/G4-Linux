#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Rename G4 Linux's internal names from the old codename "velocity".

Run once, from the top of the source tree, when no build is running (the build
root reads overlay/ live):

    scripts/rename-internal.py            show what would change
    scripts/rename-internal.py --apply    change it

Commands become g4-* (g4-get, g4-run, g4-install, g4-browser, g4-splash,
g4-setup, g4-session); everything else becomes g4linux (the package category
and repository, /usr/share/g4linux, the g4linux.live and g4linux.install boot
arguments, the CD's g4linux/root.sfs). Kept: the build VM's name
(velocity-forge) and the Phase 0 test disk (velocity-test, its root password
and first-light marker), which exist outside the tree.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SKIP_DIRS = {"out", "__pycache__", ".git", ".tools"}   # .tools: Lima and its VM
# Tied to the Phase 0 test disk image, which is not rebuilt.
SKIP_FILES = {"rootfs/make-test-image.sh", "scripts/qemu-g4.sh", "scripts/rename-internal.py",
              "scripts/rename-buildroot.sh"}   # (names the old repository on purpose)
KEEP = ["velocity-forge", "velocity-test"]

RULES = [
    (re.compile(r"VELOCITY_"), "G4_"),
    (re.compile(r'LICENSE="Velocity"'), 'LICENSE="G4Linux"'),
    (re.compile(r"(velocity/\*\s+)Velocity\b"), r"\1G4Linux"),
    (re.compile(r"\bVelocity's own packages"), "G4 Linux's own packages"),
    (re.compile(r"velocity_icon"), "g4linux_icon"),
    # GTK's window class is the program name with a capital: g4-browser.G4-browser.
    (re.compile(r"Velocity-browser"), "G4-browser"),
    (re.compile(r"velocity-"), "g4-"),
    (re.compile(r"velocity\."), "g4linux."),
    (re.compile(r"velocity/"), "g4linux/"),
    (re.compile(r"velocity:"), "g4linux:"),
    (re.compile(r"\bvelocity\b"), "g4linux"),
]


def rename_text(s):
    held = {}
    for i, k in enumerate(KEEP):
        token = f"\0KEEP{i}\0"
        held[token] = k
        s = s.replace(k, token)
    for pat, rep in RULES:
        s = pat.sub(rep, s)
    for token, k in held.items():
        s = s.replace(token, k)
    return s


def rename_path_part(name):
    if name == "Velocity":
        return "G4Linux"
    return rename_text(name)


def files():
    for p in sorted(ROOT.rglob("*")):
        rel = p.relative_to(ROOT)
        if any(part in SKIP_DIRS for part in rel.parts):
            continue
        yield p, rel


def main():
    apply = "--apply" in sys.argv[1:]
    changed = 0
    for p, rel in files():
        if not p.is_file() or str(rel) in SKIP_FILES:
            continue
        try:
            s = p.read_text()
        except (UnicodeDecodeError, OSError):
            continue
        t = rename_text(s)
        if t != s:
            changed += 1
            n = sum(1 for a, b in zip(s.splitlines(), t.splitlines()) if a != b)
            print(f"edit   {rel} ({n} lines)")
            if apply:
                p.write_text(t)
    # Deepest paths first, so a folder is renamed after what is inside it.
    moves = []
    for p, rel in files():
        if str(rel) in SKIP_FILES:
            continue
        new = rename_path_part(p.name)
        if new != p.name:
            moves.append((p, p.with_name(new)))
    for old, new in sorted(moves, key=lambda m: -len(m[0].parts)):
        print(f"rename {old.relative_to(ROOT)} -> {new.name}")
        if apply:
            old.rename(new)
    print(f"{changed} files edited, {len(moves)} renamed" + ("" if apply else " (dry run: --apply to change)"))


if __name__ == "__main__":
    main()
