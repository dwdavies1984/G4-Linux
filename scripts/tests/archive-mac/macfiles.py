#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Classic Mac archives for Archive Utility's tests, made from scratch here.

No archive is downloaded: every file is written by the encoders below, from data
made up on the spot, so the tests depend on nobody's copyrighted archives. The
encoders follow the formats as The Unarchiver reads them; the test runs check each
file with unar (an independent reader) before trusting it to test ours.

    macfiles.py make OUTDIR       write the test files and OUTDIR/manifest.json
    macfiles.py disks OUTDIR      add the HFS disk images (needs hfsutils)
    macfiles.py check OUTDIR CASE EXPANDED [--unar]
                                  compare what came out of CASE with the manifest
                                  (--unar: allowing for unar's ways of writing it)
"""
import binascii
import heapq
import json
import os
import random
import shutil
import struct
import subprocess
import sys
import zlib

# ---- Checksums ----

def crc16_arc(data, crc=0):
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def crc16_xmodem(data):
    return binascii.crc_hqx(data, 0)


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF

# ---- Bits ----

class BitsLE:
    """Bits filling each byte from its least significant end."""
    def __init__(self):
        self.out = bytearray()
        self.cur = 0
        self.n = 0

    def bit(self, b):
        self.cur |= (b & 1) << self.n
        self.n += 1
        if self.n == 8:
            self.out.append(self.cur)
            self.cur = self.n = 0

    def bits(self, v, count):           # least significant bit first
        for i in range(count):
            self.bit(v >> i)

    def code(self, code, length):       # a prefix code: its top bit first
        for i in range(length - 1, -1, -1):
            self.bit(code >> i)

    def byte(self, v):                  # only on a byte boundary
        assert self.n == 0
        self.out.append(v)

    def done(self):
        if self.n:
            self.out.append(self.cur)
            self.cur = self.n = 0
        return bytes(self.out) + bytes(8)


class BitsBE:
    """Bits filling each byte from its most significant end."""
    def __init__(self):
        self.out = bytearray()
        self.cur = 0
        self.n = 0

    def bit(self, b):
        self.cur = (self.cur << 1) | (b & 1)
        self.n += 1
        if self.n == 8:
            self.out.append(self.cur)
            self.cur = self.n = 0

    def bits(self, v, count):           # most significant bit first
        for i in range(count - 1, -1, -1):
            self.bit(v >> i)

    def code(self, code, length):
        self.bits(code, length)

    def align(self):
        while self.n:
            self.bit(0)

    def byte(self, v):
        assert self.n == 0
        self.out.append(v)

    def done(self):
        self.align()
        return bytes(self.out) + bytes(8)

# ---- Prefix codes ----

def huffman_lengths(freqs, maxlen):
    """Code lengths for the symbols with nonzero frequency, none over MAXLEN."""
    syms = [s for s, f in freqs.items() if f]
    if not syms:
        return {}
    if len(syms) == 1:
        return {syms[0]: 1}
    scale = 1
    while True:
        heap = [(max(1, f // scale), i, [s]) for i, (s, f) in enumerate(sorted(freqs.items())) if f]
        heapq.heapify(heap)
        lengths = {s: 0 for s in syms}
        tie = len(heap)
        while len(heap) > 1:
            f1, _, a = heapq.heappop(heap)
            f2, _, b = heapq.heappop(heap)
            for s in a + b:
                lengths[s] += 1
            heapq.heappush(heap, (f1 + f2, tie, a + b))
            tie += 1
        if max(lengths.values()) <= maxlen:
            return lengths
        scale *= 2


def canonical(lengths, nsyms, zeros=True):
    """XADPrefixCode's canonical codes: shortest first, in symbol order."""
    codes = {}
    code = 0
    maxlen = max(lengths.values()) if lengths else 0
    for length in range(1, maxlen + 1):
        for s in range(nsyms):
            if lengths.get(s) == length:
                codes[s] = ((code if zeros else ~code) & ((1 << length) - 1), length)
                code += 1
        code <<= 1
    return codes

# ---- StuffIt method 1: RLE90 (also BinHex's run coding) ----

def rle90(data):
    out = bytearray()
    i = 0
    while i < len(data):
        c = data[i]
        run = 1
        while i + run < len(data) and data[i + run] == c and run < 255:
            run += 1
        if c == 0x90:
            out += b'\x90\x00'
            if run > 1:
                out += bytes([0x90, run])
        elif run >= 3:
            out += bytes([c, 0x90, run])
        else:
            out += bytes([c]) * run
        i += run
    return bytes(out)

# ---- StuffIt method 2: LZW, as Unix compress (14 bits, block mode) ----

def lzw(data):
    MAX = 1 << 14
    table = {bytes([i]): i for i in range(256)}
    nextcode = 257
    numsyms, width, first = 257, 9, True
    w = BitsLE()

    def emit(code):
        nonlocal numsyms, width, first
        w.bits(code, width)
        if not first and numsyms < MAX:
            numsyms += 1
            if numsyms < MAX and not numsyms & (numsyms - 1):
                width += 1
        first = False

    cur = b''
    for c in data:
        wc = cur + bytes([c])
        if wc in table:
            cur = wc
            continue
        emit(table[cur])
        if nextcode < MAX:
            table[wc] = nextcode
            nextcode += 1
        cur = bytes([c])
    if cur:
        emit(table[cur])
    return w.done()

# ---- StuffIt method 3: Huffman, with its tree first ----

def huffman3(data):
    freqs = {}
    for b in data:
        freqs[b] = freqs.get(b, 0) + 1
    w = BitsBE()
    if len(freqs) == 1:
        w.bit(1)
        w.bits(data[0], 8)
        return w.done()
    heap = [(f, i, s) for i, (s, f) in enumerate(sorted(freqs.items()))]
    heapq.heapify(heap)
    tie = len(heap)
    while len(heap) > 1:
        f1, _, a = heapq.heappop(heap)
        f2, _, b = heapq.heappop(heap)
        heapq.heappush(heap, (f1 + f2, tie, (a, b)))
        tie += 1
    tree = heap[0][2]
    codes = {}

    def walk(node, code, length):
        if isinstance(node, tuple):
            w.bit(0)
            walk(node[0], code << 1, length + 1)
            walk(node[1], (code << 1) | 1, length + 1)
        else:
            w.bit(1)
            w.bits(node, 8)
            codes[node] = (code, length)

    walk(tree, 0, 0)
    for b in data:
        w.code(*codes[b])
    return w.done()

# ---- StuffIt method 13: LZ77 and Huffman ----

FIXED = None


def macdecomp_c():
    """The decoder's tables are the encoder's too: one copy, in macdecomp.c."""
    here = os.path.dirname(os.path.abspath(__file__))
    return os.environ.get('MACDECOMP_C') or os.path.join(here, '..', '..', '..', 'apps', 'archive', 'macdecomp.c')


def sit13_fixed_tables():
    """The five built-in table sets, read from macdecomp.c (one source of truth)."""
    global FIXED
    if FIXED is not None:
        return FIXED
    src = open(macdecomp_c()).read()
    import re

    def table(name):
        m = re.search(r'static const int %s\[\d+\] = \{(.*?)\};' % name, src, re.S)
        return [int(x) for x in m.group(1).replace('\n', ' ').split(',') if x.strip()]

    FIXED = []
    for i in range(1, 6):
        FIXED.append((table('FirstCodeLengths_%d' % i), table('SecondCodeLengths_%d' % i),
                      table('OffsetCodeLengths_%d' % i)))
    return FIXED


META_CODES = [0x5d8, 0x058, 0x040, 0x0c0, 0x000, 0x078, 0x02b, 0x014, 0x00c, 0x01c, 0x01b, 0x00b, 0x010,
              0x020, 0x038, 0x018, 0x0d8, 0xbd8, 0x180, 0x680, 0x380, 0xf80, 0x780, 0x480, 0x080, 0x280,
              0x3d8, 0xfd8, 0x7d8, 0x9d8, 0x1d8, 0x004, 0x001, 0x002, 0x007, 0x003, 0x008]
META_LENGTHS = [11, 8, 8, 8, 8, 7, 6, 5, 5, 5, 5, 6, 5, 6, 7, 7, 9, 12, 10, 11, 11, 12, 12, 11, 11, 11,
                12, 12, 12, 12, 12, 5, 2, 2, 3, 4, 5]


def lz77(data, maxoff, maxlen=1000):
    """Greedy LZ77: tokens (literal byte) or (length, offset)."""
    tokens, heads, i = [], {}, 0
    while i < len(data):
        best_len, best_off = 0, 0
        if i + 3 <= len(data):
            key = data[i:i + 3]
            for j in reversed(heads.get(key, [])[-64:]):
                if i - j > maxoff:
                    continue
                length = 0
                while i + length < len(data) and length < maxlen and data[j + length] == data[i + length]:
                    length += 1
                if length > best_len:
                    best_len, best_off = length, i - j
        if best_len >= 3:
            tokens.append((best_len, best_off))
            for k in range(i, i + best_len):
                heads.setdefault(data[k:k + 3], []).append(k)
            i += best_len
        else:
            tokens.append(data[i])
            heads.setdefault(data[i:i + 3], []).append(i)
            i += 1
    return tokens


def sit13_symbols(tokens):
    """(state, symbol, extra) for each token: state 0 after a literal, 1 after a match."""
    out, state = [], 0
    for t in tokens:
        if isinstance(t, int):
            out.append((state, t, None))
            state = 0
        else:
            length, offset = t
            if length < 65:
                sym, extra = 0x100 + length - 3, None
            elif length < 65 + 1024:
                sym, extra = 0x13e, (length - 65, 10)
            else:
                sym, extra = 0x13f, (length - 65, 15)
            bl = (offset - 1).bit_length()
            out.append((state, sym, (extra, bl, offset)))
            state = 1
    out.append((state, 0x140, None))
    return out


def sit13(data, mode='dynamic', shared=False):
    if mode == 'dynamic':
        offsize = 17
        maxoff = 1 << (offsize - 1)
    else:
        first, second, offs = sit13_fixed_tables()[mode - 1]
        offsize = len(offs)
        maxoff = 1 << (offsize - 1)
    syms = sit13_symbols(lz77(data, min(maxoff, 65536), 1000))
    w = BitsLE()
    if mode == 'dynamic':
        f1, f2, fo = {}, {}, {}
        for state, sym, x in syms:
            (f2 if state and not shared else f1)[sym] = (f2 if state and not shared else f1).get(sym, 0) + 1
            if x:
                fo[x[1]] = fo.get(x[1], 0) + 1
        l1 = huffman_lengths(f1, 31)
        l2 = huffman_lengths(f2, 31) if not shared else l1
        lo = huffman_lengths(fo or {0: 1}, 31)
        w.byte((0x08 if shared else 0) | (offsize - 10))
        for lens, n in ([(l1, 321)] + ([] if shared else [(l2, 321)]) + [(lo, offsize)]):
            for s in range(n):
                v = lens[s] - 1 if lens.get(s) else 31
                code = META_CODES[v]
                for k in range(META_LENGTHS[v]):
                    w.bit(code >> k)
        c1, c2, co = canonical(l1, 321), canonical(l2, 321), canonical(lo, offsize)
    else:
        w.byte(mode << 4)
        c1 = canonical({i: l for i, l in enumerate(first)}, 321)
        c2 = canonical({i: l for i, l in enumerate(second)}, 321)
        co = canonical({i: l for i, l in enumerate(offs)}, offsize)
    for state, sym, x in syms:
        w.code(*(c2 if state and not shared else c1)[sym])
        if x:
            extra, bl, offset = x
            if extra:
                w.bits(*extra)
            w.code(*co[bl])
            if bl >= 2:
                w.bits(offset - 1 - (1 << (bl - 1)), bl - 1)
    return w.done()

# ---- StuffIt method 15: Arsenic ----

RANDOMIZATION = None


def randomization_table():
    global RANDOMIZATION
    if RANDOMIZATION is None:
        src = open(macdecomp_c()).read()
        import re
        m = re.search(r'RandomizationTable\[256\] = \{(.*?)\};', src, re.S)
        RANDOMIZATION = [int(x, 16) for x in m.group(1).replace('\n', ' ').split(',') if x.strip()]
    return RANDOMIZATION


class Model:
    def __init__(self, first, last, increment, limit):
        self.syms = list(range(first, last + 1))
        self.increment, self.limit = increment, limit
        self.reset()

    def reset(self):
        self.freq = [self.increment] * len(self.syms)
        self.total = self.increment * len(self.syms)

    def bump(self, i):
        self.freq[i] += self.increment
        self.total += self.increment
        if self.total > self.limit:
            self.freq = [(f + 1) >> 1 for f in self.freq]
            self.total = sum(self.freq)


class ArithmeticEncoder:
    """The exact inverse of Arsenic's decoder, kept as one big integer."""
    BITS = 26
    ONE = 1 << (BITS - 1)
    HALF = 1 << (BITS - 2)

    def __init__(self):
        self.low, self.range, self.shifts = 0, self.ONE, 0

    def symbol(self, model, sym):
        i = model.syms.index(sym)
        cum = sum(model.freq[:i])
        r = self.range // model.total
        self.low += r * cum
        if cum + model.freq[i] == model.total:
            self.range -= r * cum
        else:
            self.range = model.freq[i] * r
        while self.range <= self.HALF:
            self.range <<= 1
            self.low <<= 1
            self.shifts += 1
        model.bump(i)

    def bitstring(self, model, value, count):
        for i in range(count):
            self.symbol(model, (value >> i) & 1)

    def done(self):
        total = self.BITS + self.shifts
        w = BitsBE()
        w.bits(self.low, total)
        return w.done()


def arsenic(data, blockbits=12, randomize=False):
    # Runs of four or more: four, then how many more (up to 255). The decoder
    # starts counting afresh in each block, so no run is split between blocks.
    blocksize = 1 << blockbits
    blocks, cur, i = [], bytearray(), 0
    while i < len(data):
        c = data[i]
        run = 1
        while i + run < len(data) and data[i + run] == c and run < 4 + 255:
            run += 1
        unit = bytes([c]) * 4 + bytes([run - 4]) if run >= 4 else bytes([c]) * run
        if len(cur) + len(unit) > blocksize:
            blocks.append(bytes(cur))
            cur = bytearray()
        cur += unit
        i += run
    blocks.append(bytes(cur))
    enc = ArithmeticEncoder()
    initial = Model(0, 1, 1, 256)
    selector = Model(0, 10, 8, 1024)
    models = [Model(2, 3, 8, 1024), Model(4, 7, 4, 1024), Model(8, 15, 4, 1024), Model(16, 31, 4, 1024),
              Model(32, 63, 2, 1024), Model(64, 127, 2, 1024), Model(128, 255, 1, 1024)]
    enc.bitstring(initial, ord('A'), 8)
    enc.bitstring(initial, ord('s'), 8)
    enc.bitstring(initial, blockbits - 9, 4)
    enc.symbol(initial, 0)                      # not the end yet
    table = randomization_table()
    for bi, block in enumerate(blocks):
        if randomize:
            b = bytearray(block)
            pos, ri = table[0], 0
            while pos < len(b):
                b[pos] ^= 1
                ri = (ri + 1) & 255
                pos += table[ri]
            block = bytes(b)
        n = len(block)
        rotations = sorted(range(n), key=lambda k: block[k:] + block[:k])
        last = bytes(block[(k - 1) % n] for k in rotations)
        index = rotations.index(0)
        enc.symbol(initial, 1 if randomize else 0)
        enc.bitstring(initial, index, blockbits)
        mtf = list(range(256))
        zeros = 0

        def flush_zeros(z):
            # A run of z zeros in bijective base 2: digit 1 as 0, digit 2 as 1.
            while z:
                if z & 1:
                    enc.symbol(selector, 0)
                    z = (z - 1) >> 1
                else:
                    enc.symbol(selector, 1)
                    z = (z - 2) >> 1

        for byte in last:
            v = mtf.index(byte)
            mtf.pop(v)
            mtf.insert(0, byte)
            if v == 0:
                zeros += 1
                continue
            flush_zeros(zeros)
            zeros = 0
            if v == 1:
                enc.symbol(selector, 2)
            else:
                group = v.bit_length() - 2      # 2-3: 0, 4-7: 1, ... 128-255: 6
                enc.symbol(selector, group + 3)
                enc.symbol(models[group], v)
        flush_zeros(zeros)
        enc.symbol(selector, 10)
        selector.reset()
        for m in models:
            m.reset()
        if bi == len(blocks) - 1:
            enc.symbol(initial, 1)
            enc.bitstring(initial, crc32(data), 32)
        else:
            enc.symbol(initial, 0)
    return enc.done()

# ---- Containers ----

def pstr(name, size):
    b = name.encode('mac_roman')
    return bytes([len(b)]) + b + bytes(size - 1 - len(b))


MAC_EPOCH = 2082844800
DATE = 3029529600                               # 1 January 2000, as the Mac counts


def compress(method, data):
    if not data:
        return b''
    if method == 0:
        return data
    if method == 1:
        return rle90(data)
    if method == 2:
        return lzw(data)
    if method == 3:
        return huffman3(data)
    if method == 13:
        return sit13(data, 'dynamic')
    if method == 15:
        return arsenic(data)
    if isinstance(method, tuple) and method[0] == 13:
        return sit13(data, method[1], method[2] if len(method) > 2 else False)
    if isinstance(method, tuple) and method[0] == 15:
        return arsenic(data, method[1], method[2])
    raise ValueError(method)


def method_number(method):
    return method[0] if isinstance(method, tuple) else method


def sit_classic(items):
    """items: ('file', name, type, creator, flags, data, rsrc, method) or ('dir', name, [items])."""
    body = bytearray()
    count = 0

    def header(rmethod, dmethod, name, ftype=b'\0' * 4, creator=b'\0' * 4, flags=0, rlen=0, dlen=0, rcomp=0,
               dcomp=0, rcrc=0, dcrc=0):
        h = bytearray(112)
        h[0], h[1] = rmethod, dmethod
        nb = name.encode('mac_roman')[:31]
        h[2] = len(nb)
        h[3:3 + len(nb)] = nb
        h[66:70], h[70:74] = ftype, creator
        struct.pack_into('>HII', h, 74, flags, DATE, DATE)
        struct.pack_into('>IIIIHH', h, 84, rlen, dlen, rcomp, dcomp, rcrc, dcrc)
        struct.pack_into('>H', h, 110, crc16_arc(bytes(h[:110])))
        return bytes(h)

    def add(item):
        nonlocal count
        count += 1
        if item[0] == 'dir':
            body.extend(header(0x20, 0x20, item[1]))
            for sub in item[2]:
                add(sub)
            body.extend(header(0x21, 0x21, item[1]))
            return
        _, name, ftype, creator, flags, data, rsrc, method = item
        m = method_number(method)
        rc, dc = compress(method if rsrc else 0, rsrc), compress(method if data else 0, data)
        body.extend(header(m if rsrc else 0, m if data else 0, name, ftype, creator, flags, len(rsrc), len(data),
                           len(rc), len(dc), crc16_arc(rsrc), crc16_arc(data)))
        body.extend(rc + dc)

    for it in items:
        add(it)
    total = 22 + len(body)
    head = b'SIT!' + struct.pack('>HI', count, total) + b'rLau' + bytes([2, 0]) + struct.pack('>I', 22) + b'\0\0'
    return head + bytes(body)


def sit5(items):
    notice = b'StuffIt (c)1997-2002 Aladdin Systems, Inc., http://www.aladdinsys.com/StuffIt/\r\n'
    out = bytearray(notice.ljust(82, b'\0'))
    out += bytes([5, 0]) + struct.pack('>II', 0, 0) + struct.pack('>H', len(items)) + struct.pack('>I', 100) + b'\0\0'
    assert len(out) == 100

    def entry(item, diroffs):
        offs = len(out)
        is_dir = item[0] == 'dir'
        name = item[1].encode('mac_roman')
        if is_dir:
            fixed = bytearray(48)
            struct.pack_into('>IBBHBB', fixed, 0, 0xA5A5A5A5, 1, 0, 0, 0, 0x40)
            struct.pack_into('>IIIIIHH', fixed, 10, DATE, DATE, 0, 0, diroffs, len(name), 0)
            struct.pack_into('>IIHH', fixed, 34, 0, 0, 0, 0)
            struct.pack_into('>H', fixed, 46, len(item[2]))
            head = bytes(fixed) + name
        else:
            _, _, ftype, creator, flags, data, rsrc, method = item
            m = method_number(method)
            dc = compress(method if data else 0, data)
            fixed = bytearray(48)
            struct.pack_into('>IBBHBB', fixed, 0, 0xA5A5A5A5, 1, 0, 0, 0, 0)
            struct.pack_into('>IIIIIHH', fixed, 10, DATE, DATE, 0, 0, diroffs, len(name), 0)
            struct.pack_into('>IIHH', fixed, 34, len(data), len(dc), crc16_arc(data), 0)
            fixed[46], fixed[47] = (m if data else 0), 0
            head = bytes(fixed) + name
        head = bytearray(head)
        struct.pack_into('>H', head, 6, len(head))
        second = bytearray()
        if is_dir:
            second += struct.pack('>HH', 0, 0) + bytes(10) + bytes(22)
            out.extend(head + second)
            for sub in item[2]:
                entry(sub, offs)
            return
        second += struct.pack('>HH', 1 if rsrc else 0, 0) + ftype + creator + struct.pack('>H', flags) + bytes(22)
        rc = b''
        if rsrc:
            rc = compress(method, rsrc)
            second += struct.pack('>IIHHBB', len(rsrc), len(rc), crc16_arc(rsrc), 0, m, 0)
        out.extend(head + second + rc + dc)

    for it in items:
        entry(it, 0)
    struct.pack_into('>I', out, 84, len(out))
    return bytes(out)


def cpt_rle(data):
    out = bytearray()
    i = 0
    while i < len(data):
        c = data[i]
        run = 1
        while i + run < len(data) and data[i + run] == c and run < 255:
            run += 1
        if c != 0x81 and run >= 4:
            out += bytes([c, 0x81, 0x82, run])
            i += run
            continue
        if c == 0x81:
            nxt = data[i + 1] if i + 1 < len(data) else None
            out += b'\x81\x82\x00' if nxt is None or nxt == 0x82 else b'\x81'
            if nxt == 0x82:
                i += 1                          # the 0x82 went out with it
        else:
            out.append(c)
        i += 1
    return bytes(out)


def cpt_lzh(data):
    tokens = lz77(data, 8191, 63)
    # Blocks: a new one (with tables of its own) once 0x1fff0 units have gone,
    # a literal counting 2 and a match 3.
    blocks, cur, count = [], [], 0
    for t in tokens:
        if count >= 0x1fff0:
            blocks.append(cur)
            cur, count = [], 0
        cur.append(t)
        count += 2 if isinstance(t, int) else 3
    blocks.append(cur)
    w = BitsBE()
    blockstart = None
    for block in blocks:
        if blockstart is not None:
            w.align()
            for _ in range(3 if (len(w.out) - blockstart) & 1 else 2):
                w.byte(0)
        lit, lng, off = {}, {}, {}
        for t in block:
            if isinstance(t, int):
                lit[t] = lit.get(t, 0) + 1
            else:
                lng[t[0]] = lng.get(t[0], 0) + 1
                off[t[1] >> 6] = off.get(t[1] >> 6, 0) + 1
        codes = []
        for freqs, size in ((lit or {0: 1}, 256), (lng or {3: 1}, 64), (off or {0: 1}, 128)):
            lens = huffman_lengths(freqs, 15)
            pairs = max(lens) // 2 + 1
            w.byte(pairs)
            for p in range(pairs):
                w.byte((lens.get(2 * p, 0) << 4) | lens.get(2 * p + 1, 0))
            codes.append(canonical(lens, size))
        blockstart = len(w.out)
        for t in block:
            if isinstance(t, int):
                w.bit(1)
                w.code(*codes[0][t])
            else:
                w.bit(0)
                w.code(*codes[1][t[0]])
                w.code(*codes[2][t[1] >> 6])
                w.bits(t[1] & 63, 6)
    return w.done()


def cpt(items, lzh=False):
    body = bytearray(8)
    entries = bytearray()

    def add(item):
        name = item[1].encode('mac_roman')
        if item[0] == 'dir':
            subs = bytearray()
            before = len(entries)
            n = count(item[2])
            entries.extend(bytes([0x80 | len(name)]) + name + struct.pack('>H', n))
            for sub in item[2]:
                add(sub)
            return
        _, _, ftype, creator, flags, data, rsrc, _ = item
        at = len(body)
        rc = cpt_lzh(cpt_rle(rsrc)) if lzh and rsrc else cpt_rle(rsrc)
        dc = cpt_lzh(cpt_rle(data)) if lzh and data else cpt_rle(data)
        body.extend(rc + dc)
        crc = (~crc32(rsrc if rsrc and not data else data)) & 0xFFFFFFFF
        cflags = (2 if lzh and rsrc else 0) | (4 if lzh and data else 0)
        entries.extend(bytes([len(name)]) + name + bytes([1]) + struct.pack('>I', at) + ftype + creator +
                       struct.pack('>IIHIHIIII', DATE, DATE, flags, crc, cflags, len(rsrc), len(data), len(rc),
                                   len(dc)))

    def count(items):
        return sum(1 + (count(i[2]) if i[0] == 'dir' else 0) for i in items)

    for it in items:
        add(it)
    dirbytes = struct.pack('>HB', count(items), 0) + bytes(entries)
    offset = len(body)
    body.extend(struct.pack('>I', (~crc32(dirbytes)) & 0xFFFFFFFF) + dirbytes)
    struct.pack_into('>BBHI', body, 0, 1, 1, 0, offset)
    return bytes(body)


HQX = b"!\"#$%&'()*+,-012345689@ABCDEFGHIJKLMNPQRSTUVXYZ[`abcdefhijklmpqr"


def binhex(name, ftype, creator, flags, data, rsrc):
    nb = name.encode('mac_roman')
    head = bytes([len(nb)]) + nb + b'\0' + ftype + creator + struct.pack('>HII', flags, len(data), len(rsrc))
    raw = head + struct.pack('>H', crc16_xmodem(head))
    raw += data + struct.pack('>H', crc16_xmodem(data)) + rsrc + struct.pack('>H', crc16_xmodem(rsrc))
    packed = rle90(raw)
    bits = int.from_bytes(packed, 'big') << ((6 - len(packed) * 8 % 6) % 6)
    nchars = (len(packed) * 8 + 5) // 6
    chars = bytes(HQX[(bits >> (6 * (nchars - 1 - k))) & 63] for k in range(nchars))
    lines = [chars[k:k + 64] for k in range(0, len(chars), 64)]
    body = b'\r'.join(lines)
    return b'(This file must be converted with BinHex 4.0)\r\r:' + body + b':\r'


def macbinary(name, ftype, creator, flags, data, rsrc):
    h = bytearray(128)
    nb = name.encode('mac_roman')
    h[1] = len(nb)
    h[2:2 + len(nb)] = nb
    h[65:69], h[69:73] = ftype, creator
    h[73] = flags >> 8
    struct.pack_into('>IIII', h, 83, len(data), len(rsrc), DATE, DATE)
    h[101] = flags & 0xFF
    h[102:106] = b'mBIN'
    h[122], h[123] = 130, 129
    struct.pack_into('>H', h, 124, crc16_xmodem(bytes(h[:124])))
    pad = lambda b: b + bytes(-len(b) % 128)
    return bytes(h) + pad(data) + pad(rsrc)


def applesingle(name, ftype, creator, flags, data, rsrc):
    nb = name.encode('mac_roman')
    finfo = ftype + creator + struct.pack('>H', flags) + bytes(22)
    parts = [(3, nb), (9, finfo), (2, rsrc), (1, data)]
    off = 26 + 12 * len(parts)
    head = struct.pack('>II', 0x00051600, 0x00020000) + bytes(16) + struct.pack('>H', len(parts))
    body = b''
    for eid, blob in parts:
        head += struct.pack('>III', eid, off + len(body), len(blob))
        body += blob
    return head + body

# ---- The test files ----

def sample_files(seed):
    rnd = random.Random(seed)
    words = ('the classic mac had resource forks and type codes, and every program kept its icons, '
             'menus and strings in them; ').encode() * 40
    text = (b'Read Me\r\rThis is a text file, with Mac line endings.\r' * 30)
    noise = bytes(rnd.getrandbits(8) for _ in range(3000))
    rsrc = (b'\0\0\1\0' + bytes(range(256)) * 6 + b'RSRC' * 200)
    runs = b'\x90\x90\x90\x00\x00\x00\x00\x00\x00\x81\x81\x82\x81\x82\x82' * 20 + bytes(300) + b'\xff' * 280
    return [
        ('file', 'Read Me', b'TEXT', b'ttxt', 0x0100, text, b'', None),
        ('file', 'Café Menu', b'TEXT', b'MSWD', 0, words, rsrc[:700], None),
        ('dir', 'Program Folder', [
            ('file', 'Simple App', b'APPL', b'SMPL', 0x2000, b'', rsrc, None),
            ('file', 'Noise', b'BINA', b'????', 0, noise, b'', None),
            ('dir', 'Inner', [
                ('file', 'Runs', b'DATA', b'test', 0, runs, runs[::-1], None),
            ]),
        ]),
    ]


def with_method(items, method):
    out = []
    for it in items:
        if it[0] == 'dir':
            out.append(('dir', it[1], with_method(it[2], method)))
        else:
            out.append(it[:7] + (method,))
    return out


def expected(items, prefix=''):
    """What expanding ITEMS should give: path -> (data, rsrc, type, creator)."""
    out = {}
    for it in items:
        path = prefix + it[1]
        if it[0] == 'dir':
            out[path + '/'] = None
            out.update(expected(it[2], path + '/'))
        else:
            out[path] = (it[5].hex(), it[6].hex(), it[2].decode('mac_roman'), it[3].decode('mac_roman'))
    return out


def make(outdir):
    os.makedirs(outdir, exist_ok=True)
    manifest = {}
    files = sample_files(1984)

    def write(name, blob, items):
        with open(os.path.join(outdir, name), 'wb') as f:
            f.write(blob)
        manifest[name] = expected(items)

    methods = {'stored': 0, 'rle': 1, 'lzw': 2, 'huffman': 3, 'lzhuff': 13,
               'lzhuff-fixed1': (13, 1), 'lzhuff-fixed3': (13, 3), 'lzhuff-fixed5': (13, 5),
               'lzhuff-shared': (13, 'dynamic', True), 'arsenic': 15, 'arsenic-random': (15, 10, True)}
    for label, method in methods.items():
        items = with_method(files, method)
        write('classic-%s.sit' % label, sit_classic(items), items)
    for label in ('stored', 'lzhuff', 'arsenic'):
        items = with_method(files, methods[label])
        write('sit5-%s.sit' % label, sit5(items), items)
    write('compactpro-rle.cpt', cpt(files), files)
    write('compactpro-lzh.cpt', cpt(files, lzh=True), files)
    one = [files[1]]
    write('cafe.hqx', binhex(*files[1][1:7]), one)
    write('cafe.bin', macbinary(*files[1][1:7]), one)
    write('cafe.as', applesingle(*files[1][1:7]), one)
    items = with_method(files, 13)
    sit = sit_classic(items)
    write('archive.sit.hqx', binhex('archive.sit', b'SIT!', b'SIT!', 0, sit, b''), items)
    write('archive.sea.bin', macbinary('Installer', b'APPL', b'aust', 0, sit, b'\0' * 300), items)
    # Bigger: LZW's table fills, LZ matches reach far back, Arsenic and Compact
    # Pro's LZH run to several blocks.
    rnd = random.Random(2026)
    vocab = [bytes(rnd.choice(b'abcdefghijklmnopqrstuvwxyz') for _ in range(rnd.randint(2, 9)))
             for _ in range(3000)]
    prose = b' '.join(rnd.choice(vocab) for _ in range(45000))[:300000]
    noise = bytes(rnd.getrandbits(8) for _ in range(140000))
    big = [('file', 'Prose', b'TEXT', b'ttxt', 0, prose, noise[:5000], None),
           ('file', 'Noise', b'BINA', b'????', 0, noise, b'', None)]
    for label, method in (('lzw', 2), ('lzhuff', 13), ('arsenic', (15, 14, False))):
        items = with_method(big, method)
        write('big-%s.sit' % label, sit_classic(items), items)
    write('big-lzh.cpt', cpt(big, lzh=True), big)
    if shutil.which('hformat'):
        make_disks(outdir, manifest, files)
    with open(os.path.join(outdir, 'manifest.json'), 'w') as f:
        json.dump(manifest, f, indent=1, sort_keys=True)


def make_disks(outdir, manifest, files):
    """HFS volumes, written by hfsutils (another reader's idea of HFS than ours)."""
    work = os.path.join(outdir, 'hfs-work')
    os.makedirs(work, exist_ok=True)
    env = dict(os.environ, HOME=work)           # hmount keeps its state in ~/.hcwd
    img = os.path.join(work, 'volume.raw')

    def run(*args):
        subprocess.run(args, check=True, env=env, stdout=subprocess.DEVNULL)

    with open(img, 'wb') as f:
        f.truncate(1440 * 1024)
    run('hformat', '-l', 'Test Disk', img)
    run('hmount', img)
    want = {}

    def put(item, hpath, rel):
        if item[0] == 'dir':
            run('hmkdir', hpath)
            want[rel + '/'] = None
            for sub in item[2]:
                put(sub, hpath + ':' + sub[1], rel + '/' + sub[1])
            return
        _, name, ftype, creator, flags, data, rsrc, _ = item
        mb = os.path.join(work, 'item.bin')
        with open(mb, 'wb') as f:
            f.write(macbinary(name, ftype, creator, flags, data, rsrc))
        run('hcopy', '-m', mb, hpath)
        want[rel] = (data.hex(), rsrc.hex(), ftype.decode('mac_roman'), creator.decode('mac_roman'))

    for item in files:
        if item[1].isascii():
            put(item, ':' + item[1], 'Test Disk/' + item[1])
    # A name in Mac OS Roman, given to hfsutils as the bytes the Mac would store.
    special = ('file', 'Caf\u00e9', b'TEXT', b'ttxt', 0, b'caf\xe9 au lait\r', b'', None)
    mb = os.path.join(work, 'cafe.bin')
    with open(mb, 'wb') as f:
        f.write(macbinary(*special[1:7]))
    subprocess.run([b'hcopy', b'-m', mb.encode(), b':Caf\x8e'], check=True, env=env, stdout=subprocess.DEVNULL)
    want['Test Disk/Caf\u00e9'] = (special[5].hex(), '', 'TEXT', 'ttxt')
    # Fragmented: small files, every other one removed, then a file bigger than
    # any gap, so it needs more than three extents (the overflow B-tree).
    count = 0
    while count < 400:                          # until the disk is full
        small = os.path.join(work, 'small')
        with open(small, 'wb') as f:
            f.write(bytes([count & 255]) * 9000)
        if subprocess.run(['hcopy', '-r', small, ':s%03d' % count], env=env, stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL).returncode:
            subprocess.run(['hdel', ':s%03d' % count], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            break
        count += 1
    for i in range(0, count, 2):
        run('hdel', ':s%03d' % i)
    for i in range(1, count, 2):
        want['Test Disk/s%03d' % i] = ((bytes([i & 255]) * 9000).hex(), '', None, None)
    pieces = bytes(random.Random(7).getrandbits(8) for _ in range(150000))
    with open(os.path.join(work, 'pieces'), 'wb') as f:
        f.write(pieces)
    run('hcopy', '-r', os.path.join(work, 'pieces'), ':Pieces')
    want['Test Disk/Pieces'] = (pieces.hex(), '', None, None)
    # The Finder's own, invisible at the top: left out.
    with open(os.path.join(work, 'db'), 'wb') as f:
        f.write(b'desktop database')
    run('hcopy', '-r', os.path.join(work, 'db'), ':Desktop DB')
    run('hattrib', '-t', 'BTFL', '-c', 'DMGR', '+i', ':Desktop DB')
    run('humount')
    want['Test Disk/'] = None
    raw = open(img, 'rb').read()
    shutil.rmtree(work)

    def write(name, blob):
        with open(os.path.join(outdir, name), 'wb') as f:
            f.write(blob)
        manifest[name] = want

    write('volume.dsk', raw)
    # DiskCopy 4.2: a header of 84 bytes, then the volume (no tag data).
    def dc_sum(b):
        s = 0
        for k in range(0, len(b), 2):
            s = (s + (b[k] << 8 | b[k + 1])) & 0xFFFFFFFF
            s = ((s >> 1) | (s << 31)) & 0xFFFFFFFF
        return s
    head = pstr('Test Disk', 64) + struct.pack('>IIIIBBH', len(raw), 0, dc_sum(raw), 0, 3, 0x22, 0x0100)
    write('volume.image', head + raw)
    # A CD's way: a driver descriptor, a partition map, the volume at block 64.
    ddm = bytearray(512)
    struct.pack_into('>HHI', ddm, 0, 0x4552, 512, 64 + len(raw) // 512)

    def pm(start, count, name, ptype):
        e = bytearray(512)
        struct.pack_into('>HHIII', e, 0, 0x504D, 0, 2, start, count)
        e[16:16 + len(name)] = name
        e[48:48 + len(ptype)] = ptype
        return bytes(e)
    cd = bytes(ddm) + pm(1, 63, b'Apple', b'Apple_partition_map') + \
        pm(64, len(raw) // 512, b'Test Disk', b'Apple_HFS')
    write('volume.toast', cd + bytes(64 * 512 - len(cd)) + raw)

# ---- Checking what came out ----

def read_appledouble(path):
    b = open(path, 'rb').read()
    magic, version = struct.unpack('>II', b[:8])
    assert magic == 0x00051607, 'not AppleDouble: %s' % path
    n = struct.unpack('>H', b[24:26])[0]
    ftype = creator = b''
    rsrc = b''
    for i in range(n):
        eid, off, length = struct.unpack('>III', b[26 + 12 * i:38 + 12 * i])
        if eid == 9:
            ftype, creator = b[off:off + 4], b[off + 4:off + 8]
        elif eid == 2:
            rsrc = b[off:off + length]
    return ftype, creator, rsrc


def unescape_unar(name):
    """unar writes bytes that aren't UTF-8 as %XX: Mac OS Roman, here."""
    import re
    raw = re.sub(rb'%([0-9A-Fa-f]{2})', lambda m: bytes([int(m.group(1), 16)]), name.encode())
    try:
        return raw.decode('utf-8')
    except UnicodeDecodeError:
        return raw.decode('mac_roman')


def check(outdir, case, expanded, lenient=False):
    """LENIENT: unar's ways, which Archive Utility improves on: names in Mac OS Roman
    left as %XX, no "._" file for a file without a resource fork (so no type and
    creator), and no data file for a file that has only a resource fork."""
    want = json.load(open(os.path.join(outdir, 'manifest.json')))[case]
    if lenient:
        for dirpath, dirnames, filenames in os.walk(expanded, topdown=False):
            for n in dirnames + filenames:
                fixed = unescape_unar(n)
                if fixed != n:
                    os.rename(os.path.join(dirpath, n), os.path.join(dirpath, fixed))
    # Archive Utility puts several things in a folder; unar (-D) does too. Find the top.
    entries = [e for e in os.listdir(expanded) if not e.startswith('._')]
    root = expanded
    if len(entries) == 1 and os.path.isdir(os.path.join(expanded, entries[0])) and \
            not any(k.split('/')[0] == entries[0] for k in want):
        root = os.path.join(expanded, entries[0])
    problems = []
    seen = set()
    for dirpath, dirnames, filenames in os.walk(root):
        rel = os.path.relpath(dirpath, root)
        for d in dirnames:
            seen.add((d if rel == '.' else rel + '/' + d) + '/')
        for f in filenames:
            if not f.startswith('._'):
                seen.add(f if rel == '.' else rel + '/' + f)
    for path, info in sorted(want.items()):
        full = os.path.join(root, path)
        if info is None:
            if not os.path.isdir(full):
                problems.append('missing folder %s' % path)
            continue
        ad = os.path.join(os.path.dirname(full), '._' + os.path.basename(full))
        if lenient and not info[0] and not os.path.isfile(full) and os.path.isfile(ad):
            open(full, 'wb').close()
            seen.add(path)
        if not os.path.isfile(full):
            problems.append('missing %s' % path)
            continue
        data = open(full, 'rb').read()
        if data.hex() != info[0]:
            problems.append('%s: data differs (%d bytes, want %d)' % (path, len(data), len(info[0]) // 2))
        ad = os.path.join(os.path.dirname(full), '._' + os.path.basename(full))
        if os.path.exists(ad):
            ftype, creator, rsrc = read_appledouble(ad)
        else:
            ftype = creator = rsrc = b''
        if rsrc.hex() != info[1]:
            problems.append('%s: resource fork differs (%d bytes, want %d)' % (path, len(rsrc), len(info[1]) // 2))
        if info[2] is None:
            pass
        elif ftype and (ftype.decode('mac_roman'), creator.decode('mac_roman')) != (info[2], info[3]):
            problems.append('%s: type/creator %r %r' % (path, ftype, creator))
        if not ftype and info[2] not in (None, '\0\0\0\0') and not (lenient and not info[1]):
            problems.append('%s: no Finder info' % path)
    extra = sorted(seen - set(want))
    if extra:
        problems.append('unexpected: ' + ', '.join(extra))
    return problems


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == 'make':
        make(sys.argv[2])
    elif len(sys.argv) == 3 and sys.argv[1] == 'disks':
        # Only the disk images (hfsutils is needed), added to an existing manifest.
        mpath = os.path.join(sys.argv[2], 'manifest.json')
        manifest = json.load(open(mpath))
        make_disks(sys.argv[2], manifest, sample_files(1984))
        with open(mpath, 'w') as f:
            json.dump(manifest, f, indent=1, sort_keys=True)
    elif len(sys.argv) in (5, 6) and sys.argv[1] == 'check':
        p = check(sys.argv[2], sys.argv[3], sys.argv[4], len(sys.argv) == 6 and sys.argv[5] == '--unar')
        print('ok' if not p else '; '.join(p))
        sys.exit(1 if p else 0)
    else:
        print(__doc__)
        sys.exit(2)
