/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A PDF on a thread of its own. MuPDF's document can't be used from two threads at
 * once, so one thread does everything with it: it opens the file, finds each page's
 * size, draws the pages the window wants (the ones on show first, then the
 * thumbnails), searches, picks out text, and makes and saves annotations. The window
 * says what it wants; the newest list replaces the last, so pages scrolled past are
 * never drawn. Results go back to the main loop. A G4 has one processor, so one thread
 * is right: the window stays smooth because it never waits for MuPDF. */
#include "pdfdoc.h"

#include <glib/gstdio.h>
#include <math.h>
#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
#include <string.h>

#define STORE (40 << 20)        /* MuPDF's cache of fonts and pictures: kept small for a G4 */
#define PAGES_KEPT 24           /* pages kept loaded (besides those annotated here) */
#define SIZES_AT_ONCE 12

typedef enum { K_SELECT, K_ANNOT, K_HIGHLIGHT, K_UNDO, K_ROTATE, K_CROP, K_SAVE, K_PRINT, K_PASSWORD } TaskKind;

typedef struct {
	TaskKind kind;
	int page, quarters;
	double ax, ay, bx, by;
	gboolean copy;
	MkShape *shape;
	GdkRGBA colour;
	char *text;
	double scale;
} Task;

typedef struct {
	int page;
	double scale;
} Want;

typedef enum { U_ANNOT, U_ROTATE, U_CROP } UndoKind;

typedef struct {
	UndoKind kind;
	int page;
	pdf_annot *annot;
	int rotate;
	fz_rect box;
	gboolean had_box;
} Undo;

struct Doc {
	gint refs;
	GThread *thread;
	GMutex lock;
	GCond cond;
	gboolean stop, closed;
	char *path;
	DocHooks hooks;
	gpointer data;
	GArray *want[N_WANTS];
	GQueue tasks;
	char *needle;           /* the search wanted (under lock) */
	int search_id, search_from;
	/* Printing: the main loop waits on these. */
	GMutex plock;
	GCond pcond;
	cairo_surface_t *printed;
	gboolean print_done;

	/* The thread's own. */
	fz_context *ctx;
	fz_document *doc;
	pdf_document *pdf;
	int npages, sized;
	fz_page **pages;
	gint64 *used;           /* when each page was last used, for dropping the oldest */
	gboolean *pinned;       /* annotated here: kept loaded, so undo can find its annotations */
	fz_stext_page *stext;
	int stext_page;
	GArray *undo;           /* Undo */
	char *searching;
	int sid, spage, sdone;
	gint64 clock;
	gboolean outlined, rendered_one;
};

static Doc *doc_ref(Doc *d)
{
	g_atomic_int_inc(&d->refs);
	return d;
}

static void doc_unref(Doc *d)
{
	if (!g_atomic_int_dec_and_test(&d->refs))
		return;
	for (int k = 0; k < N_WANTS; k++)
		g_array_free(d->want[k], TRUE);
	g_mutex_clear(&d->lock);
	g_cond_clear(&d->cond);
	g_mutex_clear(&d->plock);
	g_cond_clear(&d->pcond);
	g_free(d->needle);
	g_free(d->path);
	g_free(d);
}

/* ---- Back to the main loop ---- */

typedef enum { P_OPENED, P_SIZES, P_RENDERED, P_OUTLINE, P_FOUND, P_SELECTED, P_CHANGED, P_SAVED, P_UNDONE } PostKind;

typedef struct {
	Doc *d;
	PostKind kind;
	int a, b, c, n;
	double x, y;
	float *f;
	char *text;
	cairo_surface_t *s;
	GPtrArray *items;
	gboolean flag;
} Post;

static gboolean deliver(gpointer data)
{
	Post *p = data;
	Doc *d = p->d;
	const DocHooks *h = &d->hooks;
	if (!d->closed) {
		switch (p->kind) {
		case P_OPENED: h->opened(d->data, p->a, p->x, p->y, p->text, p->flag); break;
		case P_SIZES: h->sizes(d->data, p->a, p->n, p->f); break;
		case P_RENDERED: h->rendered(d->data, p->a, p->b, p->x, p->s); break;
		case P_OUTLINE: h->outline(d->data, p->items); break;
		case P_FOUND: h->found(d->data, p->a, p->b, p->n, p->f, p->c, p->flag); break;
		case P_SELECTED: h->selected(d->data, p->a, p->n, p->f, p->text); p->text = NULL; break;
		case P_CHANGED: h->changed(d->data, p->a, p->x, p->y); break;
		case P_SAVED: h->saved(d->data, p->flag, p->text); break;
		case P_UNDONE: h->undone(d->data, p->a); break;
		}
	}
	g_free(p->f);
	g_free(p->text);
	if (p->s)
		cairo_surface_destroy(p->s);
	if (p->items)
		g_ptr_array_unref(p->items);
	doc_unref(d);
	g_free(p);
	return G_SOURCE_REMOVE;
}

static Post *post_new(Doc *d, PostKind kind)
{
	Post *p = g_new0(Post, 1);
	p->d = doc_ref(d);
	p->kind = kind;
	return p;
}

static void post(Post *p)
{
	g_idle_add_full(G_PRIORITY_DEFAULT, deliver, p, NULL);
}

/* ---- Pages ---- */

static void drop_oldest(Doc *d)
{
	int loaded = 0, oldest = -1;
	for (int i = 0; i < d->npages; i++) {
		if (!d->pages[i] || d->pinned[i])
			continue;
		loaded++;
		if (oldest < 0 || d->used[i] < d->used[oldest])
			oldest = i;
	}
	if (loaded > PAGES_KEPT && oldest >= 0) {
		if (d->stext && d->stext_page == oldest) {
			fz_drop_stext_page(d->ctx, d->stext);
			d->stext = NULL;
		}
		fz_drop_page(d->ctx, d->pages[oldest]);
		d->pages[oldest] = NULL;
	}
}

/* A page, loaded (or NULL, if it can't be). */
static fz_page *page_of(Doc *d, int i)
{
	if (i < 0 || i >= d->npages)
		return NULL;
	d->used[i] = ++d->clock;
	if (d->pages[i])
		return d->pages[i];
	fz_try(d->ctx)
		d->pages[i] = fz_load_page(d->ctx, d->doc, i);
	fz_catch(d->ctx)
		d->pages[i] = NULL;
	drop_oldest(d);
	return d->pages[i];
}

static fz_rect bounds_of(Doc *d, int i)
{
	fz_page *p = page_of(d, i);
	fz_rect r = fz_empty_rect;
	fz_var(r);
	if (p) {
		fz_try(d->ctx)
			r = fz_bound_page(d->ctx, p);
		fz_catch(d->ctx)
			r = fz_empty_rect;
	}
	if (fz_is_empty_rect(r))
		r = fz_make_rect(0, 0, 612, 792);
	return r;
}

/* The page drawn at scale, as a cairo picture (white behind it). */
static cairo_surface_t *render(Doc *d, int i, double scale)
{
	fz_context *ctx = d->ctx;
	fz_page *p = page_of(d, i);
	if (!p)
		return NULL;
	fz_rect r = bounds_of(d, i);
	fz_matrix m = fz_scale((float)scale, (float)scale);
	fz_irect bb = fz_round_rect(fz_transform_rect(r, m));
	int w = bb.x1 - bb.x0, h = bb.y1 - bb.y0;
	if (w <= 0 || h <= 0 || (gint64)w * h > 40000000)
		return NULL;
	cairo_surface_t *s = NULL;
	fz_pixmap *pix = NULL;
	fz_device *dev = NULL;
	fz_var(pix);
	fz_var(dev);
	fz_try(ctx) {
		pix = fz_new_pixmap_with_bbox(ctx, fz_device_bgr(ctx), bb, NULL, 1);
		fz_clear_pixmap_with_value(ctx, pix, 0xff);
		dev = fz_new_draw_device(ctx, fz_identity, pix);
		fz_run_page(ctx, p, dev, m, NULL);
		fz_close_device(ctx, dev);
	}
	fz_always(ctx)
		fz_drop_device(ctx, dev);
	fz_catch(ctx) {
		fz_drop_pixmap(ctx, pix);
		return NULL;
	}
	s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	unsigned char *dst = cairo_image_surface_get_data(s);
	int dstride = cairo_image_surface_get_stride(s);
	/* MuPDF's bytes are blue, green, red, alpha: cairo's on a little-endian machine.
	 * On the G4 (big-endian) cairo's pixel is a word, alpha red green blue. */
	for (int y = 0; y < h; y++) {
		const unsigned char *src = pix->samples + y * pix->stride;
#if G_BYTE_ORDER == G_LITTLE_ENDIAN
		memcpy(dst + y * dstride, src, (size_t)w * 4);
#else
		guint32 *out = (guint32 *)(dst + y * dstride);
		for (int x = 0; x < w; x++, src += 4)
			out[x] = 0xff000000u | (guint32)src[2] << 16 | (guint32)src[1] << 8 | src[0];
#endif
	}
	cairo_surface_mark_dirty(s);
	fz_drop_pixmap(ctx, pix);
	return s;
}

/* ---- Opening ---- */

static void flatten_outline(Doc *d, fz_outline *o, int depth, GPtrArray *out)
{
	fz_var(o);
	for (; o; o = o->next) {
		OutlineItem *it = g_new0(OutlineItem, 1);
		it->title = g_strdup(o->title ? o->title : "");
		it->depth = depth;
		it->page = -1;
		fz_try(d->ctx)
			it->page = fz_page_number_from_location(d->ctx, d->doc, o->page);
		fz_catch(d->ctx)
			it->page = -1;
		g_ptr_array_add(out, it);
		if (o->down && depth < 6)
			flatten_outline(d, o->down, depth + 1, out);
	}
}

static void outline_item_free(OutlineItem *it)
{
	g_free(it->title);
	g_free(it);
}

static void after_open(Doc *d)
{
	fz_context *ctx = d->ctx;
	fz_try(ctx)
		d->npages = fz_count_pages(ctx, d->doc);
	fz_catch(ctx)
		d->npages = 0;
	d->pages = g_new0(fz_page *, MAX(d->npages, 1));
	d->used = g_new0(gint64, MAX(d->npages, 1));
	d->pinned = g_new0(gboolean, MAX(d->npages, 1));
	fz_rect r = d->npages ? bounds_of(d, 0) : fz_make_rect(0, 0, 612, 792);
	Post *p = post_new(d, P_OPENED);
	p->a = d->npages;
	p->x = r.x1 - r.x0;
	p->y = r.y1 - r.y0;
	if (!d->npages)
		p->text = g_strdup("It has no pages.");
	post(p);
	d->sized = d->npages ? 1 : 0;
}

/* The table of contents, once (after the first page is drawn: that comes first). */
static void load_outline(Doc *d)
{
	fz_context *ctx = d->ctx;
	d->outlined = TRUE;
	fz_outline *o = NULL;
	fz_var(o);
	fz_try(ctx)
		o = fz_load_outline(ctx, d->doc);
	fz_catch(ctx)
		o = NULL;
	GPtrArray *items = g_ptr_array_new_with_free_func((GDestroyNotify)outline_item_free);
	flatten_outline(d, o, 0, items);
	fz_drop_outline(ctx, o);
	Post *p = post_new(d, P_OUTLINE);
	p->items = items;
	post(p);
}

static gboolean open_doc(Doc *d)
{
	fz_context *ctx = d->ctx;
	const char *error = NULL;
	fz_var(error);
	fz_try(ctx) {
		d->doc = fz_open_document(ctx, d->path);
		d->pdf = pdf_document_from_fz_document(ctx, d->doc);
	}
	fz_catch(ctx)
		error = fz_caught_message(ctx);
	if (!d->doc) {
		Post *p = post_new(d, P_OPENED);
		p->text = g_strdup(error ? error : "It couldn't be read.");
		post(p);
		return FALSE;
	}
	if (fz_needs_password(ctx, d->doc)) {
		Post *p = post_new(d, P_OPENED);
		p->flag = TRUE;
		post(p);
		return TRUE;
	}
	after_open(d);
	return TRUE;
}

/* ---- Search, text, annotations ---- */

/* Where a file is written before it takes the place of dest: beside it, hidden (".name.what"),
 * so a folder shown in Files doesn't flash a half-made file. */
static char *hidden_beside(const char *dest, const char *what)
{
	g_autofree char *dir = g_path_get_dirname(dest), *base = g_path_get_basename(dest);
	g_autofree char *name = g_strdup_printf(".%s.%s", base, what);
	return g_build_filename(dir, name, NULL);
}


static void search_step(Doc *d)
{
	fz_context *ctx = d->ctx;
	int i = (d->search_from + d->sdone) % d->npages;
	fz_page *p = page_of(d, i);
	enum { MAXQ = 512 };
	fz_quad *q = g_new(fz_quad, MAXQ);
	int *mark = g_new(int, MAXQ);
	int n = 0;
	fz_var(n);
	if (p) {
		fz_try(ctx)
			n = fz_search_page(ctx, p, d->searching, mark, q, MAXQ);
		fz_catch(ctx)
			n = 0;
	}
	d->sdone++;
	gboolean finished = d->sdone >= d->npages;
	if (n > 0 || finished) {
		fz_rect r = bounds_of(d, i);
		Post *po = post_new(d, P_FOUND);
		po->a = d->sid;
		po->b = i;
		po->n = n;
		po->f = g_new(float, MAX(n, 1) * 8);
		int hits = 0;
		for (int k = 0; k < n; k++) {
			hits += mark[k] != 0;
			fz_quad x = q[k];
			float *f = po->f + k * 8;
			f[0] = x.ul.x - r.x0; f[1] = x.ul.y - r.y0; f[2] = x.ur.x - r.x0; f[3] = x.ur.y - r.y0;
			f[4] = x.ll.x - r.x0; f[5] = x.ll.y - r.y0; f[6] = x.lr.x - r.x0; f[7] = x.lr.y - r.y0;
		}
		po->c = hits;
		po->flag = finished;
		post(po);
	}
	g_free(q);
	g_free(mark);
	if (finished) {
		g_free(d->searching);
		d->searching = NULL;
	}
}

static fz_stext_page *stext_of(Doc *d, int i)
{
	if (d->stext && d->stext_page == i)
		return d->stext;
	if (d->stext)
		fz_drop_stext_page(d->ctx, d->stext);
	d->stext = NULL;
	fz_page *p = page_of(d, i);
	if (!p)
		return NULL;
	fz_try(d->ctx)
		d->stext = fz_new_stext_page_from_page(d->ctx, p, NULL);
	fz_catch(d->ctx)
		d->stext = NULL;
	d->stext_page = i;
	return d->stext;
}

static void do_select(Doc *d, Task *t)
{
	fz_context *ctx = d->ctx;
	fz_stext_page *st = stext_of(d, t->page);
	fz_rect r = bounds_of(d, t->page);
	fz_point a = fz_make_point((float)(t->ax + r.x0), (float)(t->ay + r.y0));
	fz_point b = fz_make_point((float)(t->bx + r.x0), (float)(t->by + r.y0));
	enum { MAXQ = 1024 };
	fz_quad *q = g_new(fz_quad, MAXQ);
	int n = 0;
	char *text = NULL;
	fz_var(n);
	fz_var(text);
	if (st) {
		fz_try(ctx) {
			n = fz_highlight_selection(ctx, st, a, b, q, MAXQ);
			if (t->copy) {
				char *s = fz_copy_selection(ctx, st, a, b, 0);
				text = g_strdup(s);
				fz_free(ctx, s);
			}
		}
		fz_catch(ctx)
			n = 0;
	}
	Post *p = post_new(d, P_SELECTED);
	p->a = t->page;
	p->n = n;
	p->f = g_new(float, MAX(n, 1) * 8);
	for (int k = 0; k < n; k++) {
		float *f = p->f + k * 8;
		f[0] = q[k].ul.x - r.x0; f[1] = q[k].ul.y - r.y0; f[2] = q[k].ur.x - r.x0; f[3] = q[k].ur.y - r.y0;
		f[4] = q[k].ll.x - r.x0; f[5] = q[k].ll.y - r.y0; f[6] = q[k].lr.x - r.x0; f[7] = q[k].lr.y - r.y0;
	}
	p->text = text;
	post(p);
	g_free(q);
}

static void changed(Doc *d, int page)
{
	fz_rect r = bounds_of(d, page);
	Post *p = post_new(d, P_CHANGED);
	p->a = page;
	p->x = r.x1 - r.x0;
	p->y = r.y1 - r.y0;
	post(p);
}

static void undo_count(Doc *d)
{
	Post *p = post_new(d, P_UNDONE);
	p->a = (int)d->undo->len;
	post(p);
}

static void push_annot(Doc *d, int page, pdf_annot *a)
{
	Undo u = {U_ANNOT, page, pdf_keep_annot(d->ctx, a), 0, fz_empty_rect, FALSE};
	g_array_append_val(d->undo, u);
	d->pinned[page] = TRUE;
	undo_count(d);
}

static void do_annot(Doc *d, Task *t)
{
	fz_context *ctx = d->ctx;
	MkShape *s = t->shape;
	fz_page *fp = page_of(d, s->page);
	if (!d->pdf || !fp)
		return;
	pdf_page *pp = pdf_page_from_fz_page(ctx, fp);
	fz_rect r = bounds_of(d, s->page);
	float col[3] = {(float)s->colour.red, (float)s->colour.green, (float)s->colour.blue};
	float ox = r.x0, oy = r.y0;
	pdf_annot *a = NULL;
	fz_var(a);
	fz_try(ctx) {
		switch (s->kind) {
		case T_PEN: case T_SIGN: case T_HIGHLIGHT:
			a = pdf_create_annot(ctx, pp, PDF_ANNOT_INK);
			pdf_set_annot_border_width(ctx, a, (float)s->width);
			if (s->kind == T_HIGHLIGHT)
				pdf_set_annot_opacity(ctx, a, 0.4f);
			{
				gboolean open = FALSE;
				for (guint k = 0; k < s->pts->len; k++) {
					MkPt pt = g_array_index(s->pts, MkPt, k);
					if (isnan(pt.x)) {
						open = FALSE;
						continue;
					}
					if (!open) {
						pdf_add_annot_ink_list_stroke(ctx, a);
						open = TRUE;
					}
					pdf_add_annot_ink_list_stroke_vertex(ctx, a, fz_make_point((float)pt.x + ox, (float)pt.y + oy));
				}
			}
			break;
		case T_RECT: case T_OVAL: {
			a = pdf_create_annot(ctx, pp, s->kind == T_RECT ? PDF_ANNOT_SQUARE : PDF_ANNOT_CIRCLE);
			pdf_set_annot_border_width(ctx, a, (float)s->width);
			fz_rect b = fz_make_rect((float)MIN(s->x0, s->x1) + ox, (float)MIN(s->y0, s->y1) + oy,
						 (float)MAX(s->x0, s->x1) + ox, (float)MAX(s->y0, s->y1) + oy);
			pdf_set_annot_rect(ctx, a, b);
			break;
		}
		case T_LINE: case T_ARROW:
			a = pdf_create_annot(ctx, pp, PDF_ANNOT_LINE);
			pdf_set_annot_border_width(ctx, a, (float)s->width);
			pdf_set_annot_line(ctx, a, fz_make_point((float)s->x0 + ox, (float)s->y0 + oy),
					   fz_make_point((float)s->x1 + ox, (float)s->y1 + oy));
			if (s->kind == T_ARROW)
				pdf_set_annot_line_ending_styles(ctx, a, PDF_ANNOT_LE_NONE, PDF_ANNOT_LE_OPEN_ARROW);
			break;
		case T_TEXT: {
			a = pdf_create_annot(ctx, pp, PDF_ANNOT_FREE_TEXT);
			int lines = 1, longest = 0, cur = 0;
			for (const char *c = s->text; c && *c; c = g_utf8_next_char(c)) {
				if (*c == '\n') {
					lines++;
					cur = 0;
				} else if (++cur > longest) {
					longest = cur;
				}
			}
			float w = (float)(s->width * 0.6 * MAX(longest, 1) + s->width), h = (float)(s->width * 1.25 * lines + s->width * .4);
			pdf_set_annot_rect(ctx, a, fz_make_rect((float)s->x0 + ox, (float)s->y0 + oy,
								(float)s->x0 + ox + w, (float)s->y0 + oy + h));
			pdf_set_annot_contents(ctx, a, s->text ? s->text : "");
			pdf_set_annot_default_appearance(ctx, a, "Helv", (float)s->width, 3, col);
			pdf_set_annot_border_width(ctx, a, 0);
			break;
		}
		default:
			break;
		}
		if (a) {
			if (s->kind != T_TEXT)
				pdf_set_annot_color(ctx, a, 3, col);
			pdf_update_annot(ctx, a);
		}
	}
	fz_catch(ctx) {
		g_printerr("g4-pictures: the annotation couldn't be made: %s\n", fz_caught_message(ctx));
	}
	if (a) {
		push_annot(d, s->page, a);
		pdf_drop_annot(ctx, a);
	}
	changed(d, s->page);
}

/* The highlighter over text: a highlight annotation on the lines it covers. */
static void do_highlight(Doc *d, Task *t)
{
	fz_context *ctx = d->ctx;
	fz_stext_page *st = stext_of(d, t->page);
	fz_page *fp = page_of(d, t->page);
	if (!st || !fp || !d->pdf)
		return;
	fz_rect r = bounds_of(d, t->page);
	fz_point a = fz_make_point((float)(t->ax + r.x0), (float)(t->ay + r.y0));
	fz_point b = fz_make_point((float)(t->bx + r.x0), (float)(t->by + r.y0));
	enum { MAXQ = 1024 };
	fz_quad *q = g_new(fz_quad, MAXQ);
	int n = 0;
	pdf_annot *an = NULL;
	fz_var(an);
	fz_var(n);
	fz_try(ctx) {
		n = fz_highlight_selection(ctx, st, a, b, q, MAXQ);
		if (n > 0) {
			an = pdf_create_annot(ctx, pdf_page_from_fz_page(ctx, fp), PDF_ANNOT_HIGHLIGHT);
			float col[3] = {(float)t->colour.red, (float)t->colour.green, (float)t->colour.blue};
			pdf_set_annot_color(ctx, an, 3, col);
			pdf_set_annot_quad_points(ctx, an, n, q);
			pdf_update_annot(ctx, an);
		}
	}
	fz_catch(ctx)
		g_printerr("g4-pictures: the highlight couldn't be made: %s\n", fz_caught_message(ctx));
	if (an) {
		push_annot(d, t->page, an);
		pdf_drop_annot(ctx, an);
	}
	g_free(q);
	changed(d, t->page);
}

static pdf_obj *page_obj(Doc *d, int page)
{
	fz_page *fp = page_of(d, page);
	return fp && d->pdf ? pdf_page_from_fz_page(d->ctx, fp)->obj : NULL;
}

static void do_rotate(Doc *d, Task *t)
{
	fz_context *ctx = d->ctx;
	pdf_obj *o = page_obj(d, t->page);
	if (!o)
		return;
	fz_try(ctx) {
		int old = pdf_dict_get_inheritable_int(ctx, o, PDF_NAME(Rotate));
		pdf_dict_put_int(ctx, o, PDF_NAME(Rotate), ((old + t->quarters * 90) % 360 + 360) % 360);
		Undo u = {U_ROTATE, t->page, NULL, old, fz_empty_rect, FALSE};
		g_array_append_val(d->undo, u);
	}
	fz_catch(ctx)
		return;
	if (d->stext && d->stext_page == t->page) {
		fz_drop_stext_page(ctx, d->stext);
		d->stext = NULL;
	}
	undo_count(d);
	changed(d, t->page);
}

static void do_crop(Doc *d, Task *t)
{
	fz_context *ctx = d->ctx;
	fz_page *fp = page_of(d, t->page);
	if (!fp || !d->pdf)
		return;
	pdf_page *pp = pdf_page_from_fz_page(ctx, fp);
	fz_rect r = bounds_of(d, t->page);
	fz_try(ctx) {
		pdf_obj *old = pdf_dict_get(ctx, pp->obj, PDF_NAME(CropBox));
		Undo u = {U_CROP, t->page, NULL, 0, old ? pdf_to_rect(ctx, old) : fz_empty_rect, old != NULL};
		g_array_append_val(d->undo, u);
		/* The box chosen, in the page's own space (pdf_set_page_box turns it back). */
		pdf_set_page_box(ctx, pp, FZ_CROP_BOX, fz_make_rect((float)t->ax + r.x0, (float)t->ay + r.y0,
								      (float)t->bx + r.x0, (float)t->by + r.y0));
	}
	fz_catch(ctx)
		g_printerr("g4-pictures: the page couldn't be cropped: %s\n", fz_caught_message(ctx));
	if (d->stext && d->stext_page == t->page) {
		fz_drop_stext_page(ctx, d->stext);
		d->stext = NULL;
	}
	undo_count(d);
	changed(d, t->page);
}

static void do_undo(Doc *d)
{
	fz_context *ctx = d->ctx;
	if (!d->undo->len)
		return;
	Undo u = g_array_index(d->undo, Undo, d->undo->len - 1);
	g_array_set_size(d->undo, d->undo->len - 1);
	fz_try(ctx) {
		if (u.kind == U_ANNOT) {
			fz_page *fp = page_of(d, u.page);
			if (fp)
				pdf_delete_annot(ctx, pdf_page_from_fz_page(ctx, fp), u.annot);
			pdf_drop_annot(ctx, u.annot);
		} else if (u.kind == U_ROTATE) {
			pdf_obj *o = page_obj(d, u.page);
			if (o)
				pdf_dict_put_int(ctx, o, PDF_NAME(Rotate), u.rotate);
		} else if (u.kind == U_CROP) {
			pdf_obj *o = page_obj(d, u.page);
			if (o && u.had_box)
				pdf_dict_put_rect(ctx, o, PDF_NAME(CropBox), u.box);
			else if (o)
				pdf_dict_del(ctx, o, PDF_NAME(CropBox));
		}
	}
	fz_catch(ctx)
		g_printerr("g4-pictures: undo: %s\n", fz_caught_message(ctx));
	if (d->stext && d->stext_page == u.page) {
		fz_drop_stext_page(ctx, d->stext);
		d->stext = NULL;
	}
	undo_count(d);
	changed(d, u.page);
}

static void do_save(Doc *d, Task *t)
{
	fz_context *ctx = d->ctx;
	const char *error = NULL;
	gboolean ok = FALSE;
	fz_var(error);
	fz_var(ok);
	if (!d->pdf) {
		error = "Only PDFs can be saved with markup.";
	} else {
		pdf_write_options o = pdf_default_write_options;
		gboolean in_place = !t->text;
		const char *dest = in_place ? d->path : t->text;
		g_autofree char *tmp = NULL;
		fz_var(dest);
		fz_var(tmp);
		fz_try(ctx) {
			if (in_place && pdf_can_be_saved_incrementally(ctx, d->pdf)) {
				/* Just the changes, added to the end of the file. */
				o.do_incremental = 1;
				pdf_save_document(ctx, d->pdf, dest, &o);
			} else {
				/* The whole file, written beside it and then put in its place. */
				tmp = hidden_beside(dest, "saving");
				o.do_garbage = 1;
				pdf_save_document(ctx, d->pdf, tmp, &o);
			}
			ok = TRUE;
		}
		fz_catch(ctx)
			error = fz_caught_message(ctx);
		if (ok && tmp && g_rename(tmp, dest) != 0) {
			ok = FALSE;
			error = g_strerror(errno);
		}
		if (!ok && tmp)
			g_unlink(tmp);
	}
	Post *p = post_new(d, P_SAVED);
	p->flag = ok;
	p->text = g_strdup(error);
	post(p);
}

static void run_task(Doc *d, Task *t)
{
	switch (t->kind) {
	case K_SELECT: do_select(d, t); break;
	case K_ANNOT: do_annot(d, t); break;
	case K_HIGHLIGHT: do_highlight(d, t); break;
	case K_UNDO: do_undo(d); break;
	case K_ROTATE: do_rotate(d, t); break;
	case K_CROP: do_crop(d, t); break;
	case K_SAVE: do_save(d, t); break;
	case K_PRINT: {
		cairo_surface_t *s = render(d, t->page, t->scale);
		g_mutex_lock(&d->plock);
		d->printed = s;
		d->print_done = TRUE;
		g_cond_signal(&d->pcond);
		g_mutex_unlock(&d->plock);
		break;
	}
	case K_PASSWORD:
		if (fz_authenticate_password(d->ctx, d->doc, t->text ? t->text : ""))
			after_open(d);
		else {
			Post *p = post_new(d, P_OPENED);
			p->flag = TRUE;
			p->text = g_strdup("That password isn't right.");
			post(p);
		}
		break;
	}
}

static void task_free(Task *t)
{
	if (t->shape)
		mk_shape_free(t->shape);
	g_free(t->text);
	g_free(t);
}

/* ---- The thread ---- */

static gpointer worker(gpointer data)
{
	Doc *d = data;
	d->ctx = fz_new_context(NULL, NULL, STORE);
	if (d->ctx) {
		fz_try(d->ctx)
			fz_register_document_handlers(d->ctx);
		fz_catch(d->ctx) {
		}
	}
	d->undo = g_array_new(FALSE, FALSE, sizeof(Undo));
	gboolean ok = d->ctx && open_doc(d);
	if (!d->ctx) {
		Post *p = post_new(d, P_OPENED);
		p->text = g_strdup("MuPDF couldn't start.");
		post(p);
	}
	g_mutex_lock(&d->lock);
	while (ok && !d->stop) {
		Task *t = g_queue_pop_head(&d->tasks);
		if (t) {
			g_mutex_unlock(&d->lock);
			run_task(d, t);
			task_free(t);
			g_mutex_lock(&d->lock);
			continue;
		}
		if (!d->npages) {
			g_cond_wait(&d->cond, &d->lock);
			continue;
		}
		/* The pages on show, then the thumbnails. */
		Want want = {-1, 0};
		int kind = -1;
		for (int k = 0; k < N_WANTS && kind < 0; k++)
			if (d->want[k]->len) {
				want = g_array_index(d->want[k], Want, 0);
				g_array_remove_index(d->want[k], 0);
				kind = k;
			}
		if (kind >= 0) {
			g_mutex_unlock(&d->lock);
			cairo_surface_t *s = render(d, want.page, want.scale);
			d->rendered_one = TRUE;
			if (s) {
				Post *p = post_new(d, P_RENDERED);
				p->a = want.page;
				p->b = kind;
				p->x = want.scale;
				p->s = s;
				post(p);
			}
			g_mutex_lock(&d->lock);
			continue;
		}
		if (!d->outlined && (d->rendered_one || d->sized >= d->npages)) {
			g_mutex_unlock(&d->lock);
			load_outline(d);
			g_mutex_lock(&d->lock);
			continue;
		}
		/* A search asked for (afresh, or a page more of the one under way). */
		if (d->needle && (!d->searching || d->sid != d->search_id)) {
			g_free(d->searching);
			d->searching = g_strdup(d->needle);
			d->sid = d->search_id;
			d->sdone = 0;
		}
		if (!d->needle && d->searching) {
			g_free(d->searching);
			d->searching = NULL;
		}
		if (d->searching) {
			g_mutex_unlock(&d->lock);
			search_step(d);
			g_mutex_lock(&d->lock);
			if (!d->searching && d->needle && d->sid == d->search_id) {
				g_free(d->needle);
				d->needle = NULL;
			}
			continue;
		}
		/* The sizes of the pages not yet measured, a few at a time. */
		if (d->sized < d->npages) {
			g_mutex_unlock(&d->lock);
			int first = d->sized, n = MIN(SIZES_AT_ONCE, d->npages - first);
			Post *p = post_new(d, P_SIZES);
			p->a = first;
			p->n = n;
			p->f = g_new(float, n * 2);
			for (int i = 0; i < n; i++) {
				fz_rect r = bounds_of(d, first + i);
				p->f[i * 2] = r.x1 - r.x0;
				p->f[i * 2 + 1] = r.y1 - r.y0;
			}
			d->sized += n;
			post(p);
			g_mutex_lock(&d->lock);
			continue;
		}
		g_cond_wait(&d->cond, &d->lock);
	}
	g_mutex_unlock(&d->lock);

	/* Tidy up MuPDF here, on its own thread. */
	if (d->ctx) {
		for (guint i = 0; i < d->undo->len; i++) {
			Undo *u = &g_array_index(d->undo, Undo, i);
			if (u->annot)
				pdf_drop_annot(d->ctx, u->annot);
		}
		if (d->stext)
			fz_drop_stext_page(d->ctx, d->stext);
		for (int i = 0; i < d->npages; i++)
			if (d->pages && d->pages[i])
				fz_drop_page(d->ctx, d->pages[i]);
		fz_drop_document(d->ctx, d->doc);
		fz_drop_context(d->ctx);
	}
	g_array_free(d->undo, TRUE);
	g_free(d->pages);
	g_free(d->used);
	g_free(d->pinned);
	g_free(d->searching);
	Task *t;
	while ((t = g_queue_pop_head(&d->tasks)))
		task_free(t);
	doc_unref(d);
	return NULL;
}

/* ---- The main loop's side ---- */

Doc *doc_open(const char *path, const DocHooks *hooks, gpointer data)
{
	Doc *d = g_new0(Doc, 1);
	d->refs = 2;            /* the window's, and the thread's */
	d->path = g_strdup(path);
	d->hooks = *hooks;
	d->data = data;
	g_mutex_init(&d->lock);
	g_cond_init(&d->cond);
	g_mutex_init(&d->plock);
	g_cond_init(&d->pcond);
	g_queue_init(&d->tasks);
	for (int k = 0; k < N_WANTS; k++)
		d->want[k] = g_array_new(FALSE, FALSE, sizeof(Want));
	d->thread = g_thread_new("pdf", worker, d);
	g_thread_unref(d->thread);
	return d;
}

void doc_close(Doc *d)
{
	g_mutex_lock(&d->lock);
	d->closed = TRUE;
	d->stop = TRUE;
	g_cond_signal(&d->cond);
	g_mutex_unlock(&d->lock);
	doc_unref(d);
}

static void add_task(Doc *d, Task *t)
{
	g_mutex_lock(&d->lock);
	g_queue_push_tail(&d->tasks, t);
	g_cond_signal(&d->cond);
	g_mutex_unlock(&d->lock);
}

void doc_password(Doc *d, const char *password)
{
	Task *t = g_new0(Task, 1);
	t->kind = K_PASSWORD;
	t->text = g_strdup(password);
	add_task(d, t);
}

void doc_want(Doc *d, int kind, const int *pages, int n, double scale)
{
	g_mutex_lock(&d->lock);
	g_array_set_size(d->want[kind], 0);
	for (int i = 0; i < n; i++) {
		Want w = {pages[i], scale};
		g_array_append_val(d->want[kind], w);
	}
	g_cond_signal(&d->cond);
	g_mutex_unlock(&d->lock);
}

void doc_search(Doc *d, const char *needle, int from, int id)
{
	g_mutex_lock(&d->lock);
	g_free(d->needle);
	d->needle = needle && *needle ? g_strdup(needle) : NULL;
	d->search_id = id;
	d->search_from = MAX(from, 0);
	g_cond_signal(&d->cond);
	g_mutex_unlock(&d->lock);
}

void doc_select(Doc *d, int page, double ax, double ay, double bx, double by, gboolean copy)
{
	Task *t = g_new0(Task, 1);
	t->kind = K_SELECT;
	t->page = page;
	t->ax = ax; t->ay = ay; t->bx = bx; t->by = by;
	t->copy = copy;
	add_task(d, t);
}

void doc_annot(Doc *d, const MkShape *s)
{
	Task *t = g_new0(Task, 1);
	t->kind = K_ANNOT;
	t->shape = mk_shape_copy(s);
	add_task(d, t);
}

void doc_highlight(Doc *d, int page, double ax, double ay, double bx, double by, const GdkRGBA *colour)
{
	Task *t = g_new0(Task, 1);
	t->kind = K_HIGHLIGHT;
	t->page = page;
	t->ax = ax; t->ay = ay; t->bx = bx; t->by = by;
	t->colour = *colour;
	add_task(d, t);
}

void doc_undo(Doc *d)
{
	Task *t = g_new0(Task, 1);
	t->kind = K_UNDO;
	add_task(d, t);
}

void doc_rotate(Doc *d, int page, int quarters)
{
	Task *t = g_new0(Task, 1);
	t->kind = K_ROTATE;
	t->page = page;
	t->quarters = quarters;
	add_task(d, t);
}

void doc_crop(Doc *d, int page, double x0, double y0, double x1, double y1)
{
	Task *t = g_new0(Task, 1);
	t->kind = K_CROP;
	t->page = page;
	t->ax = MIN(x0, x1); t->ay = MIN(y0, y1); t->bx = MAX(x0, x1); t->by = MAX(y0, y1);
	add_task(d, t);
}

void doc_save(Doc *d, const char *path)
{
	Task *t = g_new0(Task, 1);
	t->kind = K_SAVE;
	t->text = g_strdup(path);
	add_task(d, t);
}

cairo_surface_t *doc_render_now(Doc *d, int page, double scale)
{
	g_mutex_lock(&d->plock);
	d->print_done = FALSE;
	d->printed = NULL;
	g_mutex_unlock(&d->plock);
	Task *t = g_new0(Task, 1);
	t->kind = K_PRINT;
	t->page = page;
	t->scale = scale;
	/* Ahead of anything else waiting. */
	g_mutex_lock(&d->lock);
	g_queue_push_head(&d->tasks, t);
	g_cond_signal(&d->cond);
	g_mutex_unlock(&d->lock);
	g_mutex_lock(&d->plock);
	while (!d->print_done)
		g_cond_wait(&d->pcond, &d->plock);
	cairo_surface_t *s = d->printed;
	d->printed = NULL;
	g_mutex_unlock(&d->plock);
	return s;
}
