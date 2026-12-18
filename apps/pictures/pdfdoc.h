/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A PDF, read by MuPDF on a thread of its own (pdfdoc.c). The window (pdfwin.c) never
 * touches MuPDF: it asks for pages at a scale, and paints what comes back. Everything
 * the thread sends comes to the hooks in the main loop. Coordinates on a page are in
 * points from its top left, as the page is shown (turned, if the page is). */
#pragma once

#include <gtk/gtk.h>
#include "markup.h"

typedef struct Doc Doc;

enum { WANT_VIEW, WANT_THUMB, N_WANTS };

typedef struct {
	char *title;
	int page, depth;
} OutlineItem;

typedef struct {
	void (*opened)(gpointer data, int pages, double w, double h, const char *error, gboolean password);
	/* Page sizes, as they're found: n pairs of width and height from first. */
	void (*sizes)(gpointer data, int first, int n, const float *wh);
	void (*rendered)(gpointer data, int page, int kind, double scale, cairo_surface_t *s);
	void (*outline)(gpointer data, GPtrArray *items);
	/* Search: the hits on a page (quads: 8 floats each), or done with finished. */
	void (*found)(gpointer data, int id, int page, int nquads, const float *quads, int hits, gboolean finished);
	void (*selected)(gpointer data, int page, int nquads, const float *quads, char *text);
	/* A page looks different (an annotation, a turn, a crop): its pictures are old. */
	void (*changed)(gpointer data, int page, double w, double h);
	void (*saved)(gpointer data, gboolean ok, const char *error);
	void (*undone)(gpointer data, int left);        /* how many can still be undone */
} DocHooks;

Doc *doc_open(const char *path, const DocHooks *hooks, gpointer data);
void doc_close(Doc *d);
void doc_password(Doc *d, const char *password);
/* The pages wanted at a scale, most wanted first; replaces the last list of that kind. */
void doc_want(Doc *d, int kind, const int *pages, int n, double scale);
void doc_search(Doc *d, const char *needle, int from, int id);   /* NULL: stop */
void doc_select(Doc *d, int page, double ax, double ay, double bx, double by, gboolean copy);
void doc_annot(Doc *d, const MkShape *s);
void doc_highlight(Doc *d, int page, double ax, double ay, double bx, double by, const GdkRGBA *colour);
void doc_undo(Doc *d);
void doc_rotate(Doc *d, int page, int quarters);
void doc_crop(Doc *d, int page, double x0, double y0, double x1, double y1);
void doc_save(Doc *d, const char *path);         /* NULL: into the file itself */
/* For printing, in the main loop: the page drawn at scale, waiting for it. */
cairo_surface_t *doc_render_now(Doc *d, int page, double scale);
