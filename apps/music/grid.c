/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The Albums grid: each album's artwork, large, its title and artist below, in as many
 * columns as fit; a click opens the album's page, Return the chosen one, a right-click
 * its menu. And album artwork at the sizes Music shows it.
 *
 * Made for a 1 GHz G4. The artwork is kept on disk at the grid's own size, 150 pixels
 * (~/.cache/g4linux/music/covers/150/, made once from the album's 256-pixel cover), so a
 * tile is a small JPEG read and decoded with no scaling; that is done by a thread of its
 * own, only for tiles coming into view, newest first, and what it made is kept in memory
 * for the last few screenfuls (about 7 MB). A tile not yet decoded shows a plain square
 * for a moment (drawn once, then copied). Each drawing draws only the tiles in the part being
 * drawn, and each tile's two lines of words are drawn once into a small picture of their own
 * (kept for the last 120 tiles drawn), so scrolling copies pictures and lays out no text:
 * measured on a 1 GHz G4, laying out and drawing words was most of a frame. The grid scrolls
 * by moving the pixels already there (one copy in the X server, which even the GeForce FX and Radeon 9000s
 * do in hardware) and drawing only the strip that comes into view; its scroll bar has a window of its own, so
 * redrawing its slider doesn't make each step's drawing as tall as the view. (In a GtkViewport every step
 * drew the whole view again: on a 1 GHz G4, about 80 ms a step, most of it in the X server.)
 * G4_MUSIC_BLIT=0 draws the whole view at each step instead, for comparing.
 *
 * G4_MUSIC_MEASURE=1 scrolls the grid from top to bottom once it is shown and prints the
 * frame times; G4_MUSIC_DEBUG=1 prints what the artwork thread does.
 */
#include "music.h"
#include <gdk/gdkx.h>
#include <math.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/stat.h>

#define ART 150                  /* the artwork's side in the grid */
#define GAP_MIN 20               /* between columns, at least */
#define GAP_MAX 40
#define MARGIN 26                /* at the left and right */
#define TOP 22
#define TEXT_GAP 7
#define LINE 17
#define ROW (ART + TEXT_GAP + 2 * LINE + 20)
#define KEEP 80                  /* decoded artwork kept in memory (grid size) */

/* ---- Artwork, decoded, kept for a while ---- */

typedef struct {
	cairo_surface_t *s;          /* NULL: there is none (no cover, or it can't be read) */
	guint64 used;
	int size;
} Art;

static GHashTable *arts;         /* "size:key" -> Art* */
static guint64 clock_;

typedef struct {
	char *id, *cover;
	int size;
	cairo_surface_t *out;
} Job;

static GMutex lock;
static GCond cond;
static GQueue wanted = G_QUEUE_INIT;    /* Job*, newest first (the thread's) */
static GAsyncQueue *done;
static GHashTable *pending;             /* ids asked for and not yet back (main thread's) */
static GThread *thread;
static guint done_idle;
static GPtrArray *grids;                /* the grids made, to draw again when artwork comes */

static void art_free(Art *a)
{
	if (a->s)
		cairo_surface_destroy(a->s);
	g_free(a);
}

static void job_free(Job *j)
{
	g_free(j->id);
	g_free(j->cover);
	if (j->out)
		cairo_surface_destroy(j->out);
	g_free(j);
}

static char *art_id(Album *a, int size)
{
	return g_strdup_printf("%d:%s", size, a->key);
}

/* A pixbuf as a cairo surface (RGB24: copied straight onto the screen's surfaces). Words are
 * native-endian 0x00RRGGBB, so this is right on PowerPC and x86 alike. */
static cairo_surface_t *surface_from_pixbuf(GdkPixbuf *p)
{
	int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), n = gdk_pixbuf_get_n_channels(p);
	int rs = gdk_pixbuf_get_rowstride(p);
	const guchar *src = gdk_pixbuf_read_pixels(p);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS)
		return s;
	cairo_surface_flush(s);
	guchar *dst = cairo_image_surface_get_data(s);
	int ds = cairo_image_surface_get_stride(s);
	for (int y = 0; y < h; y++) {
		const guchar *a = src + y * rs;
		guint32 *o = (guint32 *)(dst + y * ds);
		for (int x = 0; x < w; x++, a += n)
			o[x] = (guint32)a[0] << 16 | (guint32)a[1] << 8 | a[2];
	}
	cairo_surface_mark_dirty(s);
	return s;
}

/* The artwork at size, from its file of that size if it is newer than the cover, else made
 * from the cover and saved for next time (the grid's size only). Any thread. */
static cairo_surface_t *make_art(const char *key, const char *cover, int size)
{
	if (!cover)
		return NULL;
	struct stat cs, ts;
	if (stat(cover, &cs) != 0)
		return NULL;
	g_autofree char *dir = NULL, *file = NULL;
	if (size == ART) {
		g_autofree char *cache = lib_cache_dir(), *h = g_compute_checksum_for_string(G_CHECKSUM_MD5, key, -1);
		g_autofree char *sz = g_strdup_printf("%d", size), *name = g_strconcat(h, ".jpg", NULL);
		dir = g_build_filename(cache, "covers", sz, NULL);
		file = g_build_filename(dir, name, NULL);
	}
	g_autoptr(GdkPixbuf) p = NULL;
	if (file && stat(file, &ts) == 0 && ts.st_mtime >= cs.st_mtime)
		p = gdk_pixbuf_new_from_file(file, NULL);
	if (p && (gdk_pixbuf_get_width(p) != size || gdk_pixbuf_get_height(p) != size))
		g_clear_object(&p);
	if (!p) {
		p = gdk_pixbuf_new_from_file_at_scale(cover, size, size, FALSE, NULL);
		if (!p)
			return NULL;
		if (file) {
			g_mkdir_with_parents(dir, 0755);
			g_autofree char *tmp = g_strconcat(file, ".part", NULL);
			if (gdk_pixbuf_save(p, tmp, "jpeg", NULL, "quality", "88", NULL))
				rename(tmp, file);
		}
	}
	return surface_from_pixbuf(p);
}

static gboolean on_done(gpointer u);

static gpointer art_thread(gpointer u)
{
	(void)u;
	for (;;) {
		g_mutex_lock(&lock);
		while (g_queue_is_empty(&wanted))
			g_cond_wait(&cond, &lock);
		Job *j = g_queue_pop_head(&wanted);
		g_mutex_unlock(&lock);
		gint64 t0 = g_get_monotonic_time();
		const char *key = strchr(j->id, ':') + 1;
		j->out = make_art(key, j->cover, j->size);
		if (g_getenv("G4_MUSIC_DEBUG"))
			g_printerr("music: artwork %s: %.1f ms\n", key, (g_get_monotonic_time() - t0) / 1e3);
		g_async_queue_push(done, j);
		g_mutex_lock(&lock);
		if (!done_idle)
			done_idle = g_idle_add_full(G_PRIORITY_DEFAULT, on_done, NULL, NULL);
		g_mutex_unlock(&lock);
	}
	return NULL;
}

static void keep(char *id, cairo_surface_t *s, int size)
{
	Art *a = g_new0(Art, 1);
	a->s = s;
	a->used = ++clock_;
	a->size = size;
	g_hash_table_replace(arts, id, a);
	/* Too many of the grid's size: the least lately used go. */
	guint n = 0;
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, arts);
	while (g_hash_table_iter_next(&it, &k, &v))
		n += ((Art *)v)->size == ART;
	while (n > KEEP) {
		gpointer old = NULL;
		guint64 oldest = G_MAXUINT64;
		g_hash_table_iter_init(&it, arts);
		while (g_hash_table_iter_next(&it, &k, &v))
			if (((Art *)v)->size == ART && ((Art *)v)->used < oldest)
				oldest = ((Art *)v)->used, old = k;
		if (!old)
			break;
		g_hash_table_remove(arts, old);
		n--;
	}
}

static void grid_art_came(const char *id);

static gboolean on_done(gpointer u)
{
	(void)u;
	g_mutex_lock(&lock);
	done_idle = 0;
	g_mutex_unlock(&lock);
	Job *j;
	while ((j = g_async_queue_try_pop(done))) {
		g_hash_table_remove(pending, j->id);
		keep(g_strdup(j->id), j->out, j->size);
		j->out = NULL;
		grid_art_came(j->id);
		job_free(j);
	}
	return G_SOURCE_REMOVE;
}

static void art_init(void)
{
	if (arts)
		return;
	arts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)art_free);
	pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	done = g_async_queue_new();
	grids = g_ptr_array_new();
}

/* Ask the thread for an album's artwork at the grid's size (newest asks first; old asks beyond
 * a few screenfuls are dropped, as they have scrolled away). */
static void want(Album *a)
{
	char *id = art_id(a, ART);
	if (g_hash_table_contains(pending, id)) {
		g_free(id);
		return;
	}
	g_hash_table_add(pending, g_strdup(id));
	Job *j = g_new0(Job, 1);
	j->id = id;
	j->cover = g_strdup(a->cover);
	j->size = ART;
	g_mutex_lock(&lock);
	if (!thread)
		thread = g_thread_new("music-artwork", art_thread, NULL);
	g_queue_push_head(&wanted, j);
	while (g_queue_get_length(&wanted) > 48) {
		Job *old = g_queue_pop_tail(&wanted);
		g_hash_table_remove(pending, old->id);
		job_free(old);
	}
	g_cond_signal(&cond);
	g_mutex_unlock(&lock);
}

/* (decoded at the grid's size and already here: no work) */
static Art *have(Album *a, int size)
{
	g_autofree char *id = art_id(a, size);
	Art *x = arts ? g_hash_table_lookup(arts, id) : NULL;
	if (x)
		x->used = ++clock_;
	return x;
}

cairo_surface_t *art_surface(Album *a, int size)
{
	art_init();
	if (!a || !a->cover)
		return NULL;
	Art *x = have(a, size);
	if (x)
		return x->s;
	cairo_surface_t *s = make_art(a->key, a->cover, size);
	keep(art_id(a, size), s, size);
	return s;
}

void art_forget(Album *a)
{
	if (!arts || !a)
		return;
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, arts);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		const char *c = strchr(k, ':');
		if (c && !strcmp(c + 1, a->key))
			g_hash_table_iter_remove(&it);
	}
}

/* An album with no artwork: a plain square, a little darker than what is around it, a note in
 * the middle (the theme's colours). Drawn once for each size and look, then copied: a scroll
 * through albums not yet decoded draws many. */
typedef struct {
	cairo_surface_t *s;
	int size;
	guint32 key;
} Placeholder;
static Placeholder placeholders[4];

static guint32 rgb_key(const GdkRGBA *c)
{
	return (guint32)(c->red * 255) << 16 | (guint32)(c->green * 255) << 8 | (guint32)(c->blue * 255);
}

void art_placeholder(cairo_t *cr, GtkWidget *w, double x, double y, double size)
{
	GdkRGBA bg, ink;
	ui_colour(w, "g4_content", &bg, 0xffffff);
	ui_colour(w, "g4_text", &ink, 0x1d1d1f);
	int sz = (int)size;
	guint32 key = rgb_key(&bg) ^ rgb_key(&ink) * 31;
	Placeholder *p = NULL;
	for (int i = 0; i < 4 && !p; i++)
		if (placeholders[i].s && placeholders[i].size == sz)
			p = &placeholders[i];
	for (int i = 0; i < 4 && !p; i++)
		if (!placeholders[i].s)
			p = &placeholders[i];
	if (!p)
		p = &placeholders[sz % 4];
	if (!p->s || p->size != sz || p->key != key) {
		if (p->s)
			cairo_surface_destroy(p->s);
		p->s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, sz, sz);
		p->size = sz;
		p->key = key;
		cairo_t *c = cairo_create(p->s);
		cairo_set_source_rgb(c, bg.red * 0.9 + ink.red * 0.1, bg.green * 0.9 + ink.green * 0.1, bg.blue * 0.9 + ink.blue * 0.1);
		cairo_paint(c);
		cairo_set_source_rgba(c, ink.red, ink.green, ink.blue, 0.22);
		glyph_draw(c, "note", sz / 2.0, sz / 2.0, round(sz * 0.42));
		cairo_destroy(c);
	}
	cairo_set_source_surface(cr, p->s, x, y);
	cairo_rectangle(cr, x, y, sz, sz);
	cairo_fill(cr);
}

/* ---- An album's artwork as a widget (album pages, artists) ---- */

static gboolean on_art_view_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	Album *a = g_object_get_data(G_OBJECT(w), "album");
	int size = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "size"));
	cairo_surface_t *s = a ? art_surface(a, size) : NULL;
	if (s) {
		cairo_set_source_surface(cr, s, 0, 0);
		cairo_paint(cr);
	} else {
		art_placeholder(cr, w, 0, 0, size);
	}
	GdkRGBA ink;
	ui_colour(w, "g4_text", &ink, 0x1d1d1f);
	cairo_set_source_rgba(cr, ink.red, ink.green, ink.blue, 0.10);
	cairo_set_line_width(cr, 1);
	cairo_rectangle(cr, 0.5, 0.5, size - 1, size - 1);
	cairo_stroke(cr);
	return FALSE;
}

GtkWidget *art_view_new(int size)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, size, size);
	gtk_widget_set_halign(d, GTK_ALIGN_START);
	gtk_widget_set_valign(d, GTK_ALIGN_START);
	g_object_set_data(G_OBJECT(d), "size", GINT_TO_POINTER(size));
	g_signal_connect(d, "draw", G_CALLBACK(on_art_view_draw), NULL);
	return d;
}

void art_view_set(GtkWidget *v, Album *a)
{
	g_object_set_data(G_OBJECT(v), "album", a);
	gtk_widget_queue_draw(v);
}

/* ---- The grid ---- */

#define KEEP_WORDS 120          /* tiles whose words are kept drawn */
#define WORDS_H (2 * LINE + 2)

typedef struct {
	cairo_surface_t *img;        /* the title and artist, drawn on the grid's colour, or NULL */
	guint64 used;
} Words;

typedef struct {
	GtkWidget *sw, *area, *bar;  /* sw: the box holding the area and its scroll bar */
	GtkAdjustment *vadj;
	double top;                  /* how far down the view is scrolled (the adjustment's value, whole pixels) */
	gboolean blit;
	GC gc;
	GPtrArray *albums;           /* Album*, not owned */
	GHashTable *index;           /* id at the grid's size -> tile index + 1 */
	Words *words;                /* per album, drawn when first shown */
	int nwords;                  /* how many are drawn now */
	guint64 words_clock;
	int cols, gap, rows, width, height;
	int sel, press;
	guint gen;                   /* the library's generation the albums are from */
	guint resize_id;
	/* measuring */
	gint64 frame_t, began_real, began_mono;
	double began_cpu;
	GArray *frames;
	guint measure_id;
} Grid;

static void words_clear(Grid *g)
{
	for (guint i = 0; g->words && g->albums && i < g->albums->len; i++)
		g_clear_pointer(&g->words[i].img, cairo_surface_destroy);
	g_clear_pointer(&g->words, g_free);
	g->nwords = 0;
}

static void tile_rect(Grid *g, int i, GdkRectangle *r)
{
	int row = i / g->cols, col = i % g->cols;
	r->x = MARGIN + col * (ART + g->gap);
	r->y = TOP + row * ROW;
	r->width = ART;
	r->height = ART + TEXT_GAP + 2 * LINE;
}

static int tile_at(Grid *g, double x, double y)
{
	if (!g->albums || !g->cols)
		return -1;
	int col = (int)floor((x - MARGIN) / (ART + g->gap)), row = (int)floor((y - TOP) / ROW);
	if (col < 0 || col >= g->cols || row < 0)
		return -1;
	int i = row * g->cols + col;
	GdkRectangle r;
	tile_rect(g, i, &r);
	if (i >= (int)g->albums->len || x > r.x + r.width || y > r.y + r.height)
		return -1;
	return i;
}

static void layout_for(Grid *g, int width)
{
	int avail = width - 2 * MARGIN;
	int cols = MAX(1, (avail + GAP_MIN) / (ART + GAP_MIN));
	int gap = cols > 1 ? (avail - cols * ART) / (cols - 1) : 0;
	g->cols = cols;
	g->gap = CLAMP(gap, GAP_MIN, GAP_MAX);
	int n = g->albums ? (int)g->albums->len : 0;
	g->rows = (n + cols - 1) / cols;
	g->width = width;
}

static int wanted_height(Grid *g)
{
	return TOP + g->rows * ROW + 8;
}

/* The scroll bar's range: the grid's height against the view's */
static gboolean apply_height(gpointer u)
{
	Grid *g = u;
	g->resize_id = 0;
	int h = wanted_height(g), page = gtk_widget_get_allocated_height(g->area);
	g->height = h;
	double top = CLAMP(g->top, 0, MAX(0, h - page));
	gtk_adjustment_configure(g->vadj, top, 0, MAX(h, page), 48, MAX(1, page * 0.9), page);
	gtk_widget_set_visible(g->bar, h > page);
	return G_SOURCE_REMOVE;
}

static void on_area_allocate(GtkWidget *w, GdkRectangle *a, Grid *g)
{
	(void)w;
	if (a->width != g->width)
		layout_for(g, a->width);
	if (!g->resize_id)
		g->resize_id = g_idle_add(apply_height, g);
}

/* Scrolled: the pixels already drawn moved up or down (in the X server), only the strip that comes in drawn */
static void prefetch(Grid *g, double top, gboolean down);
static void on_value(GtkAdjustment *v, Grid *g)
{
	double nv = round(gtk_adjustment_get_value(v));
	int dy = (int)(nv - g->top);
	gboolean down = dy > 0;
	g->top = nv;
	GdkWindow *w = gtk_widget_get_window(g->area);
	if (!dy || !w)
		return;
	int W = gtk_widget_get_allocated_width(g->area), H = gtk_widget_get_allocated_height(g->area);
	GdkWindow *top = gdk_window_get_toplevel(w);
	int x0, y0;
	gboolean can = g->blit && abs(dy) < H && GDK_IS_X11_WINDOW(top) &&
		       gtk_widget_translate_coordinates(g->area, gtk_widget_get_toplevel(g->area), 0, 0, &x0, &y0);
	/* (not over anything else of the window's: a popover over the grid would be copied with it) */
	for (GList *c = can ? gdk_window_peek_children(top) : NULL; c && can; c = c->next) {
		GdkWindow *o = c->data;
		if (o == w || !gdk_window_is_visible(o) || gdk_window_get_window_type(o) == GDK_WINDOW_CHILD)
			continue;
		int ox, oy;
		gdk_window_get_position(o, &ox, &oy);
		GdkRectangle a = {x0, y0, W, H}, b = {ox, oy, gdk_window_get_width(o), gdk_window_get_height(o)};
		can = !gdk_rectangle_intersect(&a, &b, NULL);
	}
	if (!can) {
		gtk_widget_queue_draw(g->area);
	} else {
		/* The grid's pixels moved where they are, in the window (in the X server: a copy even the G4's chips do
		 * in hardware), then only the strip that comes in drawn. (GTK 3 only marks the area to draw again, and a
		 * GtkViewport draws the whole view each step.) What is waiting to be drawn is taken out first and put
		 * back moved, so nothing stale is copied. */
		cairo_region_t *pending = gdk_window_get_update_area(w);
		Display *dpy = GDK_WINDOW_XDISPLAY(top);
		Window xid = GDK_WINDOW_XID(top);
		if (!g->gc) {
			XGCValues gv = {.graphics_exposures = True};   /* (parts off screen come back as exposes) */
			g->gc = XCreateGC(dpy, xid, GCGraphicsExposures, &gv);
		}
		int n = abs(dy);
		XCopyArea(dpy, xid, xid, g->gc, x0, y0 + (down ? n : 0), W, H - n, x0, y0 + (down ? 0 : n));
		GdkRectangle strip = {0, down ? H - n : 0, W, n};
		gdk_window_invalidate_rect(w, &strip, FALSE);
		if (pending) {
			cairo_region_translate(pending, 0, -dy);
			gdk_window_invalidate_region(w, pending, FALSE);
			cairo_region_destroy(pending);
		}
	}
	prefetch(g, nv, down);
}

/* The wheel, a touchpad's two fingers */
static gboolean on_area_scroll(GtkWidget *w, GdkEventScroll *e, Grid *g)
{
	(void)w;
	double page = gtk_adjustment_get_page_size(g->vadj), unit = pow(MAX(page, 1), 2.0 / 3.0), dy;
	if (e->direction == GDK_SCROLL_SMOOTH) {
		double dx;
		gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
		dy *= unit;
	} else if (e->direction == GDK_SCROLL_UP || e->direction == GDK_SCROLL_DOWN) {
		dy = e->direction == GDK_SCROLL_UP ? -unit : unit;
	} else {
		return FALSE;
	}
	double max = gtk_adjustment_get_upper(g->vadj) - page;
	gtk_adjustment_set_value(g->vadj, CLAMP(g->top + dy, 0, MAX(0, max)));
	return TRUE;
}

static PangoLayout *words_layout(GtkWidget *w, const char *s, int weight)
{
	PangoLayout *l = gtk_widget_create_pango_layout(w, s ? s : "");
	PangoFontDescription *d = pango_font_description_from_string("Inter");
	pango_font_description_set_absolute_size(d, 13 * PANGO_SCALE);
	pango_font_description_set_weight(d, weight);
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	pango_layout_set_width(l, ART * PANGO_SCALE);
	pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	pango_layout_set_single_paragraph_mode(l, TRUE);
	return l;
}

/* A tile's two lines, drawn once on the grid's own colour (an opaque picture: copied, not blended) */
static cairo_surface_t *words_image(GtkWidget *w, Album *a, const GdkRGBA *bg, const GdkRGBA *ink, const GdkRGBA *ink2)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, ART, WORDS_H);
	cairo_t *c = cairo_create(s);
	gdk_cairo_set_source_rgba(c, bg);
	cairo_paint(c);
	PangoLayout *l = words_layout(w, a->title, 400);
	gdk_cairo_set_source_rgba(c, ink);
	cairo_move_to(c, 0, 0);
	pango_cairo_show_layout(c, l);
	g_object_unref(l);
	l = words_layout(w, a->artist, 400);
	gdk_cairo_set_source_rgba(c, ink2);
	cairo_move_to(c, 0, LINE);
	pango_cairo_show_layout(c, l);
	g_object_unref(l);
	cairo_destroy(c);
	return s;
}

/* More than KEEP_WORDS drawn: the least lately shown go */
static void words_trim(Grid *g)
{
	while (g->nwords > KEEP_WORDS) {
		int old = -1;
		guint64 oldest = G_MAXUINT64;
		for (guint i = 0; i < g->albums->len; i++)
			if (g->words[i].img && g->words[i].used < oldest)
				oldest = g->words[i].used, old = i;
		if (old < 0)
			break;
		g_clear_pointer(&g->words[old].img, cairo_surface_destroy);
		g->nwords--;
	}
}

static gboolean on_area_draw(GtkWidget *w, cairo_t *cr, Grid *g)
{
	gint64 t0 = g_get_monotonic_time();
	GdkRectangle clip;
	if (!gdk_cairo_get_clip_rectangle(cr, &clip))
		return FALSE;
	/* (from here in the grid's own coordinates: the view's, plus how far it is scrolled) */
	cairo_translate(cr, 0, -g->top);
	clip.y += (int)g->top;
	GdkRGBA bg, ink, ink2, accent;
	ui_colour(w, "g4_content", &bg, 0xffffff);
	ui_colour(w, "g4_text", &ink, 0x1d1d1f);
	ui_colour(w, "g4_text_secondary", &ink2, 0x6e6e73);
	ui_colour(w, "g4_accent", &accent, 0x007aff);
	gdk_cairo_set_source_rgba(cr, &bg);
	cairo_paint(cr);
	if (!g->albums || !g->albums->len || !g->cols)
		return FALSE;
	if (!g->words)
		g->words = g_new0(Words, g->albums->len);
	int n = g->albums->len;
	int r0 = MAX(0, (clip.y - TOP) / ROW), r1 = MIN(g->rows - 1, (clip.y + clip.height - TOP) / ROW);
	gboolean focus = gtk_widget_has_focus(w);
	int drawn = 0;
	for (int row = r0; row <= r1; row++)
		for (int col = 0; col < g->cols; col++) {
			int i = row * g->cols + col;
			if (i >= n)
				break;
			GdkRectangle r, x;
			tile_rect(g, i, &r);
			if (!gdk_rectangle_intersect(&r, &clip, &x))
				continue;
			drawn++;
			Album *a = g->albums->pdata[i];
			/* the artwork, if the part drawn reaches it */
			if (clip.y < r.y + ART) {
				Art *art = a->cover ? have(a, ART) : NULL;
				if (art && art->s) {
					cairo_set_source_surface(cr, art->s, r.x, r.y);
					cairo_rectangle(cr, r.x, r.y, ART, ART);
					cairo_fill(cr);
				} else {
					art_placeholder(cr, w, r.x, r.y, ART);
					if (a->cover && !art)
						want(a);
				}
				/* a hairline round it: four filled strips (cheaper than a stroked path) */
				cairo_set_source_rgba(cr, ink.red, ink.green, ink.blue, 0.10);
				cairo_rectangle(cr, r.x, r.y, ART, 1);
				cairo_rectangle(cr, r.x, r.y + ART - 1, ART, 1);
				cairo_rectangle(cr, r.x, r.y + 1, 1, ART - 2);
				cairo_rectangle(cr, r.x + ART - 1, r.y + 1, 1, ART - 2);
				cairo_fill(cr);
				if (i == g->sel && focus) {
					gdk_cairo_set_source_rgba(cr, &accent);
					cairo_set_line_width(cr, 3);
					cairo_rectangle(cr, r.x - 1.5, r.y - 1.5, ART + 3, ART + 3);
					cairo_stroke(cr);
				}
			}
			/* the words */
			if (clip.y + clip.height > r.y + ART) {
				Words *wd = &g->words[i];
				if (!wd->img) {
					wd->img = words_image(w, a, &bg, &ink, &ink2);
					g->nwords++;
				}
				wd->used = ++g->words_clock;
				cairo_set_source_surface(cr, wd->img, r.x, r.y + ART + TEXT_GAP);
				cairo_rectangle(cr, r.x, r.y + ART + TEXT_GAP, ART, WORDS_H);
				cairo_fill(cr);
			}
		}
	words_trim(g);
	if (g->frames) {
		gint64 t = g_get_monotonic_time();
		double f[3] = {(t - t0) / 1e3, drawn, clip.height};
		g_array_append_vals(g->frames, f, 3);
	}
	return FALSE;
}

static void grid_art_came(const char *id)
{
	for (guint k = 0; grids && k < grids->len; k++) {
		Grid *g = grids->pdata[k];
		int i = GPOINTER_TO_INT(g->index ? g_hash_table_lookup(g->index, id) : NULL) - 1;
		if (i < 0 || !g->cols)
			continue;
		GdkRectangle r;
		tile_rect(g, i, &r);
		gtk_widget_queue_draw_area(g->area, r.x - 2, r.y - 2 - (int)g->top, ART + 4, ART + 4);
	}
}

static void select_tile(Grid *g, int i)
{
	if (!g->albums || !g->albums->len)
		return;
	i = CLAMP(i, 0, (int)g->albums->len - 1);
	GdkRectangle r;
	if (g->sel >= 0 && g->cols) {
		tile_rect(g, g->sel, &r);
		gtk_widget_queue_draw_area(g->area, r.x - 3, r.y - 3 - (int)g->top, ART + 6, ART + 6);
	}
	g->sel = i;
	if (!g->cols)
		return;
	tile_rect(g, i, &r);
	gtk_widget_queue_draw_area(g->area, r.x - 3, r.y - 3 - (int)g->top, ART + 6, ART + 6);
	GtkAdjustment *v = g->vadj;
	double top = gtk_adjustment_get_value(v), page = gtk_adjustment_get_page_size(v);
	if (r.y - TOP < top)
		gtk_adjustment_set_value(v, MAX(0, r.y - TOP));
	else if (r.y + r.height + 20 > top + page)
		gtk_adjustment_set_value(v, r.y + r.height + 20 - page);
}

static gboolean on_area_press(GtkWidget *w, GdkEventButton *e, Grid *g)
{
	if (e->type != GDK_BUTTON_PRESS)
		return FALSE;
	gtk_widget_grab_focus(w);
	int i = tile_at(g, e->x, e->y + g->top);
	g->press = i;
	if (i < 0)
		return TRUE;
	select_tile(g, i);
	if (e->button == 3) {
		g->press = -1;
		ui_album_menu(g->albums->pdata[i], (GdkEvent *)e);
	}
	return TRUE;
}

static gboolean on_area_release(GtkWidget *w, GdkEventButton *e, Grid *g)
{
	(void)w;
	if (e->button != 1)
		return FALSE;
	int i = tile_at(g, e->x, e->y + g->top);
	if (i >= 0 && i == g->press)
		ui_open_album(g->albums->pdata[i]);
	g->press = -1;
	return TRUE;
}

static gboolean on_area_key(GtkWidget *w, GdkEventKey *e, Grid *g)
{
	(void)w;
	if (!g->albums || !g->albums->len || (e->state & gtk_accelerator_get_default_mod_mask()))
		return FALSE;
	int s = g->sel < 0 ? 0 : g->sel;
	switch (e->keyval) {
	case GDK_KEY_Left: select_tile(g, s - 1); return TRUE;
	case GDK_KEY_Right: select_tile(g, g->sel < 0 ? 0 : s + 1); return TRUE;
	case GDK_KEY_Up: select_tile(g, s - g->cols); return TRUE;
	case GDK_KEY_Down: select_tile(g, g->sel < 0 ? 0 : s + g->cols); return TRUE;
	case GDK_KEY_Home: select_tile(g, 0); return TRUE;
	case GDK_KEY_End: select_tile(g, g->albums->len - 1); return TRUE;
	case GDK_KEY_Return: case GDK_KEY_KP_Enter:
		if (g->sel >= 0)
			ui_open_album(g->albums->pdata[g->sel]);
		return TRUE;
	default: return FALSE;
	}
}

static gboolean on_focus_change(GtkWidget *w, GdkEvent *e, Grid *g)
{
	(void)e;
	if (g->sel >= 0 && g->cols) {
		GdkRectangle r;
		tile_rect(g, g->sel, &r);
		gtk_widget_queue_draw_area(w, r.x - 3, r.y - 3 - (int)g->top, ART + 6, ART + 6);
	}
	return FALSE;
}

static void on_style(GtkWidget *w, Grid *g)
{
	(void)w;
	/* (another font, perhaps: lay the words out again when next drawn) */
	words_clear(g);
	gtk_widget_queue_draw(g->area);
}

/* Ahead of the scroll: the row below (or above) what shows, asked for before it shows. */
static void prefetch(Grid *g, double top, gboolean down)
{
	double page = gtk_adjustment_get_page_size(g->vadj);
	if (!g->albums || !g->cols)
		return;
	int row = down ? (int)((top + page - TOP) / ROW) + 1 : (int)((top - TOP) / ROW) - 1;
	if (row < 0 || row >= g->rows)
		return;
	for (int c = 0; c < g->cols; c++) {
		int i = row * g->cols + c;
		if (i >= (int)g->albums->len)
			break;
		Album *a = g->albums->pdata[i];
		if (a->cover && !have(a, ART))
			want(a);
	}
}

static void on_grid_destroy(GtkWidget *w, Grid *g)
{
	(void)w;
	if (g->gc && gtk_widget_get_realized(g->area))
		XFreeGC(GDK_WINDOW_XDISPLAY(gdk_window_get_toplevel(gtk_widget_get_window(g->area))), g->gc);
	g_ptr_array_remove(grids, g);
	if (g->resize_id)
		g_source_remove(g->resize_id);
	if (g->measure_id)
		g_source_remove(g->measure_id);
	words_clear(g);
	if (g->albums)
		g_ptr_array_unref(g->albums);
	if (g->index)
		g_hash_table_unref(g->index);
	if (g->frames)
		g_array_unref(g->frames);
	g_free(g);
}

static void on_bar_realize(GtkWidget *w, gpointer u)
{
	(void)u;
	gdk_window_ensure_native(gtk_widget_get_window(w));
}

GtkWidget *grid_new(void)
{
	art_init();
	Grid *g = g_new0(Grid, 1);
	g->sel = g->press = -1;
	g->blit = g_strcmp0(g_getenv("G4_MUSIC_BLIT"), "0") != 0;
	g->sw = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(g->sw), "g4-content");
	g->vadj = gtk_adjustment_new(0, 0, 1, 48, 100, 1);
	g->area = gtk_drawing_area_new();
	gtk_widget_set_size_request(g->area, ART + 2 * MARGIN, 120);
	gtk_widget_set_hexpand(g->area, TRUE);
	gtk_widget_set_vexpand(g->area, TRUE);
	gtk_widget_set_can_focus(g->area, TRUE);
	gtk_widget_add_events(g->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_KEY_PRESS_MASK | GDK_FOCUS_CHANGE_MASK |
					       GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
	g_signal_connect(g->area, "draw", G_CALLBACK(on_area_draw), g);
	g_signal_connect(g->area, "size-allocate", G_CALLBACK(on_area_allocate), g);
	g_signal_connect(g->area, "button-press-event", G_CALLBACK(on_area_press), g);
	g_signal_connect(g->area, "button-release-event", G_CALLBACK(on_area_release), g);
	g_signal_connect(g->area, "scroll-event", G_CALLBACK(on_area_scroll), g);
	g_signal_connect(g->area, "key-press-event", G_CALLBACK(on_area_key), g);
	g_signal_connect(g->area, "focus-in-event", G_CALLBACK(on_focus_change), g);
	g_signal_connect(g->area, "focus-out-event", G_CALLBACK(on_focus_change), g);
	g_signal_connect(g->area, "style-updated", G_CALLBACK(on_style), g);
	g_signal_connect(g->vadj, "value-changed", G_CALLBACK(on_value), g);
	/* The scroll bar in a window of its own: its slider is drawn again at every step, and drawn in the grid's
	 * window it would make each step's drawing as tall as the view (GTK draws the box round all that changed) */
	GtkWidget *sb = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, g->vadj);
	gtk_widget_show(sb);
	g->bar = gtk_event_box_new();
	gtk_event_box_set_visible_window(GTK_EVENT_BOX(g->bar), TRUE);
	gtk_container_add(GTK_CONTAINER(g->bar), sb);
	g_signal_connect(g->bar, "realize", G_CALLBACK(on_bar_realize), NULL);
	gtk_widget_set_no_show_all(g->bar, TRUE);
	gtk_box_pack_start(GTK_BOX(g->sw), g->area, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(g->sw), g->bar, FALSE, FALSE, 0);
	g_object_set_data(G_OBJECT(g->sw), "grid", g);
	g_signal_connect(g->sw, "destroy", G_CALLBACK(on_grid_destroy), g);
	g_ptr_array_add(grids, g);
	return g->sw;
}

static Grid *grid_of(GtkWidget *sw)
{
	return g_object_get_data(G_OBJECT(sw), "grid");
}

void grid_set(GtkWidget *sw, GPtrArray *albums)
{
	Grid *g = grid_of(sw);
	Album *was = g->sel >= 0 && g->albums && g->sel < (int)g->albums->len ? g->albums->pdata[g->sel] : NULL;
	gboolean same = g->albums && albums && g->gen == lib_generation && g->albums->len == albums->len &&
			!memcmp(g->albums->pdata, albums->pdata, albums->len * sizeof(gpointer));
	if (same)
		return;
	if (g->gen != lib_generation)
		was = NULL;
	g->gen = lib_generation;
	words_clear(g);
	if (g->albums)
		g_ptr_array_unref(g->albums);
	g->albums = albums ? g_ptr_array_ref(albums) : NULL;
	if (g->index)
		g_hash_table_unref(g->index);
	g->index = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g->sel = -1;
	for (guint i = 0; g->albums && i < g->albums->len; i++) {
		Album *a = g->albums->pdata[i];
		g_hash_table_insert(g->index, art_id(a, ART), GINT_TO_POINTER(i + 1));
		if (a == was)
			g->sel = i;
	}
	layout_for(g, g->width ? g->width : gtk_widget_get_allocated_width(g->area));
	g->top = 0;
	apply_height(g);
	gtk_adjustment_set_value(g->vadj, 0);
	gtk_widget_queue_draw(g->area);
}

void grid_cover_changed(GtkWidget *sw, Album *a)
{
	Grid *g = grid_of(sw);
	art_forget(a);
	g_autofree char *id = art_id(a, ART);
	g_hash_table_remove(pending, id);
	grid_art_came(id);
	(void)g;
}

Album *grid_selected(GtkWidget *sw)
{
	Grid *g = grid_of(sw);
	return g->albums && g->sel >= 0 && g->sel < (int)g->albums->len ? g->albums->pdata[g->sel] : NULL;
}

GtkWidget *grid_area(GtkWidget *sw)
{
	return grid_of(sw)->area;
}

void grid_show(GtkWidget *sw, Album *a)
{
	Grid *g = grid_of(sw);
	for (guint i = 0; g->albums && i < g->albums->len; i++)
		if (g->albums->pdata[i] == a) {
			select_tile(g, i);
			return;
		}
}

/* ---- Measuring: scroll top to bottom at 40 px a frame, as a fast flick would, and say how long each
 * frame's drawing took (the grid's own drawing; GTK's copy of what was drawn before is on top) ---- */

/* This process's processor time so far (all its threads), in seconds */
static double cpu_seconds(void)
{
	struct rusage ru;
	getrusage(RUSAGE_SELF, &ru);
	return ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
}

static gboolean measure_step(gpointer u)
{
	Grid *g = u;
	GtkAdjustment *v = g->vadj;
	double top = gtk_adjustment_get_value(v), max = gtk_adjustment_get_upper(v) - gtk_adjustment_get_page_size(v);
	gint64 now = g_get_monotonic_time();
	if (!g->frame_t && (max <= 0 || g->cols < 1 || g->height != wanted_height(g)))
		return G_SOURCE_CONTINUE;          /* (not laid out yet) */
	if (!g->frame_t) {
		g->began_real = g_get_real_time();
		g->began_mono = now;
		g->began_cpu = cpu_seconds();
	}
	if (g->frame_t) {
		double f[3] = {-(now - g->frame_t) / 1e3, 0, 0};   /* (negative: the time from one step to the next) */
		g_array_append_vals(g->frames, f, 3);
	}
	g->frame_t = now;
	if (top >= max - 0.5) {
		/* Done: what each frame cost */
		int nd = 0, ns = 0, slow = 0, worst_at = -1, dworst_at = -1;
		double sum = 0, worst = 0, ssum = 0, sworst = 0, tiles = 0, cliph = 0;
		for (guint i = 0; i < g->frames->len / 3; i++) {
			double *f = &g_array_index(g->frames, double, i * 3);
			if (f[0] >= 0) {
				nd++, sum += f[0], tiles += f[1], cliph += f[2];
				if (f[0] > worst)
					worst = f[0], dworst_at = ns;
			} else {
				ns++, ssum += -f[0];
				slow += -f[0] > 33;
				if (-f[0] > sworst)
					sworst = -f[0], worst_at = ns;
			}
		}
		g_print("music: steps over 33 ms: %d; the slowest step was number %d, the slowest drawing at step %d\n", slow,
			worst_at, dworst_at);
		double wall = (now - g->began_mono) / 1e6;
		g_print("music: scroll from %.3f to %.3f (seconds since 1970): %.2f s, this process's processor time %.2f s (%.0f%%)\n",
			g->began_real / 1e6, g_get_real_time() / 1e6, wall, cpu_seconds() - g->began_cpu,
			wall > 0 ? 100 * (cpu_seconds() - g->began_cpu) / wall : 0);
		g_print("music: grid of %u albums (%d columns, %d rows), scrolled %.0f px in %d steps\n", g->albums->len, g->cols,
			g->rows, max, ns);
		g_print("music: drawing: %d draws, %.2f ms on average, %.2f ms at worst, %.1f tiles a draw, %.0f px tall on average\n",
			nd, nd ? sum / nd : 0, worst, nd ? tiles / nd : 0, nd ? cliph / nd : 0);
		g_print("music: step to step (drawing, copying and the artwork thread together): %.2f ms on average, %.2f ms at worst\n",
			ns ? ssum / ns : 0, sworst);
		g_array_set_size(g->frames, 0);
		g_clear_pointer(&g->frames, g_array_unref);
		g->measure_id = 0;
		return G_SOURCE_REMOVE;
	}
	gtk_adjustment_set_value(v, MIN(max, top + 40));
	return G_SOURCE_CONTINUE;
}

void grid_measure(GtkWidget *sw)
{
	Grid *g = grid_of(sw);
	if (g->measure_id || !g->albums)
		return;
	g->frames = g_array_new(FALSE, FALSE, sizeof(double));
	g->frame_t = 0;
	gtk_adjustment_set_value(g->vadj, 0);
	/* (every 16 ms: 60 a second, as fast as a screen shows them) */
	g->measure_id = g_timeout_add(16, measure_step, g);
}
