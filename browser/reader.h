/* SPDX-License-Identifier: GPL-2.0-or-later */
/* reader.h: the browser's Reader. An article (or a recipe) taken out of a page's HTML as the
 * server sent it, so none of the page's scripts run, and shown as plain HTML. */
#pragma once
#include <glib.h>

typedef struct {
	char *title, *byline, *site, *date, *image;   /* image: the page's lead picture, if any */
	char *body;          /* the article, as clean HTML (only plain tags; no scripts or styles) */
	const char *method;  /* how it was found: "recipe", "article-body", "scored", "none" */
	int words;           /* in the body */
	gboolean partial;    /* the page hid part of its text (until its scripts run): not shown */
	double ms;           /* time taken */
} ReaderArticle;

/* Does this page look like an article (or a recipe)? A quick look over the HTML's bytes,
 * without parsing it: done for every page, to show the Reader button. */
gboolean reader_probably_article(const char *html, gsize len, const char *uri);

/* The article, from the page's HTML (URI resolves its links and pictures). NULL fields are
 * missing; body is NULL when nothing article-like was found. */
ReaderArticle *reader_extract(const char *html, gsize len, const char *uri);
void reader_article_free(ReaderArticle *a);

/* A whole page to show: G4 Linux's type and colours (DARK: the dark ones), a readable
 * measure, pictures fitted, and a Content-Security-Policy that allows no scripts. */
char *reader_page(const ReaderArticle *a, const char *uri, gboolean dark);
