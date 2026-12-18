/* SPDX-License-Identifier: GPL-2.0-or-later */
/* One photo, the whole window: fitted, at once from its 256-pixel thumbnail, then sharp
 * when the photo itself is ready (decoded in a thread at the window's size, a JPEG at the
 * fraction of its size that's enough). The ones either side are read ahead, so the
 * arrow keys step without waiting.
 *
 * The slideshow: the screen, black, a photo every three seconds, each fading into the
 * next.
 */
#include "photos.h"

#include <math.h>

typedef struct {
	char *path;
	gint64 mtime;
	int w, h;              /* the room it was made for */
	cairo_surface_t *s;    /* (NULL while it's being made) */
	int sw, sh;
} Sharp;

static GtkWidget *area;
static GPtrArray *list;
static guint at;
static Sharp *cache[3];        /* this one, the next, the last */
static GdkPixbuf *blurry;      /* the thumbnail, while the photo's being read */
static const Photo *blurry_of;

typedef struct {
	char *path;
	gint64 mtime;
	int orient, w, h;
} Want;

static void want_free(Want *w)
{
	g_free(w->path);
	g_free(w);
}

static void sharp_free(Sharp *s)
{
	if (!s)
		return;
	g_free(s->path);
	if (s->s)
		cairo_surface_destroy(s->s);
	g_free(s);
}

static void read_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src; (void)c;
	Want *w = data;
	GdkPixbuf *pb = picture_load(w->path, w->orient, w->w, w->h);
	g_task_return_pointer(t, pb, pb ? g_object_unref : NULL);
}

static cairo_surface_t *to_server(GtkWidget *wd, GdkPixbuf *pb, int *w, int *h)
{
	cairo_surface_t *img = surface_from_pixbuf_rgb(pb);
	*w = gdk_pixbuf_get_width(pb);
	*h = gdk_pixbuf_get_height(pb);
	GdkWindow *win = gtk_widget_get_window(wd);
	if (!win)
		return img;
	cairo_surface_t *s = gdk_window_create_similar_surface(win, CAIRO_CONTENT_COLOR, *w, *h);
	cairo_t *cr = cairo_create(s);
	cairo_set_source_surface(cr, img, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(img);
	return s;
}

static void read_done(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)o; (void)u;
	Want *w = g_task_get_task_data(G_TASK(r));
	GdkPixbuf *pb = g_task_propagate_pointer(G_TASK(r), NULL);
	for (int i = 0; i < 3; i++) {
		Sharp *s = cache[i];
		if (s && !s->s && !g_strcmp0(s->path, w->path) && s->mtime == w->mtime && pb && area) {
			s->s = to_server(area, pb, &s->sw, &s->sh);
			if (i == 0)
				gtk_widget_queue_draw(area);
		}
	}
	if (pb)
		g_object_unref(pb);
}

static Sharp *ask(const Photo *p, int w, int h)
{
	Sharp *s = g_new0(Sharp, 1);
	s->path = g_strdup(p->path);
	s->mtime = p->mtime;
	s->w = w;
	s->h = h;
	Want *wt = g_new0(Want, 1);
	wt->path = g_strdup(p->path);
	wt->mtime = p->mtime;
	wt->orient = p->orient;
	wt->w = w;
	wt->h = h;
	GTask *t = g_task_new(NULL, NULL, read_done, NULL);
	g_task_set_task_data(t, wt, (GDestroyNotify)want_free);
	g_task_set_priority(t, G_PRIORITY_DEFAULT);
	g_task_run_in_thread(t, read_thread);
	g_object_unref(t);
	return s;
}

/* The cached one for photo p at this size, else asked for. */
static Sharp *find_or_ask(GPtrArray *old, const Photo *p, int w, int h)
{
	for (guint i = 0; i < old->len; i++) {
		Sharp *s = old->pdata[i];
		if (s && !g_strcmp0(s->path, p->path) && s->mtime == p->mtime && s->w == w && s->h == h) {
			old->pdata[i] = NULL;
			return s;
		}
	}
	return ask(p, w, h);
}

static void load(void)
{
	if (!list || at >= list->len || !area)
		return;
	int W = gtk_widget_get_allocated_width(area), H = gtk_widget_get_allocated_height(area);
	if (W < 50 || H < 50)
		return;
	GPtrArray *old = g_ptr_array_new_with_free_func((GDestroyNotify)sharp_free);
	for (int i = 0; i < 3; i++) {
		g_ptr_array_add(old, cache[i]);
		cache[i] = NULL;
	}
	const Photo *p = list->pdata[at];
	cache[0] = find_or_ask(old, p, W, H);
	if (at + 1 < list->len)
		cache[1] = find_or_ask(old, list->pdata[at + 1], W, H);
	if (at > 0)
		cache[2] = find_or_ask(old, list->pdata[at - 1], W, H);
	g_ptr_array_unref(old);
	if (blurry_of != p) {
		g_clear_object(&blurry);
		blurry = thumbs_load_now(p, 256);
		blurry_of = p;
	}
	gtk_widget_queue_draw(area);
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	double bg[3];
	theme_rgb("theme_base_color", bg);
	cairo_set_source_rgb(cr, bg[0], bg[1], bg[2]);
	cairo_paint(cr);
	if (!list || at >= list->len)
		return TRUE;
	Sharp *s = cache[0];
	if (!s || s->w != W || s->h != H) {
		load();
		s = cache[0];
	}
	if (s && s->s) {
		cairo_set_source_surface(cr, s->s, (W - s->sw) / 2, (H - s->sh) / 2);
		cairo_paint(cr);
	} else if (blurry) {
		const Photo *p = list->pdata[at];
		int pw = gdk_pixbuf_get_width(blurry), ph = gdk_pixbuf_get_height(blurry);
		double fw = p->w > 0 ? p->w : pw, fh = p->h > 0 ? p->h : ph;
		double k = MIN(W / fw, H / fh);
		k = MIN(k, 1.0 * MAX(fw, fh) / MAX(pw, ph));   /* (not past its own size) */
		double dw = fw * k, dh = fh * k;
		cairo_save(cr);
		cairo_translate(cr, (W - dw) / 2, (H - dh) / 2);
		cairo_scale(cr, dw / pw, dh / ph);
		gdk_cairo_set_source_pixbuf(cr, blurry, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
		cairo_paint(cr);
		cairo_restore(cr);
	}
	return TRUE;
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	gtk_widget_grab_focus(w);
	if (e->type == GDK_2BUTTON_PRESS && e->button == 1)
		window_back_to_grid();
	return TRUE;
}

GtkWidget *viewer_new(void)
{
	area = gtk_drawing_area_new();
	gtk_widget_set_can_focus(area, TRUE);
	gtk_widget_add_events(area, GDK_BUTTON_PRESS_MASK);
	g_signal_connect(area, "draw", G_CALLBACK(on_draw), NULL);
	g_signal_connect(area, "button-press-event", G_CALLBACK(on_press), NULL);
	return area;
}

void viewer_show(GPtrArray *photos, guint index)
{
	if (list != photos) {
		if (list)
			g_ptr_array_unref(list);
		list = photos ? g_ptr_array_ref(photos) : NULL;
	}
	at = index;
	load();
	if (area)
		gtk_widget_grab_focus(area);
}

Photo *viewer_photo(void)
{
	return list && at < list->len ? list->pdata[at] : NULL;
}

void viewer_step(int d)
{
	if (!list || !list->len)
		return;
	int n = (int)at + d;
	if (n < 0 || n >= (int)list->len)
		return;
	at = (guint)n;
	load();
	window_set_viewer_buttons();
}

/* Changed (turned): read again. */
void viewer_reload(void)
{
	for (int i = 0; i < 3; i++) {
		sharp_free(cache[i]);
		cache[i] = NULL;
	}
	g_clear_object(&blurry);
	blurry_of = NULL;
	load();
}

/* ---- The slideshow ---- */

typedef struct {
	GtkWidget *win, *area;
	GPtrArray *list;
	guint at;
	cairo_surface_t *now, *next, *was;
	int nw, nh, xw, xh, ww, wh;
	double fade;           /* 0 to 1: was fading into now */
	guint timer, fader;
	gboolean asked;
} Show;

static Show *show;

static void show_ask_next(void);

static void show_got(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)o; (void)u;
	GdkPixbuf *pb = g_task_propagate_pointer(G_TASK(r), NULL);
	if (!show || !pb) {
		if (pb)
			g_object_unref(pb);
		if (show)
			show->asked = FALSE;
		return;
	}
	if (show->next)
		cairo_surface_destroy(show->next);
	show->next = to_server(show->area, pb, &show->xw, &show->xh);
	g_object_unref(pb);
	show->asked = FALSE;
	if (!show->now) {
		/* (the first) */
		show->now = show->next;
		show->nw = show->xw;
		show->nh = show->xh;
		show->next = NULL;
		show->fade = 1;
		gtk_widget_queue_draw(show->area);
		show->at++;
		show_ask_next();
	}
}

static void show_ask_next(void)
{
	if (!show || show->asked || !show->list->len)
		return;
	guint i = show->at % show->list->len;
	const Photo *p = show->list->pdata[i];
	int W = gtk_widget_get_allocated_width(show->area), H = gtk_widget_get_allocated_height(show->area);
	if (W < 50) {
		GdkRectangle r;
		GdkDisplay *d = gdk_display_get_default();
		GdkMonitor *m = gdk_display_get_primary_monitor(d);
		gdk_monitor_get_geometry(m ? m : gdk_display_get_monitor(d, 0), &r);
		W = r.width;
		H = r.height;
	}
	Want *wt = g_new0(Want, 1);
	wt->path = g_strdup(p->path);
	wt->mtime = p->mtime;
	wt->orient = p->orient;
	wt->w = W;
	wt->h = H;
	GTask *t = g_task_new(NULL, NULL, show_got, NULL);
	g_task_set_task_data(t, wt, (GDestroyNotify)want_free);
	g_task_run_in_thread(t, read_thread);
	g_object_unref(t);
	show->asked = TRUE;
}

static gboolean show_fade(gpointer u)
{
	(void)u;
	if (!show)
		return G_SOURCE_REMOVE;
	show->fade = MIN(1, show->fade + 0.08);
	gtk_widget_queue_draw(show->area);
	if (show->fade < 1)
		return G_SOURCE_CONTINUE;
	if (show->was) {
		cairo_surface_destroy(show->was);
		show->was = NULL;
	}
	show->fader = 0;
	return G_SOURCE_REMOVE;
}

static gboolean show_tick(gpointer u)
{
	(void)u;
	if (!show || !show->next)
		return G_SOURCE_CONTINUE;   /* (still reading the next: a moment longer) */
	if (show->was)
		cairo_surface_destroy(show->was);
	show->was = show->now;
	show->ww = show->nw;
	show->wh = show->nh;
	show->now = show->next;
	show->nw = show->xw;
	show->nh = show->xh;
	show->next = NULL;
	show->fade = 0;
	if (!show->fader)
		show->fader = g_timeout_add(40, show_fade, NULL);   /* 0.5 s, 25 frames a second */
	show->at++;
	show_ask_next();
	return G_SOURCE_CONTINUE;
}

static gboolean show_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	cairo_set_source_rgb(cr, 0, 0, 0);
	cairo_paint(cr);
	if (!show)
		return TRUE;
	if (show->was && show->fade < 1) {
		cairo_set_source_surface(cr, show->was, (W - show->ww) / 2, (H - show->wh) / 2);
		cairo_paint_with_alpha(cr, 1 - show->fade);
	}
	if (show->now) {
		cairo_set_source_surface(cr, show->now, (W - show->nw) / 2, (H - show->nh) / 2);
		cairo_paint_with_alpha(cr, show->fade);
	}
	return TRUE;
}

static void show_end(void)
{
	if (!show)
		return;
	Show *s = show;
	show = NULL;
	if (s->timer)
		g_source_remove(s->timer);
	if (s->fader)
		g_source_remove(s->fader);
	if (s->now)
		cairo_surface_destroy(s->now);
	if (s->next)
		cairo_surface_destroy(s->next);
	if (s->was)
		cairo_surface_destroy(s->was);
	g_ptr_array_unref(s->list);
	gtk_widget_destroy(s->win);
	g_free(s);
}

static gboolean show_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	if (e->keyval == GDK_KEY_Right && show && show->next) {
		show_tick(NULL);
		return TRUE;
	}
	show_end();
	return TRUE;
}

static gboolean show_click(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	show_end();
	return TRUE;
}

void slideshow_start(GPtrArray *photos, guint from)
{
	if (show || !photos || !photos->len)
		return;
	show = g_new0(Show, 1);
	show->list = g_ptr_array_ref(photos);
	show->at = from < photos->len ? from : 0;
	show->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(show->win), "Slideshow");
	gtk_window_set_transient_for(GTK_WINDOW(show->win), GTK_WINDOW(main_window));
	show->area = gtk_drawing_area_new();
	gtk_widget_add_events(show->area, GDK_BUTTON_PRESS_MASK);
	g_signal_connect(show->area, "draw", G_CALLBACK(show_draw), NULL);
	g_signal_connect(show->area, "button-press-event", G_CALLBACK(show_click), NULL);
	g_signal_connect(show->win, "key-press-event", G_CALLBACK(show_key), NULL);
	gtk_container_add(GTK_CONTAINER(show->win), show->area);
	gtk_window_fullscreen(GTK_WINDOW(show->win));
	gtk_widget_show_all(show->win);
	show_ask_next();
	show->timer = g_timeout_add_seconds(3, show_tick, NULL);
}
