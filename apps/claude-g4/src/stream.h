/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Rebuilds Claude's reply from the Messages API's streamed events: every
 * content block exactly as the API sent it (thinking signatures, tool inputs,
 * citations, server tool results), so it can go back into the conversation
 * unchanged. Display hooks see text as it arrives. */
#ifndef STREAM_H
#define STREAM_H

#include <cjson/cJSON.h>

#include "buf.h"

typedef struct {
	void (*block_start)(int index, const cJSON *block, void *ctx);
	void (*text)(int index, const char *type, const char *text, void *ctx); /* type: "text" or "thinking" */
	void (*block_stop)(int index, const cJSON *block, void *ctx);
} stream_handlers;

typedef struct {
	cJSON *block;
	buf_t text, thinking, signature, json;
	int stopped, bad_json;
} stream_block;

typedef struct {
	stream_block *blocks;
	int nblocks;
	char stop_reason[32];
	cJSON *stop_details;
	char model[96];
	char container_id[160];
	long input_tokens, output_tokens, cache_read_tokens, cache_write_tokens;
	long web_searches, web_fetches;
	int started, finished; /* message_start and message_stop seen */
	char error_type[64];
	char error_message[512];
	const stream_handlers *h;
	void *ctx;
} stream_t;

void stream_init(stream_t *s, const stream_handlers *h, void *ctx);
void stream_event(stream_t *s, const char *event, const char *data);
cJSON *stream_content(stream_t *s);           /* the reply's blocks in order; the caller owns them */
int stream_bad_input(const stream_t *s, const char *tool_use_id); /* a tool call whose input didn't parse */
void stream_free(stream_t *s);

/* Small cJSON helpers shared by the client. */
const cJSON *jget(const cJSON *o, const char *key);
const char *jstr(const cJSON *o, const char *key);
int streq(const char *a, const char *b);

#endif
