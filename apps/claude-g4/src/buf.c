/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "buf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void grow(buf_t *b, size_t need)
{
	if (b->len + need + 1 <= b->cap)
		return;
	size_t cap = b->cap ? b->cap : 256;
	while (cap < b->len + need + 1)
		cap *= 2;
	char *s = realloc(b->s, cap);
	if (!s) {
		perror("claude-g4: out of memory");
		abort();
	}
	b->s = s;
	b->cap = cap;
}

void buf_init(buf_t *b)
{
	b->s = NULL;
	b->len = b->cap = 0;
}

void buf_free(buf_t *b)
{
	free(b->s);
	buf_init(b);
}

void buf_clear(buf_t *b)
{
	b->len = 0;
	if (b->s)
		b->s[0] = '\0';
}

void buf_append(buf_t *b, const char *s, size_t n)
{
	grow(b, n);
	if (n)
		memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = '\0';
}

void buf_appends(buf_t *b, const char *s)
{
	buf_append(b, s, strlen(s));
}

void buf_printf(buf_t *b, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	grow(b, (size_t)n);
	va_start(ap, fmt);
	vsnprintf(b->s + b->len, (size_t)n + 1, fmt, ap);
	va_end(ap);
	b->len += (size_t)n;
}

const char *buf_str(const buf_t *b)
{
	return b->s ? b->s : "";
}

char *buf_steal(buf_t *b)
{
	char *s = b->s ? b->s : strdup("");
	buf_init(b);
	return s;
}
