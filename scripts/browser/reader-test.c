/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * reader-test: the browser's Reader (browser/reader.c) on saved pages, for its time and
 * what it finds.
 *
 *   reader-test [--repeat N] [--page OUT.html] [--dark] FILE.html URL
 *
 * Prints one line of JSON: whether the quick look calls it an article, the quick look's and
 * the extraction's times (the best of N), and what was found (method, words, title, byline,
 * site, date). --page writes the page the browser would show.
 *   cc -O2 -o reader-test scripts/browser/reader-test.c browser/reader.c \
 *      $(pkg-config --cflags --libs glib-2.0 libxml-2.0) -lm
 */
#include "../../browser/reader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void js(const char *k, const char *v, gboolean last)
{
	printf("\"%s\":", k);
	if (!v) {
		printf("null");
	} else {
		putchar('"');
		for (const char *p = v; *p; p++) {
			if (*p == '"' || *p == '\\')
				putchar('\\');
			putchar((unsigned char)*p < 0x20 ? ' ' : *p);
		}
		putchar('"');
	}
	printf(last ? "}\n" : ",");
}

int main(int argc, char **argv)
{
	int repeat = 1;
	const char *file = NULL, *uri = NULL, *page = NULL;
	gboolean dark = FALSE;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--repeat") && i + 1 < argc)
			repeat = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--page") && i + 1 < argc)
			page = argv[++i];
		else if (!strcmp(argv[i], "--dark"))
			dark = TRUE;
		else if (!file)
			file = argv[i];
		else
			uri = argv[i];
	}
	if (!file || !uri) {
		fprintf(stderr, "usage: reader-test [--repeat N] [--page OUT.html] [--dark] FILE.html URL\n");
		return 2;
	}
	gchar *html;
	gsize len;
	if (!g_file_get_contents(file, &html, &len, NULL))
		return 1;
	double scan = 1e9, extract = 1e9;
	gboolean article = FALSE;
	ReaderArticle *a = NULL;
	for (int r = 0; r < MAX(repeat, 1); r++) {
		gint64 t = g_get_monotonic_time();
		article = reader_probably_article(html, len, uri);
		scan = MIN(scan, (g_get_monotonic_time() - t) / 1000.0);
		reader_article_free(a);
		a = reader_extract(html, len, uri);
		extract = MIN(extract, a->ms);
	}
	printf("{\"bytes\":%zu,\"article\":%s,\"scan_ms\":%.2f,\"extract_ms\":%.1f,\"words\":%d,",
	       len, article ? "true" : "false", scan, extract, a->words);
	js("method", a->method, FALSE);
	js("title", a->title, FALSE);
	js("byline", a->byline, FALSE);
	js("site", a->site, FALSE);
	js("date", a->date, TRUE);
	if (page) {
		g_autofree char *p = reader_page(a, uri, dark);
		g_file_set_contents(page, p, -1, NULL);
	}
	reader_article_free(a);
	g_free(html);
	return 0;
}
