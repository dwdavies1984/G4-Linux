/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* The classic Mac archivers' decompressors, in plain C for Archive Utility.
 *
 * Ported from XADMaster, The Unarchiver's engine (XADStuffIt13Handle.m,
 * XADStuffItArsenicHandle.m, XADStuffItHuffmanHandle.m, XADRLE90Handle.m,
 * XADCompressHandle.m and LZW.c, XADCompactProRLEHandle.m,
 * XADCompactProLZHHandle.m, XADPrefixCode.m, BWT.c):
 *   Copyright (c) 2017-present MacPaw Way Ltd., and Dag Ågren before that.
 *   GNU Lesser General Public License, version 2.1 or (at your option) any later
 *   version. https://github.com/MacPaw/XADMaster
 * Rewritten without Objective-C or Foundation for G4 Linux, 2026, under the same
 * licence; the code tables are XADMaster's. Unlike the originals, every read and
 * write is bounds-checked: these run on files from anywhere. */
#include "macdecomp.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* ---- Checksums ---- */

static uint16_t tab_arc[256], tab_xmodem[256];
static uint32_t tab_crc32[256];
static pthread_once_t tabs_once = PTHREAD_ONCE_INIT;

static void make_tables(void)
{
	for (unsigned i = 0; i < 256; i++) {
		uint16_t a = i, x = i << 8;
		uint32_t c = i;
		for (int k = 0; k < 8; k++) {
			a = (a & 1) ? (a >> 1) ^ 0xA001 : a >> 1;
			x = (x & 0x8000) ? (x << 1) ^ 0x1021 : x << 1;
			c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
		}
		tab_arc[i] = a;
		tab_xmodem[i] = x;
		tab_crc32[i] = c;
	}
}

uint16_t crc16_arc(uint16_t crc, const uint8_t *p, size_t n)
{
	pthread_once(&tabs_once, make_tables);
	while (n--)
		crc = (crc >> 8) ^ tab_arc[(crc ^ *p++) & 0xff];
	return crc;
}

uint16_t crc16_xmodem(uint16_t crc, const uint8_t *p, size_t n)
{
	pthread_once(&tabs_once, make_tables);
	while (n--)
		crc = (uint16_t)(crc << 8) ^ tab_xmodem[((crc >> 8) ^ *p++) & 0xff];
	return crc;
}

uint32_t crc32_ieee(uint32_t crc, const uint8_t *p, size_t n)
{
	pthread_once(&tabs_once, make_tables);
	crc = ~crc;
	while (n--)
		crc = (crc >> 8) ^ tab_crc32[(crc ^ *p++) & 0xff];
	return ~crc;
}

/* ---- Reading bits ----
 * As XADMaster's CSInputBuffer: a byte counts as read once any of its bits is, and
 * lining up with a byte skips the rest of the one begun. Past the end come zeros,
 * counted in OVER: a little is normal (decoders look ahead), a lot means damage. */

typedef struct {
	const uint8_t *p;
	size_t n, pos;              /* pos: the next byte not yet touched */
	unsigned cur;
	int left;                   /* bits of CUR not yet read */
	size_t over;
} Bits;

#define TOO_FAR 16

static void bits_init(Bits *b, const uint8_t *p, size_t n)
{
	memset(b, 0, sizeof *b);
	b->p = p;
	b->n = n;
}

static int next_byte(Bits *b)
{
	if (b->pos < b->n)
		return b->p[b->pos++];
	b->pos++;
	b->over++;
	return 0;
}

/* Most significant bit first. */
static int bit_be(Bits *b)
{
	if (!b->left) {
		b->cur = next_byte(b);
		b->left = 8;
	}
	return (b->cur >> --b->left) & 1;
}

static uint32_t bits_be(Bits *b, int n)
{
	uint32_t v = 0;
	while (n-- > 0)
		v = (v << 1) | bit_be(b);
	return v;
}

/* Least significant bit first. */
static int bit_le(Bits *b)
{
	if (!b->left) {
		b->cur = next_byte(b);
		b->left = 8;
	}
	int bit = (b->cur >> (8 - b->left)) & 1;
	b->left--;
	return bit;
}

static uint32_t bits_le(Bits *b, int n)
{
	uint32_t v = 0;
	for (int i = 0; i < n; i++)
		v |= (uint32_t)bit_le(b) << i;
	return v;
}

static void skip_le(Bits *b, int n)
{
	while (n-- > 0)
		bit_le(b);
}

static void align(Bits *b)
{
	b->left = 0;
}

static int at_end(const Bits *b)
{
	return b->pos >= b->n && !b->left;
}

/* ---- Prefix codes (Huffman), as a tree walked one bit at a time ----
 * An entry is 0 (nothing there), a node's index, or -(value + 1) for a leaf. */

typedef struct {
	int32_t (*n)[2];
	int count, cap;
} Code;

static int code_init(Code *c)
{
	c->cap = 64;
	c->count = 1;               /* node 0 is the root */
	c->n = calloc(c->cap, sizeof *c->n);
	return c->n ? 0 : -1;
}

static void code_free(Code *c)
{
	free(c->n);
	c->n = NULL;
	c->count = c->cap = 0;
}

static int code_node(Code *c)
{
	if (c->count == c->cap) {
		if (c->cap >= 1 << 20)
			return -1;
		int32_t (*m)[2] = realloc(c->n, sizeof *c->n * c->cap * 2);
		if (!m)
			return -1;
		memset(m + c->cap, 0, sizeof *m * c->cap);
		c->n = m;
		c->cap *= 2;
	}
	return c->count++;
}

/* Add VALUE with CODE, LEN bits long. HIGHFIRST: the first bit read is the code's
 * most significant one; otherwise its least. */
static int code_add(Code *c, int value, uint32_t code, int len, int highfirst)
{
	if (len < 1 || len > 32)
		return -1;
	int node = 0;
	for (int k = 0; k < len; k++) {
		int bit = highfirst ? (code >> (len - 1 - k)) & 1 : (code >> k) & 1;
		int32_t e = c->n[node][bit];
		if (k == len - 1) {
			if (e)
				return -1;          /* a code that is another's prefix, or a repeat */
			c->n[node][bit] = -(value + 1);
		} else {
			if (e < 0)
				return -1;
			if (!e) {
				int nn = code_node(c);
				if (nn < 0)
					return -1;
				c->n[node][bit] = nn;
				e = nn;
			}
			node = e;
		}
	}
	return 0;
}

/* The canonical code for these lengths (XADPrefixCode's initWithLengths): shortest
 * first, in symbol order. ZEROS: the shortest code is all zeros (else all ones). */
static int code_lengths(Code *c, const int *lengths, int n, int maxlen, int zeros)
{
	if (code_init(c))
		return -1;
	uint32_t code = 0;
	for (int len = 1; len <= maxlen; len++) {
		for (int i = 0; i < n; i++) {
			if (lengths[i] != len)
				continue;
			if (code_add(c, i, zeros ? code : ~code, len, 1))
				return -1;
			code++;
		}
		code <<= 1;
	}
	return 0;
}

/* The next symbol, starting at ROOT; -1 if the bits lead nowhere. */
static int code_sym(const Code *c, Bits *b, int le, int root)
{
	int node = root;
	for (int depth = 0; depth < 40; depth++) {
		int bit = le ? bit_le(b) : bit_be(b);
		int32_t e = c->n[node][bit];
		if (e < 0)
			return -e - 1;
		if (!e)
			return -1;
		node = e;
	}
	return -1;
}

/* ---- Method 1: RLE90 ---- */

static int rle90(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
	size_t i = 0, o = 0;
	uint8_t last = 0;
	while (o < outlen) {
		if (i >= inlen)
			return -1;
		uint8_t b = in[i++];
		if (b != 0x90) {
			out[o++] = last = b;
			continue;
		}
		if (i >= inlen)
			return -1;
		uint8_t c = in[i++];
		if (c == 0) {
			out[o++] = last = 0x90;
		} else {
			if (c == 1)
				return -1;
			for (int k = 0; k < c - 1 && o < outlen; k++)
				out[o++] = last;
		}
	}
	return 0;
}

/* ---- Method 2: LZW, as Unix compress, 14 bits, block mode ---- */

typedef struct {
	int parent;
	uint8_t chr;
} LzwNode;

static int lzw(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
	enum { MAX = 1 << 14, RESERVED = 1 };
	LzwNode *nodes = malloc(sizeof *nodes * MAX);
	uint8_t *stack = malloc(MAX);
	if (!nodes || !stack) {
		free(nodes);
		free(stack);
		return -1;
	}
	for (int i = 0; i < 256; i++) {
		nodes[i].chr = i;
		nodes[i].parent = -1;
	}
	int numsymbols = 256 + RESERVED, prev = -1, symsize = 9, counter = 0, ret = -1;
	Bits b;
	bits_init(&b, in, inlen);
	size_t o = 0;
	while (o < outlen) {
		if (at_end(&b))
			goto done;
		int sym = bits_le(&b, symsize);
		counter++;
		if (sym == 256) {
			/* A clear: after it, the rest of the group of eight codes is padding. */
			if (counter % 8)
				skip_le(&b, symsize * (8 - counter % 8));
			numsymbols = 256 + RESERVED;
			prev = -1;
			symsize = 9;
			counter = 0;
			continue;
		}
		if (prev < 0) {
			if (sym >= numsymbols)
				goto done;
			prev = sym;
		} else {
			int first;
			if (sym < numsymbols)
				first = sym;
			else if (sym == numsymbols)
				first = prev;
			else
				goto done;
			for (int guard = 0; nodes[first].parent >= 0; guard++) {
				if (guard > MAX)
					goto done;
				first = nodes[first].parent;
			}
			int parent = prev;
			prev = sym;
			if (numsymbols < MAX) {
				nodes[numsymbols].parent = parent;
				nodes[numsymbols].chr = nodes[first].chr;
				numsymbols++;
				if (numsymbols < MAX && !(numsymbols & (numsymbols - 1)))
					symsize++;
			}
		}
		/* PREV's string, which ends with its own byte: written backwards. */
		int n = 0;
		for (int s = prev; s >= 0; s = nodes[s].parent) {
			if (n >= MAX)
				goto done;
			stack[n++] = nodes[s].chr;
		}
		while (n && o < outlen)
			out[o++] = stack[--n];
	}
	ret = 0;
done:
	free(nodes);
	free(stack);
	return ret;
}

/* ---- Method 3: Huffman, its tree stored before the data ---- */

static int32_t huff_tree(Code *c, Bits *b, int depth)
{
	if (depth > 300 || b->over > TOO_FAR)
		return INT32_MIN;
	if (bit_be(b))
		return -(int32_t)bits_be(b, 8) - 1;
	int nn = code_node(c);
	if (nn < 0)
		return INT32_MIN;
	int32_t z = huff_tree(c, b, depth + 1);
	if (z == INT32_MIN)
		return z;
	c->n[nn][0] = z;
	int32_t one = huff_tree(c, b, depth + 1);
	if (one == INT32_MIN)
		return one;
	c->n[nn][1] = one;
	return nn;
}

static int huffman(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
	Code c;
	if (code_init(&c))
		return -1;
	Bits b;
	bits_init(&b, in, inlen);
	int ret = -1;
	int32_t root = huff_tree(&c, &b, 0);
	if (root == INT32_MIN)
		goto done;
	if (root < 0) {
		memset(out, -root - 1, outlen);     /* one symbol: no bits for it */
		ret = 0;
		goto done;
	}
	for (size_t o = 0; o < outlen; o++) {
		int v = code_sym(&c, &b, 0, root);
		if (v < 0 || b.over > TOO_FAR)
			goto done;
		out[o] = v;
	}
	ret = 0;
done:
	code_free(&c);
	return ret;
}

/* ---- Method 13: LZ77 with Huffman codes (StuffIt 3 to 5's usual one) ---- */

static const int FirstCodeLengths_1[321] = {
	4,5,7,8,8,9,9,9,9,7,9,9,9,8,9,9,9,9,9,9,9,9,9,10,9,9,10,10,9,10,9,9,
	5,9,9,9,9,10,9,9,9,9,9,9,9,9,7,9,9,8,9,9,9,9,9,9,9,9,9,9,9,9,9,9,
	9,8,9,9,8,8,9,9,9,9,9,9,9,7,8,9,7,9,9,7,7,9,9,9,9,10,9,10,10,10,9,9,
	9,5,9,8,7,5,9,8,8,7,9,9,8,8,5,5,7,10,5,8,5,8,9,9,9,9,9,10,9,9,10,9,
	9,10,10,10,10,10,10,10,9,10,10,10,10,10,10,10,9,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,
	9,10,10,10,10,10,10,10,9,9,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,9,10,10,10,10,10,
	9,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,
	9,10,10,10,10,10,10,10,10,10,10,10,9,9,10,10,9,10,10,10,10,10,10,10,9,10,10,10,9,10,9,5,
	6,5,5,8,9,9,9,9,9,9,10,10,10,9,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,
	10,10,10,9,10,9,9,9,10,9,10,9,10,9,10,9,10,10,10,9,10,9,10,10,9,9,9,6,9,9,10,9,
	5,
};
static const int SecondCodeLengths_1[321] = {
	4,5,6,6,7,7,6,7,7,7,6,8,7,8,8,8,8,9,6,9,8,9,8,9,9,9,8,10,5,9,7,9,
	6,9,8,10,9,10,8,8,9,9,7,9,8,9,8,9,8,8,6,9,9,8,8,9,9,10,8,9,9,10,8,10,
	8,8,8,8,8,9,7,10,6,9,9,11,7,8,8,9,8,10,7,8,6,9,10,9,9,10,8,11,9,11,9,10,
	9,8,9,8,8,8,8,10,9,9,10,10,8,9,8,8,8,11,9,8,8,9,9,10,8,11,10,10,8,10,9,10,
	8,9,9,11,9,11,9,10,10,11,10,12,9,12,10,11,10,11,9,10,10,11,10,11,10,11,10,11,10,10,10,9,
	9,9,8,7,6,8,11,11,9,12,10,12,9,11,11,11,10,12,11,11,10,12,10,11,10,10,10,11,10,11,11,11,
	9,12,10,12,11,12,10,11,10,12,11,12,11,12,11,12,10,12,11,12,11,11,10,12,10,11,10,12,10,12,10,12,
	10,11,11,11,10,11,11,11,10,12,11,12,10,10,11,11,9,12,11,12,10,11,10,12,10,11,10,12,10,11,10,7,
	5,4,6,6,7,7,7,8,8,7,7,6,8,6,7,7,9,8,9,9,10,11,11,11,12,11,10,11,12,11,12,11,
	12,12,12,12,11,12,12,11,12,11,12,11,13,11,12,10,13,10,14,14,13,14,15,14,16,15,15,18,18,18,9,18,
	8,
};
static const int OffsetCodeLengths_1[11] = {5,6,3,3,3,3,3,3,3,4,6};

static const int FirstCodeLengths_2[321] = {
	4,7,7,8,7,8,8,8,8,7,8,7,8,7,9,8,8,8,9,9,9,9,10,10,9,10,10,10,10,10,9,9,
	5,9,8,9,9,11,10,9,8,9,9,9,8,9,7,8,8,8,9,9,9,9,9,10,9,9,9,10,9,9,10,9,
	8,8,7,7,7,8,8,9,8,8,9,9,8,8,7,8,7,10,8,7,7,9,9,9,9,10,10,11,11,11,10,9,
	8,6,8,7,7,5,7,7,7,6,9,8,6,7,6,6,7,9,6,6,6,7,8,8,8,8,9,10,9,10,9,9,
	8,9,10,10,9,10,10,9,9,10,10,10,10,10,10,10,9,10,10,11,10,10,10,10,10,10,10,11,10,11,10,10,
	9,11,10,10,10,10,10,10,9,9,10,11,10,11,10,11,10,12,10,11,10,12,11,12,10,12,10,11,10,11,11,11,
	9,10,11,11,11,12,12,10,10,10,11,11,10,11,10,10,9,11,10,11,10,11,11,11,10,11,11,12,11,11,10,10,
	10,11,10,10,11,11,12,10,10,11,11,12,11,11,10,11,9,12,10,11,11,11,10,11,10,11,10,11,9,10,9,7,
	3,5,6,6,7,7,8,8,8,9,9,9,11,10,10,10,12,13,11,12,12,11,13,12,12,11,12,12,13,12,14,13,
	14,13,15,13,14,15,15,14,13,15,15,14,15,14,15,15,14,15,13,13,14,15,15,14,14,16,16,15,15,15,12,15,
	10,
};
static const int SecondCodeLengths_2[321] = {
	5,6,6,6,6,7,7,7,7,7,7,8,7,8,7,7,7,8,8,8,8,9,8,9,8,9,9,9,7,9,8,8,
	6,9,8,9,8,9,8,9,8,9,8,9,8,9,8,8,8,8,8,9,8,9,8,9,9,10,8,10,8,9,9,8,
	8,8,7,8,8,9,8,9,7,9,8,10,8,9,8,9,8,9,8,8,8,9,9,9,9,10,9,11,9,10,9,10,
	8,8,8,9,8,8,8,9,9,8,9,10,8,9,8,8,8,11,8,7,8,9,9,9,9,10,9,10,9,10,9,8,
	8,9,9,10,9,10,9,10,8,10,9,10,9,11,10,11,9,11,10,10,10,11,9,11,9,10,9,11,9,11,10,10,
	9,10,9,9,8,10,9,11,9,9,9,11,10,11,9,11,9,11,9,11,10,11,10,11,10,11,9,10,10,11,10,10,
	8,10,9,10,10,11,9,11,9,10,10,11,9,10,10,9,9,10,9,10,9,10,9,10,9,11,9,11,10,10,9,10,
	9,11,9,11,9,11,9,10,9,11,9,11,9,11,9,10,8,11,9,10,9,10,9,10,8,10,8,9,8,9,8,7,
	4,4,5,6,6,6,7,7,7,7,8,8,8,7,8,8,9,9,10,10,10,10,10,10,11,11,10,10,12,11,11,12,
	12,11,12,12,11,12,12,12,12,12,12,11,12,11,13,12,13,12,13,14,14,14,15,13,14,13,14,18,18,17,7,16,
	9,
};
static const int OffsetCodeLengths_2[13] = {5,6,4,4,3,3,3,3,3,4,4,4,6};

static const int FirstCodeLengths_3[321] = {
	6,6,6,6,6,9,8,8,4,9,8,9,8,9,9,9,8,9,9,10,8,10,10,10,9,10,10,10,9,10,10,9,
	9,9,8,10,9,10,9,10,9,10,9,10,9,9,8,9,8,9,9,9,10,10,10,10,9,9,9,10,9,10,9,9,
	7,8,8,9,8,9,9,9,8,9,9,10,9,9,8,9,8,9,8,8,8,9,9,9,9,9,10,10,10,10,10,9,
	8,8,9,8,9,7,8,8,9,8,10,10,8,9,8,8,8,10,8,8,8,8,9,9,9,9,10,10,10,10,10,9,
	7,9,9,10,10,10,10,10,9,10,10,10,10,10,10,9,9,10,10,10,10,10,10,10,10,9,10,10,10,10,10,10,
	9,10,10,10,10,10,10,10,9,9,9,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,9,10,10,10,10,9,
	8,9,10,10,10,10,10,10,10,10,10,10,9,10,10,10,9,10,10,10,10,10,10,10,10,10,10,10,10,10,10,9,
	9,10,10,10,10,10,10,9,10,10,10,10,10,10,9,9,9,10,10,10,10,10,10,9,9,10,9,9,8,9,8,9,
	4,6,6,6,7,8,8,9,9,10,10,10,9,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,7,10,
	10,10,7,10,10,7,7,7,7,7,6,7,10,7,7,10,7,7,7,6,7,6,6,7,7,6,6,9,6,9,10,6,
	10,
};
static const int SecondCodeLengths_3[321] = {
	5,6,6,6,6,7,7,7,6,8,7,8,7,9,8,8,7,7,8,9,9,9,9,10,8,9,9,10,8,10,9,8,
	6,10,8,10,8,10,9,9,9,9,9,10,9,9,8,9,8,9,8,9,9,10,9,10,9,9,8,10,9,11,10,8,
	8,8,8,9,7,9,9,10,8,9,8,11,9,10,9,10,8,9,9,9,9,8,9,9,10,10,10,12,10,11,10,10,
	8,9,9,9,8,9,8,8,10,9,10,11,8,10,9,9,8,12,8,9,9,9,9,8,9,10,9,12,10,10,10,8,
	7,11,10,9,10,11,9,11,7,11,10,12,10,12,10,11,9,11,9,12,10,12,10,12,10,9,11,12,10,12,10,11,
	9,10,9,10,9,11,11,12,9,10,8,12,11,12,9,12,10,12,10,13,10,12,10,12,10,12,10,9,10,12,10,9,
	8,11,10,12,10,12,10,12,10,11,10,12,8,12,10,11,10,10,10,12,9,11,10,12,10,12,11,12,10,9,10,12,
	9,10,10,12,10,11,10,11,10,12,8,12,9,12,8,12,8,11,10,11,10,11,9,10,8,10,9,9,8,9,8,7,
	4,3,5,5,6,5,6,6,7,7,8,8,8,7,7,7,9,8,9,9,11,9,11,9,8,9,9,11,12,11,12,12,
	13,13,12,13,14,13,14,13,14,13,13,13,12,13,13,12,13,13,14,14,13,13,14,14,14,14,15,18,17,18,8,16,
	10,
};
static const int OffsetCodeLengths_3[14] = {6,7,4,4,3,3,3,3,3,4,4,4,5,7};

static const int FirstCodeLengths_4[321] = {
	2,6,6,7,7,8,7,8,7,8,8,9,8,9,9,9,8,8,9,9,9,10,10,9,8,10,9,10,9,10,9,9,
	6,9,8,9,9,10,9,9,9,10,9,9,9,9,8,8,8,8,8,9,9,9,9,9,9,9,9,9,9,10,10,9,
	7,7,8,8,8,8,9,9,7,8,9,10,8,8,7,8,8,10,8,8,8,9,8,9,9,10,9,11,10,11,9,9,
	8,7,9,8,8,6,8,8,8,7,10,9,7,8,7,7,8,10,7,7,7,8,9,9,9,9,10,11,9,11,10,9,
	7,9,10,10,10,11,11,10,10,11,10,10,10,11,11,10,9,10,10,11,10,11,10,11,10,10,10,11,10,11,10,10,
	9,10,10,11,10,10,10,10,9,10,10,10,10,11,10,11,10,11,10,11,11,11,10,12,10,11,10,11,10,11,11,10,
	8,10,10,11,10,11,11,11,10,11,10,11,10,11,11,11,9,10,11,11,10,11,11,11,10,11,11,11,10,10,10,10,
	10,11,10,10,11,11,10,10,9,11,10,10,11,11,10,10,10,11,10,10,10,10,10,10,9,11,10,10,8,10,8,6,
	5,6,6,7,7,8,8,8,9,10,11,10,10,11,11,12,12,10,11,12,12,12,12,13,13,13,13,13,12,13,13,15,
	14,12,14,15,16,12,12,13,15,14,16,15,17,18,15,17,16,15,15,15,15,13,13,10,14,12,13,17,17,18,10,17,
	4,
};
static const int SecondCodeLengths_4[321] = {
	4,5,6,6,6,6,7,7,6,7,7,9,6,8,8,7,7,8,8,8,6,9,8,8,7,9,8,9,8,9,8,9,
	6,9,8,9,8,10,9,9,8,10,8,10,8,9,8,9,8,8,7,9,9,9,9,9,8,10,9,10,9,10,9,8,
	7,8,9,9,8,9,9,9,7,10,9,10,9,9,8,9,8,9,8,8,8,9,9,10,9,9,8,11,9,11,10,10,
	8,8,10,8,8,9,9,9,10,9,10,11,9,9,9,9,8,9,8,8,8,10,10,9,9,8,10,11,10,11,11,9,
	8,9,10,11,9,10,11,11,9,12,10,10,10,12,11,11,9,11,11,12,9,11,9,10,10,10,10,12,9,11,10,11,
	9,11,11,11,10,11,11,12,9,10,10,12,11,11,10,11,9,11,10,11,10,11,9,11,11,9,8,11,10,11,11,10,
	7,12,11,11,11,11,11,12,10,12,11,13,11,10,12,11,10,11,10,11,10,11,11,11,10,12,11,11,10,11,10,10,
	10,11,10,12,11,12,10,11,9,11,10,11,10,11,10,12,9,11,11,11,9,11,10,10,9,11,10,10,9,10,9,7,
	4,5,5,5,6,6,7,6,8,7,8,9,9,7,8,8,10,9,10,10,12,10,11,11,11,11,10,11,12,11,11,11,
	11,11,13,12,11,12,13,12,12,12,13,11,9,12,13,7,13,11,13,11,10,11,13,15,15,12,14,15,15,15,6,15,
	5,
};
static const int OffsetCodeLengths_4[11] = {3,6,5,4,2,3,3,3,4,4,6};

static const int FirstCodeLengths_5[321] = {
	7,9,9,9,9,9,9,9,9,8,9,9,9,7,9,9,9,9,9,9,9,9,9,10,9,10,9,10,9,10,9,9,
	5,9,7,9,9,9,9,9,7,7,7,9,7,7,8,7,8,8,7,7,9,9,9,9,7,7,7,9,9,9,9,9,
	9,7,9,7,7,7,7,9,9,7,9,9,7,7,7,7,7,9,7,8,7,9,9,9,9,9,9,9,9,9,9,9,
	9,7,8,7,7,7,8,8,6,7,9,7,7,8,7,5,6,9,5,7,5,6,7,7,9,8,9,9,9,9,9,9,
	9,9,10,9,10,10,10,9,9,10,10,10,10,10,10,10,9,10,10,10,10,10,10,10,10,10,10,10,9,10,10,10,
	9,10,10,10,9,9,10,9,9,9,9,10,10,10,10,10,10,10,10,10,10,10,9,10,10,10,10,10,10,10,10,10,
	9,10,10,10,9,10,10,10,9,9,9,10,10,10,10,10,9,10,9,10,10,9,10,10,9,10,10,10,10,10,10,10,
	9,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,9,10,10,10,10,10,10,10,9,10,9,10,9,10,10,9,
	5,6,8,8,7,7,7,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,
	9,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,9,10,10,5,10,8,9,8,
	9,
};
static const int SecondCodeLengths_5[321] = {
	8,10,11,11,11,12,11,11,12,6,11,12,10,5,12,12,12,12,12,12,12,13,13,14,13,13,12,13,12,13,12,15,
	4,10,7,9,11,11,10,9,6,7,8,9,6,7,6,7,8,7,7,8,8,8,8,8,8,9,8,7,10,9,10,10,
	11,7,8,6,7,8,8,9,8,7,10,10,8,7,8,8,7,10,7,6,7,9,9,8,11,11,11,10,11,11,11,8,
	11,6,7,6,6,6,6,8,7,6,10,9,6,7,6,6,7,10,6,5,6,7,7,7,10,8,11,9,13,7,14,16,
	12,14,14,15,15,16,16,14,15,15,15,15,15,15,15,15,14,15,13,14,14,16,15,17,14,17,15,17,12,14,13,16,
	12,17,13,17,14,13,13,14,14,12,13,15,15,14,15,17,14,17,15,14,15,16,12,16,15,14,15,16,15,16,17,17,
	15,15,17,17,13,14,15,15,13,12,16,16,17,14,15,16,15,15,13,13,15,13,16,17,15,17,17,17,16,17,14,17,
	14,16,15,17,15,15,14,17,15,17,15,16,15,15,16,16,14,17,17,15,15,16,15,17,15,14,16,16,16,16,16,12,
	4,4,5,5,6,6,6,7,7,7,8,8,8,8,9,9,9,9,9,10,10,10,11,10,11,11,11,11,11,12,12,12,
	13,13,12,13,12,14,14,12,13,13,13,13,14,12,13,13,14,14,14,13,14,14,15,15,13,15,13,17,17,17,9,17,
	7,
};
static const int OffsetCodeLengths_5[11] = {6,7,7,6,4,3,2,2,3,3,6};

static const int *const FirstCodeLengths[5] = {
	FirstCodeLengths_1, FirstCodeLengths_2, FirstCodeLengths_3, FirstCodeLengths_4, FirstCodeLengths_5,
};
static const int *const SecondCodeLengths[5] = {
	SecondCodeLengths_1, SecondCodeLengths_2, SecondCodeLengths_3, SecondCodeLengths_4, SecondCodeLengths_5,
};
static const int *const OffsetCodeLengths[5] = {
	OffsetCodeLengths_1, OffsetCodeLengths_2, OffsetCodeLengths_3, OffsetCodeLengths_4, OffsetCodeLengths_5,
};
static const int OffsetCodeSize[5] = {11, 13, 14, 11, 11};

/* The code that the code lengths of an archive's own tables are written in. */
static const uint32_t MetaCodes[37] = {
	0x5d8, 0x058, 0x040, 0x0c0, 0x000, 0x078, 0x02b, 0x014, 0x00c, 0x01c, 0x01b, 0x00b, 0x010,
	0x020, 0x038, 0x018, 0x0d8, 0xbd8, 0x180, 0x680, 0x380, 0xf80, 0x780, 0x480, 0x080, 0x280,
	0x3d8, 0xfd8, 0x7d8, 0x9d8, 0x1d8, 0x004, 0x001, 0x002, 0x007, 0x003, 0x008,
};
static const int MetaCodeLengths[37] = {
	11, 8, 8, 8, 8, 7, 6, 5, 5, 5, 5, 6, 5, 6, 7, 7, 9, 12, 10, 11, 11, 12, 12, 11, 11, 11, 12,
	12, 12, 12, 12, 5, 2, 2, 3, 4, 5,
};

static int sit13_table(Code *dst, const Code *meta, Bits *b, int n)
{
	int lengths[321];
	int length = 0;
	if (n > 321)
		return -1;
	for (int i = 0; i < n; i++) {
		int val = code_sym(meta, b, 1, 0);
		if (val < 0 || b->over > TOO_FAR)
			return -1;
		switch (val) {
		case 31: length = -1; break;
		case 32: length++; break;
		case 33: length--; break;
		case 34:
			if (bit_le(b)) {
				if (i >= n)
					return -1;
				lengths[i++] = length;
			}
			break;
		case 35:
		case 36: {
			int run = val == 35 ? (int)bits_le(b, 3) + 2 : (int)bits_le(b, 6) + 10;
			while (run--) {
				if (i >= n)
					return -1;
				lengths[i++] = length;
			}
			break;
		}
		default: length = val + 1; break;
		}
		if (i >= n)
			break;
		lengths[i] = length;
	}
	return code_lengths(dst, lengths, n, 32, 1);
}

static int sit13(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
	Code first = {0}, second = {0}, offs = {0}, meta = {0};
	uint8_t *win = calloc(1, 65536);
	int ret = -1, shared = 0;
	Bits b;
	bits_init(&b, in, inlen);
	if (!win)
		return -1;
	int val = next_byte(&b);
	int set = val >> 4;
	if (set == 0) {
		if (code_init(&meta))
			goto done;
		for (int i = 0; i < 37; i++)
			if (code_add(&meta, i, MetaCodes[i], MetaCodeLengths[i], 0))
				goto done;
		if (sit13_table(&first, &meta, &b, 321))
			goto done;
		if (val & 0x08)
			shared = 1;
		else if (sit13_table(&second, &meta, &b, 321))
			goto done;
		if (sit13_table(&offs, &meta, &b, (val & 0x07) + 10))
			goto done;
	} else if (set < 6) {
		if (code_lengths(&first, FirstCodeLengths[set - 1], 321, 32, 1) ||
		    code_lengths(&second, SecondCodeLengths[set - 1], 321, 32, 1) ||
		    code_lengths(&offs, OffsetCodeLengths[set - 1], OffsetCodeSize[set - 1], 32, 1))
			goto done;
	} else {
		goto done;
	}
	const Code *cur = &first, *after_match = shared ? &first : &second;
	size_t pos = 0;
	while (pos < outlen) {
		int v = code_sym(cur, &b, 1, 0);
		if (v < 0 || b.over > TOO_FAR)
			goto done;
		if (v < 0x100) {
			out[pos] = v;
			win[pos & 0xffff] = v;
			pos++;
			cur = &first;
			continue;
		}
		cur = after_match;
		int len;
		if (v < 0x13e)
			len = v - 0x100 + 3;
		else if (v == 0x13e)
			len = bits_le(&b, 10) + 65;
		else if (v == 0x13f)
			len = bits_le(&b, 15) + 65;
		else
			break;              /* the end */
		int bl = code_sym(&offs, &b, 1, 0);
		if (bl < 0 || bl > 31)
			goto done;
		uint32_t offset = bl == 0 ? 1 : bl == 1 ? 2 : (1u << (bl - 1)) + bits_le(&b, bl - 1) + 1;
		uint32_t from = (uint32_t)pos - offset;
		for (int k = 0; k < len && pos < outlen; k++) {
			uint8_t byte = win[(from + k) & 0xffff];
			out[pos] = byte;
			win[pos & 0xffff] = byte;
			pos++;
		}
	}
	ret = pos == outlen ? 0 : -1;
done:
	code_free(&first);
	code_free(&second);
	code_free(&offs);
	code_free(&meta);
	free(win);
	return ret;
}

/* ---- Method 15: Arsenic (Burrows-Wheeler, move-to-front, arithmetic coding) ---- */

static const uint16_t RandomizationTable[256] = {
	0xee, 0x56, 0xf8, 0xc3, 0x9d, 0x9f, 0xae, 0x2c, 0xad, 0xcd, 0x24, 0x9d, 0xa6, 0x101, 0x18, 0xb9,
	0xa1, 0x82, 0x75, 0xe9, 0x9f, 0x55, 0x66, 0x6a, 0x86, 0x71, 0xdc, 0x84, 0x56, 0x96, 0x56, 0xa1,
	0x84, 0x78, 0xb7, 0x32, 0x6a, 0x3, 0xe3, 0x2, 0x11, 0x101, 0x8, 0x44, 0x83, 0x100, 0x43, 0xe3,
	0x1c, 0xf0, 0x86, 0x6a, 0x6b, 0xf, 0x3, 0x2d, 0x86, 0x17, 0x7b, 0x10, 0xf6, 0x80, 0x78, 0x7a,
	0xa1, 0xe1, 0xef, 0x8c, 0xf6, 0x87, 0x4b, 0xa7, 0xe2, 0x77, 0xfa, 0xb8, 0x81, 0xee, 0x77, 0xc0,
	0x9d, 0x29, 0x20, 0x27, 0x71, 0x12, 0xe0, 0x6b, 0xd1, 0x7c, 0xa, 0x89, 0x7d, 0x87, 0xc4, 0x101,
	0xc1, 0x31, 0xaf, 0x38, 0x3, 0x68, 0x1b, 0x76, 0x79, 0x3f, 0xdb, 0xc7, 0x1b, 0x36, 0x7b, 0xe2,
	0x63, 0x81, 0xee, 0xc, 0x63, 0x8b, 0x78, 0x38, 0x97, 0x9b, 0xd7, 0x8f, 0xdd, 0xf2, 0xa3, 0x77,
	0x8c, 0xc3, 0x39, 0x20, 0xb3, 0x12, 0x11, 0xe, 0x17, 0x42, 0x80, 0x2c, 0xc4, 0x92, 0x59, 0xc8,
	0xdb, 0x40, 0x76, 0x64, 0xb4, 0x55, 0x1a, 0x9e, 0xfe, 0x5f, 0x6, 0x3c, 0x41, 0xef, 0xd4, 0xaa,
	0x98, 0x29, 0xcd, 0x1f, 0x2, 0xa8, 0x87, 0xd2, 0xa0, 0x93, 0x98, 0xef, 0xc, 0x43, 0xed, 0x9d,
	0xc2, 0xeb, 0x81, 0xe9, 0x64, 0x23, 0x68, 0x1e, 0x25, 0x57, 0xde, 0x9a, 0xcf, 0x7f, 0xe5, 0xba,
	0x41, 0xea, 0xea, 0x36, 0x1a, 0x28, 0x79, 0x20, 0x5e, 0x18, 0x4e, 0x7c, 0x8e, 0x58, 0x7a, 0xef,
	0x91, 0x2, 0x93, 0xbb, 0x56, 0xa1, 0x49, 0x1b, 0x79, 0x92, 0xf3, 0x58, 0x4f, 0x52, 0x9c, 0x2,
	0x77, 0xaf, 0x2a, 0x8f, 0x49, 0xd0, 0x99, 0x4d, 0x98, 0x101, 0x60, 0x93, 0x100, 0x75, 0x31, 0xce,
	0x49, 0x20, 0x56, 0x57, 0xe2, 0xf5, 0x26, 0x2b, 0x8a, 0xbf, 0xde, 0xd0, 0x83, 0x34, 0xf4, 0x17,
};

typedef struct {
	int sym, freq;
} ASym;

typedef struct {
	int total, increment, limit, n;
	ASym s[128];
} AModel;

static void amodel_reset(AModel *m)
{
	m->total = m->increment * m->n;
	for (int i = 0; i < m->n; i++)
		m->s[i].freq = m->increment;
}

static void amodel_init(AModel *m, int first, int last, int increment, int limit)
{
	m->increment = increment;
	m->limit = limit;
	m->n = last - first + 1;
	for (int i = 0; i < m->n; i++)
		m->s[i].sym = i + first;
	amodel_reset(m);
}

static void amodel_bump(AModel *m, int i)
{
	m->s[i].freq += m->increment;
	m->total += m->increment;
	if (m->total > m->limit) {
		m->total = 0;
		for (int k = 0; k < m->n; k++) {
			m->s[k].freq = (m->s[k].freq + 1) >> 1;
			m->total += m->s[k].freq;
		}
	}
}

#define A_BITS 26
#define A_ONE (1 << (A_BITS - 1))
#define A_HALF (1 << (A_BITS - 2))

typedef struct {
	Bits *in;
	uint32_t range, code;
	int bad;
} ADec;

static void adec_init(ADec *d, Bits *in)
{
	d->in = in;
	d->range = A_ONE;
	d->code = bits_be(in, A_BITS);
	d->bad = 0;
}

static int adec_sym(ADec *d, AModel *m)
{
	uint32_t step = d->range / m->total;
	if (!step) {
		d->bad = 1;
		return m->s[0].sym;
	}
	uint32_t frequency = d->code / step;
	int cumulative = 0, n;
	for (n = 0; n < m->n - 1; n++) {
		if ((uint32_t)(cumulative + m->s[n].freq) > frequency)
			break;
		cumulative += m->s[n].freq;
	}
	uint32_t low = step * cumulative;
	d->code -= low;
	if (cumulative + m->s[n].freq == m->total)
		d->range -= low;
	else
		d->range = m->s[n].freq * step;
	while (d->range <= A_HALF) {
		d->range <<= 1;
		d->code = (d->code << 1) | bit_be(d->in);
	}
	if (d->code >= (1u << 30) || d->in->over > TOO_FAR)
		d->bad = 1;
	int sym = m->s[n].sym;
	amodel_bump(m, n);
	return sym;
}

static uint32_t adec_bits(ADec *d, AModel *m, int bits)
{
	uint32_t v = 0;
	for (int i = 0; i < bits; i++)
		if (adec_sym(d, m))
			v |= 1u << i;
	return v;
}

static void inverse_bwt(uint32_t *transform, const uint8_t *block, size_t len)
{
	size_t counts[256] = {0}, cumulative[256];
	for (size_t i = 0; i < len; i++)
		counts[block[i]]++;
	size_t total = 0;
	for (int i = 0; i < 256; i++) {
		cumulative[i] = total;
		total += counts[i];
		counts[i] = 0;
	}
	for (size_t i = 0; i < len; i++) {
		transform[cumulative[block[i]] + counts[block[i]]] = i;
		counts[block[i]]++;
	}
}

static int mtf(uint8_t *table, int symbol)
{
	int res = table[symbol];
	memmove(table + 1, table, symbol);
	table[0] = res;
	return res;
}

static int arsenic(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
	if (!outlen)
		return 0;
	Bits b;
	bits_init(&b, in, inlen);
	ADec d;
	AModel initial, selector, models[7];
	adec_init(&d, &b);
	amodel_init(&initial, 0, 1, 1, 256);
	amodel_init(&selector, 0, 10, 8, 1024);
	amodel_init(&models[0], 2, 3, 8, 1024);
	amodel_init(&models[1], 4, 7, 4, 1024);
	amodel_init(&models[2], 8, 15, 4, 1024);
	amodel_init(&models[3], 16, 31, 4, 1024);
	amodel_init(&models[4], 32, 63, 2, 1024);
	amodel_init(&models[5], 64, 127, 2, 1024);
	amodel_init(&models[6], 128, 255, 1, 1024);
	if (adec_bits(&d, &initial, 8) != 'A' || adec_bits(&d, &initial, 8) != 's')
		return -1;
	int blockbits = adec_bits(&d, &initial, 4) + 9;
	size_t blocksize = (size_t)1 << blockbits;
	int endofblocks = adec_sym(&d, &initial);
	uint8_t *block = malloc(blocksize);
	uint32_t *transform = malloc(sizeof *transform * blocksize);
	int ret = -1;
	if (!block || !transform || d.bad)
		goto done;

	uint32_t compcrc = 0;
	size_t o = 0;
	while (o < outlen) {
		if (endofblocks)
			goto done;          /* the data ends before the fork does */
		/* A block: its bytes, move-to-front coded, zero runs counted in base 2. */
		uint8_t table[256];
		for (int i = 0; i < 256; i++)
			table[i] = i;
		int randomized = adec_sym(&d, &initial);
		uint32_t index = adec_bits(&d, &initial, blockbits);
		size_t numbytes = 0;
		for (;;) {
			int sel = adec_sym(&d, &selector);
			if (d.bad)
				goto done;
			if (sel == 0 || sel == 1) {
				size_t state = 1, zeros = 0;
				while (sel < 2) {
					zeros += sel == 0 ? state : 2 * state;
					if (state > blocksize)
						goto done;
					state *= 2;
					sel = adec_sym(&d, &selector);
					if (d.bad)
						goto done;
				}
				if (numbytes + zeros > blocksize)
					goto done;
				memset(block + numbytes, mtf(table, 0), zeros);
				numbytes += zeros;
			}
			int symbol;
			if (sel == 10)
				break;
			else if (sel == 2)
				symbol = 1;
			else
				symbol = adec_sym(&d, &models[sel - 3]);
			if (numbytes >= blocksize || d.bad)
				goto done;
			block[numbytes++] = mtf(table, symbol);
		}
		if (index >= numbytes)
			goto done;
		amodel_reset(&selector);
		for (int i = 0; i < 7; i++)
			amodel_reset(&models[i]);
		if (adec_sym(&d, &initial)) {
			compcrc = adec_bits(&d, &initial, 32);
			endofblocks = 1;
		}
		if (d.bad)
			goto done;
		inverse_bwt(transform, block, numbytes);

		/* Undo the transform, the randomizing, and the run-length coding of
		 * runs of four or more. */
		size_t count_out = 0;
		int count = 0, last = 0, randindex = 0;
		size_t randcount = RandomizationTable[0];
		int repeat = 0;
		while (o < outlen && (repeat || count_out < numbytes)) {
			int byte;
			if (repeat) {
				repeat--;
				byte = last;
			} else {
				index = transform[index];
				byte = block[index];
				if (randomized && randcount == count_out) {
					byte ^= 1;
					randindex = (randindex + 1) & 255;
					randcount += RandomizationTable[randindex];
				}
				count_out++;
				if (count == 4) {
					count = 0;
					if (byte == 0)
						continue;
					repeat = byte - 1;
					byte = last;
				} else {
					if (byte == last) {
						count++;
					} else {
						count = 1;
						last = byte;
					}
				}
			}
			out[o++] = byte;
		}
	}
	/* The stream ends with the CRC-32 of everything it held. */
	if (!endofblocks || compcrc != crc32_ieee(0, out, outlen))
		goto done;
	ret = 0;
done:
	free(block);
	free(transform);
	return ret;
}

/* ---- StuffIt: choose the method ---- */

int sit_method_supported(int method)
{
	switch (method & 0x0f) {
	case SIT_STORED: case SIT_RLE90: case SIT_COMPRESS: case SIT_HUFFMAN:
	case SIT_LZHUFF: case SIT_ARSENIC:
		return 1;
	}
	return 0;
}

const char *sit_method_name(int method)
{
	switch (method & 0x0f) {
	case 0: return "none";
	case 1: return "RLE";
	case 2: return "Compress";
	case 3: return "Huffman";
	case 5: return "LZAH";
	case 6: return "fixed Huffman";
	case 8: return "MW";
	case 13: return "LZ+Huffman";
	case 14: return "Installer";
	case 15: return "Arsenic";
	}
	return "unknown";
}

int sit_decompress(int method, const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen, int *checked)
{
	*checked = 0;
	switch (method & 0x0f) {
	case SIT_STORED:
		if (inlen < outlen)
			return -1;
		memcpy(out, in, outlen);
		return 0;
	case SIT_RLE90: return rle90(in, inlen, out, outlen);
	case SIT_COMPRESS: return lzw(in, inlen, out, outlen);
	case SIT_HUFFMAN: return huffman(in, inlen, out, outlen);
	case SIT_LZHUFF: return sit13(in, inlen, out, outlen);
	case SIT_ARSENIC:
		*checked = 1;
		return arsenic(in, inlen, out, outlen);
	}
	return -1;
}

/* ---- Compact Pro ---- */

typedef struct {
	Bits b;
	Code lit, len, off;
	int have;
	size_t blockcount, blockstart;
	uint8_t win[8192];
	size_t pos;
	int matchlen;
	size_t matchoff;
	int ended;
} CptLzh;

static int cpt_table(Code *c, Bits *b, int size)
{
	int lengths[256];
	int numbytes = next_byte(b);
	if (numbytes * 2 > size || b->over)
		return -1;
	for (int i = 0; i < numbytes; i++) {
		int val = next_byte(b);
		lengths[2 * i] = val >> 4;
		lengths[2 * i + 1] = val & 0x0f;
	}
	for (int i = numbytes * 2; i < size; i++)
		lengths[i] = 0;
	return code_lengths(c, lengths, size, 15, 1);
}

static int lzh_byte(CptLzh *z)
{
	if (z->ended)
		return -1;
	if (!z->matchlen) {
		if (z->blockcount >= 0x1fff0 || !z->have) {
			if (z->blockstart) {
				align(&z->b);
				size_t skip = ((z->b.pos - z->blockstart) & 1) ? 3 : 2;
				z->b.pos += skip;
			}
			code_free(&z->lit);
			code_free(&z->len);
			code_free(&z->off);
			if (cpt_table(&z->lit, &z->b, 256) || cpt_table(&z->len, &z->b, 64) ||
			    cpt_table(&z->off, &z->b, 128)) {
				z->ended = 1;
				return -1;
			}
			z->have = 1;
			z->blockcount = 0;
			z->blockstart = z->b.pos;
		}
		if (z->b.over > TOO_FAR) {
			z->ended = 1;
			return -1;
		}
		if (bit_be(&z->b)) {
			z->blockcount += 2;
			int v = code_sym(&z->lit, &z->b, 0, 0);
			if (v < 0) {
				z->ended = 1;
				return -1;
			}
			z->win[z->pos++ & 8191] = v;
			return v;
		}
		z->blockcount += 3;
		int len = code_sym(&z->len, &z->b, 0, 0);
		int hi = code_sym(&z->off, &z->b, 0, 0);
		if (len <= 0 || hi < 0) {
			z->ended = 1;
			return -1;
		}
		size_t offset = ((size_t)hi << 6) | bits_be(&z->b, 6);
		z->matchlen = len;
		z->matchoff = z->pos - offset;
	}
	z->matchlen--;
	uint8_t byte = z->win[z->matchoff++ & 8191];
	z->win[z->pos++ & 8191] = byte;
	return byte;
}

int cpt_decompress(int use_lzh, const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
	CptLzh *z = NULL;
	size_t i = 0;
	if (use_lzh) {
		z = calloc(1, sizeof *z);
		if (!z)
			return -1;
		bits_init(&z->b, in, inlen);
	}
#define NEXT() (z ? lzh_byte(z) : (i < inlen ? in[i++] : -1))
	int ret = -1, saved = 0, repeat = 0, halfescaped = 0;
	size_t o = 0;
	while (o < outlen) {
		if (repeat) {
			repeat--;
			out[o++] = saved;
			continue;
		}
		int byte;
		if (halfescaped) {
			byte = 0x81;
			halfescaped = 0;
		} else {
			byte = NEXT();
		}
		if (byte < 0)
			goto done;
		if (byte != 0x81) {
			out[o++] = saved = byte;
			continue;
		}
		byte = NEXT();
		if (byte < 0)
			goto done;
		if (byte == 0x82) {
			byte = NEXT();
			if (byte < 0 || byte == 1)
				goto done;
			if (byte != 0) {
				repeat = byte - 2;
				out[o++] = saved;
			} else {
				repeat = 1;
				saved = 0x82;
				out[o++] = 0x81;
			}
		} else if (byte == 0x81) {
			halfescaped = 1;
			out[o++] = saved = 0x81;
		} else {
			repeat = 1;
			saved = byte;
			out[o++] = 0x81;
		}
	}
#undef NEXT
	ret = 0;
done:
	if (z) {
		code_free(&z->lit);
		code_free(&z->len);
		code_free(&z->off);
		free(z);
	}
	return ret;
}
