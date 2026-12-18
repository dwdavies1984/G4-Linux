/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A growable string buffer. */
#ifndef BUF_H
#define BUF_H

#include <stddef.h>

typedef struct {
	char *s;
	size_t len, cap;
} buf_t;

void buf_init(buf_t *b);
void buf_free(buf_t *b);
void buf_clear(buf_t *b);
void buf_append(buf_t *b, const char *s, size_t n);
void buf_appends(buf_t *b, const char *s);
void buf_printf(buf_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
const char *buf_str(const buf_t *b);
char *buf_steal(buf_t *b); /* the caller frees the string; the buffer is left empty */

#endif
