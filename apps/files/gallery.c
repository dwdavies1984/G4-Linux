/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Gallery view, the modern Finder's replacement for Cover Flow: the chosen item large, a strip
 * of small pictures of the rest along the bottom (the chosen one lit and kept in
 * view), and the preview pane at the right (preview.c).
 *
 * Made for holding an arrow key down on a 1 GHz G4:
 *  - The strip is drawn here from small plain previews (thumbs.c, STRIP_PX square),
 *    asked for only as they come into view, newest first.
 *  - The large picture is, in order of what is at hand: one decoded at the size it is
 *    shown (sharp; kept for the last CACHE_KEEP items), the 256-pixel preview from the
 *    thumbnail cache, the strip's small one scaled up, or the item's icon. Nothing is
 *    decoded while the choice keeps moving: once it rests for REST_MS, the big preview
 *    is asked for and the picture is decoded at display size in a thread of its own
 *    (JPEG scales while it decodes; a PDF's first page is drawn by mutool to fit), and
 *    then its neighbours, so stepping one at a time finds them ready.
 *  - Choosing costs a redraw of the strip and the picture, both plain copies or one
 *    scale of a small picture: no decoding, no layout of text.
 *
 * The choice is each Entry's sel bit, as in Icons, so it carries from one to the other.
 * --fps prints the first paint, steps a second while moving, the time from a step to
 * its picture, and how long until a picture is sharp.
 */
#include "files.h"
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

#define STRIP_PX 50       /* the strip's pictures */
#define CELL_W 62
#define STRIP_H 74
#define PAD 24            /* round the large picture */
#define REST_MS 90
#define CACHE_KEEP 5
#define CMD_MASK (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)

typedef struct {
	char *key;            /* path and time: a changed file is another key */
	cairo_surface_t *s;
	int bw, bh;           /* the room it was made for */
} Big;

struct Gallery {
	Win *w;
	guint id;
	GtkWidget *box, *left, *area, *strip;
	Preview *pane;
	GtkTreeModel *model;
	gulong sig[4];
	GPtrArray *rows;
	gboolean dirty;
	int cur, anchor;
	Entry *cur_e;         /* compared, never followed, after the rows change */
	double sx;            /* how far the strip is scrolled */
	guint rest_id;
	GQueue cache;         /* Big, newest first */
	Entry *big_e;         /* the 256-pixel preview made a surface, for the item shown */
	GdkPixbuf *big_pb;
	cairo_surface_t *big_s;
	int press_i;
	/* --fps */
	gint64 shown_at, step_at, chosen_at;
	gboolean painted, sharp_said;
	int steps, frames;
	double lat_sum, lat_max, draw_sum;
	gint64 stats_since;
};

static GHashTable *galleries;    /* id -> Gallery, for the decoder's answers */
static guint next_id = 1;

/* ---- Decoding at display size, in a thread ---- */

typedef struct {
	guint gid, epoch, seq;
	char *path, *type, *key;
	int bw, bh;
	cairo_surface_t *result;
} Job;

static GThreadPool *pool;
static GMutex epoch_lock;
static GHashTable *epochs;       /* gallery id -> the newest batch of jobs it wants */
static guint job_seq;

static void job_free(Job *j)
{
	g_free(j->path);
	g_free(j->type);
	g_free(j->key);
	if (j->result)
		cairo_surface_destroy(j->result);
	g_free(j);
}

static gboolean job_wanted(Job *j)
{
	g_mutex_lock(&epoch_lock);
	gboolean r = epochs && GPOINTER_TO_UINT(g_hash_table_lookup(epochs, GUINT_TO_POINTER(j->gid))) == j->epoch;
	g_mutex_unlock(&epoch_lock);
	return r;
}

int media_jpeg_orientation(const char *path, goffset *where, gboolean *big_endian);

static GdkPixbuf *decode(Job *j)
{
	GdkPixbuf *pb = NULL;
	if (!strcmp(j->type, "application/pdf")) {
		char *out = g_strdup_printf("%s/gallery-%u.png", temp_dir(), j->epoch);
		char w[16], h[16];
		snprintf(w, sizeof w, "%d", j->bw);
		snprintf(h, sizeof h, "%d", j->bh);
		const char *argv[] = {"mutool", "draw", "-o", out, "-w", w, "-h", h, "-F", "png", j->path, "1", NULL};
		int status = -1;
		if (g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL,
				 NULL, NULL, NULL, &status, NULL) &&
		    g_spawn_check_wait_status(status, NULL))
			pb = gdk_pixbuf_new_from_file(out, NULL);
		g_remove(out); /* this run's own scratch file */
		g_free(out);
	} else {
		int w = 0, h = 0;
		if (!gdk_pixbuf_get_file_info(j->path, &w, &h))
			return NULL;
		gboolean jpeg = !strcmp(j->type, "image/jpeg");
		if (w > 0 && h > 0 && (gint64)w * h > (jpeg ? 80000000 : 24000000))
			return NULL;
		/* A square box of the larger side: a turned photo still fits once upright. */
		int box = MAX(j->bw, j->bh);
		pb = w > box || h > box || w <= 0 ? gdk_pixbuf_new_from_file_at_scale(j->path, box, box, TRUE, NULL)
						  : gdk_pixbuf_new_from_file(j->path, NULL);
		if (pb) {
			GdkPixbuf *o = gdk_pixbuf_apply_embedded_orientation(pb);
			g_object_unref(pb);
			pb = o;
		}
	}
	if (pb) {
		int pw = gdk_pixbuf_get_width(pb), ph = gdk_pixbuf_get_height(pb);
		if (pw > j->bw || ph > j->bh) {
			double k = MIN((double)j->bw / pw, (double)j->bh / ph);
			GdkPixbuf *s = gdk_pixbuf_scale_simple(pb, MAX(1, (int)(pw * k + .5)), MAX(1, (int)(ph * k + .5)), GDK_INTERP_BILINEAR);
			g_object_unref(pb);
			pb = s;
		}
	}
	return pb;
}

static gboolean deliver(gpointer p);

static void work(gpointer data, gpointer u)
{
	(void)u;
	Job *j = data;
	if (job_wanted(j)) {
		GdkPixbuf *pb = decode(j);
		if (pb) {
			j->result = surface_from_pixbuf(pb);
			g_object_unref(pb);
		}
	}
	g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, deliver, j, NULL);
}

static int jobs_in_order(gconstpointer a, gconstpointer b, gpointer u)
{
	(void)u;
	/* The newest ask first; within one, in the order asked (the chosen item, then its
	 * neighbours). */
	const Job *x = a, *y = b;
	if (x->epoch != y->epoch)
		return x->epoch > y->epoch ? -1 : 1;
	return (x->seq > y->seq) - (x->seq < y->seq);
}

static char *key_for(Entry *e)
{
	return g_strdup_printf("%s\n%" G_GINT64_FORMAT, e->base, e->mtime);
}

static Big *cache_find(Gallery *g, Entry *e)
{
	char *k = key_for(e);
	Big *found = NULL;
	for (GList *l = g->cache.head; l && !found; l = l->next)
		if (!strcmp(((Big *)l->data)->key, k))
			found = l->data;
	g_free(k);
	return found;
}

static void big_free(Big *b)
{
	g_free(b->key);
	cairo_surface_destroy(b->s);
	g_free(b);
}

static void room(Gallery *g, int *bw, int *bh)
{
	*bw = MIN(1200, MAX(32, gtk_widget_get_allocated_width(g->area) - 2 * PAD));
	*bh = MIN(900, MAX(32, gtk_widget_get_allocated_height(g->area) - 2 * PAD));
}

static gboolean deliver(gpointer p)
{
	Job *j = p;
	Gallery *g = galleries ? g_hash_table_lookup(galleries, GUINT_TO_POINTER(j->gid)) : NULL;
	if (g && j->result) {
		Big *b = g_new0(Big, 1);
		b->key = g_strdup(j->key);
		b->s = j->result;
		j->result = NULL;
		b->bw = j->bw;
		b->bh = j->bh;
		g_queue_push_head(&g->cache, b);
		while (g->cache.length > CACHE_KEEP)
			big_free(g_queue_pop_tail(&g->cache));
		Entry *e = g->cur >= 0 && g->cur < (int)g->rows->len ? g->rows->pdata[g->cur] : NULL;
		char *k = e ? key_for(e) : NULL;
		if (k && !strcmp(k, j->key)) {
			gtk_widget_queue_draw(g->area);
			if (debug_fps && !g->sharp_said) {
				g->sharp_said = TRUE;
				g_printerr("gallery: sharp picture %.0f ms after it was chosen\n", (g_get_monotonic_time() - g->chosen_at) / 1000.0);
			}
		}
		g_free(k);
	}
	job_free(j);
	return G_SOURCE_REMOVE;
}

/* The decodes it wants now: the chosen item, then the ones either side. Earlier asks
 * that haven't started are dropped. */
static void want_decodes(Gallery *g)
{
	int n = g->rows->len;
	if (g->cur < 0 || g->cur >= n)
		return;
	g_mutex_lock(&epoch_lock);
	if (!epochs)
		epochs = g_hash_table_new(NULL, NULL);
	guint epoch = ++job_seq;
	g_hash_table_insert(epochs, GUINT_TO_POINTER(g->id), GUINT_TO_POINTER(epoch));
	g_mutex_unlock(&epoch_lock);
	int bw, bh;
	room(g, &bw, &bh);
	int order[3] = {g->cur, g->cur + 1, g->cur - 1};
	for (int k = 0; k < 3; k++) {
		int i = order[k];
		if (i < 0 || i >= n)
			continue;
		Entry *e = g->rows->pdata[i];
		if (!e->can_thumb || !g_file_peek_path(e->file))
			continue;
		Big *b = cache_find(g, e);
		if (b && (b->bw == bw || b->bh == bh))
			continue;
		Job *j = g_new0(Job, 1);
		j->gid = g->id;
		j->epoch = epoch;
		j->seq = k;
		j->path = g_file_get_path(e->file);
		j->type = g_strdup(e->type);
		j->key = key_for(e);
		j->bw = bw;
		j->bh = bh;
		g_thread_pool_push(pool, j, NULL);
	}
}

/* ---- Rows ---- */

static void ensure_rows(Gallery *g)
{
	if (!g->dirty && g->rows)
		return;
	if (!g->rows)
		g->rows = g_ptr_array_new();
	g_ptr_array_set_size(g->rows, 0);
	int found = -1;
	if (g->model) {
		GtkTreeIter it;
		gboolean ok = gtk_tree_model_get_iter_first(g->model, &it);
		while (ok) {
			Entry *e = row_entry(g->model, &it);
			if (e && !e->dummy) {
				if (e == g->cur_e)
					found = g->rows->len;
				g_ptr_array_add(g->rows, e);
			}
			ok = gtk_tree_model_iter_next(g->model, &it);
		}
	}
	g->dirty = FALSE;
	int n = g->rows->len;
	if (found >= 0)
		g->cur = found;
	else if (g->cur >= n)
		g->cur = n - 1;
	if (g->anchor >= n)
		g->anchor = n - 1;
	g->cur_e = g->cur >= 0 && g->cur < n ? g->rows->pdata[g->cur] : NULL;
}

static Entry *row(Gallery *g, int i)
{
	return i >= 0 && i < (int)g->rows->len ? g->rows->pdata[i] : NULL;
}

/* ---- Drawing ---- */

static void stats(Gallery *g)
{
	gint64 now = g_get_monotonic_time();
	if (!debug_fps || now - g->stats_since < 2000000)
		return;
	if (g->steps)
		g_printerr("gallery: %.1f steps/s, %d frames, %.1f ms a frame; a step to its picture %.1f ms on average, %.1f at most\n",
			   g->steps * 1e6 / (now - g->stats_since), g->frames, g->frames ? g->draw_sum / g->frames : 0,
			   g->frames ? g->lat_sum / g->frames : 0, g->lat_max);
	g->steps = g->frames = 0;
	g->lat_sum = g->lat_max = g->draw_sum = 0;
	g->stats_since = now;
}

static void paint_fit(cairo_t *cr, cairo_surface_t *s, int sw, int sh, double x, double y, double w, double h, gboolean grow)
{
	double k = MIN(w / sw, h / sh);
	if (!grow)
		k = MIN(k, 1);
	double dw = sw * k, dh = sh * k;
	cairo_save(cr);
	cairo_translate(cr, floor(x + (w - dw) / 2), floor(y + (h - dh) / 2));
	cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, s, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), fabs(k - 1) < .001 ? CAIRO_FILTER_FAST : CAIRO_FILTER_GOOD);
	cairo_rectangle(cr, 0, 0, sw, sh);
	cairo_fill(cr);
	cairo_restore(cr);
}

static gboolean draw_area(GtkWidget *a, cairo_t *cr, Gallery *g)
{
	gint64 t0 = g_get_monotonic_time();
	ensure_rows(g);
	int W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a);
	set_rgb(cr, C_CONTENT, 1);
	cairo_paint(cr);
	Entry *e = row(g, g->cur);
	if (!e)
		return TRUE;
	int bw, bh;
	room(g, &bw, &bh);
	double x = PAD, y = PAD;
	Big *b = e->can_thumb ? cache_find(g, e) : NULL;
	if (b) {
		paint_fit(cr, b->s, cairo_image_surface_get_width(b->s), cairo_image_surface_get_height(b->s), x, y, bw, bh, FALSE);
	} else if (e->big) {
		if (g->big_e != e || g->big_pb != e->big) {
			g_clear_pointer(&g->big_s, cairo_surface_destroy);
			g->big_s = surface_from_pixbuf(e->big);
			g->big_e = e;
			g->big_pb = e->big;
		}
		int pw = gdk_pixbuf_get_width(e->big), ph = gdk_pixbuf_get_height(e->big);
		/* Made smaller to 256 pixels: grown to the room for now. Under that, it is the
		 * picture's own size. */
		paint_fit(cr, g->big_s, pw, ph, x, y, bw, bh, MAX(pw, ph) >= 256);
	} else if (e->thumb && e->thumb_plain) {
		int tw = cairo_image_surface_get_width(e->thumb), th = cairo_image_surface_get_height(e->thumb);
		paint_fit(cr, e->thumb, tw, th, x, y, bw, bh, TRUE);
	} else {
		int size = MIN(bw, bh) >= 256 ? 256 : 128;
		paint_fit(cr, icon_surface(e->icon, size), size, size, x, y, bw, bh, FALSE);
	}
	gint64 now = g_get_monotonic_time();
	if (debug_fps) {
		if (!g->painted && g->shown_at) {
			g->painted = TRUE;
			g_printerr("gallery: first paint %.1f ms after it was shown (%u items, %dx%d)\n", (now - g->shown_at) / 1000.0,
				   g->rows->len, W, H);
		}
		g->frames++;
		g->draw_sum += (now - t0) / 1000.0;
		if (g->step_at) {
			double lat = (now - g->step_at) / 1000.0;
			g->lat_sum += lat;
			g->lat_max = MAX(g->lat_max, lat);
			g->step_at = 0;
		}
		stats(g);
	}
	return TRUE;
}

static double cell_x(int i)
{
	return 8 + i * CELL_W;
}

static gboolean draw_strip(GtkWidget *a, cairo_t *cr, Gallery *g)
{
	ensure_rows(g);
	int W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a), n = g->rows->len;
	set_rgb(cr, C_CONTENT, 1);
	cairo_paint(cr);
	int i0 = MAX(0, (int)((g->sx - 8) / CELL_W)), i1 = MIN(n - 1, (int)((g->sx + W) / CELL_W) + 1);
	double cy = H / 2.0;
	for (int i = i0; i <= i1; i++) {
		Entry *e = g->rows->pdata[i];
		double x = cell_x(i) - g->sx;
		if (e->sel) {
			rounded(cr, x + 2, cy - CELL_W / 2.0 + 2, CELL_W - 4, CELL_W - 4, 6);
			set_rgb(cr, i == g->cur && gtk_widget_has_focus(g->area) ? C_SEPARATOR : C_UNFOCUSED, 1);
			cairo_fill(cr);
		}
		gboolean mine = e->thumb && e->thumb_plain && e->thumb_size == STRIP_PX;
		if (e->can_thumb && !mine && (!e->thumb_asked || e->thumb_px != STRIP_PX || !e->thumb_plain))
			thumbs_request_plain(e, STRIP_PX);
		cairo_surface_t *s = mine ? e->thumb : icon_surface(e->icon, 48);
		int sw = cairo_image_surface_get_width(s), sh = cairo_image_surface_get_height(s);
		cairo_set_source_surface(cr, s, floor(x + (CELL_W - sw) / 2.0), floor(cy - sh / 2.0));
		cairo_paint_with_alpha(cr, e->hidden ? .5 : 1);
	}
	/* The next strip-full either way, so scrolling finds them ready. */
	int span = i1 - i0 + 1;
	for (int i = MAX(0, i0 - span); i <= MIN(n - 1, i1 + span); i++) {
		Entry *e = g->rows->pdata[i];
		if (e->can_thumb && (!e->thumb_asked || e->thumb_px != STRIP_PX || !e->thumb_plain))
			thumbs_request_plain(e, STRIP_PX);
	}
	return TRUE;
}

/* ---- Choosing ---- */

static void keep_in_view(Gallery *g)
{
	int W = gtk_widget_get_allocated_width(g->strip), n = g->rows->len;
	if (g->cur < 0 || W < CELL_W)
		return;
	double l = cell_x(g->cur) - 8, r = cell_x(g->cur) + CELL_W + 8;
	if (l < g->sx)
		g->sx = l;
	else if (r > g->sx + W)
		g->sx = r - W;
	g->sx = CLAMP(g->sx, 0, MAX(0, cell_x(n) + 8 - W));
}

static gboolean on_rest(gpointer p)
{
	Gallery *g = p;
	g->rest_id = 0;
	Entry *e = row(g, g->cur);
	if (e && e->can_thumb && !e->big && !e->big_asked)
		thumbs_request(e, TRUE, 256);
	want_decodes(g);
	return G_SOURCE_REMOVE;
}

static void chosen(Gallery *g)
{
	g->cur_e = row(g, g->cur);
	keep_in_view(g);
	gtk_widget_queue_draw(g->area);
	gtk_widget_queue_draw(g->strip);
	win_selection_changed(g->w);
	g->steps++;
	g->step_at = g->chosen_at = g_get_monotonic_time();
	g->sharp_said = FALSE;
	if (g->rest_id)
		g_source_remove(g->rest_id);
	g->rest_id = g_timeout_add(REST_MS, on_rest, g);
}

static void select_only(Gallery *g, int i)
{
	for (guint k = 0; k < g->rows->len; k++)
		((Entry *)g->rows->pdata[k])->sel = 0;
	Entry *e = row(g, i);
	if (e)
		e->sel = 1;
	g->cur = g->anchor = i;
}

static void select_range(Gallery *g, int to)
{
	for (guint k = 0; k < g->rows->len; k++)
		((Entry *)g->rows->pdata[k])->sel = 0;
	int a = g->anchor < 0 ? to : g->anchor;
	for (int k = MIN(a, to); k <= MAX(a, to); k++)
		((Entry *)g->rows->pdata[k])->sel = 1;
	g->cur = to;
}

gboolean gallery_key(Gallery *g, GdkEventKey *ev)
{
	ensure_rows(g);
	int n = g->rows->len, to = g->cur;
	if (!n)
		return FALSE;
	switch (ev->keyval) {
	case GDK_KEY_Left:
	case GDK_KEY_Up: to = g->cur < 0 ? 0 : g->cur - 1; break;
	case GDK_KEY_Right:
	case GDK_KEY_Down: to = g->cur < 0 ? 0 : g->cur + 1; break;
	case GDK_KEY_Home: to = 0; break;
	case GDK_KEY_End: to = n - 1; break;
	case GDK_KEY_Page_Up: to = g->cur - MAX(1, gtk_widget_get_allocated_width(g->strip) / CELL_W); break;
	case GDK_KEY_Page_Down: to = g->cur + MAX(1, gtk_widget_get_allocated_width(g->strip) / CELL_W); break;
	default: return FALSE;
	}
	to = CLAMP(to, 0, n - 1);
	if (to == g->cur && row(g, to) && row(g, to)->sel)
		return TRUE;
	if (ev->state & GDK_SHIFT_MASK)
		select_range(g, to);
	else
		select_only(g, to);
	chosen(g);
	return TRUE;
}

static gboolean on_area_key(GtkWidget *a, GdkEventKey *ev, Gallery *g)
{
	(void)a;
	return gallery_key(g, ev);
}

/* ---- Mouse ---- */

static int strip_hit(Gallery *g, double x)
{
	double cx = x + g->sx - 8;
	if (cx < 0)
		return -1;
	int i = (int)(cx / CELL_W);
	return i < (int)g->rows->len ? i : -1;
}

static void open_chosen(Gallery *g, gboolean tab)
{
	GList *sel = gallery_selected(g);
	if (tab)
		win_open_cmd(g->w, sel);
	else
		win_open(g->w, sel, FALSE);
	g_list_free(sel);
}

static gboolean on_strip_press(GtkWidget *a, GdkEventButton *ev, Gallery *g)
{
	(void)a;
	ensure_rows(g);
	gtk_widget_grab_focus(g->area);
	int i = strip_hit(g, ev->x);
	Entry *e = row(g, i);
	if (ev->type == GDK_2BUTTON_PRESS && ev->button == 1 && e) {
		open_chosen(g, (ev->state & CMD_MASK) != 0);
		return TRUE;
	}
	if (ev->type != GDK_BUTTON_PRESS)
		return TRUE;
	if (ev->button == 2 && e && e->is_dir) {
		GList *l = g_list_prepend(NULL, e);
		win_open_cmd(g->w, l);
		g_list_free(l);
		return TRUE;
	}
	if (ev->button == 3) {
		if (e && !e->sel) {
			select_only(g, i);
			chosen(g);
		}
		win_popup_menu(g->w, (GdkEvent *)ev, e != NULL);
		return TRUE;
	}
	if (ev->button != 1 || !e)
		return TRUE;
	if (ev->state & CMD_MASK) {
		e->sel = !e->sel;
		g->cur = g->anchor = i;
	} else if (ev->state & GDK_SHIFT_MASK)
		select_range(g, i);
	else
		select_only(g, i);
	chosen(g);
	return TRUE;
}

static gboolean on_strip_scroll(GtkWidget *a, GdkEventScroll *ev, Gallery *g)
{
	double d = 0;
	if (ev->direction == GDK_SCROLL_UP || ev->direction == GDK_SCROLL_LEFT)
		d = -CELL_W * 2;
	else if (ev->direction == GDK_SCROLL_DOWN || ev->direction == GDK_SCROLL_RIGHT)
		d = CELL_W * 2;
	else if (ev->direction == GDK_SCROLL_SMOOTH)
		d = (fabs(ev->delta_x) > fabs(ev->delta_y) ? ev->delta_x : ev->delta_y) * CELL_W * 2;
	int W = gtk_widget_get_allocated_width(a);
	g->sx = CLAMP(g->sx + d, 0, MAX(0, cell_x(g->rows->len) + 8 - W));
	gtk_widget_queue_draw(a);
	return TRUE;
}

static gboolean on_area_press(GtkWidget *a, GdkEventButton *ev, Gallery *g)
{
	gtk_widget_grab_focus(a);
	Entry *e = row(g, g->cur);
	if (ev->type == GDK_2BUTTON_PRESS && ev->button == 1 && e) {
		open_chosen(g, (ev->state & CMD_MASK) != 0);
		return TRUE;
	}
	if (ev->type == GDK_BUTTON_PRESS && ev->button == 3) {
		win_popup_menu(g->w, (GdkEvent *)ev, e && e->sel);
		return TRUE;
	}
	return FALSE;   /* a drag may start */
}

static gboolean on_area_scroll(GtkWidget *a, GdkEventScroll *ev, Gallery *g)
{
	(void)a;
	GdkEventKey k = {0};
	k.state = 0;
	if (ev->direction == GDK_SCROLL_UP || ev->direction == GDK_SCROLL_LEFT)
		k.keyval = GDK_KEY_Left;
	else if (ev->direction == GDK_SCROLL_DOWN || ev->direction == GDK_SCROLL_RIGHT)
		k.keyval = GDK_KEY_Right;
	else if (ev->direction == GDK_SCROLL_SMOOTH) {
		double v = fabs(ev->delta_x) > fabs(ev->delta_y) ? ev->delta_x : ev->delta_y;
		k.keyval = v > .3 ? GDK_KEY_Right : v < -.3 ? GDK_KEY_Left : 0;
	}
	if (k.keyval)
		gallery_key(g, &k);
	return TRUE;
}

static gboolean on_focus(GtkWidget *a, GdkEvent *e, Gallery *g)
{
	(void)a;
	(void)e;
	gtk_widget_queue_draw(g->strip);
	return FALSE;
}

static void on_map(GtkWidget *a, Gallery *g)
{
	(void)a;
	g->shown_at = g_get_monotonic_time();
	g->painted = FALSE;
	if (!g->rest_id)
		g->rest_id = g_timeout_add(REST_MS, on_rest, g);
}

static void on_area_size(GtkWidget *a, GdkRectangle *r, Gallery *g)
{
	(void)a;
	(void)r;
	/* A new size: the sharp picture is made again for it once things settle. */
	if (g->rest_id)
		g_source_remove(g->rest_id);
	g->rest_id = g_timeout_add(REST_MS * 3, on_rest, g);
}

/* ---- Dragging the chosen items out, and dropping in ---- */

static void on_drag_begin(GtkWidget *a, GdkDragContext *ctx, Gallery *g)
{
	(void)a;
	GList *sel = gallery_selected(g);
	g_list_free_full(dnd_own, g_object_unref);
	dnd_own = NULL;
	for (GList *l = sel; l; l = l->next)
		dnd_own = g_list_append(dnd_own, g_object_ref(((Entry *)l->data)->file));
	Entry *e = sel ? sel->data : NULL;
	if (e) {
		gboolean mine = e->thumb && e->thumb_plain && e->thumb_size == STRIP_PX;
		gtk_drag_set_icon_surface(ctx, mine ? e->thumb : icon_surface(e->icon, 48));
	}
	g_list_free(sel);
}

static void on_drag_get(GtkWidget *a, GdkDragContext *ctx, GtkSelectionData *data, guint info, guint time, Gallery *g)
{
	(void)a;
	(void)ctx;
	(void)info;
	(void)time;
	GList *sel = gallery_selected(g), *files = NULL;
	for (GList *l = sel; l; l = l->next)
		files = g_list_append(files, ((Entry *)l->data)->file);
	dnd_set_uris(data, files);
	g_list_free(files);
	g_list_free(sel);
}

static void on_drag_end(GtkWidget *a, GdkDragContext *ctx, Gallery *g)
{
	(void)a;
	(void)ctx;
	(void)g;
	g_list_free_full(dnd_own, g_object_unref);
	dnd_own = NULL;
}

static GFile *drop_dest(GtkWidget *a, int x, int y, gpointer data)
{
	(void)a;
	(void)x;
	(void)y;
	Gallery *g = data;
	return g->w->location ? g_object_ref(g->w->location) : NULL;
}

/* ---- Model ---- */

static void on_rows(Gallery *g)
{
	g->dirty = TRUE;
	gtk_widget_queue_draw(g->area);
	gtk_widget_queue_draw(g->strip);
}

static void on_inserted(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, Gallery *g)
{
	(void)m;
	(void)it;
	if (gtk_tree_path_get_depth(p) == 1)
		on_rows(g);
}

static void on_deleted(GtkTreeModel *m, GtkTreePath *p, Gallery *g)
{
	(void)m;
	if (gtk_tree_path_get_depth(p) == 1) {
		on_rows(g);
		win_selection_changed(g->w);
	}
}

static void on_reordered(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, gpointer o, Gallery *g)
{
	(void)m;
	(void)it;
	(void)o;
	if (gtk_tree_path_get_depth(p) == 0)
		on_rows(g);
}

static void on_changed(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, Gallery *g)
{
	(void)m;
	(void)it;
	if (gtk_tree_path_get_depth(p) != 1)
		return;
	/* A preview arrived: the strip if it shows that item, the picture if it is the one. */
	int i = gtk_tree_path_get_indices(p)[0];
	gtk_widget_queue_draw(g->strip);
	if (abs(i - g->cur) <= 1 || g->dirty)
		gtk_widget_queue_draw(g->area);
}

void gallery_set_model(Gallery *g, GtkTreeModel *m)
{
	if (g->model) {
		for (int i = 0; i < 4; i++)
			g_signal_handler_disconnect(g->model, g->sig[i]);
		g_object_unref(g->model);
	}
	g->model = m ? g_object_ref(m) : NULL;
	if (m) {
		g->sig[0] = g_signal_connect(m, "row-inserted", G_CALLBACK(on_inserted), g);
		g->sig[1] = g_signal_connect(m, "row-deleted", G_CALLBACK(on_deleted), g);
		g->sig[2] = g_signal_connect(m, "rows-reordered", G_CALLBACK(on_reordered), g);
		g->sig[3] = g_signal_connect(m, "row-changed", G_CALLBACK(on_changed), g);
	}
	g->dirty = TRUE;
	g->cur = g->anchor = -1;
	g->cur_e = NULL;
	g->sx = 0;
	g->big_e = NULL;
	g->big_pb = NULL;
	g_clear_pointer(&g->big_s, cairo_surface_destroy);
	gtk_widget_queue_draw(g->area);
	gtk_widget_queue_draw(g->strip);
}

/* ---- What the window asks ---- */

GList *gallery_selected(Gallery *g)
{
	ensure_rows(g);
	GList *l = NULL;
	for (int i = (int)g->rows->len - 1; i >= 0; i--)
		if (((Entry *)g->rows->pdata[i])->sel)
			l = g_list_prepend(l, g->rows->pdata[i]);
	return l;
}

void gallery_select(Gallery *g, GList *files, gboolean scroll)
{
	(void)scroll;
	ensure_rows(g);
	int first = -1;
	for (guint i = 0; i < g->rows->len; i++) {
		Entry *e = g->rows->pdata[i];
		e->sel = 0;
		for (GList *f = files; f; f = f->next)
			if (g_file_equal(f->data, e->file)) {
				e->sel = 1;
				if (first < 0)
					first = i;
				break;
			}
	}
	/* Nothing chosen: the first item, as the Mac's gallery always shows one. */
	if (first < 0 && g->rows->len) {
		first = 0;
		((Entry *)g->rows->pdata[0])->sel = 1;
	}
	g->cur = g->anchor = first;
	chosen(g);
}

void gallery_select_all(Gallery *g)
{
	ensure_rows(g);
	for (guint i = 0; i < g->rows->len; i++)
		((Entry *)g->rows->pdata[i])->sel = 1;
	gtk_widget_queue_draw(g->strip);
	win_selection_changed(g->w);
}

void gallery_focus(Gallery *g)
{
	gtk_widget_grab_focus(g->area);
	ensure_rows(g);
	if (g->cur < 0 && g->rows->len) {
		GList *none = NULL;
		gallery_select(g, none, TRUE);
	}
}

Preview *gallery_pane(Gallery *g)
{
	return g->pane;
}

void gallery_show_pane(Gallery *g, gboolean on)
{
	gtk_widget_set_visible(preview_widget(g->pane), on);
}

/* ---- Making it ---- */

Gallery *gallery_new(Win *w)
{
	Gallery *g = g_new0(Gallery, 1);
	g->w = w;
	g->id = next_id++;
	g->cur = g->anchor = g->press_i = -1;
	g->dirty = TRUE;
	g_queue_init(&g->cache);
	if (!galleries)
		galleries = g_hash_table_new(NULL, NULL);
	g_hash_table_insert(galleries, GUINT_TO_POINTER(g->id), g);
	if (!pool) {
		pool = g_thread_pool_new(work, NULL, 1, FALSE, NULL);
		g_thread_pool_set_sort_function(pool, jobs_in_order, NULL);
	}
	g->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(g->box, "content");
	g->left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(g->box), g->left, TRUE, TRUE, 0);
	g->area = gtk_drawing_area_new();
	gtk_widget_set_can_focus(g->area, TRUE);
	gtk_widget_set_size_request(g->area, 60, 60);
	gtk_widget_add_events(g->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK |
					       GDK_KEY_PRESS_MASK | GDK_FOCUS_CHANGE_MASK);
	g_signal_connect(g->area, "draw", G_CALLBACK(draw_area), g);
	g_signal_connect(g->area, "key-press-event", G_CALLBACK(on_area_key), g);
	g_signal_connect(g->area, "button-press-event", G_CALLBACK(on_area_press), g);
	g_signal_connect(g->area, "scroll-event", G_CALLBACK(on_area_scroll), g);
	g_signal_connect(g->area, "focus-in-event", G_CALLBACK(on_focus), g);
	g_signal_connect(g->area, "focus-out-event", G_CALLBACK(on_focus), g);
	g_signal_connect(g->area, "map", G_CALLBACK(on_map), g);
	g_signal_connect(g->area, "size-allocate", G_CALLBACK(on_area_size), g);
	gtk_drag_source_set(g->area, GDK_BUTTON1_MASK, uri_targets, n_uri_targets, GDK_ACTION_COPY | GDK_ACTION_MOVE);
	g_signal_connect(g->area, "drag-begin", G_CALLBACK(on_drag_begin), g);
	g_signal_connect(g->area, "drag-data-get", G_CALLBACK(on_drag_get), g);
	g_signal_connect(g->area, "drag-end", G_CALLBACK(on_drag_end), g);
	drop_setup(g->area, drop_dest, NULL, g);
	gtk_box_pack_start(GTK_BOX(g->left), g->area, TRUE, TRUE, 0);
	g->strip = gtk_drawing_area_new();
	add_class(g->strip, "gallery-strip");
	gtk_widget_set_size_request(g->strip, 60, STRIP_H);
	gtk_widget_add_events(g->strip, GDK_BUTTON_PRESS_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
	g_signal_connect(g->strip, "draw", G_CALLBACK(draw_strip), g);
	g_signal_connect(g->strip, "button-press-event", G_CALLBACK(on_strip_press), g);
	g_signal_connect(g->strip, "scroll-event", G_CALLBACK(on_strip_scroll), g);
	gtk_box_pack_start(GTK_BOX(g->left), g->strip, FALSE, FALSE, 0);
	g->pane = preview_new(w, FALSE);
	gtk_box_pack_start(GTK_BOX(g->box), preview_widget(g->pane), FALSE, FALSE, 0);
	g->stats_since = g_get_monotonic_time();
	return g;
}

GtkWidget *gallery_widget(Gallery *g)
{
	return g->box;
}

void gallery_free(Gallery *g)
{
	g_hash_table_remove(galleries, GUINT_TO_POINTER(g->id));
	g_mutex_lock(&epoch_lock);
	if (epochs)
		g_hash_table_remove(epochs, GUINT_TO_POINTER(g->id));
	g_mutex_unlock(&epoch_lock);
	if (g->rest_id)
		g_source_remove(g->rest_id);
	g_signal_handlers_disconnect_by_data(g->area, g);
	g_signal_handlers_disconnect_by_data(g->strip, g);
	gtk_drag_dest_unset(g->area);
	gallery_set_model(g, NULL);
	while (g->cache.length)
		big_free(g_queue_pop_head(&g->cache));
	g_clear_pointer(&g->big_s, cairo_surface_destroy);
	g_clear_pointer(&g->rows, g_ptr_array_unref);
	g_free(g);
}
