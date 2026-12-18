#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Reads only: the NV34's PLL registers (core NVPLL, memory MPLL), the crystal strap and
# the VRAM tile regions, through BAR0. Prints the clocks they give. Run as root.
# (Each register is read with one 32-bit load: an mmap slice goes byte by byte, which
# MMIO registers don't all take. The mapping is writable only because ctypes needs it.)
import ctypes, mmap, os
dev = "/sys/bus/pci/devices/0000:00:10.0/resource0"
fd = os.open(dev, os.O_RDWR | os.O_SYNC)
m = mmap.mmap(fd, 0x1000000, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)
def rd(a): return ctypes.c_uint32.from_buffer(m, a).value
boot0 = rd(0x000000); strap = rd(0x101000)
xtal = 14318.18 if strap & (1 << 6) else 13500.0
print("PMC_BOOT_0 %08x  strap %08x  crystal %.2f MHz" % (boot0, strap, xtal / 1000))
for name, a, b in (("core NVPLL", 0x680500, 0x680570), ("memory MPLL", 0x680504, 0x680574)):
    c1, c2 = rd(a), rd(b)
    M1, N1, P = c1 & 0xff, (c1 >> 8) & 0xff, (c1 >> 16) & 7
    M2, N2 = c2 & 0xff, (c2 >> 8) & 0xff
    f = xtal * N1 / M1 if M1 else 0
    two = (c2 & 0x80000000) == 0 and M2
    f2 = f * N2 / M2 if two else f
    print("%-12s coeff %08x  B %08x  -> %.1f MHz (one stage)  %.1f MHz (two stages)" % (name, c1, c2, f / (1 << P) / 1000, f2 / (1 << P) / 1000))
print("PFB_CFG0 %08x  PFB_CFG1 %08x  PFB tile0 %08x %08x %08x" % (rd(0x100200), rd(0x100204), rd(0x100240), rd(0x100244), rd(0x100248)))
for i in range(8):
    print("  tile %d: addr %08x limit %08x pitch %08x" % (i, rd(0x100240 + i * 16), rd(0x100244 + i * 16), rd(0x100248 + i * 16)))
