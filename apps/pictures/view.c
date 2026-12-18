/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The picture on show: fitted to the window or zoomed, dragged about when it is bigger
 * than the window, turned in quarter turns; a moving GIF plays.
 *
 * Drawing is all in software on a G4, so the picture is scaled once to the size on
 * show and kept (redrawing is then a copy), unless that copy would be very big, when
 * the part in view is scaled each time instead. */
#include "pictures.h"

#include <math.h>
#include <string.h>

#define SCALED_MAX (4200 * 1000)        /* pixels: the biggest scaled copy kept */

struct View {
	GtkWidget *da;
	ViewEvent ev;
	gpointer data;
	Pic *pic;                   /* at screen size (or the whole of a small picture) */
	char *path;
	cairo_surface_t *src;       /* what is drawn: pic's pixbuf, a frame, or the full picture */
	int src_w, src_h;
	gboolean src_full;
	int pw, ph;                 /* the picture's own size, upright, before turning */
	int rot;                    /* quarter turns clockwise */
	gboolean fit;
	double zoom;                /* when not fitting: screen pixels for each of the picture's */
	double cx, cy;              /* the point of the turned picture at the middle of the view */
	cairo_surface_t *scaled;    /* src drawn at the scale on show */
	cairo_surface_t *scaled_src;
	double scaled_k;
	int scaled_rot;
	guint rescale_id;
	gboolean dragging;
	double drag_x, drag_y, drag_cx, drag_cy;
	GdkPixbufAnimationIter *iter;
	guint anim_id;
	char *message;
	gboolean dark, placeholder;
	GdkCursor *grab, *grabbing;
	int cursor_kind;
};

static const double levels[] = {.03, .05, .0625, .083, .1, .125, .167, .2, .25, .333, .5, .667, .75, 1,
				1.25, 1.5, 2, 3, 4, 6, 8, 12, 16};
#define ZMIN .03
#define ZMAX 16.0

static void emit(View *v, int what, GdkEvent *e)
{
	if (v->ev)
		v->ev(what, e, v->data);
}

static void drop_scaled(View *v)
{
	g_clear_pointer(&v->scaled, cairo_surface_destroy);
	v->scaled_src = NULL;
}

static void set_src(View *v, cairo_surface_t *s, int w, int h, gboolean full)
{
	drop_scaled(v);
	g_clear_pointer(&v->src, cairo_surface_destroy);
	v->src = s;
	v->src_w = w;
	v->src_h = h;
	v->src_full = full;
}

static cairo_surface_t *surface_of(GdkPixbuf *pb)
{
	return gdk_cairo_surface_create_from_pixbuf(pb, 1, NULL);
}

static void stop_anim(View *v)
{
	if (v->anim_id)
		g_source_remove(v->anim_id);
	v->anim_id = 0;
	g_clear_object(&v->iter);
}

/* ---- Geometry ---- */

static gboolean turned(View *v)
{
	return v->rot & 1;
}

/* The scale on show, and where the turned picture's top left corner is in the view. */
static void geometry(View *v, double *scale, double *ox, double *oy, double *dw, double *dh)
{
	int vw = gtk_widget_get_allocated_width(v->da), vh = gtk_widget_get_allocated_height(v->da);
	double rw = turned(v) ? v->ph : v->pw, rh = turned(v) ? v->pw : v->ph;
	if (rw < 1 || rh < 1)
		rw = rh = 1;
	double s = v->fit ? MIN(1.0, MIN(vw / rw, vh / rh)) : v->zoom;
	double w = rw * s, h = rh * s;
	if (w <= vw) {
		v->cx = rw / 2;
		*ox = floor((vw - w) / 2);
	} else {
		v->cx = CLAMP(v->cx, vw / 2.0 / s, rw - vw / 2.0 / s);
		*ox = floor(vw / 2.0 - v->cx * s);
	}
	if (h <= vh) {
		v->cy = rh / 2;
		*oy = floor((vh - h) / 2);
	} else {
		v->cy = CLAMP(v->cy, vh / 2.0 / s, rh - vh / 2.0 / s);
		*oy = floor(vh / 2.0 - v->cy * s);
	}
	*scale = s;
	*dw = w;
	*dh = h;
}

static gboolean pannable(View *v)
{
	double s, ox, oy, dw, dh;
	if (!v->src)
		return FALSE;
	geometry(v, &s, &ox, &oy, &dw, &dh);
	return dw > gtk_widget_get_allocated_width(v->da) + .5 || dh > gtk_widget_get_allocated_height(v->da) + .5;
}

/* Draw src turned and scaled to fill DW x DH (turned) at (OX, OY). */
static void paint_src(View *v, cairo_t *cr, double ox, double oy, double dw, double dh, cairo_filter_t f)
{
	double uw = turned(v) ? dh : dw, uh = turned(v) ? dw : dh;
	cairo_save(cr);
	cairo_translate(cr, ox + dw / 2, oy + dh / 2);
	cairo_rotate(cr, v->rot * G_PI / 2);
	cairo_scale(cr, uw / v->src_w, uh / v->src_h);
	cairo_translate(cr, -v->src_w / 2.0, -v->src_h / 2.0);
	cairo_set_source_surface(cr, v->src, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), f);
	/* The edges' own colour beyond them, not black, when scaling blends across them. */
	cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	cairo_rectangle(cr, 0, 0, v->src_w, v->src_h);
	cairo_fill(cr);
	cairo_restore(cr);
}

static gboolean rescale_now(gpointer data)
{
	View *v = data;
	v->rescale_id = 0;
	drop_scaled(v);
	gtk_widget_queue_draw(v->da);
	return G_SOURCE_REMOVE;
}

static void draw_message(View *v, cairo_t *cr, const char *text)
{
	PangoLayout *l = gtk_widget_create_pango_layout(v->da, text);
	PangoFontDescription *fd = pango_font_description_from_string("Inter 12");
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	int w, h, vw = gtk_widget_get_allocated_width(v->da), vh = gtk_widget_get_allocated_height(v->da);
	pango_layout_set_width(l, (vw - 40) * PANGO_SCALE);
	pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
	pango_layout_get_pixel_size(l, &w, &h);
	GdkRGBA ink = {.45, .45, .48, 1};
	gtk_style_context_lookup_color(gtk_widget_get_style_context(v->da), "g4_text_secondary", &ink);
	if (v->dark)
		cairo_set_source_rgb(cr, .75, .75, .78);
	else
		gdk_cairo_set_source_rgba(cr, &ink);
	cairo_move_to(cr, 20, (vh - h) / 2);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
}

static gboolean on_draw(GtkWidget *da, cairo_t *cr, View *v)
{
	GdkRGBA bg = {.925, .925, .937, 1};
	gtk_style_context_lookup_color(gtk_widget_get_style_context(da), "g4_window", &bg);   /* (Light or Dark) */
	if (v->dark)
		cairo_set_source_rgb(cr, 0, 0, 0);
	else
		gdk_cairo_set_source_rgba(cr, &bg);
	cairo_paint(cr);
	if (v->message) {
		draw_message(v, cr, v->message);
		return TRUE;
	}
	if (!v->src)
		return TRUE;
	double s, ox, oy, dw, dh;
	geometry(v, &s, &ox, &oy, &dw, &dh);
	double k = s * v->pw / v->src_w;          /* screen pixels for each of src's */
	gboolean animating = v->iter != NULL;

	if (k > .999 && k < 1.001 && v->rot == 0) {
		/* Actual size: a plain copy. */
		cairo_set_source_surface(cr, v->src, ox, oy);
		cairo_rectangle(cr, ox, oy, v->src_w, v->src_h);
		cairo_fill(cr);
	} else if (k >= 1 || animating || v->placeholder || dw * dh > SCALED_MAX) {
		/* Bigger than src, or too big to keep scaled: scale what is in view. */
		paint_src(v, cr, ox, oy, dw, dh, k >= 1 ? CAIRO_FILTER_BILINEAR : CAIRO_FILTER_GOOD);
	} else {
		gboolean same = v->scaled && v->scaled_src == v->src && v->scaled_rot == v->rot;
		if (same && fabs(v->scaled_k - k) < 1e-6) {
			cairo_set_source_surface(cr, v->scaled, ox, oy);
			cairo_paint(cr);
		} else if (same) {
			/* The window is being resized: stretch the copy for now, and scale it
			 * properly once the resizing stops. */
			cairo_save(cr);
			cairo_translate(cr, ox, oy);
			cairo_scale(cr, dw / cairo_image_surface_get_width(v->scaled), dh / cairo_image_surface_get_height(v->scaled));
			cairo_set_source_surface(cr, v->scaled, 0, 0);
			cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_FAST);
			cairo_paint(cr);
			cairo_restore(cr);
			if (v->rescale_id)
				g_source_remove(v->rescale_id);
			v->rescale_id = g_timeout_add(150, rescale_now, v);
		} else {
			drop_scaled(v);
			gint64 t0 = g_get_monotonic_time();
			int w = MAX(1, (int)round(dw)), h = MAX(1, (int)round(dh));
			cairo_format_t fmt = cairo_surface_get_content(v->src) == CAIRO_CONTENT_COLOR ? CAIRO_FORMAT_RGB24 : CAIRO_FORMAT_ARGB32;
			v->scaled = cairo_image_surface_create(fmt, w, h);
			cairo_t *sc = cairo_create(v->scaled);
			paint_src(v, sc, 0, 0, w, h, CAIRO_FILTER_GOOD);
			cairo_destroy(sc);
			v->scaled_src = v->src;
			v->scaled_k = k;
			v->scaled_rot = v->rot;
			cairo_set_source_surface(cr, v->scaled, ox, oy);
			cairo_paint(cr);
			if (g_getenv("G4_PICTURES_TIMING"))
				g_printerr("g4-pictures: scaled %dx%d to %dx%d: %.0f ms\n", v->src_w, v->src_h, w, h,
					   (g_get_monotonic_time() - t0) / 1000.0);
		}
	}
	return TRUE;
}

static void changed(View *v)
{
	gtk_widget_queue_draw(v->da);
	emit(v, VIEW_CHANGED, NULL);
	if (view_wants_full(v))
		emit(v, VIEW_WANT_FULL, NULL);
}

/* ---- Moving pictures ---- */

/* (GdkPixbuf 2.44 calls its animations old-fashioned; see loader.c.) */
G_GNUC_BEGIN_IGNORE_DEPRECATIONS

static gboolean anim_step(gpointer data);

static void anim_frame(View *v)
{
	GdkPixbuf *pb = gdk_pixbuf_animation_iter_get_pixbuf(v->iter);
	set_src(v, surface_of(pb), gdk_pixbuf_get_width(pb), gdk_pixbuf_get_height(pb), TRUE);
	gtk_widget_queue_draw(v->da);
	int delay = gdk_pixbuf_animation_iter_get_delay_time(v->iter);
	if (delay >= 0)
		v->anim_id = g_timeout_add(MAX(delay, 20), anim_step, v);
}

static gboolean anim_step(gpointer data)
{
	View *v = data;
	v->anim_id = 0;
	gdk_pixbuf_animation_iter_advance(v->iter, NULL);
	anim_frame(v);
	return G_SOURCE_REMOVE;
}

static void anim_start(View *v, GdkPixbufAnimation *a)
{
	v->iter = gdk_pixbuf_animation_get_iter(a, NULL);
	anim_frame(v);
}

G_GNUC_END_IGNORE_DEPRECATIONS

/* ---- Showing ---- */

void view_show(View *v, Pic *p, int quarters)
{
	stop_anim(v);
	g_clear_pointer(&v->message, g_free);
	pic_unref(v->pic);
	v->pic = pic_ref(p);
	g_free(v->path);
	v->path = g_strdup(p->path);
	gboolean same_size = v->placeholder && v->pw == p->width && v->ph == p->height;
	v->placeholder = FALSE;
	v->pw = p->width;
	v->ph = p->height;
	v->rot = quarters & 3;
	if (!same_size) {
		v->fit = TRUE;
		v->zoom = 1;
	}
	if (p->anim) {
		anim_start(v, p->anim);
	} else {
		set_src(v, cairo_surface_reference(p->surface), p->sw, p->sh, !p->reduced);
		/* Scaled to fit this view already, in the background: drawing it is a copy. */
		if (p->fit && v->fit && v->rot == 0 && p->fit_w == gtk_widget_get_allocated_width(v->da) &&
		    p->fit_h == gtk_widget_get_allocated_height(v->da)) {
			double s, ox, oy, dw, dh;
			geometry(v, &s, &ox, &oy, &dw, &dh);
			v->scaled = cairo_surface_reference(p->fit);
			v->scaled_src = v->src;
			v->scaled_k = s * v->pw / v->src_w;
			v->scaled_rot = 0;
		}
	}
	changed(v);
}

/* A thumbnail, scaled up, while the picture itself is decoded. */
void view_placeholder(View *v, GdkPixbuf *thumb, int width, int height)
{
	stop_anim(v);
	g_clear_pointer(&v->message, g_free);
	g_clear_pointer(&v->pic, pic_unref);
	g_clear_pointer(&v->path, g_free);
	v->placeholder = TRUE;
	v->fit = TRUE;
	v->zoom = 1;
	v->rot = 0;
	if (thumb && width > 0 && height > 0) {
		v->pw = width;
		v->ph = height;
		set_src(v, surface_of(thumb), gdk_pixbuf_get_width(thumb), gdk_pixbuf_get_height(thumb), FALSE);
	} else {
		set_src(v, NULL, 0, 0, FALSE);
	}
	gtk_widget_queue_draw(v->da);
}

void view_message(View *v, const char *text)
{
	stop_anim(v);
	g_clear_pointer(&v->pic, pic_unref);
	g_clear_pointer(&v->path, g_free);
	set_src(v, NULL, 0, 0, FALSE);
	v->placeholder = FALSE;
	g_free(v->message);
	v->message = g_strdup(text);
	gtk_widget_queue_draw(v->da);
	emit(v, VIEW_CHANGED, NULL);
}

void view_set_full(View *v, Pic *full)
{
	if (!v->pic || v->pic->anim || g_strcmp0(full->path, v->path))
		return;
	set_src(v, cairo_surface_reference(full->surface), full->sw, full->sh, TRUE);
	gtk_widget_queue_draw(v->da);
}

/* Zoomed in well past the decoded copy's size? (A little past it, as a JPEG decoded at
 * a quarter of its size is in full screen, doesn't show.) */
gboolean view_wants_full(View *v)
{
	if (!v->pic || v->src_full || v->placeholder || v->message || !v->src_w)
		return FALSE;
	double s, ox, oy, dw, dh;
	geometry(v, &s, &ox, &oy, &dw, &dh);
	return s * v->pw / v->src_w > 1.25;
}

const char *view_path(View *v)
{
	return v->path;
}

/* The picture's size as shown (turned), or 0 x 0. */
void view_picture_size(View *v, int *w, int *h)
{
	*w = *h = 0;
	if (!v->path)
		return;
	*w = turned(v) ? v->ph : v->pw;
	*h = turned(v) ? v->pw : v->ph;
}

/* ---- Zooming ---- */

static void zoom_at(View *v, double ns, double px, double py)
{
	double s, ox, oy, dw, dh;
	geometry(v, &s, &ox, &oy, &dw, &dh);
	ns = CLAMP(ns, ZMIN, ZMAX);
	double ix = (px - ox) / s, iy = (py - oy) / s;
	int vw = gtk_widget_get_allocated_width(v->da), vh = gtk_widget_get_allocated_height(v->da);
	v->fit = FALSE;
	v->zoom = ns;
	v->cx = (vw / 2.0 - (px - ix * ns)) / ns;
	v->cy = (vh / 2.0 - (py - iy * ns)) / ns;
	changed(v);
}

static void zoom_step(View *v, int dir, double px, double py)
{
	double s = view_scale(v), ns = s;
	int n = G_N_ELEMENTS(levels);
	if (dir > 0) {
		ns = levels[n - 1];
		for (int i = 0; i < n; i++)
			if (levels[i] > s * 1.01) {
				ns = levels[i];
				break;
			}
	} else {
		ns = levels[0];
		for (int i = n - 1; i >= 0; i--)
			if (levels[i] < s * .99) {
				ns = levels[i];
				break;
			}
	}
	zoom_at(v, ns, px, py);
}

static void centre(View *v, double *x, double *y)
{
	*x = gtk_widget_get_allocated_width(v->da) / 2.0;
	*y = gtk_widget_get_allocated_height(v->da) / 2.0;
}

void view_zoom_in(View *v)
{
	double x, y;
	centre(v, &x, &y);
	zoom_step(v, 1, x, y);
}

void view_zoom_out(View *v)
{
	double x, y;
	centre(v, &x, &y);
	zoom_step(v, -1, x, y);
}

void view_fit(View *v)
{
	v->fit = TRUE;
	changed(v);
}

void view_actual(View *v)
{
	double x, y;
	centre(v, &x, &y);
	zoom_at(v, 1, x, y);
}

gboolean view_is_fit(View *v)
{
	return v->fit;
}

double view_scale(View *v)
{
	double s, ox, oy, dw, dh;
	geometry(v, &s, &ox, &oy, &dw, &dh);
	return s;
}

void view_turn(View *v, int quarters)
{
	double rw = turned(v) ? v->ph : v->pw, rh = turned(v) ? v->pw : v->ph;
	double x = v->cx, y = v->cy;
	if ((quarters & 3) == 1) {
		v->cx = rh - y;
		v->cy = x;
	} else if ((quarters & 3) == 3) {
		v->cx = y;
		v->cy = rw - x;
	}
	v->rot = (v->rot + quarters) & 3;
	changed(v);
}

int view_turns(View *v)
{
	return v->rot;
}

void view_set_dark(View *v, gboolean dark)
{
	v->dark = dark;
	gtk_widget_queue_draw(v->da);
}

/* ---- The mouse ---- */

static void set_cursor(View *v, int kind)
{
	GdkWindow *gw = gtk_widget_get_window(v->da);
	if (!gw || v->cursor_kind == kind)
		return;
	v->cursor_kind = kind;
	if (!v->grab) {
		GdkDisplay *d = gtk_widget_get_display(v->da);
		v->grab = gdk_cursor_new_from_name(d, "grab");
		v->grabbing = gdk_cursor_new_from_name(d, "grabbing");
	}
	gdk_window_set_cursor(gw, kind == 2 ? v->grabbing : kind == 1 ? v->grab : NULL);
}

static gboolean on_press(GtkWidget *da, GdkEventButton *e, View *v)
{
	gtk_widget_grab_focus(da);
	if (e->button == 3 && e->type == GDK_BUTTON_PRESS) {
		emit(v, VIEW_MENU, (GdkEvent *)e);
		return TRUE;
	}
	if (e->button != 1)
		return FALSE;
	if (e->type == GDK_2BUTTON_PRESS) {
		v->dragging = FALSE;
		emit(v, VIEW_DOUBLE_CLICK, (GdkEvent *)e);
		return TRUE;
	}
	if (e->type == GDK_BUTTON_PRESS && pannable(v)) {
		v->dragging = TRUE;
		v->drag_x = e->x;
		v->drag_y = e->y;
		v->drag_cx = v->cx;
		v->drag_cy = v->cy;
		set_cursor(v, 2);
	}
	return TRUE;
}

static gboolean on_release(GtkWidget *da, GdkEventButton *e, View *v)
{
	(void)da;
	if (e->button == 1 && v->dragging) {
		v->dragging = FALSE;
		set_cursor(v, pannable(v) ? 1 : 0);
	}
	return TRUE;
}

static gboolean on_motion(GtkWidget *da, GdkEventMotion *e, View *v)
{
	(void)da;
	if (v->dragging) {
		double s = view_scale(v);
		v->cx = v->drag_cx - (e->x - v->drag_x) / s;
		v->cy = v->drag_cy - (e->y - v->drag_y) / s;
		gtk_widget_queue_draw(v->da);
	} else {
		set_cursor(v, pannable(v) ? 1 : 0);
	}
	emit(v, VIEW_MOTION, (GdkEvent *)e);
	return FALSE;
}

static gboolean on_scroll(GtkWidget *da, GdkEventScroll *e, View *v)
{
	(void)da;
	double dx = 0, dy = 0;
	if (e->direction == GDK_SCROLL_SMOOTH) {
		gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
	} else {
		dy = e->direction == GDK_SCROLL_UP ? -1 : e->direction == GDK_SCROLL_DOWN ? 1 : 0;
		dx = e->direction == GDK_SCROLL_LEFT ? -1 : e->direction == GDK_SCROLL_RIGHT ? 1 : 0;
	}
	if (e->state & GDK_CONTROL_MASK) {
		if (e->direction == GDK_SCROLL_SMOOTH)
			zoom_at(v, view_scale(v) * pow(1.25, -dy), e->x, e->y);
		else if (dy)
			zoom_step(v, dy < 0 ? 1 : -1, e->x, e->y);
		return TRUE;
	}
	if (!pannable(v))
		return FALSE;
	double s = view_scale(v);
	v->cx += dx * 48 / s;
	v->cy += dy * 48 / s;
	gtk_widget_queue_draw(v->da);
	return TRUE;
}

static void on_size(GtkWidget *da, GdkRectangle *r, View *v)
{
	(void)da;
	(void)r;
	if (v->fit)
		emit(v, VIEW_CHANGED, NULL);
}

static void on_destroy(GtkWidget *da, View *v)
{
	(void)da;
	stop_anim(v);
	if (v->rescale_id)
		g_source_remove(v->rescale_id);
	set_src(v, NULL, 0, 0, FALSE);
	pic_unref(v->pic);
	g_free(v->path);
	g_free(v->message);
	g_clear_object(&v->grab);
	g_clear_object(&v->grabbing);
	g_free(v);
}

View *view_new(ViewEvent ev, gpointer data)
{
	View *v = g_new0(View, 1);
	v->ev = ev;
	v->data = data;
	v->fit = TRUE;
	v->zoom = 1;
	v->da = gtk_drawing_area_new();
	gtk_widget_set_can_focus(v->da, TRUE);
	gtk_widget_add_events(v->da, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
					     GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
	g_signal_connect(v->da, "draw", G_CALLBACK(on_draw), v);
	g_signal_connect(v->da, "button-press-event", G_CALLBACK(on_press), v);
	g_signal_connect(v->da, "button-release-event", G_CALLBACK(on_release), v);
	g_signal_connect(v->da, "motion-notify-event", G_CALLBACK(on_motion), v);
	g_signal_connect(v->da, "scroll-event", G_CALLBACK(on_scroll), v);
	g_signal_connect(v->da, "size-allocate", G_CALLBACK(on_size), v);
	g_signal_connect(v->da, "destroy", G_CALLBACK(on_destroy), v);
	return v;
}

GtkWidget *view_widget(View *v)
{
	return v->da;
}
