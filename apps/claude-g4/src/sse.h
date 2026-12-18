/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A parser for server-sent events, fed with whatever chunks the network gives. */
#ifndef SSE_H
#define SSE_H

#include "buf.h"

typedef void (*sse_event_fn)(const char *event, const char *data, void *ctx);

typedef struct {
	buf_t line, event, data;
	int has_data;
	sse_event_fn fn;
	void *ctx;
} sse_parser;

void sse_init(sse_parser *p, sse_event_fn fn, void *ctx);
void sse_feed(sse_parser *p, const char *chunk, size_t n);
void sse_finish(sse_parser *p); /* at the end of the stream: deliver any last event */
void sse_free(sse_parser *p);

#endif
