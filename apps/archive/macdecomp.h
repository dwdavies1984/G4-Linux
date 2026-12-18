/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* The decompressors of the classic Mac's archivers, for Archive Utility (macarc.c):
 * StuffIt's methods 0-3, 13 and 15 (Arsenic), and Compact Pro's RLE and LZH.
 *
 * Each takes a whole compressed fork and fills OUT with exactly OUTLEN bytes.
 * They return 0, or -1 if the data is damaged (never reading or writing outside
 * the buffers they were given). */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* StuffIt's compression method numbers (the low four bits of its method byte). */
enum {
	SIT_STORED = 0, SIT_RLE90 = 1, SIT_COMPRESS = 2, SIT_HUFFMAN = 3,
	SIT_LZAH = 5, SIT_MW = 8, SIT_LZHUFF = 13, SIT_INSTALLER = 14, SIT_ARSENIC = 15,
};

/* Is METHOD one these decoders handle? */
int sit_method_supported(int method);
/* A short name for it, for messages ("LZ+Huffman"). */
const char *sit_method_name(int method);

/* StuffIt (classic and StuffIt 5) method METHOD. *CHECKED is set if the method
 * checked its own data (Arsenic carries a CRC-32); otherwise the caller checks the
 * archive's CRC-16 of the output. */
int sit_decompress(int method, const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen, int *checked);

/* Compact Pro: its RLE, after its LZH if LZH is set. */
int cpt_decompress(int lzh, const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);

/* Checksums the formats use. */
uint16_t crc16_arc(uint16_t crc, const uint8_t *p, size_t n);      /* StuffIt: poly 0xA001, reflected */
uint16_t crc16_xmodem(uint16_t crc, const uint8_t *p, size_t n);   /* BinHex, MacBinary II: 0x1021 */
uint32_t crc32_ieee(uint32_t crc, const uint8_t *p, size_t n);     /* conditioned: start with 0 */
