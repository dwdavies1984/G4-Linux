/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "sse.h"

#include <string.h>

void sse_init(sse_parser *p, sse_event_fn fn, void *ctx)
{
	buf_init(&p->line);
	buf_init(&p->event);
	buf_init(&p->data);
	p->has_data = 0;
	p->fn = fn;
	p->ctx = ctx;
}

static void dispatch(sse_parser *p)
{
	if (p->has_data)
		p->fn(p->event.len ? p->event.s : "message", buf_str(&p->data), p->ctx);
	buf_clear(&p->event);
	buf_clear(&p->data);
	p->has_data = 0;
}

static void process_line(sse_parser *p, char *line, size_t n)
{
	if (n && line[n - 1] == '\r')
		line[--n] = '\0';
	if (n == 0) { /* a blank line ends the event */
		dispatch(p);
		return;
	}
	if (line[0] == ':') /* a comment */
		return;
	const char *value = "";
	size_t vlen = 0;
	char *colon = memchr(line, ':', n);
	if (colon) {
		*colon = '\0';
		value = colon + 1;
		if (*value == ' ')
			value++;
		vlen = n - (size_t)(value - line);
	}
	if (!strcmp(line, "event")) {
		buf_clear(&p->event);
		buf_append(&p->event, value, vlen);
	} else if (!strcmp(line, "data")) {
		if (p->has_data)
			buf_append(&p->data, "\n", 1);
		buf_append(&p->data, value, vlen);
		p->has_data = 1;
	}
}

void sse_feed(sse_parser *p, const char *chunk, size_t n)
{
	while (n) {
		const char *nl = memchr(chunk, '\n', n);
		size_t take = nl ? (size_t)(nl - chunk) : n;
		buf_append(&p->line, chunk, take);
		if (!nl)
			return;
		process_line(p, p->line.s, p->line.len);
		buf_clear(&p->line);
		chunk = nl + 1;
		n -= take + 1;
	}
}

void sse_finish(sse_parser *p)
{
	if (p->line.len) {
		process_line(p, p->line.s, p->line.len);
		buf_clear(&p->line);
	}
	dispatch(p);
}

void sse_free(sse_parser *p)
{
	buf_free(&p->line);
	buf_free(&p->event);
	buf_free(&p->data);
}
