/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A PDF's window, as Preview shows one: the toolbar (sidebar, zoom, rotate, Markup,
 * search), the sidebar (thumbnails, or the table of contents, or what a search found),
 * the pages one after another, scrolled through continuously, and Markup's bar when
 * it's on. The pages are drawn by the document's own thread (pdfdoc.c) at the size
 * they're shown; until a page arrives, its thumbnail stands in, or white paper.
 *
 * This is the module Pictures loads when it's first asked to open a PDF (pdf.so):
 * MuPDF is in memory only once a PDF has been opened. */
#include "pdf.h"
#include "pdfdoc.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MARGIN 16
#define GAP 14
#define THUMB_W 96
#define SIDE_W 150
#define CACHE_BYTES (36 << 20)  /* the pages kept drawn: about a dozen, on a 12-inch screen */
#define CMD_MASK (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)

enum { Z_WIDTH, Z_PAGE, Z_FREE };

typedef struct {
	cairo_surface_t *s;
	double scale;
	gint64 used;
} Drawn;

typedef struct {
	GtkApplication *app;
	GtkWindow *win;
	Doc *doc;
	char *path, *name;
	gint64 opened_at;
	gboolean first_shown, failed;
	char *message;
	int npages;
	double *pw, *ph;        /* each page's size, in points */
	double *top;            /* where each page starts, in pixels at the scale */
	double total_h, total_w, scale;
	int zoom;
	GtkWidget *view, *vbar, *hbar, *side, *side_stack, *thumbs, *tbar, *tree, *results;
	GtkWidget *b_side, *b_thumbs, *b_toc, *search, *search_bar, *search_label, *b_markup, *mk_revealer;
	GtkAdjustment *vadj, *hadj, *tadj;
	GtkTreeStore *toc;
	GHashTable *drawn;      /* page -> Drawn */
	GHashTable *thumb;      /* page -> cairo_surface_t */
	gsize drawn_bytes;
	gint64 clock;
	guint wants_id;
	int last_page;          /* the page in the middle of the window */
	/* Search */
	int sid, found_pages;
	GHashTable *hits;       /* page -> GArray of float (8 a quad) */
	GArray *order;          /* int pairs: page, quad, in page order */
	int cur_hit;
	gboolean search_done;
	/* Text picked out */
	int sel_page;
	GArray *sel;            /* float quads */
	double sel_ax, sel_ay, sel_bx, sel_by;
	gboolean selecting, sel_busy, sel_again, copy_wanted;
	/* Markup */
	Markup *mk;
	gboolean markup_on, dirty, close_after_save, pressed_mk;
	GPtrArray *pending;     /* MkShape*: sent to be annotations, shown till the page is redrawn */
	GHashTable *stale;      /* pages changed, whose new picture hasn't come yet */
	int mk_page;
	int undo_left;
	char *dup_path;
	/* Tests */
	char **test;
	int test_i;
} PWin;

static int windows;

static void relayout(PWin *w, gboolean keep);
static void queue_wants(PWin *w);
static void go_page(PWin *w, int page);

/* ---- Small things ---- */

static void add_class(GtkWidget *wd, const char *c) { gtk_style_context_add_class(gtk_widget_get_style_context(wd), c); }

static void message(PWin *w, const char *primary, const char *secondary)
{
	GtkWidget *d = gtk_message_dialog_new(w->win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", primary);
	if (secondary)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", secondary);
	gtk_window_set_title(GTK_WINDOW(d), "Pictures");
	gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
}

static void drawn_free(Drawn *d)
{
	cairo_surface_destroy(d->s);
	g_free(d);
}

static gsize surface_bytes(cairo_surface_t *s)
{
	return (gsize)cairo_image_surface_get_stride(s) * cairo_image_surface_get_height(s);
}

static double page_w(PWin *w, int i) { return w->pw[i] * w->scale; }
static double page_h(PWin *w, int i) { return w->ph[i] * w->scale; }

static double page_x(PWin *w, int i)
{
	double vw = gtk_widget_get_allocated_width(w->view);
	double total = MAX(w->total_w, vw);
	return (total - page_w(w, i)) / 2 - gtk_adjustment_get_value(w->hadj);
}

static double page_y(PWin *w, int i) { return w->top[i] - gtk_adjustment_get_value(w->vadj); }

/* The page at y pixels down the document (the one it's on, or the one just above). */
static int page_at(PWin *w, double y)
{
	int lo = 0, hi = w->npages - 1;
	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;
		if (w->top[mid] <= y)
			lo = mid;
		else
			hi = mid - 1;
	}
	return lo;
}

/* ---- The title, and the page you were on ---- */

static char *places_file(void)
{
	return g_build_filename(g_get_user_state_dir(), "g4linux", "pictures-pages.ini", NULL);
}

static int remembered_page(const char *path)
{
	g_autofree char *f = places_file();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
		return 0;
	return g_key_file_get_integer(k, "Pages", path, NULL);
}

static void remember_page(PWin *w)
{
	if (!w->npages)
		return;
	g_autofree char *f = places_file();
	g_autofree char *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL);
	/* The last 300 documents, at most. */
	gsize n = 0;
	g_auto(GStrv) keys = g_key_file_get_keys(k, "Pages", &n, NULL);
	for (gsize i = 0; n > 300 && i < n - 300; i++)
		g_key_file_remove_key(k, "Pages", keys[i], NULL);
	g_key_file_remove_key(k, "Pages", w->path, NULL);
	if (w->last_page > 0)
		g_key_file_set_integer(k, "Pages", w->path, w->last_page);
	g_key_file_save_to_file(k, f, NULL);
}

static void sync_title(PWin *w)
{
	g_autofree char *t = w->npages ? g_strdup_printf("%s%s (page %d of %d)", w->dirty ? "• " : "", w->name,
							  w->last_page + 1, w->npages)
				       : g_strdup(w->name);
	gtk_window_set_title(w->win, t);
}

/* ---- Laying the pages out ---- */

static double fit_scale(PWin *w, int mode)
{
	if (!w->npages)
		return 1;
	double vw = gtk_widget_get_allocated_width(w->view) - 2 * MARGIN;
	double vh = gtk_widget_get_allocated_height(w->view) - 2 * MARGIN;
	int p = CLAMP(w->last_page, 0, w->npages - 1);
	double s = vw / MAX(w->pw[p], 1);
	if (mode == Z_PAGE)
		s = MIN(s, vh / MAX(w->ph[p], 1));
	return CLAMP(s, .1, 8);
}

/* Lay the pages out at the scale; keep: the page in view stays in view. */
static void relayout(PWin *w, gboolean keep)
{
	if (!w->npages)
		return;
	double vy = gtk_adjustment_get_value(w->vadj);
	int anchor = page_at(w, vy);
	double frac = (vy - w->top[anchor]) / MAX(w->top[anchor + 1 < w->npages ? anchor + 1 : anchor] - w->top[anchor], 1);
	if (anchor + 1 >= w->npages)
		frac = (vy - w->top[anchor]) / MAX(page_h(w, anchor) + GAP, 1);
	if (w->zoom != Z_FREE)
		w->scale = fit_scale(w, w->zoom);
	double y = MARGIN, maxw = 0;
	for (int i = 0; i < w->npages; i++) {
		w->top[i] = y;
		y += page_h(w, i) + GAP;
		maxw = MAX(maxw, page_w(w, i));
	}
	w->total_h = y - GAP + MARGIN;
	w->total_w = maxw + 2 * MARGIN;
	double vh = gtk_widget_get_allocated_height(w->view), vw = gtk_widget_get_allocated_width(w->view);
	gtk_adjustment_configure(w->vadj, gtk_adjustment_get_value(w->vadj), 0, w->total_h, 40, MAX(vh - 40, 40), vh);
	gtk_adjustment_configure(w->hadj, gtk_adjustment_get_value(w->hadj), 0, MAX(w->total_w, vw), 40, vw, vw);
	gtk_widget_set_visible(w->hbar, w->total_w > vw + 1);
	if (keep) {
		double step = anchor + 1 < w->npages ? w->top[anchor + 1] - w->top[anchor] : page_h(w, anchor) + GAP;
		gtk_adjustment_set_value(w->vadj, w->top[anchor] + frac * step);
	}
	gtk_widget_queue_draw(w->view);
	queue_wants(w);
}

static void set_zoom(PWin *w, int mode, double scale)
{
	w->zoom = mode;
	if (mode == Z_FREE)
		w->scale = CLAMP(scale, .1, 8);
	relayout(w, TRUE);
}

static void zoom_by(PWin *w, double k) { set_zoom(w, Z_FREE, w->scale * k); }

/* ---- Asking for pages ---- */

static gboolean send_wants(gpointer data)
{
	PWin *w = data;
	w->wants_id = 0;
	if (!w->npages || !w->doc)
		return G_SOURCE_REMOVE;
	double vy = gtk_adjustment_get_value(w->vadj), vh = gtk_widget_get_allocated_height(w->view);
	int first = page_at(w, vy), last = page_at(w, vy + vh);
	int mid = page_at(w, vy + vh / 2);
	if (mid != w->last_page) {
		w->last_page = mid;
		sync_title(w);
	}
	/* Those on show, from the middle outwards; then one either side. */
	GArray *want = g_array_new(FALSE, FALSE, sizeof(int));
	for (int d = 0; d <= last - first + 1; d++) {
		int c[2] = {mid - d, mid + d};
		for (int k = 0; k < (d ? 2 : 1); k++) {
			int p = c[k];
			if (p < first - 1 || p > last + 1 || p < 0 || p >= w->npages)
				continue;
			Drawn *dr = g_hash_table_lookup(w->drawn, GINT_TO_POINTER(p));
			if (!dr || fabs(dr->scale - w->scale) > w->scale * .001)
				g_array_append_val(want, p);
		}
	}
	doc_want(w->doc, WANT_VIEW, (int *)want->data, (int)want->len, w->scale);
	g_array_set_size(want, 0);
	/* The thumbnails in the sidebar, if it's showing. */
	if (gtk_widget_get_visible(w->side) && w->tadj) {
		double ty = gtk_adjustment_get_value(w->tadj), th = gtk_widget_get_allocated_height(w->thumbs);
		double each = THUMB_W * (w->ph[0] / MAX(w->pw[0], 1)) + 30;
		int a = MAX(0, (int)(ty / each) - 1), b = MIN(w->npages - 1, (int)((ty + th) / each) + 1);
		for (int p = a; p <= b; p++)
			if (!g_hash_table_contains(w->thumb, GINT_TO_POINTER(p)))
				g_array_append_val(want, p);
	}
	doc_want(w->doc, WANT_THUMB, (int *)want->data, (int)want->len, THUMB_W / MAX(w->pw[0], 1));
	g_array_free(want, TRUE);
	return G_SOURCE_REMOVE;
}

static void queue_wants(PWin *w)
{
	if (!w->wants_id)
		w->wants_id = g_idle_add_full(G_PRIORITY_HIGH_IDLE + 30, send_wants, w, NULL);
}

/* Keep the drawn pages within the budget: those furthest from the window go first. */
static void trim_cache(PWin *w)
{
	while (w->drawn_bytes > CACHE_BYTES && g_hash_table_size(w->drawn) > 2) {
		GHashTableIter it;
		gpointer k, v;
		int worst = -1;
		double far = -1;
		g_hash_table_iter_init(&it, w->drawn);
		while (g_hash_table_iter_next(&it, &k, &v)) {
			int p = GPOINTER_TO_INT(k);
			double d = fabs((double)p - w->last_page) + (((Drawn *)v)->scale != w->scale ? 1000 : 0);
			if (d > far) {
				far = d;
				worst = p;
			}
		}
		Drawn *dr = g_hash_table_lookup(w->drawn, GINT_TO_POINTER(worst));
		w->drawn_bytes -= surface_bytes(dr->s);
		g_hash_table_remove(w->drawn, GINT_TO_POINTER(worst));
	}
}

/* ---- Drawing ---- */

static void quads(cairo_t *cr, const float *f, int n)
{
	for (int k = 0; k < n; k++, f += 8) {
		cairo_move_to(cr, f[0], f[1]);
		cairo_line_to(cr, f[2], f[3]);
		cairo_line_to(cr, f[6], f[7]);
		cairo_line_to(cr, f[4], f[5]);
		cairo_close_path(cr);
	}
}

/* One of the theme's colours (g4_*: Light or Dark), or FALLBACK. */
static GdkRGBA theme_colour(GtkWidget *wd, const char *name, const char *fallback)
{
	GdkRGBA c;
	if (!gtk_style_context_lookup_color(gtk_widget_get_style_context(wd), name, &c))
		gdk_rgba_parse(&c, fallback);
	return c;
}

static gboolean draw_view(GtkWidget *wd, cairo_t *cr, PWin *w)
{
	int vw = gtk_widget_get_allocated_width(wd), vh = gtk_widget_get_allocated_height(wd);
	/* Around the pages: a shade darker than the window (Light or Dark); the paper stays white. */
	GdkRGBA around = theme_colour(wd, "g4_window", "#ececec");
	cairo_set_source_rgb(cr, around.red * .88, around.green * .88, around.blue * .88);
	cairo_paint(cr);
	if (!w->npages) {
		PangoLayout *l = gtk_widget_create_pango_layout(wd, w->message ? w->message : "Opening…");
		int tw, th;
		pango_layout_get_pixel_size(l, &tw, &th);
		GdkRGBA ink = theme_colour(wd, "g4_text_secondary", "#6e6e73");
		gdk_cairo_set_source_rgba(cr, &ink);
		cairo_move_to(cr, (vw - tw) / 2.0, (vh - th) / 2.0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
		return TRUE;
	}
	double vy = gtk_adjustment_get_value(w->vadj);
	int first = page_at(w, vy), last = page_at(w, vy + vh);
	for (int i = first; i <= last && i < w->npages; i++) {
		double x = floor(page_x(w, i)), y = floor(page_y(w, i)), pw = page_w(w, i), ph = page_h(w, i);
		/* The paper, with a soft edge under it. */
		cairo_set_source_rgba(cr, 0, 0, 0, .12);
		cairo_rectangle(cr, x - 1, y, pw + 2, ph + 2);
		cairo_fill(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .06);
		cairo_rectangle(cr, x - 2, y + 1, pw + 4, ph + 3);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_rectangle(cr, x, y, pw, ph);
		cairo_fill(cr);
		Drawn *dr = g_hash_table_lookup(w->drawn, GINT_TO_POINTER(i));
		cairo_surface_t *s = dr ? dr->s : g_hash_table_lookup(w->thumb, GINT_TO_POINTER(i));
		if (s) {
			double k = pw / cairo_image_surface_get_width(s);
			cairo_save(cr);
			cairo_rectangle(cr, x, y, pw, ph);
			cairo_clip(cr);
			cairo_translate(cr, x, y);
			if (fabs(k - 1) > .002)
				cairo_scale(cr, k, (ph / cairo_image_surface_get_height(s)));
			cairo_set_source_surface(cr, s, 0, 0);
			if (fabs(k - 1) > .002)
				cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
			cairo_paint(cr);
			cairo_restore(cr);
			if (dr)
				dr->used = ++w->clock;
		}
		/* What a search found, the text picked out, and markup on its way. */
		cairo_save(cr);
		cairo_translate(cr, x, y);
		cairo_scale(cr, w->scale, w->scale);
		GArray *h = w->hits ? g_hash_table_lookup(w->hits, GINT_TO_POINTER(i)) : NULL;
		if (h && h->len) {
			cairo_set_source_rgba(cr, 1, .85, 0, .38);
			quads(cr, (float *)h->data, (int)(h->len / 8));
			cairo_fill(cr);
			if (w->order && w->cur_hit >= 0 && w->cur_hit < (int)(w->order->len / 2) &&
			    g_array_index(w->order, int, w->cur_hit * 2) == i) {
				int q = g_array_index(w->order, int, w->cur_hit * 2 + 1);
				cairo_set_source_rgba(cr, 1, .55, 0, .55);
				quads(cr, (float *)h->data + q * 8, 1);
				cairo_fill(cr);
			}
		}
		if (w->sel && w->sel_page == i && w->sel->len) {
			GdkRGBA sel = theme_colour(wd, "g4_accent", "#007aff");
			cairo_set_source_rgba(cr, sel.red, sel.green, sel.blue, .28);
			quads(cr, (float *)w->sel->data, (int)(w->sel->len / 8));
			cairo_fill(cr);
		}
		for (guint k = 0; k < w->pending->len; k++) {
			MkShape *ps = w->pending->pdata[k];
			if (ps->page == i)
				mk_shape_draw(cr, ps);
		}
		if (w->mk)
			markup_draw(w->mk, cr, i, w->scale);
		cairo_restore(cr);
	}
	if (!w->first_shown && g_hash_table_size(w->drawn)) {
		w->first_shown = TRUE;
		if (g_getenv("G4_PICTURES_TIMING"))
			g_printerr("g4-pictures: %s: first page shown %d ms after opening\n", w->name,
				   (int)((g_get_monotonic_time() - w->opened_at) / 1000));
	}
	return TRUE;
}

/* ---- The thumbnails ---- */

static double thumb_each(PWin *w) { return THUMB_W * (w->ph[0] / MAX(w->pw[0], 1)) + 30; }

static void thumbs_layout(PWin *w)
{
	if (!w->npages)
		return;
	double th = gtk_widget_get_allocated_height(w->thumbs);
	gtk_adjustment_configure(w->tadj, gtk_adjustment_get_value(w->tadj), 0, thumb_each(w) * w->npages + 8, 30,
				 MAX(th - 30, 30), th);
}

static gboolean draw_thumbs(GtkWidget *wd, cairo_t *cr, PWin *w)
{
	int tw = gtk_widget_get_allocated_width(wd), th = gtk_widget_get_allocated_height(wd);
	if (!w->npages)
		return FALSE;
	GdkRGBA ink = theme_colour(wd, "g4_text_secondary", "#6e6e73"), accent = theme_colour(wd, "g4_accent", "#007aff");
	double each = thumb_each(w), ty = gtk_adjustment_get_value(w->tadj);
	int a = MAX(0, (int)(ty / each)), b = MIN(w->npages - 1, (int)((ty + th) / each));
	PangoLayout *l = gtk_widget_create_pango_layout(wd, "");
	for (int i = a; i <= b; i++) {
		double y = 8 + i * each - ty, h = THUMB_W * (w->ph[i] / MAX(w->pw[i], 1));
		double ww = THUMB_W, x = (tw - ww) / 2;
		if (h > each - 30) {
			ww = ww * (each - 30) / h;
			h = each - 30;
			x = (tw - ww) / 2;
		}
		if (i == w->last_page) {
			cairo_set_source_rgba(cr, accent.red, accent.green, accent.blue, .28);
			cairo_rectangle(cr, x - 6, y - 5, ww + 12, h + 10);
			cairo_fill(cr);
		}
		cairo_set_source_rgba(cr, 0, 0, 0, .2);
		cairo_rectangle(cr, x - .5, y - .5, ww + 1, h + 1.5);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_rectangle(cr, x, y, ww, h);
		cairo_fill(cr);
		cairo_surface_t *s = g_hash_table_lookup(w->thumb, GINT_TO_POINTER(i));
		if (s) {
			cairo_save(cr);
			cairo_translate(cr, x, y);
			cairo_scale(cr, ww / cairo_image_surface_get_width(s), h / cairo_image_surface_get_height(s));
			cairo_set_source_surface(cr, s, 0, 0);
			cairo_paint(cr);
			cairo_restore(cr);
		}
		char num[16];
		g_snprintf(num, sizeof num, "%d", i + 1);
		pango_layout_set_text(l, num, -1);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		gdk_cairo_set_source_rgba(cr, &ink);
		cairo_move_to(cr, (tw - lw) / 2.0, y + h + 5);
		pango_cairo_show_layout(cr, l);
	}
	g_object_unref(l);
	return FALSE;
}

static gboolean thumbs_press(GtkWidget *wd, GdkEventButton *e, PWin *w)
{
	(void)wd;
	if (e->button != 1 || !w->npages)
		return FALSE;
	int p = (int)((e->y + gtk_adjustment_get_value(w->tadj) - 8) / thumb_each(w));
	go_page(w, CLAMP(p, 0, w->npages - 1));
	return TRUE;
}

static gboolean thumbs_scroll(GtkWidget *wd, GdkEventScroll *e, PWin *w)
{
	(void)wd;
	double dy = 0, dx;
	if (e->direction == GDK_SCROLL_SMOOTH)
		gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
	else
		dy = e->direction == GDK_SCROLL_UP ? -1 : e->direction == GDK_SCROLL_DOWN ? 1 : 0;
	gtk_adjustment_set_value(w->tadj, gtk_adjustment_get_value(w->tadj) + dy * 60);
	return TRUE;
}

/* ---- Going places ---- */

static void go_page(PWin *w, int page)
{
	if (!w->npages)
		return;
	page = CLAMP(page, 0, w->npages - 1);
	gtk_adjustment_set_value(w->vadj, w->top[page] - MARGIN / 2.0);
	w->last_page = page;
	sync_title(w);
	gtk_widget_queue_draw(w->thumbs);
	queue_wants(w);
}

/* Bring a spot on a page (in points) into view. */
static void show_spot(PWin *w, int page, double x, double y)
{
	double vh = gtk_widget_get_allocated_height(w->view), vw = gtk_widget_get_allocated_width(w->view);
	double sy = w->top[page] + y * w->scale, vy = gtk_adjustment_get_value(w->vadj);
	if (sy < vy + 40 || sy > vy + vh - 60)
		gtk_adjustment_set_value(w->vadj, sy - vh / 3);
	double total = MAX(w->total_w, vw), sx = (total - page_w(w, page)) / 2 + x * w->scale;
	double hx = gtk_adjustment_get_value(w->hadj);
	if (sx < hx + 20 || sx > hx + vw - 20)
		gtk_adjustment_set_value(w->hadj, sx - vw / 2);
	queue_wants(w);
}

static void on_vscroll(GtkAdjustment *a, PWin *w)
{
	(void)a;
	gtk_widget_queue_draw(w->view);
	queue_wants(w);
	/* The thumbnail of the page in view, in view. */
	if (gtk_widget_get_visible(w->side) && w->npages) {
		double each = thumb_each(w), ty = gtk_adjustment_get_value(w->tadj);
		double th = gtk_widget_get_allocated_height(w->thumbs), y = 8 + w->last_page * each;
		if (y < ty || y + each > ty + th)
			gtk_adjustment_set_value(w->tadj, y - th / 3);
		gtk_widget_queue_draw(w->thumbs);
	}
}

static void on_tscroll(GtkAdjustment *a, PWin *w)
{
	(void)a;
	gtk_widget_queue_draw(w->thumbs);
	queue_wants(w);
}

static gboolean view_scroll(GtkWidget *wd, GdkEventScroll *e, PWin *w)
{
	(void)wd;
	double dx = 0, dy = 0;
	if (e->direction == GDK_SCROLL_SMOOTH)
		gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
	else if (e->direction == GDK_SCROLL_UP)
		dy = -1;
	else if (e->direction == GDK_SCROLL_DOWN)
		dy = 1;
	else if (e->direction == GDK_SCROLL_LEFT)
		dx = -1;
	else if (e->direction == GDK_SCROLL_RIGHT)
		dx = 1;
	if (e->state & CMD_MASK) {
		zoom_by(w, dy < 0 ? 1.1 : 1 / 1.1);
		return TRUE;
	}
	gtk_adjustment_set_value(w->vadj, gtk_adjustment_get_value(w->vadj) + dy * 60);
	gtk_adjustment_set_value(w->hadj, gtk_adjustment_get_value(w->hadj) + dx * 60);
	return TRUE;
}

static void on_view_size(GtkWidget *wd, GdkRectangle *r, PWin *w)
{
	(void)wd; (void)r;
	relayout(w, TRUE);
	thumbs_layout(w);
}

/* ---- The pointer on the pages: picking out text, or Markup ---- */

static gboolean to_page(PWin *w, double ex, double ey, int *page, double *x, double *y)
{
	if (!w->npages)
		return FALSE;
	int p = page_at(w, ey + gtk_adjustment_get_value(w->vadj));
	*page = p;
	*x = (ex - page_x(w, p)) / w->scale;
	*y = (ey - page_y(w, p)) / w->scale;
	return *x >= -20 && *y >= -20 && *x <= w->pw[p] + 20 && *y <= w->ph[p] + 20;
}

static void send_select(PWin *w, gboolean copy)
{
	if (w->sel_busy && !copy) {
		w->sel_again = TRUE;
		return;
	}
	w->sel_busy = TRUE;
	w->sel_again = FALSE;
	doc_select(w->doc, w->sel_page, w->sel_ax, w->sel_ay, w->sel_bx, w->sel_by, copy);
}

static gboolean view_press(GtkWidget *wd, GdkEventButton *e, PWin *w)
{
	gtk_widget_grab_focus(wd);
	int page;
	double x, y;
	if (e->button != 1 || e->type != GDK_BUTTON_PRESS || !to_page(w, e->x, e->y, &page, &x, &y))
		return FALSE;
	w->pressed_mk = FALSE;
	if (w->markup_on && markup_press(w->mk, page, x, y, w->scale)) {
		w->pressed_mk = TRUE;
		w->mk_page = page;
		gtk_widget_queue_draw(w->view);
		return TRUE;
	}
	/* Pick out text, from here. */
	w->selecting = TRUE;
	w->sel_page = page;
	w->sel_ax = w->sel_bx = x;
	w->sel_ay = w->sel_by = y;
	if (w->sel)
		g_array_set_size(w->sel, 0);
	gtk_widget_queue_draw(w->view);
	return TRUE;
}

static gboolean view_motion(GtkWidget *wd, GdkEventMotion *e, PWin *w)
{
	(void)wd;
	if (!(e->state & GDK_BUTTON1_MASK))
		return FALSE;
	if (w->pressed_mk) {
		/* On the page it started on. */
		markup_drag(w->mk, (e->x - page_x(w, w->mk_page)) / w->scale, (e->y - page_y(w, w->mk_page)) / w->scale);
		return TRUE;
	}
	if (w->selecting) {
		w->sel_bx = (e->x - page_x(w, w->sel_page)) / w->scale;
		w->sel_by = (e->y - page_y(w, w->sel_page)) / w->scale;
		send_select(w, FALSE);
	}
	return TRUE;
}

static gboolean view_release(GtkWidget *wd, GdkEventButton *e, PWin *w)
{
	(void)wd;
	if (e->button != 1)
		return FALSE;
	if (w->pressed_mk) {
		markup_release(w->mk, (e->x - page_x(w, w->mk_page)) / w->scale, (e->y - page_y(w, w->mk_page)) / w->scale);
		w->pressed_mk = FALSE;
		return TRUE;
	}
	if (w->selecting) {
		w->selecting = FALSE;
		w->sel_bx = (e->x - page_x(w, w->sel_page)) / w->scale;
		w->sel_by = (e->y - page_y(w, w->sel_page)) / w->scale;
		if (hypot(w->sel_bx - w->sel_ax, w->sel_by - w->sel_ay) * w->scale > 2)
			send_select(w, FALSE);
	}
	return TRUE;
}

static void copy_text(PWin *w)
{
	if (!w->sel || !w->sel->len)
		return;
	w->copy_wanted = TRUE;
	w->sel_busy = FALSE;
	send_select(w, TRUE);
}

/* ---- The document's thread, reporting ---- */

static void on_opened(gpointer data, int pages, double pw, double ph, const char *error, gboolean password)
{
	PWin *w = data;
	if (password) {
		GtkWidget *d = gtk_dialog_new_with_buttons("Password", w->win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
							   "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
		gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
		gtk_container_set_border_width(GTK_CONTAINER(box), 12);
		g_autofree char *what = g_strdup_printf(error ? "%s Try again:" : "“%s” is protected by a password:",
							error ? error : w->name);
		GtkWidget *l = gtk_label_new(what);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		GtkWidget *e = gtk_entry_new();
		gtk_entry_set_visibility(GTK_ENTRY(e), FALSE);
		gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
		gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), e, FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), box);
		gtk_widget_show_all(box);
		if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT)
			doc_password(w->doc, gtk_entry_get_text(GTK_ENTRY(e)));
		else
			gtk_widget_destroy(GTK_WIDGET(w->win));
		gtk_widget_destroy(d);
		return;
	}
	if (error || !pages) {
		w->failed = TRUE;
		w->message = g_strdup_printf("“%s” can’t be opened: %s", w->name, error ? error : "it has no pages");
		gtk_widget_queue_draw(w->view);
		return;
	}
	w->npages = pages;
	w->pw = g_new(double, pages);
	w->ph = g_new(double, pages);
	w->top = g_new0(double, pages);
	/* Until each page is measured, it's taken to be the size of the first. */
	for (int i = 0; i < pages; i++) {
		w->pw[i] = pw;
		w->ph[i] = ph;
	}
	relayout(w, FALSE);
	thumbs_layout(w);
	int back = remembered_page(w->path);
	if (back > 0 && back < pages)
		go_page(w, back);
	sync_title(w);
	queue_wants(w);
}

static void on_sizes(gpointer data, int first, int n, const float *wh)
{
	PWin *w = data;
	gboolean moved = FALSE;
	for (int i = 0; i < n && first + i < w->npages; i++) {
		int p = first + i;
		if (fabs(w->pw[p] - wh[i * 2]) > .01 || fabs(w->ph[p] - wh[i * 2 + 1]) > .01) {
			w->pw[p] = wh[i * 2];
			w->ph[p] = wh[i * 2 + 1];
			moved = TRUE;
		}
	}
	if (moved)
		relayout(w, TRUE);
}

static void on_rendered(gpointer data, int page, int kind, double scale, cairo_surface_t *s)
{
	PWin *w = data;
	if (page < 0 || page >= w->npages)
		return;
	if (kind == WANT_THUMB) {
		g_hash_table_insert(w->thumb, GINT_TO_POINTER(page), cairo_surface_reference(s));
		gtk_widget_queue_draw(w->thumbs);
		if (!g_hash_table_contains(w->drawn, GINT_TO_POINTER(page)))
			gtk_widget_queue_draw(w->view);
		return;
	}
	if (fabs(scale - w->scale) > w->scale * .001)
		return;         /* drawn for a zoom since changed */
	Drawn *old = g_hash_table_lookup(w->drawn, GINT_TO_POINTER(page));
	if (old)
		w->drawn_bytes -= surface_bytes(old->s);
	Drawn *d = g_new0(Drawn, 1);
	d->s = cairo_surface_reference(s);
	d->scale = scale;
	d->used = ++w->clock;
	g_hash_table_insert(w->drawn, GINT_TO_POINTER(page), d);
	w->drawn_bytes += surface_bytes(s);
	trim_cache(w);
	/* Markup made into annotations on this page now shows in the page itself. */
	if (g_hash_table_remove(w->stale, GINT_TO_POINTER(page)))
		for (guint k = w->pending->len; k-- > 0;)
			if (((MkShape *)w->pending->pdata[k])->page == page)
				g_ptr_array_remove_index(w->pending, k);
	gtk_widget_queue_draw(w->view);
}

static void toc_fill(PWin *w, GPtrArray *items)
{
	gtk_tree_store_clear(w->toc);
	GtkTreeIter parents[8];
	for (guint i = 0; i < items->len; i++) {
		OutlineItem *it = items->pdata[i];
		GtkTreeIter row;
		int depth = MIN(it->depth, 7);
		gtk_tree_store_append(w->toc, &row, depth > 0 ? &parents[depth - 1] : NULL);
		gtk_tree_store_set(w->toc, &row, 0, it->title, 1, it->page, -1);
		parents[depth] = row;
	}
}

static void on_outline(gpointer data, GPtrArray *items)
{
	PWin *w = data;
	toc_fill(w, items);
	gtk_widget_set_sensitive(w->b_toc, items->len > 0);
}

static void results_add(PWin *w, int page, int hits);

static void on_found(gpointer data, int id, int page, int nq, const float *q, int hits, gboolean finished)
{
	PWin *w = data;
	if (id != w->sid)
		return;
	if (nq > 0) {
		GArray *a = g_array_sized_new(FALSE, FALSE, sizeof(float), nq * 8);
		g_array_append_vals(a, q, nq * 8);
		g_hash_table_insert(w->hits, GINT_TO_POINTER(page), a);
		w->found_pages++;
		results_add(w, page, MAX(hits, 1));
		/* In page order: rebuilt as pages come in (the search starts at the page in view). */
		g_array_set_size(w->order, 0);
		for (int p = 0; p < w->npages; p++) {
			GArray *h = g_hash_table_lookup(w->hits, GINT_TO_POINTER(p));
			for (guint k = 0; h && k < h->len / 8; k++) {
				int pair[2] = {p, (int)k};
				g_array_append_vals(w->order, pair, 2);
			}
		}
		if (w->cur_hit < 0) {
			/* The first found: shown at once. */
			for (guint k = 0; k < w->order->len / 2; k++)
				if (g_array_index(w->order, int, k * 2) == page) {
					w->cur_hit = (int)k;
					break;
				}
			show_spot(w, page, q[0], q[1]);
		} else {
			/* Keep the current hit the same one, now its place in the order may move. */
			for (guint k = 0; k < w->order->len / 2; k++)
				if (g_array_index(w->order, int, k * 2) == page && k <= (guint)w->cur_hit && page < w->last_page) {
					w->cur_hit++;
					break;
				}
		}
	}
	if (finished)
		w->search_done = TRUE;
	g_autofree char *t = w->found_pages ? g_strdup_printf("Found on %d page%s%s", w->found_pages,
							     w->found_pages == 1 ? "" : "s", w->search_done ? "" : "…")
					    : g_strdup(w->search_done ? "Not found" : "Searching…");
	gtk_label_set_text(GTK_LABEL(w->search_label), t);
	gtk_widget_queue_draw(w->view);
}

static void on_selected(gpointer data, int page, int n, const float *q, char *text)
{
	PWin *w = data;
	w->sel_busy = FALSE;
	if (page == w->sel_page) {
		g_array_set_size(w->sel, 0);
		g_array_append_vals(w->sel, q, n * 8);
		gtk_widget_queue_draw(w->view);
	}
	if (text && w->copy_wanted) {
		w->copy_wanted = FALSE;
		gtk_clipboard_set_text(gtk_widget_get_clipboard(w->view, GDK_SELECTION_CLIPBOARD), text, -1);
		if (g_getenv("G4_PDF_TEST"))
			g_printerr("g4-pictures: copied: %s\n", text);
	}
	g_free(text);
	if (w->sel_again)
		send_select(w, FALSE);
}

static void on_changed(gpointer data, int page, double pw, double ph)
{
	PWin *w = data;
	if (page < 0 || page >= w->npages)
		return;
	/* Its pictures are old: drawn again (the old one shows till then). */
	Drawn *d = g_hash_table_lookup(w->drawn, GINT_TO_POINTER(page));
	if (d)
		d->scale = -1;
	g_hash_table_remove(w->thumb, GINT_TO_POINTER(page));
	/* Markup on its way stays drawn over it until its new picture comes. */
	g_hash_table_add(w->stale, GINT_TO_POINTER(page));
	w->dirty = TRUE;
	sync_title(w);
	if (fabs(w->pw[page] - pw) > .01 || fabs(w->ph[page] - ph) > .01) {
		w->pw[page] = pw;
		w->ph[page] = ph;
		relayout(w, TRUE);
	}
	gtk_widget_queue_draw(w->view);
	gtk_widget_queue_draw(w->thumbs);
	queue_wants(w);
}

static void on_saved(gpointer data, gboolean ok, const char *error)
{
	PWin *w = data;
	if (!ok) {
		message(w, "The PDF couldn’t be saved.", error);
		w->close_after_save = FALSE;
		return;
	}
	if (w->dup_path) {
		/* The copy: opened in a window of its own. */
		g_autofree char *dup = w->dup_path;
		w->dup_path = NULL;
		const PdfModule *mod = pdf_module(NULL);
		if (mod)
			mod->open(w->app, dup, FALSE, NULL);
		return;
	}
	w->dirty = FALSE;
	sync_title(w);
	if (w->close_after_save)
		gtk_widget_destroy(GTK_WIDGET(w->win));
}

static void on_undone(gpointer data, int left)
{
	PWin *w = data;
	w->undo_left = left;
	if (w->mk)
		markup_set_can_undo(w->mk, left > 0);
}

/* ---- Search ---- */

static void results_clear(PWin *w)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w->results));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
}

static void results_add(PWin *w, int page, int hits)
{
	GtkWidget *row = gtk_list_box_row_new();
	g_object_set_data(G_OBJECT(row), "page", GINT_TO_POINTER(page));
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	g_autofree char *t = g_strdup_printf("Page %d", page + 1);
	GtkWidget *l = gtk_label_new(t);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	char n[16];
	g_snprintf(n, sizeof n, "%d", hits);
	GtkWidget *c = gtk_label_new(n);
	add_class(c, "count");
	gtk_box_pack_start(GTK_BOX(h), l, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(h), c, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(row), h);
	gtk_widget_show_all(row);
	/* In page order. */
	int at = 0;
	for (;; at++) {
		GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w->results), at);
		if (!r || GPOINTER_TO_INT(g_object_get_data(G_OBJECT(r), "page")) > page)
			break;
	}
	gtk_list_box_insert(GTK_LIST_BOX(w->results), row, at);
}

static void on_result(GtkListBox *lb, GtkListBoxRow *row, PWin *w)
{
	(void)lb;
	if (!row)
		return;
	int page = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "page"));
	for (guint k = 0; k < w->order->len / 2; k++)
		if (g_array_index(w->order, int, k * 2) == page) {
			w->cur_hit = (int)k;
			GArray *h = g_hash_table_lookup(w->hits, GINT_TO_POINTER(page));
			show_spot(w, page, g_array_index(h, float, 0), g_array_index(h, float, 1));
			gtk_widget_queue_draw(w->view);
			return;
		}
}

static void set_side_page(PWin *w, const char *which)
{
	gtk_stack_set_visible_child_name(GTK_STACK(w->side_stack), which);
}

static void search_stop(PWin *w)
{
	w->sid++;
	doc_search(w->doc, NULL, 0, w->sid);
	g_hash_table_remove_all(w->hits);
	g_array_set_size(w->order, 0);
	w->cur_hit = -1;
	w->found_pages = 0;
	results_clear(w);
	gtk_widget_hide(w->search_bar);
	set_side_page(w, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w->b_toc)) ? "toc" : "thumbs");
	gtk_widget_queue_draw(w->view);
}

static void on_search(GtkSearchEntry *e, PWin *w)
{
	const char *q = gtk_entry_get_text(GTK_ENTRY(e));
	if (!*q) {
		search_stop(w);
		return;
	}
	w->sid++;
	g_hash_table_remove_all(w->hits);
	g_array_set_size(w->order, 0);
	w->cur_hit = -1;
	w->found_pages = 0;
	w->search_done = FALSE;
	results_clear(w);
	gtk_label_set_text(GTK_LABEL(w->search_label), "Searching…");
	gtk_widget_show(w->search_bar);
	set_side_page(w, "results");
	if (!gtk_widget_get_visible(w->side)) {
		gtk_widget_show(w->side);
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_side), TRUE);
	}
	doc_search(w->doc, q, w->last_page, w->sid);
}

static void next_hit(PWin *w, int by)
{
	int n = (int)(w->order->len / 2);
	if (!n)
		return;
	w->cur_hit = ((w->cur_hit < 0 ? 0 : w->cur_hit + by) % n + n) % n;
	int page = g_array_index(w->order, int, w->cur_hit * 2), q = g_array_index(w->order, int, w->cur_hit * 2 + 1);
	GArray *h = g_hash_table_lookup(w->hits, GINT_TO_POINTER(page));
	show_spot(w, page, g_array_index(h, float, q * 8), g_array_index(h, float, q * 8 + 1));
	gtk_widget_queue_draw(w->view);
}

static void on_prev_hit(GtkButton *b, PWin *w) { (void)b; next_hit(w, -1); }
static void on_next_hit(GtkButton *b, PWin *w) { (void)b; next_hit(w, 1); }

static void on_search_done(GtkButton *b, PWin *w)
{
	(void)b;
	gtk_entry_set_text(GTK_ENTRY(w->search), "");
	search_stop(w);
}

/* ---- Markup on a PDF: annotations ---- */

static void mk_redraw(gpointer data)
{
	PWin *w = data;
	if (w->view)
		gtk_widget_queue_draw(w->view);
}

static gboolean mk_finished(gpointer data, MkShape *s)
{
	PWin *w = data;
	g_ptr_array_add(w->pending, mk_shape_copy(s));
	doc_annot(w->doc, s);
	return TRUE;
}

static gboolean mk_highlight(gpointer data, int page, double ax, double ay, double bx, double by, const GdkRGBA *c)
{
	PWin *w = data;
	doc_highlight(w->doc, page, ax, ay, bx, by, c);
	return TRUE;
}

static void mk_undo(gpointer data) { doc_undo(((PWin *)data)->doc); }
static void mk_rotate(gpointer data) { PWin *w = data; doc_rotate(w->doc, w->last_page, -1); }

static void mk_crop(gpointer data, int page, double x0, double y0, double x1, double y1)
{
	doc_crop(((PWin *)data)->doc, page, x0, y0, x1, y1);
}

static void set_markup(PWin *w, gboolean on)
{
	w->markup_on = on;
	gtk_revealer_set_reveal_child(GTK_REVEALER(w->mk_revealer), on);
	g_signal_handlers_block_matched(w->b_markup, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_markup), on);
	g_signal_handlers_unblock_matched(w->b_markup, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
	if (!on)
		markup_set_tool(w->mk, T_SELECT);
	gtk_widget_queue_draw(w->view);
}

static void mk_done(gpointer data)
{
	PWin *w = data;
	if (w->dirty)
		doc_save(w->doc, NULL);
	set_markup(w, FALSE);
}

static char *copy_name(const char *path)
{
	g_autofree char *dir = g_path_get_dirname(path), *base = g_path_get_basename(path);
	const char *dot = strrchr(base, '.');
	g_autofree char *stem = dot ? g_strndup(base, dot - base) : g_strdup(base);
	for (int n = 1; n < 1000; n++) {
		g_autofree char *f = n == 1 ? g_strdup_printf("%s copy%s", stem, dot ? dot : "")
					    : g_strdup_printf("%s copy %d%s", stem, n, dot ? dot : "");
		char *p = g_build_filename(dir, f, NULL);
		if (!g_file_test(p, G_FILE_TEST_EXISTS))
			return p;
		g_free(p);
	}
	return NULL;
}

static void mk_duplicate(gpointer data)
{
	PWin *w = data;
	g_free(w->dup_path);
	w->dup_path = copy_name(w->path);
	if (w->dup_path)
		doc_save(w->doc, w->dup_path);
}

/* ---- Printing ---- */

static void print_begin(GtkPrintOperation *op, GtkPrintContext *pc, PWin *w)
{
	(void)pc;
	gtk_print_operation_set_n_pages(op, w->npages);
}

static void print_page(GtkPrintOperation *op, GtkPrintContext *pc, int page, PWin *w)
{
	(void)op;
	double cw = gtk_print_context_get_width(pc), ch = gtk_print_context_get_height(pc);
	double k = MIN(cw / MAX(w->pw[page], 1), ch / MAX(w->ph[page], 1));
	/* Drawn at 150 dots an inch: sharp on paper, and not too much for a G4's memory. */
	double dots = 150.0 / 72;
	cairo_surface_t *s = doc_render_now(w->doc, page, k * dots);
	if (!s)
		return;
	cairo_t *cr = gtk_print_context_get_cairo_context(pc);
	cairo_save(cr);
	cairo_translate(cr, (cw - w->pw[page] * k) / 2, (ch - w->ph[page] * k) / 2);
	cairo_scale(cr, 1 / dots, 1 / dots);
	cairo_set_source_surface(cr, s, 0, 0);
	cairo_paint(cr);
	cairo_restore(cr);
	cairo_surface_destroy(s);
}

static void print_doc(PWin *w, const char *export_to)
{
	if (!w->npages)
		return;
	GtkPrintOperation *op = gtk_print_operation_new();
	gtk_print_operation_set_unit(op, GTK_UNIT_POINTS);
	gtk_print_operation_set_job_name(op, w->name);
	gtk_print_operation_set_use_full_page(op, FALSE);
	g_signal_connect(op, "begin-print", G_CALLBACK(print_begin), w);
	g_signal_connect(op, "draw-page", G_CALLBACK(print_page), w);
	GError *e = NULL;
	if (export_to)
		gtk_print_operation_set_export_filename(op, export_to);
	gtk_print_operation_run(op, export_to ? GTK_PRINT_OPERATION_ACTION_EXPORT : GTK_PRINT_OPERATION_ACTION_PRINT_DIALOG,
				w->win, &e);
	if (e) {
		message(w, "The PDF couldn’t be printed.", e->message);
		g_clear_error(&e);
	}
	g_object_unref(op);
}

/* ---- The menu, keys, closing ---- */

static void on_print_item(GtkMenuItem *i, PWin *w) { (void)i; print_doc(w, NULL); }
static void on_dup_item(GtkMenuItem *i, PWin *w) { (void)i; mk_duplicate(w); }
static void on_save_item(GtkMenuItem *i, PWin *w) { (void)i; if (w->dirty) doc_save(w->doc, NULL); }

static void on_files_item(GtkMenuItem *i, PWin *w)
{
	(void)i;
	g_autofree char *uri = g_filename_to_uri(w->path, NULL, NULL);
	g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	const char *uris[] = {uri, NULL};
	if (bus)
		g_dbus_connection_call(bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
				       "org.freedesktop.FileManager1", "ShowItems", g_variant_new("(^ass)", uris, ""),
				       NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

static void on_menu_button(GtkButton *b, PWin *w)
{
	GtkWidget *m = gtk_menu_new();
	GtkWidget *i;
	i = gtk_menu_item_new_with_label("Print…");
	g_signal_connect(i, "activate", G_CALLBACK(on_print_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
	i = gtk_menu_item_new_with_label("Duplicate");
	g_signal_connect(i, "activate", G_CALLBACK(on_dup_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
	i = gtk_menu_item_new_with_label("Save");
	gtk_widget_set_sensitive(i, w->dirty);
	g_signal_connect(i, "activate", G_CALLBACK(on_save_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	i = gtk_menu_item_new_with_label("Show in Files");
	g_signal_connect(i, "activate", G_CALLBACK(on_files_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
	gtk_widget_show_all(m);
	g_signal_connect(m, "deactivate", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(m), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_EAST, GDK_GRAVITY_NORTH_EAST, NULL);
}

static void scroll_by(PWin *w, double dy) { gtk_adjustment_set_value(w->vadj, gtk_adjustment_get_value(w->vadj) + dy); }

/* ---- The menu bar's menus: this window's actions (win.*), named as a picture window's (window.c has the
 * menus); what a document hasn't (Slideshow, Move to Trash) is dimmed here ---- */

#define PDF_ACTION(name, ...) \
	static void p_##name(GSimpleAction *a, GVariant *v, gpointer data) { (void)a; (void)v; PWin *w = data; __VA_ARGS__; }
PDF_ACTION(close, gtk_window_close(w->win))
PDF_ACTION(save, if (w->dirty) doc_save(w->doc, NULL))
PDF_ACTION(print, print_doc(w, NULL))
PDF_ACTION(undo, if (w->undo_left) doc_undo(w->doc))
PDF_ACTION(find, gtk_widget_grab_focus(w->search))
PDF_ACTION(find_next, next_hit(w, 1))
PDF_ACTION(find_previous, next_hit(w, -1))
PDF_ACTION(actual, set_zoom(w, Z_FREE, 1))
PDF_ACTION(fit, set_zoom(w, Z_PAGE, 0))
PDF_ACTION(width, set_zoom(w, Z_WIDTH, 0))
PDF_ACTION(zoom_in, zoom_by(w, 1.25))
PDF_ACTION(zoom_out, zoom_by(w, 1 / 1.25))
PDF_ACTION(previous, go_page(w, w->last_page - 1))
PDF_ACTION(next, go_page(w, w->last_page + 1))
PDF_ACTION(first, go_page(w, 0))
PDF_ACTION(last, go_page(w, w->npages - 1))
PDF_ACTION(rotate_left, doc_rotate(w->doc, w->last_page, -1))
PDF_ACTION(rotate_right, doc_rotate(w->doc, w->last_page, 1))
PDF_ACTION(markup, set_markup(w, !w->markup_on))
PDF_ACTION(sidebar, gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_side), !gtk_widget_get_visible(w->side)))

/* Copy: a field's text while typing in one (Find), else the document's */
static void p_copy(GSimpleAction *a, GVariant *v, gpointer data)
{
	(void)a;
	(void)v;
	PWin *w = data;
	GtkWidget *f = gtk_window_get_focus(w->win);
	if (f && GTK_IS_EDITABLE(f))
		gtk_editable_copy_clipboard(GTK_EDITABLE(f));
	else
		copy_text(w);
}

/* The ticks, as the window is */
static void pdf_menus(PWin *w)
{
	GAction *a;
	if ((a = g_action_map_lookup_action(G_ACTION_MAP(w->win), "sidebar")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(gtk_widget_get_visible(w->side)));
	if ((a = g_action_map_lookup_action(G_ACTION_MAP(w->win), "markup")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(w->markup_on));
}

static void pdf_actions_add(PWin *w)
{
	static const GActionEntry actions[] = {
		{"close", p_close, NULL, NULL, NULL, {0}},
		{"save", p_save, NULL, NULL, NULL, {0}}, {"print", p_print, NULL, NULL, NULL, {0}},
		{"undo", p_undo, NULL, NULL, NULL, {0}}, {"copy", p_copy, NULL, NULL, NULL, {0}},
		{"find", p_find, NULL, NULL, NULL, {0}}, {"find-next", p_find_next, NULL, NULL, NULL, {0}},
		{"find-previous", p_find_previous, NULL, NULL, NULL, {0}},
		{"actual-size", p_actual, NULL, NULL, NULL, {0}}, {"zoom-to-fit", p_fit, NULL, NULL, NULL, {0}},
		{"zoom-to-width", p_width, NULL, NULL, NULL, {0}}, {"zoom-in", p_zoom_in, NULL, NULL, NULL, {0}},
		{"zoom-out", p_zoom_out, NULL, NULL, NULL, {0}},
		{"previous", p_previous, NULL, NULL, NULL, {0}}, {"next", p_next, NULL, NULL, NULL, {0}},
		{"first", p_first, NULL, NULL, NULL, {0}}, {"last", p_last, NULL, NULL, NULL, {0}},
		{"rotate-left", p_rotate_left, NULL, NULL, NULL, {0}}, {"rotate-right", p_rotate_right, NULL, NULL, NULL, {0}},
		{"markup", NULL, NULL, "false", p_markup, {0}}, {"sidebar", NULL, NULL, "true", p_sidebar, {0}},
	};
	g_action_map_add_action_entries(G_ACTION_MAP(w->win), actions, G_N_ELEMENTS(actions), w);
	g_signal_connect_swapped(w->b_side, "toggled", G_CALLBACK(pdf_menus), w);
	g_signal_connect_swapped(w->b_markup, "toggled", G_CALLBACK(pdf_menus), w);
	pdf_menus(w);
}

static gboolean on_key(GtkWidget *wd, GdkEventKey *e, PWin *w)
{
	(void)wd;
	GtkWidget *f = gtk_window_get_focus(w->win);
	gboolean in_entry = f && GTK_IS_ENTRY(f);
	gboolean cmd = (e->state & CMD_MASK) != 0, shift = (e->state & GDK_SHIFT_MASK) != 0;
	guint k = gdk_keyval_to_lower(e->keyval);
	double vh = gtk_widget_get_allocated_height(w->view);
	if (w->markup_on && !in_entry && markup_key(w->mk, e))
		return TRUE;
	if (cmd) {
		switch (k) {
		case GDK_KEY_plus: case GDK_KEY_equal: case GDK_KEY_KP_Add: zoom_by(w, 1.25); return TRUE;
		case GDK_KEY_minus: case GDK_KEY_KP_Subtract: zoom_by(w, 1 / 1.25); return TRUE;
		case GDK_KEY_0: case GDK_KEY_KP_0: set_zoom(w, Z_FREE, 1); return TRUE;
		case GDK_KEY_9: case GDK_KEY_KP_9: set_zoom(w, Z_PAGE, 0); return TRUE;
		case GDK_KEY_8: set_zoom(w, Z_WIDTH, 0); return TRUE;
		case GDK_KEY_f: gtk_widget_grab_focus(w->search); return TRUE;
		case GDK_KEY_g: next_hit(w, shift ? -1 : 1); return TRUE;
		case GDK_KEY_c: if (in_entry) return FALSE; copy_text(w); return TRUE;
		case GDK_KEY_p: print_doc(w, NULL); return TRUE;
		case GDK_KEY_s: if (w->dirty) doc_save(w->doc, NULL); return TRUE;
		case GDK_KEY_z: if (in_entry) return FALSE; if (w->undo_left) doc_undo(w->doc); return TRUE;
		case GDK_KEY_a: if (!shift) return FALSE; set_markup(w, !w->markup_on); return TRUE;
		case GDK_KEY_l: doc_rotate(w->doc, w->last_page, -1); return TRUE;
		case GDK_KEY_r: doc_rotate(w->doc, w->last_page, 1); return TRUE;
		case GDK_KEY_w: gtk_window_close(w->win); return TRUE;
		case GDK_KEY_q: g_application_quit(G_APPLICATION(w->app)); return TRUE;
		}
		return FALSE;
	}
	if (in_entry) {
		if (e->keyval == GDK_KEY_Escape) {
			on_search_done(NULL, w);
			gtk_widget_grab_focus(w->view);
			return TRUE;
		}
		if (e->keyval == GDK_KEY_Return && f == w->search) {
			next_hit(w, shift ? -1 : 1);
			return TRUE;
		}
		return FALSE;
	}
	switch (e->keyval) {
	case GDK_KEY_Up: scroll_by(w, -50); return TRUE;
	case GDK_KEY_Down: scroll_by(w, 50); return TRUE;
	case GDK_KEY_Page_Up: scroll_by(w, -(vh - 40)); return TRUE;
	case GDK_KEY_Page_Down: case GDK_KEY_space: scroll_by(w, shift ? -(vh - 40) : vh - 40); return TRUE;
	case GDK_KEY_Home: go_page(w, 0); return TRUE;
	case GDK_KEY_End: go_page(w, w->npages - 1); return TRUE;
	case GDK_KEY_Left: go_page(w, w->last_page - 1); return TRUE;
	case GDK_KEY_Right: go_page(w, w->last_page + 1); return TRUE;
	case GDK_KEY_F9: gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_side), !gtk_widget_get_visible(w->side)); return TRUE;
	}
	return FALSE;
}

static gboolean on_delete(GtkWidget *wd, GdkEvent *e, PWin *w)
{
	(void)wd; (void)e;
	if (!w->dirty)
		return FALSE;
	GtkWidget *m = gtk_message_dialog_new(w->win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Save the changes to “%s”?", w->name);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "The markup, turns and crops made to it are lost if not.");
	gtk_dialog_add_buttons(GTK_DIALOG(m), "_Don’t Save", 1, "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(m), GTK_RESPONSE_ACCEPT);
	int r = gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
	if (r == 1)
		return FALSE;
	if (r == GTK_RESPONSE_ACCEPT) {
		w->close_after_save = TRUE;
		doc_save(w->doc, NULL);
	}
	return TRUE;
}

static void on_destroy(GtkWidget *wd, PWin *w)
{
	(void)wd;
	remember_page(w);
	if (w->wants_id)
		g_source_remove(w->wants_id);
	doc_close(w->doc);
	markup_free(w->mk);
	g_hash_table_destroy(w->drawn);
	g_hash_table_destroy(w->thumb);
	g_hash_table_destroy(w->hits);
	g_array_free(w->order, TRUE);
	g_array_free(w->sel, TRUE);
	g_ptr_array_unref(w->pending);
	g_hash_table_destroy(w->stale);
	g_strfreev(w->test);
	g_free(w->pw);
	g_free(w->ph);
	g_free(w->top);
	g_free(w->path);
	g_free(w->name);
	g_free(w->message);
	g_free(w->dup_path);
	g_free(w);
	windows--;
}

/* ---- Tests: G4_PDF_TEST="step,step" a step every 1.2 s ---- */

static gboolean test_step(gpointer data)
{
	PWin *w = data;
	const char *s = w->test[w->test_i];
	if (!s)
		return G_SOURCE_REMOVE;
	w->test_i++;
	g_printerr("g4-pictures: pdf test: %s\n", s);
	double a[8] = {0};
	int page = 0;
	if (g_str_has_prefix(s, "page="))
		go_page(w, atoi(s + 5) - 1);
	else if (!strcmp(s, "zoom-in"))
		zoom_by(w, 1.25);
	else if (!strcmp(s, "zoom-out"))
		zoom_by(w, 1 / 1.25);
	else if (!strcmp(s, "fit-page"))
		set_zoom(w, Z_PAGE, 0);
	else if (!strcmp(s, "fit-width"))
		set_zoom(w, Z_WIDTH, 0);
	else if (g_str_has_prefix(s, "search="))
		gtk_entry_set_text(GTK_ENTRY(w->search), s + 7);
	else if (!strcmp(s, "next"))
		next_hit(w, 1);
	else if (!strcmp(s, "toc"))
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_toc), TRUE);
	else if (!strcmp(s, "markup"))
		set_markup(w, !w->markup_on);
	else if (g_str_has_prefix(s, "tool=")) {
		static const char *names[] = {"select", "pen", "highlight", "rect", "oval", "line", "arrow", "text", "sign", "crop"};
		for (int t = 0; t < T_COUNT; t++)
			if (!strcmp(s + 5, names[t]))
				markup_set_tool(w->mk, t);
	} else if (g_str_has_prefix(s, "drag=") || g_str_has_prefix(s, "select=")) {
		/* drag=PAGE:X0:Y0:X1:Y1 in points: the pointer pressed, moved and let go. */
		const char *v = strchr(s, '=') + 1;
		sscanf(v, "%d:%lf:%lf:%lf:%lf", &page, &a[0], &a[1], &a[2], &a[3]);
		page--;
		if (s[0] == 'd' && w->markup_on && markup_press(w->mk, page, a[0], a[1], w->scale)) {
			for (int k = 1; k <= 8; k++)
				markup_drag(w->mk, a[0] + (a[2] - a[0]) * k / 8, a[1] + (a[3] - a[1]) * k / 8 + (k % 2) * 4);
			markup_release(w->mk, a[2], a[3]);
		} else {
			w->sel_page = page;
			w->sel_ax = a[0]; w->sel_ay = a[1]; w->sel_bx = a[2]; w->sel_by = a[3];
			w->sel_busy = FALSE;
			send_select(w, FALSE);
		}
	} else if (g_str_has_prefix(s, "text=")) {
		/* text=PAGE:X:Y:words */
		char words[200] = "";
		if (sscanf(s + 5, "%d:%lf:%lf:%199[^\n]", &page, &a[0], &a[1], words) == 4) {
			MkShape *t = mk_shape_new(T_TEXT, page - 1);
			gdk_rgba_parse(&t->colour, "#e03a3e");
			t->width = 16;
			t->x0 = a[0];
			t->y0 = a[1];
			t->text = g_strdup(words);
			mk_finished(w, t);
			mk_shape_free(t);
		}
	} else if (g_str_has_prefix(s, "crop=")) {
		sscanf(s + 5, "%d:%lf:%lf:%lf:%lf", &page, &a[0], &a[1], &a[2], &a[3]);
		doc_crop(w->doc, page - 1, a[0], a[1], a[2], a[3]);
	} else if (!strcmp(s, "copy"))
		copy_text(w);
	else if (!strcmp(s, "sign"))
		markup_sign(w->mk);
	else if (!strcmp(s, "undo"))
		doc_undo(w->doc);
	else if (!strcmp(s, "rotate"))
		doc_rotate(w->doc, w->last_page, -1);
	else if (!strcmp(s, "save"))
		doc_save(w->doc, NULL);
	else if (!strcmp(s, "done"))
		mk_done(w);
	else if (!strcmp(s, "duplicate"))
		mk_duplicate(w);
	else if (g_str_has_prefix(s, "print="))
		print_doc(w, s + 6);
	else if (!strcmp(s, "sidebar"))
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_side), !gtk_widget_get_visible(w->side));
	else if (!strcmp(s, "close"))
		gtk_window_close(w->win);
	return G_SOURCE_CONTINUE;
}

/* ---- Building the window ---- */

static GtkWidget *tool(const char *icon, const char *tip, gboolean toggle)
{
	GtkWidget *b = toggle ? gtk_toggle_button_new() : gtk_button_new();
	gtk_container_add(GTK_CONTAINER(b), gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU));
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	return b;
}

static GtkWidget *linked(GtkWidget *a, GtkWidget *b)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(box, "linked");
	gtk_box_pack_start(GTK_BOX(box), a, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
	return box;
}

static gboolean draw_markup_glyph(GtkWidget *wd, cairo_t *cr, gpointer u)
{
	(void)u;
	GdkRGBA c;
	GtkWidget *b = gtk_widget_get_parent(wd);
	gtk_style_context_get_color(gtk_widget_get_style_context(b), gtk_widget_get_state_flags(b), &c);
	gdk_cairo_set_source_rgba(cr, &c);
	double s = MIN(gtk_widget_get_allocated_width(wd), gtk_widget_get_allocated_height(wd));
	cairo_translate(cr, (gtk_widget_get_allocated_width(wd) - s) / 2, (gtk_widget_get_allocated_height(wd) - s) / 2);
	cairo_scale(cr, s / 16, s / 16);
	cairo_set_line_width(cr, 1.2);
	cairo_arc(cr, 8, 8, 6.6, 0, 2 * G_PI);
	cairo_stroke(cr);
	/* A pen's nib in the ring: Markup. */
	cairo_move_to(cr, 5.2, 11.6); cairo_line_to(cr, 8, 4.2); cairo_line_to(cr, 10.8, 11.6);
	cairo_move_to(cr, 6.3, 8.8); cairo_line_to(cr, 9.7, 8.8);
	cairo_stroke(cr);
	return TRUE;
}

static void on_side_toggle(GtkToggleButton *b, PWin *w)
{
	gtk_widget_set_visible(w->side, gtk_toggle_button_get_active(b));
	queue_wants(w);
}

static void on_side_mode(GtkToggleButton *b, PWin *w)
{
	if (!gtk_toggle_button_get_active(b))
		return;
	gboolean toc = GTK_WIDGET(b) == w->b_toc;
	GtkToggleButton *other = GTK_TOGGLE_BUTTON(toc ? w->b_thumbs : w->b_toc);
	g_signal_handlers_block_matched(other, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
	gtk_toggle_button_set_active(other, FALSE);
	g_signal_handlers_unblock_matched(other, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
	if (!*gtk_entry_get_text(GTK_ENTRY(w->search)))
		set_side_page(w, toc ? "toc" : "thumbs");
	queue_wants(w);
}

static void on_toc_row(GtkTreeView *tv, GtkTreePath *p, GtkTreeViewColumn *c, PWin *w)
{
	(void)c;
	GtkTreeIter it;
	int page = -1;
	if (gtk_tree_model_get_iter(gtk_tree_view_get_model(tv), &it, p))
		gtk_tree_model_get(gtk_tree_view_get_model(tv), &it, 1, &page, -1);
	if (page >= 0)
		go_page(w, page);
}

static void on_markup_btn(GtkToggleButton *b, PWin *w) { set_markup(w, gtk_toggle_button_get_active(b)); }
static void on_zin(GtkButton *b, PWin *w) { (void)b; zoom_by(w, 1.25); }
static void on_zout(GtkButton *b, PWin *w) { (void)b; zoom_by(w, 1 / 1.25); }
static void on_rotate_btn(GtkButton *b, PWin *w) { (void)b; doc_rotate(w->doc, w->last_page, -1); }

static void on_fit(GtkButton *b, PWin *w)
{
	(void)b;
	set_zoom(w, w->zoom == Z_WIDTH ? Z_PAGE : Z_WIDTH, 0);
}

/* (in the theme's colours, g4_*: Light and Dark both) */
static const char css[] =

	".g4-pdf .pdf-side .side-switch { margin: 6px 8px; }\n"
	".g4-pdf .pdf-side .side-switch button { padding: 1px 8px; font-size: 11px; }\n"

	".g4-pdf .pdf-side list row { padding: 5px 12px; }\n"
	".g4-pdf .pdf-side .count { color: @g4_text_secondary; }\n"
	".g4-pdf .search-bar { background-color: @g4_toolbar; background-image: none; border-bottom: 1px solid @g4_toolbar_line; padding: 2px 10px; }\n"
	".g4-pdf .search-bar label { font-size: 12px; color: @g4_text_secondary; }\n"
	".g4-pdf .search-bar button { min-height: 18px; padding: 0 7px; }\n"
	".g4-pdf .markup-bar { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-bottom: 1px solid @g4_toolbar_line; padding: 4px 10px; }\n"
	".g4-pdf .markup-bar button { min-height: 22px; min-width: 24px; padding: 0 6px; }\n"
	".g4-pdf .markup-bar button.more { min-width: 12px; padding: 0 2px; }\n"
	".g4-pdf .markup-bar button.suggested-action { padding: 0 12px; }\n";

static gboolean opened_once;

/* g4-wm draws the title bar in the toolbar's colour, with no line between: one band. */
static void pdf_realize(GtkWidget *win, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(win), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"unified", 7);
}

static gboolean pdf_open(GtkApplication *app, const char *path, gboolean markup, GError **error)
{
	if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
		g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_NOENT, "“%s” isn’t there.", path);
		return FALSE;
	}
	if (!opened_once) {
		opened_once = TRUE;
		GtkCssProvider *p = gtk_css_provider_new();
		gtk_css_provider_load_from_data(p, css, -1, NULL);
		gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
							  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
		g_object_unref(p);
	}
	PWin *w = g_new0(PWin, 1);
	windows++;
	w->app = app;
	w->opened_at = g_get_monotonic_time();
	w->path = g_strdup(path);
	g_autofree char *base = g_path_get_basename(path);
	w->name = g_filename_display_name(base);
	w->scale = 1;
	w->zoom = Z_WIDTH;
	w->drawn = g_hash_table_new_full(NULL, NULL, NULL, (GDestroyNotify)drawn_free);
	w->thumb = g_hash_table_new_full(NULL, NULL, NULL, (GDestroyNotify)cairo_surface_destroy);
	w->hits = g_hash_table_new_full(NULL, NULL, NULL, (GDestroyNotify)g_array_unref);
	w->order = g_array_new(FALSE, FALSE, sizeof(int));
	w->sel = g_array_new(FALSE, FALSE, sizeof(float));
	w->pending = g_ptr_array_new_with_free_func((GDestroyNotify)mk_shape_free);
	w->stale = g_hash_table_new(NULL, NULL);
	w->cur_hit = -1;
	w->sel_page = -1;

	GtkWidget *win = gtk_application_window_new(app);
	w->win = GTK_WINDOW(win);
	add_class(win, "g4-pictures");
	add_class(win, "g4-pdf");
	g_signal_connect(win, "realize", G_CALLBACK(pdf_realize), NULL);
	gtk_window_set_icon_name(w->win, "g4-pictures");
	GdkRectangle wa = {0, 0, 1024, 740};
	GdkMonitor *mon = gdk_display_get_primary_monitor(gtk_widget_get_display(win));
	if (mon)
		gdk_monitor_get_workarea(mon, &wa);
	gtk_window_set_default_size(w->win, MIN(860, wa.width * 85 / 100), MIN(720, wa.height * 90 / 100));
	g_signal_connect(win, "destroy", G_CALLBACK(on_destroy), w);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete), w);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), w);

	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), v);
	/* The toolbar, as Preview's. */
	GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	add_class(tb, "g4-toolbar");
	w->b_side = tool("sidebar-show-symbolic", "Sidebar (F9)", TRUE);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_side), TRUE);
	g_signal_connect(w->b_side, "toggled", G_CALLBACK(on_side_toggle), w);
	gtk_box_pack_start(GTK_BOX(tb), w->b_side, FALSE, FALSE, 0);
	GtkWidget *zo = tool("zoom-out-symbolic", "Zoom Out (Cmd-minus)", FALSE), *zi = tool("zoom-in-symbolic", "Zoom In (Cmd-plus)", FALSE);
	g_signal_connect(zo, "clicked", G_CALLBACK(on_zout), w);
	g_signal_connect(zi, "clicked", G_CALLBACK(on_zin), w);
	gtk_box_pack_start(GTK_BOX(tb), linked(zo, zi), FALSE, FALSE, 0);
	GtkWidget *fit = tool("zoom-fit-best-symbolic", "Fit the width, or the whole page (Cmd-8, Cmd-9)", FALSE);
	g_signal_connect(fit, "clicked", G_CALLBACK(on_fit), w);
	gtk_box_pack_start(GTK_BOX(tb), fit, FALSE, FALSE, 0);
	w->search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(w->search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(w->search), 16);
	gtk_widget_set_valign(w->search, GTK_ALIGN_CENTER);
	g_signal_connect(w->search, "search-changed", G_CALLBACK(on_search), w);
	gtk_box_pack_end(GTK_BOX(tb), w->search, FALSE, FALSE, 0);
	GtkWidget *menu = tool("open-menu-symbolic", "Print, Duplicate, Show in Files", FALSE);
	g_signal_connect(menu, "clicked", G_CALLBACK(on_menu_button), w);
	gtk_box_pack_end(GTK_BOX(tb), menu, FALSE, FALSE, 0);
	w->b_markup = gtk_toggle_button_new();
	GtkWidget *mg = gtk_drawing_area_new();
	gtk_widget_set_size_request(mg, 16, 16);
	g_signal_connect(mg, "draw", G_CALLBACK(draw_markup_glyph), NULL);
	gtk_container_add(GTK_CONTAINER(w->b_markup), mg);
	gtk_widget_set_tooltip_text(w->b_markup, "Markup (Cmd-Shift-A)");
	gtk_widget_set_focus_on_click(w->b_markup, FALSE);
	gtk_widget_set_valign(w->b_markup, GTK_ALIGN_CENTER);
	g_signal_connect(w->b_markup, "toggled", G_CALLBACK(on_markup_btn), w);
	gtk_box_pack_end(GTK_BOX(tb), w->b_markup, FALSE, FALSE, 0);
	GtkWidget *rot = tool("object-rotate-left-symbolic", "Rotate the page (Cmd-L)", FALSE);
	g_signal_connect(rot, "clicked", G_CALLBACK(on_rotate_btn), w);
	gtk_box_pack_end(GTK_BOX(tb), rot, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), tb, FALSE, FALSE, 0);

	/* Markup's bar, shown with the Markup button. */
	static const MarkupHooks hooks = {
		.redraw = mk_redraw, .done = mk_done, .duplicate = mk_duplicate, .rotate = mk_rotate, .crop = mk_crop,
		.size = NULL, .undo = mk_undo, .finished = mk_finished, .highlight = mk_highlight,
	};
	w->mk = markup_new(w->win, &hooks, w);
	w->mk_revealer = gtk_revealer_new();
	gtk_revealer_set_transition_type(GTK_REVEALER(w->mk_revealer), GTK_REVEALER_TRANSITION_TYPE_NONE);
	gtk_container_add(GTK_CONTAINER(w->mk_revealer), markup_bar(w->mk));
	gtk_box_pack_start(GTK_BOX(v), w->mk_revealer, FALSE, FALSE, 0);

	/* The search's bar: how many found, back and forth, Done. */
	w->search_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	add_class(w->search_bar, "search-bar");
	w->search_label = gtk_label_new("");
	GtkWidget *pv = tool("go-previous-symbolic", "Previous (Cmd-Shift-G)", FALSE), *nx = tool("go-next-symbolic", "Next (Cmd-G)", FALSE);
	g_signal_connect(pv, "clicked", G_CALLBACK(on_prev_hit), w);
	g_signal_connect(nx, "clicked", G_CALLBACK(on_next_hit), w);
	GtkWidget *sdone = gtk_button_new_with_label("Done");
	g_signal_connect(sdone, "clicked", G_CALLBACK(on_search_done), w);
	gtk_box_pack_end(GTK_BOX(w->search_bar), sdone, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(w->search_bar), linked(pv, nx), FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(w->search_bar), w->search_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), w->search_bar, FALSE, FALSE, 0);

	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(v), h, TRUE, TRUE, 0);

	/* The sidebar: thumbnails, contents, or search results. */
	w->side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(w->side, "pdf-side");
	add_class(w->side, "g4-sidebar");
	gtk_widget_set_size_request(w->side, SIDE_W, -1);
	w->b_thumbs = gtk_toggle_button_new_with_label("Thumbnails");
	w->b_toc = gtk_toggle_button_new_with_label("Contents");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_thumbs), TRUE);
	gtk_widget_set_sensitive(w->b_toc, FALSE);
	g_signal_connect(w->b_thumbs, "toggled", G_CALLBACK(on_side_mode), w);
	g_signal_connect(w->b_toc, "toggled", G_CALLBACK(on_side_mode), w);
	GtkWidget *sw = linked(w->b_thumbs, w->b_toc);
	add_class(sw, "side-switch");
	add_class(sw, "g4-segmented");
	gtk_widget_set_halign(sw, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(w->side), sw, FALSE, FALSE, 0);
	w->side_stack = gtk_stack_new();
	GtkWidget *tbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	w->thumbs = gtk_drawing_area_new();
	gtk_widget_add_events(w->thumbs, GDK_BUTTON_PRESS_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
	g_signal_connect(w->thumbs, "draw", G_CALLBACK(draw_thumbs), w);
	g_signal_connect(w->thumbs, "button-press-event", G_CALLBACK(thumbs_press), w);
	g_signal_connect(w->thumbs, "scroll-event", G_CALLBACK(thumbs_scroll), w);
	w->tadj = gtk_adjustment_new(0, 0, 1, 30, 300, 1);
	g_signal_connect(w->tadj, "value-changed", G_CALLBACK(on_tscroll), w);
	w->tbar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, w->tadj);
	gtk_box_pack_start(GTK_BOX(tbox), w->thumbs, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(tbox), w->tbar, FALSE, FALSE, 0);
	gtk_stack_add_named(GTK_STACK(w->side_stack), tbox, "thumbs");
	w->toc = gtk_tree_store_new(2, G_TYPE_STRING, G_TYPE_INT);
	w->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(w->toc));
	gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(w->tree), FALSE);
	GtkCellRenderer *tr = gtk_cell_renderer_text_new();
	g_object_set(tr, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
	gtk_tree_view_append_column(GTK_TREE_VIEW(w->tree), gtk_tree_view_column_new_with_attributes("", tr, "text", 0, NULL));
	gtk_tree_view_set_activate_on_single_click(GTK_TREE_VIEW(w->tree), TRUE);
	g_signal_connect(w->tree, "row-activated", G_CALLBACK(on_toc_row), w);
	GtkWidget *tsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tsw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(tsw), w->tree);
	gtk_stack_add_named(GTK_STACK(w->side_stack), tsw, "toc");
	w->results = gtk_list_box_new();
	g_signal_connect(w->results, "row-activated", G_CALLBACK(on_result), w);
	g_signal_connect(w->results, "row-selected", G_CALLBACK(on_result), w);
	GtkWidget *rsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(rsw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(rsw), w->results);
	gtk_stack_add_named(GTK_STACK(w->side_stack), rsw, "results");
	gtk_box_pack_start(GTK_BOX(w->side), w->side_stack, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(h), w->side, FALSE, FALSE, 0);

	/* The pages, with scroll bars of their own (a long PDF is taller than any window
	 * can be). */
	GtkWidget *grid = gtk_grid_new();
	w->view = gtk_drawing_area_new();
	gtk_widget_set_hexpand(w->view, TRUE);
	gtk_widget_set_vexpand(w->view, TRUE);
	gtk_widget_set_can_focus(w->view, TRUE);
	gtk_widget_add_events(w->view, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK |
			      GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK | GDK_KEY_PRESS_MASK);
	g_signal_connect(w->view, "draw", G_CALLBACK(draw_view), w);
	g_signal_connect(w->view, "size-allocate", G_CALLBACK(on_view_size), w);
	g_signal_connect(w->view, "scroll-event", G_CALLBACK(view_scroll), w);
	g_signal_connect(w->view, "button-press-event", G_CALLBACK(view_press), w);
	g_signal_connect(w->view, "motion-notify-event", G_CALLBACK(view_motion), w);
	g_signal_connect(w->view, "button-release-event", G_CALLBACK(view_release), w);
	w->vadj = gtk_adjustment_new(0, 0, 1, 40, 400, 1);
	w->hadj = gtk_adjustment_new(0, 0, 1, 40, 400, 1);
	g_signal_connect(w->vadj, "value-changed", G_CALLBACK(on_vscroll), w);
	g_signal_connect_swapped(w->hadj, "value-changed", G_CALLBACK(gtk_widget_queue_draw), w->view);
	w->vbar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, w->vadj);
	w->hbar = gtk_scrollbar_new(GTK_ORIENTATION_HORIZONTAL, w->hadj);
	gtk_grid_attach(GTK_GRID(grid), w->view, 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), w->vbar, 1, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), w->hbar, 0, 1, 1, 1);
	gtk_box_pack_start(GTK_BOX(h), grid, TRUE, TRUE, 0);

	gtk_widget_show_all(v);
	gtk_widget_hide(w->search_bar);
	gtk_widget_hide(w->hbar);
	static const DocHooks dh = {on_opened, on_sizes, on_rendered, on_outline, on_found, on_selected,
				    on_changed, on_saved, on_undone};
	g_autofree char *title = g_strdup(w->name);
	gtk_window_set_title(w->win, title);
	w->doc = doc_open(path, &dh, w);
	pdf_actions_add(w);
	gtk_window_present(w->win);
	gtk_widget_grab_focus(w->view);
	if (markup)
		set_markup(w, TRUE);
	const char *t = g_getenv("G4_PDF_TEST");
	if (t && *t) {
		w->test = g_strsplit(t, ",", -1);
		g_timeout_add(1200, test_step, w);
	}
	return TRUE;
}

static gboolean pdf_has_windows(void) { return windows > 0; }

static const PdfModule module = {PDF_MODULE_API, pdf_open, pdf_has_windows};

G_MODULE_EXPORT const PdfModule *g4_pictures_pdf_module(void);

G_MODULE_EXPORT const PdfModule *g4_pictures_pdf_module(void)
{
	return &module;
}

/* The module's own copy of Pictures' "which module" (for opening a Duplicate). */
const PdfModule *pdf_module(GError **error)
{
	(void)error;
	return &module;
}

gboolean is_pdf(const char *path)
{
	return path && g_str_has_suffix(path, ".pdf");
}
