/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const cJSON *jget(const cJSON *o, const char *key)
{
	return cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, key) : NULL;
}

const char *jstr(const cJSON *o, const char *key)
{
	const cJSON *v = jget(o, key);
	return cJSON_IsString(v) ? v->valuestring : NULL;
}

int streq(const char *a, const char *b)
{
	return a && b && !strcmp(a, b);
}

void stream_init(stream_t *s, const stream_handlers *h, void *ctx)
{
	memset(s, 0, sizeof *s);
	s->h = h;
	s->ctx = ctx;
}

static stream_block *get_block(stream_t *s, long index)
{
	if (index < 0 || index > 4096)
		return NULL;
	if (index >= s->nblocks) {
		stream_block *b = realloc(s->blocks, (size_t)(index + 1) * sizeof *b);
		if (!b)
			return NULL;
		memset(b + s->nblocks, 0, (size_t)(index + 1 - s->nblocks) * sizeof *b);
		s->blocks = b;
		s->nblocks = (int)index + 1;
	}
	return &s->blocks[index];
}

static long jlong(const cJSON *o, const char *key, long dflt)
{
	const cJSON *v = jget(o, key);
	return cJSON_IsNumber(v) ? (long)v->valuedouble : dflt;
}

static void set_string(cJSON *o, const char *key, const char *value)
{
	if (cJSON_HasObjectItem(o, key))
		cJSON_ReplaceItemInObjectCaseSensitive(o, key, cJSON_CreateString(value));
	else
		cJSON_AddStringToObject(o, key, value);
}

static void read_usage(stream_t *s, const cJSON *u)
{
	if (!cJSON_IsObject(u))
		return;
	s->input_tokens = jlong(u, "input_tokens", s->input_tokens);
	s->output_tokens = jlong(u, "output_tokens", s->output_tokens);
	s->cache_read_tokens = jlong(u, "cache_read_input_tokens", s->cache_read_tokens);
	s->cache_write_tokens = jlong(u, "cache_creation_input_tokens", s->cache_write_tokens);
	const cJSON *st = jget(u, "server_tool_use");
	s->web_searches = jlong(st, "web_search_requests", s->web_searches);
	s->web_fetches = jlong(st, "web_fetch_requests", s->web_fetches);
}

static void read_container(stream_t *s, const cJSON *c)
{
	const char *id = cJSON_IsString(c) ? c->valuestring : jstr(c, "id");
	if (id)
		snprintf(s->container_id, sizeof s->container_id, "%s", id);
}

/* Write the accumulated pieces into the block and hand it to the display. */
static void finish_block(stream_t *s, int index)
{
	stream_block *b = &s->blocks[index];
	if (!b->block || b->stopped)
		return;
	b->stopped = 1;
	if (b->text.len || cJSON_HasObjectItem(b->block, "text"))
		set_string(b->block, "text", buf_str(&b->text));
	if (b->thinking.len || cJSON_HasObjectItem(b->block, "thinking"))
		set_string(b->block, "thinking", buf_str(&b->thinking));
	if (b->signature.len || cJSON_HasObjectItem(b->block, "signature"))
		set_string(b->block, "signature", buf_str(&b->signature));
	if (b->json.len) {
		cJSON *input = cJSON_Parse(buf_str(&b->json));
		if (!cJSON_IsObject(input)) {
			cJSON_Delete(input);
			input = cJSON_CreateObject();
			b->bad_json = 1;
		}
		if (cJSON_HasObjectItem(b->block, "input"))
			cJSON_ReplaceItemInObjectCaseSensitive(b->block, "input", input);
		else
			cJSON_AddItemToObject(b->block, "input", input);
	}
	if (s->h && s->h->block_stop)
		s->h->block_stop(index, b->block, s->ctx);
}

/* A delta type this client doesn't know: append its strings and copy the rest. */
static void apply_generic_delta(cJSON *block, const cJSON *delta)
{
	const cJSON *field;
	cJSON_ArrayForEach(field, delta)
	{
		if (!field->string || !strcmp(field->string, "type"))
			continue;
		cJSON *have = cJSON_GetObjectItemCaseSensitive(block, field->string);
		if (cJSON_IsString(field) && cJSON_IsString(have)) {
			buf_t joined;
			buf_init(&joined);
			buf_appends(&joined, have->valuestring);
			buf_appends(&joined, field->valuestring);
			cJSON_ReplaceItemInObjectCaseSensitive(block, field->string, cJSON_CreateString(joined.s));
			buf_free(&joined);
		} else if (have) {
			cJSON_ReplaceItemInObjectCaseSensitive(block, field->string, cJSON_Duplicate(field, 1));
		} else {
			cJSON_AddItemToObject(block, field->string, cJSON_Duplicate(field, 1));
		}
	}
}

void stream_event(stream_t *s, const char *event, const char *data)
{
	(void)event; /* the type inside the data says the same */
	cJSON *ev = cJSON_Parse(data);
	if (!ev)
		return;
	const char *type = jstr(ev, "type");

	if (streq(type, "message_start")) {
		const cJSON *msg = jget(ev, "message");
		const char *model = jstr(msg, "model");
		if (model)
			snprintf(s->model, sizeof s->model, "%s", model);
		read_usage(s, jget(msg, "usage"));
		read_container(s, jget(msg, "container"));
		s->started = 1;
	} else if (streq(type, "content_block_start")) {
		const cJSON *cb = jget(ev, "content_block");
		stream_block *b = get_block(s, jlong(ev, "index", -1));
		if (b && cJSON_IsObject(cb)) {
			cJSON_Delete(b->block);
			buf_free(&b->text);
			buf_free(&b->thinking);
			buf_free(&b->signature);
			buf_free(&b->json);
			b->stopped = b->bad_json = 0;
			b->block = cJSON_Duplicate(cb, 1);
			const char *t;
			if ((t = jstr(cb, "text")))
				buf_appends(&b->text, t);
			if ((t = jstr(cb, "thinking")))
				buf_appends(&b->thinking, t);
			if ((t = jstr(cb, "signature")))
				buf_appends(&b->signature, t);
			if (s->h && s->h->block_start)
				s->h->block_start((int)(b - s->blocks), b->block, s->ctx);
		}
	} else if (streq(type, "content_block_delta")) {
		long index = jlong(ev, "index", -1);
		stream_block *b = get_block(s, index);
		const cJSON *d = jget(ev, "delta");
		const char *dt = jstr(d, "type");
		const char *t;
		if (!b || !b->block || !dt) {
			/* nothing to attach it to */
		} else if (streq(dt, "text_delta") && (t = jstr(d, "text"))) {
			buf_appends(&b->text, t);
			if (s->h && s->h->text)
				s->h->text((int)index, "text", t, s->ctx);
		} else if (streq(dt, "thinking_delta") && (t = jstr(d, "thinking"))) {
			buf_appends(&b->thinking, t);
			if (s->h && s->h->text)
				s->h->text((int)index, "thinking", t, s->ctx);
		} else if (streq(dt, "signature_delta") && (t = jstr(d, "signature"))) {
			buf_appends(&b->signature, t);
		} else if (streq(dt, "input_json_delta") && (t = jstr(d, "partial_json"))) {
			buf_appends(&b->json, t);
		} else if (streq(dt, "citations_delta")) {
			cJSON *list = cJSON_GetObjectItemCaseSensitive(b->block, "citations");
			if (!cJSON_IsArray(list)) {
				cJSON_DeleteItemFromObjectCaseSensitive(b->block, "citations");
				list = cJSON_AddArrayToObject(b->block, "citations");
			}
			const cJSON *c = jget(d, "citation");
			if (c)
				cJSON_AddItemToArray(list, cJSON_Duplicate(c, 1));
		} else {
			apply_generic_delta(b->block, d);
		}
	} else if (streq(type, "content_block_stop")) {
		long index = jlong(ev, "index", -1);
		if (index >= 0 && index < s->nblocks)
			finish_block(s, (int)index);
	} else if (streq(type, "message_delta")) {
		const cJSON *d = jget(ev, "delta");
		const char *sr = jstr(d, "stop_reason");
		if (sr)
			snprintf(s->stop_reason, sizeof s->stop_reason, "%s", sr);
		const cJSON *sd = jget(d, "stop_details");
		if (sd && !cJSON_IsNull(sd)) {
			cJSON_Delete(s->stop_details);
			s->stop_details = cJSON_Duplicate(sd, 1);
		}
		read_container(s, jget(d, "container"));
		read_usage(s, jget(ev, "usage"));
	} else if (streq(type, "message_stop")) {
		for (int i = 0; i < s->nblocks; i++)
			finish_block(s, i);
		s->finished = 1;
	} else if (streq(type, "error")) {
		const cJSON *e = jget(ev, "error");
		snprintf(s->error_type, sizeof s->error_type, "%s", jstr(e, "type") ? jstr(e, "type") : "error");
		snprintf(s->error_message, sizeof s->error_message, "%s", jstr(e, "message") ? jstr(e, "message") : "");
	}
	cJSON_Delete(ev);
}

cJSON *stream_content(stream_t *s)
{
	cJSON *content = cJSON_CreateArray();
	for (int i = 0; i < s->nblocks; i++) {
		if (!s->blocks[i].block)
			continue;
		finish_block(s, i);
		cJSON_AddItemToArray(content, cJSON_Duplicate(s->blocks[i].block, 1));
	}
	return content;
}

int stream_bad_input(const stream_t *s, const char *tool_use_id)
{
	for (int i = 0; i < s->nblocks; i++)
		if (s->blocks[i].bad_json && streq(jstr(s->blocks[i].block, "id"), tool_use_id))
			return 1;
	return 0;
}

void stream_free(stream_t *s)
{
	for (int i = 0; i < s->nblocks; i++) {
		cJSON_Delete(s->blocks[i].block);
		buf_free(&s->blocks[i].text);
		buf_free(&s->blocks[i].thinking);
		buf_free(&s->blocks[i].signature);
		buf_free(&s->blocks[i].json);
	}
	free(s->blocks);
	cJSON_Delete(s->stop_details);
	const stream_handlers *h = s->h;
	void *ctx = s->ctx;
	stream_init(s, h, ctx);
}
