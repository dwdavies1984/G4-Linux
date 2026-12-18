/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The middle of the toolbar: the now-playing panel. A plain inset panel in the theme's
 * colours (light in Light, a lighter grey than the toolbar in Dark): the album's artwork
 * at its left; the song's name and, below it, its artist and album; the time gone and the
 * time left at either end of that line; and a thin bar along its foot showing how far the
 * song has played (click or drag along the foot to go elsewhere in it). Shuffle and repeat
 * sit in its top corners, in the accent when on; a click turns them. For a radio station:
 * the song it says it plays, the station, and how long it has played. With nothing
 * playing: the artwork's place and a note. A message (looking for music, importing a CD)
 * takes the second line for a few seconds.
 *
 * And the toolbar's glyph buttons (previous, play or pause, next): drawn flat, in the
 * theme's words colour, darker while pressed.
 */
#include "music.h"
#include <math.h>

static GtkWidget *panel;
static gboolean dragging;
static double drag_frac;
static char *message;
static double message_until;
static cairo_surface_t *art;       /* the artwork for what plays, at the panel's size */
static char *art_for;              /* (its album's key) */
static int art_size;

/* ---- Colours: the theme's, by name ---- */

void ui_colour(GtkWidget *w, const char *name, GdkRGBA *out, guint32 fallback)
{
	if (!gtk_style_context_lookup_color(gtk_widget_get_style_context(w), name, out))
		*out = (GdkRGBA){((fallback >> 16) & 255) / 255.0, ((fallback >> 8) & 255) / 255.0, (fallback & 255) / 255.0, 1};
}

gboolean ui_dark(GtkWidget *w)
{
	GdkRGBA c;
	ui_colour(w, "g4_window", &c, 0xececec);
	return 0.2126 * c.red + 0.7152 * c.green + 0.0722 * c.blue < 0.5;
}

static void set(cairo_t *cr, const GdkRGBA *c, double alpha)
{
	cairo_set_source_rgba(cr, c->red, c->green, c->blue, c->alpha * alpha);
}

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

/* Words in Inter, from x (align 0), centred on x (1) or ending at x (2), their top at y; returns the width. */
static double text(cairo_t *cr, const char *s, double x, double y, double max_w, double px, int weight, int align)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *d = pango_font_description_from_string("Inter");
	pango_font_description_set_absolute_size(d, px * PANGO_SCALE);
	pango_font_description_set_weight(d, weight);
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	pango_layout_set_text(l, s ? s : "", -1);
	pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	pango_layout_set_width(l, (int)(MAX(1, max_w) * PANGO_SCALE));
	pango_layout_set_single_paragraph_mode(l, TRUE);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	cairo_move_to(cr, align == 1 ? x - w / 2.0 : align == 2 ? x - w : x, y);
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

/* ---- Glyphs (the transport's, shuffle and repeat, the small note) ---- */

void glyph_draw(cairo_t *cr, const char *g, double cx, double cy, double s)
{
	if (!strcmp(g, "play")) {
		cairo_move_to(cr, cx - s * 0.30, cy - s * 0.42);
		cairo_line_to(cr, cx + s * 0.44, cy);
		cairo_line_to(cr, cx - s * 0.30, cy + s * 0.42);
		cairo_close_path(cr);
		cairo_fill(cr);
	} else if (!strcmp(g, "pause")) {
		cairo_rectangle(cr, cx - s * 0.30, cy - s * 0.40, s * 0.20, s * 0.80);
		cairo_rectangle(cr, cx + s * 0.10, cy - s * 0.40, s * 0.20, s * 0.80);
		cairo_fill(cr);
	} else if (!strcmp(g, "stop")) {
		cairo_rectangle(cr, cx - s * 0.30, cy - s * 0.30, s * 0.60, s * 0.60);
		cairo_fill(cr);
	} else if (!strcmp(g, "next") || !strcmp(g, "prev")) {
		double d = !strcmp(g, "next") ? 1 : -1;
		for (int i = 0; i < 2; i++) {
			double x0 = cx + d * (-s * 0.46 + i * s * 0.46);
			cairo_move_to(cr, x0, cy - s * 0.30);
			cairo_line_to(cr, x0 + d * s * 0.46, cy);
			cairo_line_to(cr, x0, cy + s * 0.30);
			cairo_close_path(cr);
		}
		cairo_fill(cr);
	} else if (!strcmp(g, "shuffle")) {
		cairo_set_line_width(cr, MAX(1.1, s * 0.1));
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		double x0 = cx - s * 0.45, x1 = cx + s * 0.30, y0 = cy - s * 0.25, y1 = cy + s * 0.25;
		cairo_move_to(cr, x0, y0);
		cairo_curve_to(cr, cx, y0, cx - s * 0.1, y1, x1, y1);
		cairo_move_to(cr, x0, y1);
		cairo_curve_to(cr, cx, y1, cx - s * 0.1, y0, x1, y0);
		cairo_stroke(cr);
		for (int i = 0; i < 2; i++) {
			double y = i ? y1 : y0;
			cairo_move_to(cr, x1 + s * 0.17, y);
			cairo_line_to(cr, x1 - s * 0.02, y - s * 0.15);
			cairo_line_to(cr, x1 - s * 0.02, y + s * 0.15);
			cairo_close_path(cr);
		}
		cairo_fill(cr);
	} else if (g_str_has_prefix(g, "repeat")) {
		cairo_set_line_width(cr, MAX(1.1, s * 0.1));
		double x0 = cx - s * 0.42, x1 = cx + s * 0.42, y0 = cy - s * 0.24, y1 = cy + s * 0.24, r = s * 0.14;
		cairo_move_to(cr, cx - s * 0.18, y0);
		cairo_line_to(cr, x1 - r, y0);
		cairo_arc(cr, x1 - r, y0 + r, r, -G_PI / 2, 0);
		cairo_line_to(cr, x1, y1 - r * 0.5);
		cairo_move_to(cr, cx + s * 0.18, y1);
		cairo_line_to(cr, x0 + r, y1);
		cairo_arc(cr, x0 + r, y1 - r, r, G_PI / 2, G_PI);
		cairo_line_to(cr, x0, y0 + r * 0.5);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - s * 0.18, y0 - s * 0.15);
		cairo_line_to(cr, cx - s * 0.02, y0);
		cairo_line_to(cr, cx - s * 0.18, y0 + s * 0.15);
		cairo_close_path(cr);
		cairo_move_to(cr, cx + s * 0.18, y1 - s * 0.15);
		cairo_line_to(cr, cx + s * 0.02, y1);
		cairo_line_to(cr, cx + s * 0.18, y1 + s * 0.15);
		cairo_close_path(cr);
		cairo_fill(cr);
		if (!strcmp(g, "repeat-one")) {
			cairo_set_line_width(cr, MAX(1, s * 0.09));
			cairo_move_to(cr, cx - s * 0.06, cy - s * 0.04);
			cairo_line_to(cr, cx + s * 0.03, cy - s * 0.10);
			cairo_line_to(cr, cx + s * 0.03, cy + s * 0.12);
			cairo_stroke(cr);
		}
	} else if (!strcmp(g, "note")) {
		cairo_save(cr);
		cairo_translate(cr, cx - s / 2, cy - s / 2);
		cairo_surface_t *n = ui_icon("note", (int)s, 0, 0, 0);
		cairo_mask_surface(cr, n, 0, 0);
		cairo_surface_destroy(n);
		cairo_restore(cr);
	}
}

/* ---- The panel ---- */

/* Where things are, for the panel's size. */
typedef struct {
	double art, x0, x1, bar_y;
} Geo;

static Geo geo(int w, int h)
{
	Geo g;
	g.art = h - 2;                 /* the artwork, square, inside the border */
	g.x0 = h + 8;                  /* the words, between x0 and x1 */
	g.x1 = w - 9;
	g.bar_y = h - 4;               /* the bar along the foot */
	return g;
}

static void ensure_art(int size)
{
	Album *a = player_track ? player_track->alb : NULL;
	const char *key = a ? a->key : NULL;
	if (size == art_size && !g_strcmp0(key, art_for))
		return;
	g_clear_pointer(&art, cairo_surface_destroy);
	g_free(art_for);
	art_for = g_strdup(key);
	art_size = size;
	cairo_surface_t *s = a ? art_surface(a, size) : NULL;
	art = s ? cairo_surface_reference(s) : NULL;
}

static const char *live_message(void)
{
	if (message && ui_monotonic() < message_until)
		return message;
	return NULL;
}

typedef struct {
	GdkRGBA bg, edge, ink, ink2, ink3, accent;
} Inks;

/* What is inside the panel (clipped to it): the artwork, the words, the bar. */
static void draw_inside(GtkWidget *wd, cairo_t *cr, int w, int h, const Inks *k)
{
	Geo g = geo(w, h);
	/* The artwork, or its place */
	ensure_art((int)g.art);
	if (art) {
		cairo_set_source_surface(cr, art, 1, 1);
		cairo_paint(cr);
	} else {
		art_placeholder(cr, wd, 1, 1, g.art);
	}
	set(cr, &k->edge, 1);
	cairo_rectangle(cr, g.art + 1, 1, 1, h - 2);
	cairo_fill(cr);

	const char *msg = live_message();
	double tw = g.x1 - g.x0, cx = (g.x0 + g.x1) / 2;
	if (!player_track && !player_station) {
		if (msg) {
			set(cr, &k->ink2, 1);
			text(cr, msg, cx, h / 2.0 - 8, tw, 12, 400, 1);
		} else {
			set(cr, &k->ink3, 1);
			glyph_draw(cr, "note", cx, h / 2.0, 20);
		}
		return;
	}

	/* Shuffle and repeat, in the top corners (not for a station) */
	if (player_track) {
		set(cr, player_shuffle ? &k->accent : &k->ink3, 1);
		glyph_draw(cr, "shuffle", g.x0 + 6, 10, 11);
		set(cr, player_repeat ? &k->accent : &k->ink3, 1);
		glyph_draw(cr, player_repeat == REPEAT_ONE ? "repeat-one" : "repeat", g.x1 - 6, 10, 11);
	}

	double inner = tw - 44;
	if (player_station) {
		const char *song = player_stream_title && *player_stream_title ? player_stream_title : player_station->name;
		set(cr, &k->ink, 1);
		text(cr, song, cx, 4, inner, 12.5, 500, 1);
		set(cr, &k->ink2, 1);
		g_autofree char *line = msg ? g_strdup(msg)
				    : player_stream_title && *player_stream_title
					? g_strdup(player_station->name)
					: g_strdup_printf("%s%s%d kbit/s", player_station->genre ? player_station->genre : "",
							  player_station->genre ? "  ·  " : "", player_station->bitrate);
		text(cr, line, cx, 21, inner - 70, 11.5, 400, 1);
		double p, len;
		set(cr, &k->ink3, 1);
		if (player_playing && player_position(&p, &len)) {
			g_autofree char *t = clock_text(p, FALSE);
			text(cr, t, g.x0, 22, 60, 10.5, 500, 0);
		}
		text(cr, player_playing ? "Live" : "", g.x1, 22, 60, 10.5, 500, 2);
		return;
	}

	Track *t = player_track;
	set(cr, &k->ink, 1);
	text(cr, t->title, cx, 4, inner, 12.5, 500, 1);
	g_autofree char *who = NULL;
	if (msg)
		who = g_strdup(msg);
	else if (t->artist && t->album)
		who = g_strdup_printf("%s — %s", t->artist, t->album);
	else
		who = g_strdup(t->artist ? t->artist : t->album ? t->album : "");
	set(cr, &k->ink2, 1);
	text(cr, who, cx, 21, inner - 70, 11.5, 400, 1);

	double p = 0, len = t->length;
	player_position(&p, &len);
	if (len <= 0)
		len = t->length;
	double frac = dragging ? drag_frac : len > 0 ? CLAMP(p / len, 0, 1) : 0;
	if (dragging)
		p = frac * len;
	g_autofree char *gone = clock_text(p, FALSE), *left = clock_text(MAX(0, len - p), TRUE);
	set(cr, &k->ink3, 1);
	text(cr, gone, g.x0, 22, 60, 10.5, 500, 0);
	text(cr, left, g.x1, 22, 60, 10.5, 500, 2);

	/* The bar along the foot: the whole song faint, what has played in the words' grey */
	double bx = g.art + 2, bw = w - bx;
	set(cr, &k->ink, 0.10);
	cairo_rectangle(cr, bx, g.bar_y, bw, 3);
	cairo_fill(cr);
	set(cr, &k->ink2, 1);
	cairo_rectangle(cr, bx, g.bar_y, bw * frac, 3);
	cairo_fill(cr);
}

static gboolean on_draw(GtkWidget *wd, cairo_t *cr, gpointer u)
{
	(void)u;
	int w = gtk_widget_get_allocated_width(wd), h = gtk_widget_get_allocated_height(wd);
	Inks k;
	ui_colour(wd, "g4_panel", &k.bg, 0xfafafb);
	ui_colour(wd, "g4_panel_border", &k.edge, 0xcdcdd1);
	ui_colour(wd, "g4_text", &k.ink, 0x1d1d1f);
	ui_colour(wd, "g4_text_secondary", &k.ink2, 0x6e6e73);
	ui_colour(wd, "g4_text_tertiary", &k.ink3, 0xa5a5aa);
	ui_colour(wd, "g4_accent", &k.accent, 0x007aff);
	rounded(cr, 0.5, 0.5, w - 1, h - 1, 4);
	set(cr, &k.bg, 1);
	cairo_fill_preserve(cr);
	cairo_save(cr);
	cairo_clip(cr);
	draw_inside(wd, cr, w, h, &k);
	cairo_restore(cr);
	rounded(cr, 0.5, 0.5, w - 1, h - 1, 4);
	set(cr, &k.edge, 1);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	return FALSE;
}

/* Where a press lands: the bar (and how far along), shuffle, repeat or nothing. */
enum { HIT_NONE, HIT_BAR, HIT_SHUFFLE, HIT_REPEAT };

static int hit(GtkWidget *wd, double x, double y, double *frac)
{
	int w = gtk_widget_get_allocated_width(wd), h = gtk_widget_get_allocated_height(wd);
	Geo g = geo(w, h);
	if (!player_track)
		return HIT_NONE;
	double bx = g.art + 2, bw = w - bx;
	if (frac)
		*frac = CLAMP((x - bx) / bw, 0, 1);
	if (y >= h - 11 && x >= bx)
		return HIT_BAR;
	if (y < 20 && x >= g.x0 - 2 && x <= g.x0 + 16)
		return HIT_SHUFFLE;
	if (y < 20 && x >= g.x1 - 16 && x <= g.x1 + 4)
		return HIT_REPEAT;
	return HIT_NONE;
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->button != 1 || e->type != GDK_BUTTON_PRESS)
		return FALSE;
	switch (hit(w, e->x, e->y, &drag_frac)) {
	case HIT_BAR:
		dragging = TRUE;
		gtk_widget_queue_draw(w);
		break;
	case HIT_SHUFFLE: ui_shuffle_toggle(); break;
	case HIT_REPEAT: ui_repeat_next(); break;
	default: break;
	}
	return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)u;
	if (dragging) {
		hit(w, e->x, e->y, &drag_frac);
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

static gboolean on_query_tooltip(GtkWidget *w, int x, int y, gboolean kb, GtkTooltip *tip, gpointer u)
{
	(void)kb; (void)u;
	switch (hit(w, x, y, NULL)) {
	case HIT_SHUFFLE: gtk_tooltip_set_text(tip, player_shuffle ? "Shuffle: on" : "Shuffle: off"); return TRUE;
	case HIT_REPEAT:
		gtk_tooltip_set_text(tip, player_repeat == REPEAT_OFF ? "Repeat: off" : player_repeat == REPEAT_ALL ? "Repeat: all" : "Repeat: this song");
		return TRUE;
	default: return FALSE;
	}
}

GtkWidget *panel_new(void)
{
	panel = gtk_drawing_area_new();
	gtk_widget_set_size_request(panel, 380, 42);
	gtk_widget_set_valign(panel, GTK_ALIGN_CENTER);
	gtk_widget_add_events(panel, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
	gtk_widget_set_has_tooltip(panel, TRUE);
	g_signal_connect(panel, "draw", G_CALLBACK(on_draw), NULL);
	g_signal_connect(panel, "button-press-event", G_CALLBACK(on_press), NULL);
	g_signal_connect(panel, "motion-notify-event", G_CALLBACK(on_motion), NULL);
	g_signal_connect(panel, "button-release-event", G_CALLBACK(on_release), NULL);
	g_signal_connect(panel, "query-tooltip", G_CALLBACK(on_query_tooltip), NULL);
	return panel;
}

void panel_update(void)
{
	if (panel) {
		/* (the artwork again: what plays may be another album, or its cover new) */
		g_clear_pointer(&art_for, g_free);
		art_size = 0;
		gtk_widget_queue_draw(panel);
	}
}

void panel_tick(void)
{
	if (!panel)
		return;
	static gboolean had_message;
	gboolean m = live_message() != NULL;
	if ((player_playing && !player_paused) || dragging || m != had_message)
		gtk_widget_queue_draw(panel);
	had_message = m;
}

void panel_message(const char *text)
{
	g_free(message);
	message = g_strdup(text);
	message_until = text ? ui_monotonic() + 5 : 0;
	if (panel)
		gtk_widget_queue_draw(panel);
}

/* ---- Glyph buttons ---- */

typedef struct {
	char *glyph;
	int size;
	void (*clicked)(void);
} Glyph;

static gboolean on_glyph_draw(GtkWidget *w, cairo_t *cr, Glyph *g)
{
	GtkWidget *b = gtk_widget_get_parent(w);
	GtkStyleContext *sc = gtk_widget_get_style_context(b);
	GdkRGBA c;
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &c);
	gdk_cairo_set_source_rgba(cr, &c);
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	glyph_draw(cr, g->glyph, W / 2.0 + (!strcmp(g->glyph, "play") ? 1 : 0), H / 2.0, g->size);
	return FALSE;
}

static void on_glyph_clicked(GtkButton *b, Glyph *g)
{
	(void)b;
	if (g->clicked)
		g->clicked();
}

static void glyph_free(Glyph *g)
{
	g_free(g->glyph);
	g_free(g);
}

GtkWidget *glyph_button_new(const char *glyph, int size, void (*clicked)(void))
{
	Glyph *g = g_new0(Glyph, 1);
	g->glyph = g_strdup(glyph);
	g->size = size;
	g->clicked = clicked;
	GtkWidget *b = gtk_button_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(b), "g4-glyph-button");
	gtk_style_context_add_class(gtk_widget_get_style_context(b), "transport");
	gtk_widget_set_can_focus(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, size + 8, size + 4);
	g_signal_connect(d, "draw", G_CALLBACK(on_glyph_draw), g);
	gtk_container_add(GTK_CONTAINER(b), d);
	g_object_set_data_full(G_OBJECT(b), "glyph", g, (GDestroyNotify)glyph_free);
	g_signal_connect(b, "clicked", G_CALLBACK(on_glyph_clicked), g);
	return b;
}

void glyph_button_set_glyph(GtkWidget *b, const char *glyph)
{
	Glyph *g = g_object_get_data(G_OBJECT(b), "glyph");
	if (g && strcmp(g->glyph, glyph)) {
		g_free(g->glyph);
		g->glyph = g_strdup(glyph);
		gtk_widget_queue_draw(b);
	}
}
