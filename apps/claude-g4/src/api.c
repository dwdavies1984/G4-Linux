/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "buf.h"
#include "sse.h"

#ifndef VERSION
#define VERSION "0"
#endif

struct ctx {
	CURL *curl;
	sse_parser sse;
	stream_t *st;
	api_result *r;
	buf_t body;
	int checked;
	volatile sig_atomic_t *stop;
};

static void on_sse(const char *event, const char *data, void *ud)
{
	struct ctx *c = ud;
	stream_event(c->st, event, data);
}

static size_t on_write(char *p, size_t size, size_t nmemb, void *ud)
{
	struct ctx *c = ud;
	size_t n = size * nmemb;
	if (!c->checked) {
		curl_easy_getinfo(c->curl, CURLINFO_RESPONSE_CODE, &c->r->status);
		c->checked = 1;
	}
	if (c->r->status != 200) {
		if (c->body.len < 65536)
			buf_append(&c->body, p, n);
	} else {
		sse_feed(&c->sse, p, n);
	}
	return n;
}

static size_t on_header(char *p, size_t size, size_t nmemb, void *ud)
{
	struct ctx *c = ud;
	size_t n = size * nmemb;
	if (n > 12 && !strncasecmp(p, "retry-after:", 12))
		c->r->retry_after = strtol(p + 12, NULL, 10);
	return n;
}

static int on_progress(void *ud, curl_off_t a, curl_off_t b, curl_off_t c2, curl_off_t d)
{
	(void)a, (void)b, (void)c2, (void)d;
	struct ctx *c = ud;
	return c->stop && *c->stop; /* nonzero makes curl give up */
}

int api_stream(const api_config *cfg, const char *json, stream_t *st,
	       volatile sig_atomic_t *stop, api_result *r)
{
	memset(r, 0, sizeof *r);
	r->retry_after = -1;

	struct ctx c;
	memset(&c, 0, sizeof c);
	c.st = st;
	c.r = r;
	c.stop = stop;
	buf_init(&c.body);
	sse_init(&c.sse, on_sse, &c);

	CURL *h = curl_easy_init();
	if (!h) {
		snprintf(r->curl_error, sizeof r->curl_error, "could not start libcurl");
		r->curl_code = CURLE_FAILED_INIT;
		return -1;
	}
	c.curl = h;

	buf_t url, key;
	buf_init(&url);
	buf_init(&key);
	buf_printf(&url, "%s/v1/messages", cfg->base_url);
	buf_printf(&key, "x-api-key: %s", cfg->key);

	struct curl_slist *hd = NULL;
	hd = curl_slist_append(hd, "content-type: application/json");
	hd = curl_slist_append(hd, "accept: text/event-stream");
	hd = curl_slist_append(hd, "anthropic-version: " API_VERSION);
	hd = curl_slist_append(hd, key.s);
	if (cfg->fallbacks)
		hd = curl_slist_append(hd, "anthropic-beta: server-side-fallback-2026-07-01");

	curl_easy_setopt(h, CURLOPT_URL, url.s);
	curl_easy_setopt(h, CURLOPT_HTTPHEADER, hd);
	curl_easy_setopt(h, CURLOPT_POSTFIELDS, json);
	curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)strlen(json));
	curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_write);
	curl_easy_setopt(h, CURLOPT_WRITEDATA, &c);
	curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, on_header);
	curl_easy_setopt(h, CURLOPT_HEADERDATA, &c);
	curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, on_progress);
	curl_easy_setopt(h, CURLOPT_XFERINFODATA, &c);
	curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 30L);
	/* The API sends keep-alive pings while Claude thinks; five silent
	 * minutes means the connection is gone. */
	curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 300L);
	curl_easy_setopt(h, CURLOPT_TCP_KEEPALIVE, 1L);
	curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(h, CURLOPT_USERAGENT, "claude-g4/" VERSION);
	curl_easy_setopt(h, CURLOPT_ERRORBUFFER, r->curl_error);

	CURLcode cc = curl_easy_perform(h);
	r->curl_code = cc;
	if (!c.checked)
		curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &r->status);
	if (cc == CURLE_ABORTED_BY_CALLBACK)
		r->aborted = 1;
	if (cc == CURLE_OK)
		sse_finish(&c.sse);
	if (c.body.len)
		r->body = buf_steal(&c.body);

	curl_slist_free_all(hd);
	curl_easy_cleanup(h);
	/* Wipe the key from the header buffer before freeing it. */
	memset(key.s, 0, key.len);
	buf_free(&key);
	buf_free(&url);
	buf_free(&c.body);
	sse_free(&c.sse);

	return (cc == CURLE_OK && r->status == 200 && st->finished && !st->error_type[0]) ? 0 : -1;
}

void api_result_free(api_result *r)
{
	free(r->body);
	r->body = NULL;
}
