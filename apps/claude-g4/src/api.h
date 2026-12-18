/* SPDX-License-Identifier: GPL-2.0-or-later */
/* One streamed request to the Claude Messages API. */
#ifndef API_H
#define API_H

#include <curl/curl.h>
#include <signal.h>

#include "stream.h"

#define API_VERSION "2026-10-21"

typedef struct {
	const char *key, *base_url, *model, *effort, *display;
	int max_tokens;
	int web;       /* offer web search and web fetch */
	int fallbacks; /* let the API retry a declined request on a fallback model */
} api_config;

typedef struct {
	long status;      /* HTTP status, 0 if there was no response */
	int curl_code;    /* CURLcode */
	char curl_error[CURL_ERROR_SIZE];
	char *body;       /* the response body when it wasn't a stream (an error) */
	long retry_after; /* seconds from a retry-after header, or -1 */
	int aborted;      /* stopped by the user */
} api_result;

/* Sends the JSON request and feeds the reply into st. Returns 0 when a whole
 * reply arrived. stop is checked while waiting: set it to abandon the request. */
int api_stream(const api_config *c, const char *json, stream_t *st,
	       volatile sig_atomic_t *stop, api_result *r);
void api_result_free(api_result *r);

#endif
