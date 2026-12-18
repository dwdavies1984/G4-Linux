/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A family or face drawn: Sample (each style's name, then the alphabet and numbers in it,
 * as Font Book shows them; a font of symbols, or of another script, its own characters)
 * and Repertoire (every character it has, in a grid, only the rows in sight drawn). */
#include "fontbook.h"
#include <string.h>

static void colours(GtkWidget *w, GdkRGBA *fg, GdkRGBA *quiet)
{
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	gtk_style_context_get_color(sc, gtk_widget_get_state_flags(w), fg);
	if (!gtk_style_context_lookup_color(sc, "g4_text_secondary", quiet)) {
		*quiet = *fg;
		quiet->alpha = .55;
	}
}

static gboolean has(Face *f, gunichar c)
{
	FcCharSet *cs = NULL;
	return FcPatternGetCharSet(f->pat, FC_CHARSET, 0, &cs) == FcResultMatch && FcCharSetHasChar(cs, c);
}

/* What to show a face with: the alphabet if it has one, else its first characters. */
static char *sample_text(Face *f)
{
	if (has(f, 'A') && has(f, 'z'))
		return g_strdup("ABCDEFGHIJKLM\nNOPQRSTUVWXYZ\nabcdefghijklm\nnopqrstuvwxyz\n1234567890");
	GArray *cs = face_chars(f);
	GString *s = g_string_new(NULL);
	for (guint i = 0; i < cs->len && i < 72; i++) {
		if (i && i % 12 == 0)
			g_string_append_c(s, '\n');
		g_string_append_unichar(s, g_array_index(cs, gunichar, i));
	}
	g_array_unref(cs);
	return g_string_free(s, FALSE);
}

/* ---- Sample ---- */

typedef struct {
	Family *family;
	Face *face;        /* or NULL: all the family's */
	int size, width, height;
} Sample;

/* How tall a face's sample will be, from its size and lines alone (no font loaded):
 * generous, so a face drawn is never taller than its place. */
static int estimate(GtkWidget *w, const char *text, int size, int width)
{
	/* set in the interface's own font (loaded already), wide enough for most faces */
	PangoLayout *l = gtk_widget_create_pango_layout(w, text);
	PangoFontDescription *d = pango_font_description_from_string("Inter");
	pango_font_description_set_absolute_size(d, size * 1.12 * PANGO_SCALE);
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	pango_layout_set_width(l, (width - 40) * PANGO_SCALE);
	pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
	int h;
	pango_layout_get_pixel_size(l, NULL, &h);
	g_object_unref(l);
	return h + size / 3;
}

/* Lays out the faces, each in its place, and (given cr) draws those in the part being
 * drawn: only the faces in sight are loaded, so a family of twenty styles opens as fast
 * as one. Returns the height they take. */
static int sample_walk(GtkWidget *w, Sample *s, cairo_t *cr, int width)
{
	if (!s->family)
		return 0;
	GdkRGBA fg, quiet;
	colours(w, &fg, &quiet);
	double top = 0, bottom = G_MAXINT;
	if (cr) {
		double x1, x2;
		cairo_clip_extents(cr, &x1, &top, &x2, &bottom);
	}
	PangoContext *ctx = gtk_widget_get_pango_context(w);
	PangoLayout *name = pango_layout_new(ctx);
	PangoFontDescription *nd = pango_font_description_from_string("Inter 14px");
	pango_layout_set_font_description(name, nd);
	pango_font_description_free(nd);
	pango_layout_set_alignment(name, PANGO_ALIGN_CENTER);
	pango_layout_set_width(name, (width - 40) * PANGO_SCALE);
	pango_layout_set_ellipsize(name, PANGO_ELLIPSIZE_END);
	int y = 24;
	for (guint i = 0; i < s->family->faces->len; i++) {
		Face *f = s->family->faces->pdata[i];
		if (s->face && f != s->face)
			continue;
		char *t = f->disabled ? NULL : sample_text(f);
		int h = 26 + (t ? estimate(w, t, s->size, width) : 0);
		if (cr && y + h >= top && y <= bottom) {
			if (f->disabled) {
				char *n = g_strdup_printf("%s \xe2\x80\x94 turned off", f->fullname);
				pango_layout_set_text(name, n, -1);
				g_free(n);
			} else
				pango_layout_set_text(name, f->fullname, -1);
			gdk_cairo_set_source_rgba(cr, &quiet);
			cairo_move_to(cr, 20, y);
			pango_cairo_show_layout(cr, name);
			if (t) {
				PangoLayout *l = pango_layout_new(ctx);
				PangoFontDescription *d = pango_font_description_copy(f->desc);
				pango_font_description_set_absolute_size(d, s->size * PANGO_SCALE);
				pango_layout_set_font_description(l, d);
				pango_font_description_free(d);
				pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
				pango_layout_set_width(l, (width - 40) * PANGO_SCALE);
				pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
				pango_layout_set_text(l, t, -1);
				gdk_cairo_set_source_rgba(cr, &fg);
				cairo_move_to(cr, 20, y + 26);
				pango_cairo_show_layout(cr, l);
				g_object_unref(l);
			}
		}
		g_free(t);
		y += h + 30;
	}
	g_object_unref(name);
	return y;
}

static void sample_measure(GtkWidget *w, Sample *s)
{
	int width = gtk_widget_get_allocated_width(w);
	if (width <= 1)
		return;
	int h = sample_walk(w, s, NULL, width);
	s->width = width;
	if (h != s->height) {
		s->height = h;
		gtk_widget_set_size_request(w, -1, h);
	}
}

static gboolean sample_draw(GtkWidget *w, cairo_t *cr, Sample *s)
{
	int width = gtk_widget_get_allocated_width(w);
	sample_walk(w, s, cr, width);
	static gboolean told;
	if (s->family && !told && g_getenv("G4_FONTBOOK_TIMING")) {
		told = TRUE;
		g_printerr("first sample drawn: %.0f ms\n", (g_get_monotonic_time() - started) / 1000.0);
	}
	return FALSE;
}

static void sample_alloc(GtkWidget *w, GdkRectangle *a, Sample *s)
{
	if (a->width != s->width)
		sample_measure(w, s);
}

GtkWidget *sample_new(void)
{
	GtkWidget *w = gtk_drawing_area_new();
	Sample *s = g_new0(Sample, 1);
	s->size = 36;
	g_object_set_data_full(G_OBJECT(w), "sample", s, g_free);
	g_signal_connect(w, "draw", G_CALLBACK(sample_draw), s);
	g_signal_connect(w, "size-allocate", G_CALLBACK(sample_alloc), s);
	return w;
}

void sample_set(GtkWidget *w, Family *f, Face *face, int size)
{
	Sample *s = g_object_get_data(G_OBJECT(w), "sample");
	s->family = f;
	s->face = face;
	s->size = size;
	sample_measure(w, s);
	gtk_widget_queue_draw(w);
}

/* ---- Repertoire ---- */

typedef struct {
	Face *face;
	GArray *chars;     /* gunichar */
	int size, cell, cols, width;
} Rep;

static void rep_measure(GtkWidget *w, Rep *r)
{
	int width = gtk_widget_get_allocated_width(w);
	r->cell = MAX(r->size * 3 / 2, 30);
	r->cols = MAX((width - 20) / r->cell, 1);
	r->width = width;
	int rows = r->chars ? ((int)r->chars->len + r->cols - 1) / r->cols : 0;
	gtk_widget_set_size_request(w, -1, rows * r->cell + 20);
}

static gboolean rep_draw(GtkWidget *w, cairo_t *cr, Rep *r)
{
	if (!r->face || !r->chars)
		return FALSE;
	GdkRGBA fg, quiet;
	colours(w, &fg, &quiet);
	double x1, y1, x2, y2;
	cairo_clip_extents(cr, &x1, &y1, &x2, &y2);
	int left = (gtk_widget_get_allocated_width(w) - r->cols * r->cell) / 2, top = 10;
	int first = MAX(0, ((int)y1 - top) / r->cell), last = ((int)y2 - top) / r->cell + 1;
	PangoLayout *l = gtk_widget_create_pango_layout(w, NULL);
	PangoFontDescription *d = pango_font_description_copy(r->face->desc);
	pango_font_description_set_absolute_size(d, r->size * PANGO_SCALE);
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	/* the grid's lines */
	GdkRGBA line = quiet;
	line.alpha *= .35;
	gdk_cairo_set_source_rgba(cr, &line);
	cairo_set_line_width(cr, 1);
	int rows = ((int)r->chars->len + r->cols - 1) / r->cols;
	for (int row = first; row <= MIN(last, rows); row++) {
		cairo_move_to(cr, left, top + row * r->cell + .5);
		cairo_line_to(cr, left + r->cols * r->cell, top + row * r->cell + .5);
	}
	for (int c = 0; c <= r->cols; c++) {
		cairo_move_to(cr, left + c * r->cell + .5, top + first * r->cell);
		cairo_line_to(cr, left + c * r->cell + .5, top + MIN(last, rows) * r->cell);
	}
	cairo_stroke(cr);
	gdk_cairo_set_source_rgba(cr, &fg);
	for (int row = first; row < MIN(last, rows); row++)
		for (int c = 0; c < r->cols; c++) {
			guint i = (guint)(row * r->cols + c);
			if (i >= r->chars->len)
				break;
			char buf[8] = {0};
			g_unichar_to_utf8(g_array_index(r->chars, gunichar, i), buf);
			pango_layout_set_text(l, buf, -1);
			PangoRectangle ink, log;
			pango_layout_get_pixel_extents(l, &ink, &log);
			cairo_move_to(cr, left + c * r->cell + (r->cell - log.width) / 2.0, top + row * r->cell + (r->cell - log.height) / 2.0);
			pango_cairo_show_layout(cr, l);
		}
	g_object_unref(l);
	return FALSE;
}

static gboolean rep_tip(GtkWidget *w, int x, int y, gboolean kb, GtkTooltip *tip, Rep *r)
{
	(void)kb;
	if (!r->chars)
		return FALSE;
	int left = (gtk_widget_get_allocated_width(w) - r->cols * r->cell) / 2;
	int c = (x - left) / r->cell, row = (y - 10) / r->cell;
	if (x < left || c >= r->cols || y < 10)
		return FALSE;
	guint i = (guint)(row * r->cols + c);
	if (i >= r->chars->len)
		return FALSE;
	gunichar ch = g_array_index(r->chars, gunichar, i);
	char buf[8] = {0}, *t;
	g_unichar_to_utf8(ch, buf);
	t = g_strdup_printf("%s   U+%04X", buf, ch);
	gtk_tooltip_set_text(tip, t);
	g_free(t);
	return TRUE;
}

static void rep_alloc(GtkWidget *w, GdkRectangle *a, Rep *r)
{
	if (a->width != r->width)
		rep_measure(w, r);
}

static void rep_free(Rep *r)
{
	if (r->chars)
		g_array_unref(r->chars);
	g_free(r);
}

GtkWidget *repertoire_new(void)
{
	GtkWidget *w = gtk_drawing_area_new();
	Rep *r = g_new0(Rep, 1);
	r->size = 24;
	g_object_set_data_full(G_OBJECT(w), "rep", r, (GDestroyNotify)rep_free);
	g_signal_connect(w, "draw", G_CALLBACK(rep_draw), r);
	g_signal_connect(w, "size-allocate", G_CALLBACK(rep_alloc), r);
	g_signal_connect(w, "query-tooltip", G_CALLBACK(rep_tip), r);
	gtk_widget_set_has_tooltip(w, TRUE);
	return w;
}

void repertoire_set(GtkWidget *w, Face *face, int size)
{
	Rep *r = g_object_get_data(G_OBJECT(w), "rep");
	if (face != r->face) {
		if (r->chars)
			g_array_unref(r->chars);
		r->chars = face && !face->disabled ? face_chars(face) : NULL;
		r->face = face;
	}
	r->size = MIN(size, 96);
	rep_measure(w, r);
	gtk_widget_queue_draw(w);
}
