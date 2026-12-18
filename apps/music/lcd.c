/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The display in the top bar, as iTunes 7 had it on Leopard: a rounded grey-green
 * panel with the song's name, its artist and album, and below them the time gone,
 * a bar to click or drag to go elsewhere in the song, and the time left. For a radio
 * station: the song it says it plays, its name, and how long it has played.
 *
 * And the round previous / play / next buttons beside it.
 */
#include "music.h"
#include <math.h>

static GtkWidget *lcd;
static gboolean dragging;
static double drag_frac;

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

static void hex(cairo_t *cr, guint32 c, double a)
{
	cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
}

/* The display's inks: Leopard's grey-green in Light; in Dark a smoked panel, as Catalina's Music has. */
typedef struct {
	guint32 top, mid, low, edge, note, title, sub, clock, track, track_edge, played, knob;
	double shade;
} Ink;
static const Ink ink_light = {0xf3f5e9, 0xe8ecda, 0xdce1c9, 0x8c917e, 0x7c826c, 0x20241a, 0x3a3f31, 0x2b3024,
			      0xfafcf3, 0x666c58, 0x5d6450, 0x2a2e22, 0.13};
static const Ink ink_dark = {0x3b3b3e, 0x333336, 0x2b2b2e, 0x18181a, 0x6c6c70, 0xececee, 0xb4b4b8, 0xc8c8cc,
			     0x1e1e1f, 0x6c6c70, 0x98989d, 0xe5e5e7, 0.35};

static gboolean desktop_dark(GtkWidget *w)
{
	GdkRGBA c;
	if (!gtk_style_context_lookup_color(gtk_widget_get_style_context(w), "g4_window", &c))
		return FALSE;
	return 0.2126 * c.red + 0.7152 * c.green + 0.0722 * c.blue < 0.5;
}

static void stop(cairo_pattern_t *g, double at, guint32 c)
{
	cairo_pattern_add_color_stop_rgb(g, at, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0);
}

/* Text in Inter, centred on cx (or from x when align is 0, to x when 2), its top at y. */
static double text(cairo_t *cr, const char *s, double x, double y, double max_w, int px, int weight, int align)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *d = pango_font_description_from_string("Inter");
	pango_font_description_set_absolute_size(d, px * PANGO_SCALE);
	pango_font_description_set_weight(d, weight);
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	pango_layout_set_text(l, s ? s : "", -1);
	pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	pango_layout_set_width(l, (int)(max_w * PANGO_SCALE));
	pango_layout_set_single_paragraph_mode(l, TRUE);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	double lx = align == 1 ? x - w / 2.0 : align == 2 ? x - w : x;
	cairo_move_to(cr, lx, y);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return w;
}

static char *clock_text(double s, gboolean minus)
{
	int t = (int)floor(fabs(s) + (minus ? 0.999 : 0));
	if (t >= 3600)
		return g_strdup_printf("%s%d:%02d:%02d", minus ? "-" : "", t / 3600, t / 60 % 60, t % 60);
	return g_strdup_printf("%s%d:%02d", minus ? "-" : "", t / 60, t % 60);
}

/* Where the bar is, for the size given. */
static void bar_rect(int w, double *x, double *y, double *bw, double *bh)
{
	*x = 52;
	*bw = MAX(40, w - 104);
	*y = 37;
	*bh = 8;
}

static gboolean on_draw(GtkWidget *wd, cairo_t *cr, gpointer u)
{
	(void)u;
	int w = gtk_widget_get_allocated_width(wd), h = gtk_widget_get_allocated_height(wd);
	const Ink *k = desktop_dark(wd) ? &ink_dark : &ink_light;
	/* The panel: a lit glass over grey-green, as on Leopard. */
	rounded(cr, 0.5, 0.5, w - 1, h - 1, 7);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, h);
	stop(g, 0, k->top);
	stop(g, 0.5, k->mid);
	stop(g, 1, k->low);
	cairo_set_source(cr, g);
	cairo_fill_preserve(cr);
	cairo_pattern_destroy(g);
	hex(cr, k->edge, 1);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	/* An inner shadow along the top. */
	rounded(cr, 1.5, 1.5, w - 3, h - 3, 6);
	cairo_clip(cr);
	g = cairo_pattern_create_linear(0, 0, 0, 5);
	cairo_pattern_add_color_stop_rgba(g, 0, 0, 0, 0, k->shade);
	cairo_pattern_add_color_stop_rgba(g, 1, 0, 0, 0, 0);
	cairo_set_source(cr, g);
	cairo_paint(cr);
	cairo_pattern_destroy(g);

	double inner = w - 24;
	if (!player_track && !player_station) {
		hex(cr, k->note, 1);
		text(cr, "♫", w / 2.0, h / 2.0 - 15, inner, 24, 400, 1);
		return FALSE;
	}
	hex(cr, k->title, 1);
	if (player_station) {
		const char *song = player_stream_title && *player_stream_title ? player_stream_title : player_station->name;
		text(cr, song, w / 2.0, 4, inner, 12, 600, 1);
		hex(cr, k->sub, 1);
		g_autofree char *line = player_stream_title && *player_stream_title
						? g_strdup(player_station->name)
						: g_strdup_printf("%s%s%d kbit/s", player_station->genre ? player_station->genre : "",
								  player_station->genre ? "  ·  " : "", player_station->bitrate);
		text(cr, line, w / 2.0, 20, inner, 11, 400, 1);
		double p, len;
		if (player_playing && player_position(&p, &len)) {
			g_autofree char *t = clock_text(p, FALSE);
			text(cr, t, w / 2.0, 35, inner, 10, 500, 1);
		} else if (player_playing) {
			text(cr, "Streaming", w / 2.0, 35, inner, 10, 500, 1);
		}
		return FALSE;
	}
	Track *t = player_track;
	text(cr, t->title, w / 2.0, 4, inner, 12, 600, 1);
	hex(cr, k->sub, 1);
	g_autofree char *who = NULL;
	if (t->artist && t->album)
		who = g_strdup_printf("%s — %s", t->artist, t->album);
	else
		who = g_strdup(t->artist ? t->artist : t->album ? t->album : "");
	text(cr, who, w / 2.0, 20, inner, 11, 400, 1);

	double p = 0, len = t->length;
	player_position(&p, &len);
	if (len <= 0)
		len = t->length;
	double frac = dragging ? drag_frac : len > 0 ? CLAMP(p / len, 0, 1) : 0;
	if (dragging)
		p = frac * len;
	double bx, by, bw, bh;
	bar_rect(w, &bx, &by, &bw, &bh);
	g_autofree char *gone = clock_text(p, FALSE), *left = clock_text(MAX(0, len - p), TRUE);
	hex(cr, k->clock, 1);
	text(cr, gone, bx - 7, by - 3, 50, 10, 500, 2);
	text(cr, left, bx + bw + 7, by - 3, 50, 10, 500, 0);
	/* The bar: an outline, filled as far as the song has played, and a diamond. */
	rounded(cr, bx + 0.5, by + 0.5, bw - 1, bh - 1, 3.5);
	hex(cr, k->track, 0.9);
	cairo_fill_preserve(cr);
	hex(cr, k->track_edge, 1);
	cairo_stroke(cr);
	if (frac > 0) {
		cairo_save(cr);
		rounded(cr, bx + 0.5, by + 0.5, bw - 1, bh - 1, 3.5);
		cairo_clip(cr);
		hex(cr, k->played, 1);
		cairo_rectangle(cr, bx, by, (bw) * frac, bh);
		cairo_fill(cr);
		cairo_restore(cr);
	}
	double kx = bx + 3 + (bw - 6) * frac, ky = by + bh / 2;
	cairo_move_to(cr, kx, ky - 5.5);
	cairo_line_to(cr, kx + 4.5, ky);
	cairo_line_to(cr, kx, ky + 5.5);
	cairo_line_to(cr, kx - 4.5, ky);
	cairo_close_path(cr);
	hex(cr, k->knob, 1);
	cairo_fill(cr);
	return FALSE;
}

static gboolean on_bar(int w, double x, double y, double *frac)
{
	double bx, by, bw, bh;
	bar_rect(w, &bx, &by, &bw, &bh);
	*frac = CLAMP((x - bx) / bw, 0, 1);
	return x >= bx - 6 && x <= bx + bw + 6 && y >= by - 6 && y <= by + bh + 6;
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->button != 1 || !player_track)
		return FALSE;
	if (on_bar(gtk_widget_get_allocated_width(w), e->x, e->y, &drag_frac)) {
		dragging = TRUE;
		gtk_widget_queue_draw(w);
	}
	return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)u;
	if (dragging) {
		double bx, by, bw, bh;
		bar_rect(gtk_widget_get_allocated_width(w), &bx, &by, &bw, &bh);
		drag_frac = CLAMP((e->x - bx) / bw, 0, 1);
		gtk_widget_queue_draw(w);
	}
	return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u; (void)e;
	if (!dragging)
		return FALSE;
	dragging = FALSE;
	double p, len;
	if (player_track && player_position(&p, &len) && len > 0)
		player_seek(drag_frac * len);
	else if (player_track && player_track->length)
		player_seek(drag_frac * player_track->length);
	gtk_widget_queue_draw(w);
	return TRUE;
}

GtkWidget *lcd_new(void)
{
	lcd = gtk_drawing_area_new();
	gtk_widget_set_size_request(lcd, 300, 50);
	gtk_widget_add_events(lcd, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
	g_signal_connect(lcd, "draw", G_CALLBACK(on_draw), NULL);
	g_signal_connect(lcd, "button-press-event", G_CALLBACK(on_press), NULL);
	g_signal_connect(lcd, "motion-notify-event", G_CALLBACK(on_motion), NULL);
	g_signal_connect(lcd, "button-release-event", G_CALLBACK(on_release), NULL);
	return lcd;
}

void lcd_update(void)
{
	if (lcd)
		gtk_widget_queue_draw(lcd);
}

void lcd_tick(void)
{
	if (lcd && (player_playing || dragging))
		gtk_widget_queue_draw(lcd);
}

/* ---- Round buttons ---- */

typedef struct {
	char *glyph;
	int size;
	gboolean down, inside;
	void (*clicked)(void);
} Round;

static void glyph(cairo_t *cr, const char *g, double cx, double cy, double s)
{
	if (!strcmp(g, "play")) {
		cairo_move_to(cr, cx - s * 0.32, cy - s * 0.42);
		cairo_line_to(cr, cx + s * 0.45, cy);
		cairo_line_to(cr, cx - s * 0.32, cy + s * 0.42);
		cairo_close_path(cr);
		cairo_fill(cr);
	} else if (!strcmp(g, "pause")) {
		cairo_rectangle(cr, cx - s * 0.34, cy - s * 0.38, s * 0.24, s * 0.76);
		cairo_rectangle(cr, cx + s * 0.10, cy - s * 0.38, s * 0.24, s * 0.76);
		cairo_fill(cr);
	} else if (!strcmp(g, "stop")) {
		cairo_rectangle(cr, cx - s * 0.32, cy - s * 0.32, s * 0.64, s * 0.64);
		cairo_fill(cr);
	} else {
		double d = !strcmp(g, "next") ? 1 : -1;
		for (int i = 0; i < 2; i++) {
			double x0 = cx + d * (-s * 0.42 + i * s * 0.40);
			cairo_move_to(cr, x0, cy - s * 0.30);
			cairo_line_to(cr, x0 + d * s * 0.42, cy);
			cairo_line_to(cr, x0, cy + s * 0.30);
			cairo_close_path(cr);
		}
		cairo_fill(cr);
	}
}

static gboolean on_round_draw(GtkWidget *w, cairo_t *cr, Round *r)
{
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	double cx = W / 2.0, cy = H / 2.0, rad = r->size / 2.0;
	gboolean dark = desktop_dark(w);
	/* A soft drop below, then the lit dome (in Dark, a smoked one). */
	cairo_arc(cr, cx, cy + 1, rad, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 1, 1, 1, dark ? 0.08 : 0.6);
	cairo_fill(cr);
	cairo_arc(cr, cx, cy, rad - 0.5, 0, 2 * G_PI);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, cy - rad, 0, cy + rad);
	gboolean down = r->down && r->inside;
	if (dark && down) {
		stop(g, 0, 0x3a3a3d);
		stop(g, 1, 0x4a4a4e);
	} else if (dark) {
		stop(g, 0, 0x6e6e72);
		stop(g, 0.5, 0x5c5c60);
		stop(g, 0.52, 0x515155);
		stop(g, 1, 0x5a5a5e);
	} else if (down) {
		cairo_pattern_add_color_stop_rgb(g, 0, 0.62, 0.63, 0.66);
		cairo_pattern_add_color_stop_rgb(g, 1, 0.86, 0.87, 0.89);
	} else {
		cairo_pattern_add_color_stop_rgb(g, 0, 1, 1, 1);
		cairo_pattern_add_color_stop_rgb(g, 0.5, 0.93, 0.93, 0.95);
		cairo_pattern_add_color_stop_rgb(g, 0.52, 0.87, 0.87, 0.89);
		cairo_pattern_add_color_stop_rgb(g, 1, 0.95, 0.95, 0.97);
	}
	cairo_set_source(cr, g);
	cairo_fill_preserve(cr);
	cairo_pattern_destroy(g);
	cairo_set_line_width(cr, 1);
	if (dark)
		cairo_set_source_rgba(cr, 0, 0, 0, r->inside ? 0.85 : 0.7);
	else
		cairo_set_source_rgba(cr, 0.33, 0.34, 0.37, r->inside ? 0.9 : 0.75);
	cairo_stroke(cr);
	if (dark)
		hex(cr, 0xe5e5e7, 1);
	else
		cairo_set_source_rgb(cr, 0.16, 0.16, 0.18);
	glyph(cr, r->glyph, cx + (!strcmp(r->glyph, "play") ? rad * 0.06 : 0), cy, rad * 0.95);
	return TRUE;
}

static gboolean on_round_press(GtkWidget *w, GdkEventButton *e, Round *r)
{
	if (e->button == 1 && e->type == GDK_BUTTON_PRESS) {
		r->down = TRUE;
		gtk_widget_queue_draw(w);
	}
	return TRUE;
}

static gboolean on_round_release(GtkWidget *w, GdkEventButton *e, Round *r)
{
	if (e->button != 1 || !r->down)
		return TRUE;
	r->down = FALSE;
	gtk_widget_queue_draw(w);
	if (r->inside && r->clicked)
		r->clicked();
	return TRUE;
}

static gboolean on_round_cross(GtkWidget *w, GdkEventCrossing *e, Round *r)
{
	r->inside = e->type == GDK_ENTER_NOTIFY;
	gtk_widget_queue_draw(w);
	return FALSE;
}

static void round_free(Round *r)
{
	g_free(r->glyph);
	g_free(r);
}

GtkWidget *round_button_new(const char *g, int size, void (*clicked)(void))
{
	Round *r = g_new0(Round, 1);
	r->glyph = g_strdup(g);
	r->size = size;
	r->clicked = clicked;
	GtkWidget *w = gtk_drawing_area_new();
	gtk_widget_set_size_request(w, size + 4, size + 4);
	gtk_widget_set_valign(w, GTK_ALIGN_CENTER);
	gtk_widget_add_events(w, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
	g_object_set_data_full(G_OBJECT(w), "round", r, (GDestroyNotify)round_free);
	g_signal_connect(w, "draw", G_CALLBACK(on_round_draw), r);
	g_signal_connect(w, "button-press-event", G_CALLBACK(on_round_press), r);
	g_signal_connect(w, "button-release-event", G_CALLBACK(on_round_release), r);
	g_signal_connect(w, "enter-notify-event", G_CALLBACK(on_round_cross), r);
	g_signal_connect(w, "leave-notify-event", G_CALLBACK(on_round_cross), r);
	return w;
}

void round_button_set_glyph(GtkWidget *w, const char *g)
{
	Round *r = g_object_get_data(G_OBJECT(w), "round");
	if (r && strcmp(r->glyph, g)) {
		g_free(r->glyph);
		r->glyph = g_strdup(g);
		gtk_widget_queue_draw(w);
	}
}
