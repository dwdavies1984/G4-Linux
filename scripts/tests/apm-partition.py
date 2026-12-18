#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Where a partition lies in a disk image with an Apple Partition Map:
prints "OFFSET SIZE" in bytes for the partition named NAME (for losetup -o and
--sizelimit), so tests can open the installed system without the host kernel
knowing Apple's partition maps.

    scripts/tests/apm-partition.py DISK.img g4linux
"""
import struct
import sys

disk, want = sys.argv[1], sys.argv[2].encode()
with open(disk, "rb") as f:
    block0 = f.read(512)
    if block0[:2] != b"ER":
        sys.exit("no Apple Partition Map (driver descriptor missing)")
    bs = struct.unpack(">H", block0[2:4])[0] or 512
    f.seek(bs)
    entry = f.read(512)
    if entry[:2] != b"PM":
        sys.exit("no Apple Partition Map entries")
    count = struct.unpack(">I", entry[4:8])[0]
    for i in range(count):
        f.seek(bs * (1 + i))
        entry = f.read(512)
        if entry[:2] != b"PM":
            break
        start, blocks = struct.unpack(">II", entry[8:16])
        name = entry[16:48].split(b"\0")[0]
        if name == want:
            print(bs * start, bs * blocks)
            sys.exit(0)
sys.exit(f"no partition named {want.decode()}")
