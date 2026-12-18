/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The photo grid: one widget that draws what's in view, with a scroll bar of its own
 * (a library of thousands is far taller than the 32,767 pixels an X window can be).
 *
 * Its styles, as Catalina's:
 *   Years      a card a year: its number and a band of small photos from through it
 *   Months     a card a month: one photo large and a band of small ones beside it
 *   Days       a heading a day, then its photos in rows of one height, each its own shape
 *   All Photos square tiles, as many across as the zoom says
 *   Fit        an album (Favourites, Recently Deleted...): a title, then whole photos,
 *              each fitted in a square
 *   Imports    the same, a heading for each import
 *   Source     Import's: a card's photos, those already in the library dimmed
 *
 * The layout (where every item goes) is worked out once, when the photos, the style,
 * the zoom or the width change: a few milliseconds for thousands. Drawing then finds the
 * first item in view by halving, and draws until it's past the bottom; a photo whose
 * tile isn't ready yet is a grey square until thumbs.c has it. Tiles a screen above and
 * below are asked for too (after those in view), so scrolling finds them ready.
 */
#include "photos.h"

#include <math.h>
#include <string.h>
#include <time.h>

typedef enum { I_TILE, I_HEAD, I_CARD } ItemKind;

typedef struct {
	ItemKind kind;
	int x, y, w, h;
	int photo;             /* tiles: index into photos; heads and cards: the first photo's */
	int count;             /* heads and cards: how many photos */
	gint64 t;              /* heads and cards: the time it's for */
	int import;            /* G_IMPORTS heads: index into imports */
} Item;

struct Grid {
	GtkWidget *box, *area, *bar;
	GtkAdjustment *adj;
	GPtrArray *photos;
	GridStyle style;
	char *title, *subtitle;
	const char *const *links;
	GPtrArray *imports;
	double zoom;
	GArray *items;
	int laid_w, content_h, head_h;
	gboolean dirty;
	GHashTable *sel;       /* Photo* */
	int anchor, cursor;
	GridCalls calls;
	GdkRectangle link_box[4];
	gint64 t_end;          /* (to scroll to the end once laid out) */
	const Photo *t_photo;
	gboolean t_top;
	gint64 t_time;
	gboolean want_end;
	/* timing */
	gint64 frames, frame_us, frame_max;
};

#define PAD 20
#define GAP 2

static void rgb(const char *name, double c[3])
{
	theme_rgb(name, c);
}

/* ---- Time ---- */

static void local(gint64 t, struct tm *tm)
{
	time_t tt = (time_t)t;
	localtime_r(&tt, tm);
}

static int day_key(gint64 t)
{
	struct tm tm;
	local(t, &tm);
	return (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}

static gint64 start_of(int key, int unit)   /* unit: 0 day, 1 month, 2 year */
{
	struct tm tm = {0};
	tm.tm_year = key / 10000 - 1900;
	tm.tm_mon = unit == 2 ? 0 : (key / 100 % 100) - 1;
	tm.tm_mday = unit == 0 ? key % 100 : 1;
	tm.tm_isdst = -1;
	return (gint64)mktime(&tm);
}

static const char *const MONTHS[] = {"January", "February", "March", "April", "May", "June", "July",
				     "August", "September", "October", "November", "December"};
static const char *const DAYS[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};

static char *count_words(int n)
{
	if (n == 1)
		return g_strdup("1 Photo");
	if (n < 1000)
		return g_strdup_printf("%d Photos", n);
	return g_strdup_printf("%d,%03d Photos", n / 1000, n % 1000);
}

/* ---- Layout ---- */

static void add(Grid *g, Item it)
{
	g_array_append_val(g->items, it);
}

static Photo *P(Grid *g, int i)
{
	return g->photos->pdata[i];
}

/* Square cells, cols across, from y: tiles of photos [from, to). */
static int squares(Grid *g, int from, int to, int y, int avail, int cols)
{
	int cell = (avail - (cols - 1) * GAP) / cols;
	for (int i = from; i < to; i++) {
		int c = (i - from) % cols;
		if (c == 0 && i > from)
			y += cell + GAP;
		add(g, (Item){I_TILE, PAD + c * (cell + GAP), y, cell, cell, i, 0, 0, 0});
	}
	return to > from ? y + cell + GAP : y;
}

static int cols_for(double zoom, int lo, int hi)
{
	return (int)floor(hi - zoom * (hi - lo) + .5);
}

/* Days: rows of one height, each photo its own shape, filling the width. */
static int justified(Grid *g, int from, int to, int y, int avail, double target)
{
	int i = from;
	while (i < to) {
		double sum = 0;
		int j = i;
		while (j < to) {
			Photo *p = P(g, j);
			double a = p->w > 0 && p->h > 0 ? CLAMP((double)p->w / p->h, 0.5, 2.5) : 1.33;
			sum += a;
			j++;
			if (sum * target + (j - i - 1) * GAP >= avail)
				break;
		}
		double h = (avail - (j - i - 1) * GAP) / sum;
		if (j == to && h > target)
			h = target;   /* (the last row: not stretched) */
		int x = PAD, rh = (int)h;
		for (int k = i; k < j; k++) {
			Photo *p = P(g, k);
			double a = p->w > 0 && p->h > 0 ? CLAMP((double)p->w / p->h, 0.5, 2.5) : 1.33;
			int w = k == j - 1 && h < target ? PAD + avail - x : (int)(a * h);
			if (k == j - 1 && h >= target)
				w = (int)(a * h);
			add(g, (Item){I_TILE, x, y, MAX(8, w), rh, k, 0, 0, 0});
			x += w + GAP;
		}
		y += rh + GAP;
		i = j;
	}
	return y;
}

/* A card's band: n evenly chosen photos of [from, to), small tiles of size u, rows high. */
static void band(Grid *g, int from, int to, int x, int y, int cols, int rows, int u)
{
	int slots = cols * rows, n = to - from;
	int show = MIN(slots, n);
	for (int k = 0; k < show; k++) {
		int i = from + (int)((gint64)k * n / show);
		add(g, (Item){I_TILE, x + (k % cols) * (u + GAP), y + (k / cols) * (u + GAP), u, u, i, 0, 0, 0});
	}
}

static void layout(Grid *g, int width)
{
	g_array_set_size(g->items, 0);
	int avail = MAX(100, width - 2 * PAD), y = 0, n = g->photos ? (int)g->photos->len : 0;
	g->head_h = 0;
	if (g->style == G_FIT || g->style == G_IMPORTS || g->style == G_SOURCE) {
		g->head_h = g->title ? 86 : 10;
		y = g->head_h;
	} else
		y = 10;
	switch (g->style) {
	case G_ALL:
		y = squares(g, 0, n, y, avail, cols_for(g->zoom, 3, 12));
		break;
	case G_FIT:
	case G_SOURCE:
		y = squares(g, 0, n, y, avail, cols_for(g->zoom, 3, 9));
		break;
	case G_IMPORTS: {
		int cols = cols_for(g->zoom, 3, 9);
		for (int i = 0; i < n;) {
			int j = i;
			while (j < n && P(g, j)->import_id == P(g, i)->import_id)
				j++;
			int which = -1;
			for (guint k = 0; g->imports && k < g->imports->len; k++)
				if (((Import *)g->imports->pdata[k])->id == P(g, i)->import_id)
					which = (int)k;
			add(g, (Item){I_HEAD, PAD, y, avail, 40, i, j - i, P(g, i)->taken, which});
			y = squares(g, i, j, y + 40, avail, cols) + 12;
			i = j;
		}
		break;
	}
	case G_DAYS: {
		double target = 100 + g->zoom * 160;
		for (int i = 0; i < n;) {
			int key = day_key(P(g, i)->taken), j = i;
			while (j < n && day_key(P(g, j)->taken) == key)
				j++;
			add(g, (Item){I_HEAD, PAD, y, avail, 46, i, j - i, start_of(key, 0), -1});
			y = justified(g, i, j, y + 46, avail, target) + 14;
			i = j;
		}
		break;
	}
	case G_MONTHS: {
		int u = CLAMP(avail / 9, 56, 104);
		int cols = MAX(3, (avail + GAP) / (u + GAP));
		for (int i = 0; i < n;) {
			int key = day_key(P(g, i)->taken) / 100, j = i;
			while (j < n && day_key(P(g, j)->taken) / 100 == key)
				j++;
			int ch = 52 + 2 * u + GAP + 28;
			add(g, (Item){I_CARD, PAD, y, avail, ch, i, j - i, start_of(key * 100 + 1, 1), -1});
			/* Its key photo large, from the middle of the month; the rest beside. */
			int key_i = i + (j - i) / 2;
			add(g, (Item){I_TILE, PAD, y + 52, 2 * u + GAP, 2 * u + GAP, key_i, 0, 0, 0});
			if (j - i > 1)
				band(g, i, j, PAD + 2 * (u + GAP), y + 52, cols - 2, 2, u);
			y += ch;
			i = j;
		}
		break;
	}
	case G_YEARS: {
		int u = CLAMP(avail / 14, 38, 64);
		int cols = MAX(4, (avail + GAP) / (u + GAP));
		for (int i = 0; i < n;) {
			int key = day_key(P(g, i)->taken) / 10000, j = i;
			while (j < n && day_key(P(g, j)->taken) / 10000 == key)
				j++;
			int ch = 58 + 2 * u + GAP + 30;
			add(g, (Item){I_CARD, PAD, y, avail, ch, i, j - i, start_of(key * 10000 + 101, 2), -1});
			band(g, i, j, PAD, y + 58, cols, 2, u);
			y += ch;
			i = j;
		}
		break;
	}
	}
	g->content_h = y + 20;
	g->laid_w = width;
	g->dirty = FALSE;
}

static void update_adj(Grid *g)
{
	int h = gtk_widget_get_allocated_height(g->area);
	double v = gtk_adjustment_get_value(g->adj);
	gtk_adjustment_configure(g->adj, CLAMP(v, 0, MAX(0, g->content_h - h)), 0, MAX(g->content_h, h), 40, h * 0.9, h);
}

static void relayout(Grid *g)
{
	int w = gtk_widget_get_allocated_width(g->area);
	if (w <= 1)
		return;
	layout(g, w);
	update_adj(g);
	if (g->want_end) {
		g->want_end = FALSE;
		gtk_adjustment_set_value(g->adj, MAX(0, g->content_h - gtk_widget_get_allocated_height(g->area)));
	}
	if (g->t_photo || g->t_time) {
		for (guint k = 0; k < g->items->len; k++) {
			Item *it = &g_array_index(g->items, Item, k);
			gboolean hit = g->t_photo ? it->kind == I_TILE && P(g, it->photo) == g->t_photo
						  : (it->kind != I_TILE && it->t >= g->t_time) || (it->kind == I_TILE && P(g, it->photo)->taken >= g->t_time);
			if (hit) {
				int h = gtk_widget_get_allocated_height(g->area);
				double v = g->t_photo && !g->t_top ? it->y - h / 3 : it->y - 4;
				gtk_adjustment_set_value(g->adj, CLAMP(v, 0, MAX(0, g->content_h - h)));
				break;
			}
		}
		g->t_photo = NULL;
		g->t_top = FALSE;
		g->t_time = 0;
	}
}

/* The first item reaching below y (items are in order down the page). */
static guint first_at(Grid *g, int y)
{
	guint lo = 0, hi = g->items->len;
	while (lo < hi) {
		guint mid = (lo + hi) / 2;
		Item *it = &g_array_index(g->items, Item, mid);
		/* (cards hold their tiles: a card's bottom decides for it) */
		if (it->y + it->h < y)
			lo = mid + 1;
		else
			hi = mid;
	}
	/* Back to the start of a row or card that reaches y. */
	while (lo > 0 && g_array_index(g->items, Item, lo - 1).y + g_array_index(g->items, Item, lo - 1).h >= y)
		lo--;
	return lo;
}

/* ---- Drawing ---- */

static PangoLayout *text(Grid *g, const char *s, double px, int weight)
{
	PangoLayout *l = gtk_widget_create_pango_layout(g->area, s);
	PangoFontDescription *fd = pango_font_description_copy(pango_context_get_font_description(pango_layout_get_context(l)));
	pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
	pango_font_description_set_weight(fd, weight);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	return l;
}

static void show(cairo_t *cr, PangoLayout *l, double x, double y, const double c[3], double a)
{
	cairo_set_source_rgba(cr, c[0], c[1], c[2], a);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, l);
}

static void heart(cairo_t *cr, double x, double y, double s)
{
	cairo_move_to(cr, x + s / 2, y + s * .9);
	cairo_curve_to(cr, x - s * .1, y + s * .45, x + s * .05, y - s * .05, x + s / 2, y + s * .25);
	cairo_curve_to(cr, x + s * .95, y - s * .05, x + s * 1.1, y + s * .45, x + s / 2, y + s * .9);
	cairo_close_path(cr);
}

static void draw_tile(Grid *g, cairo_t *cr, Item *it, int top, const double fg[3], const double acc[3])
{
	Photo *p = P(g, it->photo);
	gboolean fit = g->style == G_FIT || g->style == G_IMPORTS || g->style == G_SOURCE;
	int y = it->y - top;
	cairo_surface_t *s = thumbs_get(p, it->w, it->h, fit ? T_FIT : T_CROP, TRUE);
	double ix = it->x, iy = y, iw = it->w, ih = it->h;
	if (s) {
		int sw, sh;
		thumbs_surface_size(s, &sw, &sh);
		if (fit) {
			ix = it->x + (it->w - sw) / 2;
			iy = y + (it->h - sh) / 2;
			iw = sw;
			ih = sh;
		}
		cairo_set_source_surface(cr, s, (int)ix, (int)iy);
		cairo_rectangle(cr, (int)ix, (int)iy, iw, ih);
		cairo_fill(cr);
	} else {
		cairo_set_source_rgba(cr, fg[0], fg[1], fg[2], 0.07);
		if (fit && p->w > 0 && p->h > 0) {
			double k = MIN((double)it->w / p->w, (double)it->h / p->h);
			iw = (int)(p->w * k);
			ih = (int)(p->h * k);
			ix = it->x + (it->w - iw) / 2;
			iy = y + (it->h - ih) / 2;
		}
		cairo_rectangle(cr, (int)ix, (int)iy, iw, ih);
		cairo_fill(cr);
	}
	if (g->style == G_SOURCE && p->dupe) {
		cairo_set_source_rgba(cr, 1, 1, 1, window_dark() ? .35 : .55);
		cairo_rectangle(cr, (int)ix, (int)iy, iw, ih);
		cairo_fill(cr);
	}
	if (p->fav && it->w >= 56 && g->style != G_SOURCE) {
		cairo_set_source_rgba(cr, 0, 0, 0, .35);
		heart(cr, ix + 6, iy + ih - 18, 13);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		heart(cr, ix + 5, iy + ih - 19, 13);
		cairo_fill(cr);
	}
	if (g_hash_table_contains(g->sel, p)) {
		cairo_set_source_rgb(cr, acc[0], acc[1], acc[2]);
		cairo_set_line_width(cr, 3);
		cairo_rectangle(cr, (int)ix + 1.5, (int)iy + 1.5, iw - 3, ih - 3);
		cairo_stroke(cr);
		if (g->style == G_SOURCE) {
			/* Chosen to import: a tick. */
			double cx = ix + iw - 13, cy = iy + ih - 13;
			cairo_arc(cr, cx, cy, 9, 0, 2 * G_PI);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_set_line_width(cr, 2);
			cairo_move_to(cr, cx - 4, cy);
			cairo_line_to(cr, cx - 1, cy + 3);
			cairo_line_to(cr, cx + 4, cy - 3);
			cairo_stroke(cr);
		}
	}
}

static void draw_head(Grid *g, cairo_t *cr, Item *it, int top, const double fg[3])
{
	int y = it->y - top;
	struct tm tm;
	local(it->t, &tm);
	g_autofree char *t = NULL, *sub = count_words(it->count);
	if (g->style == G_DAYS)
		t = g_strdup_printf("%s, %d %s %d", DAYS[tm.tm_wday], tm.tm_mday, MONTHS[tm.tm_mon], tm.tm_year + 1900);
	else if (g->style == G_IMPORTS) {
		Import *im = it->import >= 0 ? g->imports->pdata[it->import] : NULL;
		if (im) {
			struct tm itm;
			local(im->time, &itm);
			t = g_strdup_printf("%d %s %d", itm.tm_mday, MONTHS[itm.tm_mon], itm.tm_year + 1900);
			g_free(sub);
			sub = im->source && *im->source ? g_strdup_printf("%d Photo%s from %s", it->count, it->count == 1 ? "" : "s", im->source)
							: count_words(it->count);
		} else
			t = g_strdup("Earlier");
	}
	PangoLayout *l = text(g, t ? t : "", 15, PANGO_WEIGHT_BOLD);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	show(cr, l, it->x, y + it->h - lh - 10, fg, 1);
	g_object_unref(l);
	l = text(g, sub, 13, PANGO_WEIGHT_NORMAL);
	int sw, sh;
	pango_layout_get_pixel_size(l, &sw, &sh);
	show(cr, l, it->x + lw + 10, y + it->h - sh - 11, fg, 0.5);
	g_object_unref(l);
}

static void draw_card(Grid *g, cairo_t *cr, Item *it, int top, const double fg[3])
{
	int y = it->y - top;
	struct tm tm;
	local(it->t, &tm);
	g_autofree char *t = g->style == G_YEARS ? g_strdup_printf("%d", tm.tm_year + 1900)
						 : g_strdup_printf("%s %d", MONTHS[tm.tm_mon], tm.tm_year + 1900);
	g_autofree char *sub = count_words(it->count);
	PangoLayout *l = text(g, t, g->style == G_YEARS ? 26 : 21, PANGO_WEIGHT_BOLD);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	show(cr, l, it->x, y + 8, fg, 1);
	g_object_unref(l);
	l = text(g, sub, 13, PANGO_WEIGHT_NORMAL);
	show(cr, l, it->x, y + 10 + lh, fg, 0.5);
	g_object_unref(l);
}

static void draw_header(Grid *g, cairo_t *cr, int top, int W, const double fg[3], const double accent[3])
{
	if (!g->title || g->head_h - top <= 0)
		return;
	/* (links lighter on Dark, as the Mac's) */
	double acc[3];
	for (int i = 0; i < 3; i++)
		acc[i] = window_dark() ? accent[i] + (1 - accent[i]) * 0.35 : accent[i];
	int y = -top;
	PangoLayout *l = text(g, g->title, 30, PANGO_WEIGHT_BOLD);
	show(cr, l, PAD, y + 12, fg, 1);
	g_object_unref(l);
	int x = PAD;
	if (g->subtitle) {
		l = text(g, g->subtitle, 14, PANGO_WEIGHT_SEMIBOLD);
		int w, h;
		pango_layout_get_pixel_size(l, &w, &h);
		show(cr, l, x, y + 54, fg, 0.55);
		g_object_unref(l);
		x += w + 22;
	}
	for (int i = 0; g->links && g->links[i] && i < 4; i++) {
		l = text(g, g->links[i], 14, PANGO_WEIGHT_NORMAL);
		int w, h;
		pango_layout_get_pixel_size(l, &w, &h);
		show(cr, l, x, y + 54, acc, 1);
		g->link_box[i] = (GdkRectangle){x, 54, w, h};
		g_object_unref(l);
		x += w + 22;
	}
	cairo_set_source_rgba(cr, fg[0], fg[1], fg[2], 0.12);
	cairo_rectangle(cr, PAD, y + g->head_h - 8, W - 2 * PAD, 1);
	cairo_fill(cr);
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, Grid *g)
{
	gint64 t0 = g_get_monotonic_time();
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	if (g->dirty || g->laid_w != W)
		relayout(g);
	double base[3], fg[3], acc[3];
	rgb("theme_base_color", base);
	rgb("theme_fg_color", fg);
	rgb("theme_selected_bg_color", acc);
	cairo_set_source_rgb(cr, base[0], base[1], base[2]);
	cairo_paint(cr);
	int top = (int)gtk_adjustment_get_value(g->adj);
	draw_header(g, cr, top, W, fg, acc);
	if (g->items->len) {
		/* In view, then (asked for, not drawn) a screen above and below. */
		for (guint i = first_at(g, top); i < g->items->len; i++) {
			Item *it = &g_array_index(g->items, Item, i);
			if (it->y > top + H)
				break;
			if (it->y + it->h < top)
				continue;
			if (it->kind == I_TILE)
				draw_tile(g, cr, it, top, fg, acc);
			else if (it->kind == I_HEAD)
				draw_head(g, cr, it, top, fg);
			else
				draw_card(g, cr, it, top, fg);
		}
		gboolean fit = g->style == G_FIT || g->style == G_IMPORTS || g->style == G_SOURCE;
		for (guint i = first_at(g, top + H); i < g->items->len; i++) {
			Item *it = &g_array_index(g->items, Item, i);
			if (it->y > top + 2 * H)
				break;
			if (it->kind == I_TILE && it->y > top + H)
				thumbs_get(P(g, it->photo), it->w, it->h, fit ? T_FIT : T_CROP, FALSE);
		}
		for (guint i = first_at(g, MAX(0, top - H)); i < g->items->len; i++) {
			Item *it = &g_array_index(g->items, Item, i);
			if (it->y + it->h >= top)
				break;
			if (it->kind == I_TILE)
				thumbs_get(P(g, it->photo), it->w, it->h, fit ? T_FIT : T_CROP, FALSE);
		}
	}
	thumbs_frame();
	gint64 dt = g_get_monotonic_time() - t0;
	g->frames++;
	g->frame_us += dt;
	g->frame_max = MAX(g->frame_max, dt);
	if (timing_from && g->photos && g->photos->len) {
		g_printerr("g4-photos: the grid of %u drawn %d ms after starting\n", g->photos->len,
			   (int)((g_get_monotonic_time() - timing_from) / 1000));
		timing_from = 0;
	}
	return TRUE;
}

/* ---- Picking ---- */

static int item_at(Grid *g, double x, double y)
{
	int cy = (int)(y + gtk_adjustment_get_value(g->adj));
	for (guint i = first_at(g, cy); i < g->items->len; i++) {
		Item *it = &g_array_index(g->items, Item, i);
		if (it->y > cy)
			break;
		if (it->kind == I_TILE && x >= it->x && x < it->x + it->w && cy >= it->y && cy < it->y + it->h)
			return (int)i;
	}
	/* (no tile: a card or heading under it) */
	for (guint i = first_at(g, cy); i < g->items->len; i++) {
		Item *it = &g_array_index(g->items, Item, i);
		if (it->y > cy)
			break;
		if (it->kind != I_TILE && x >= it->x && x < it->x + it->w && cy >= it->y && cy < it->y + it->h)
			return (int)i;
	}
	return -1;
}

static void select_only(Grid *g, Photo *p)
{
	g_hash_table_remove_all(g->sel);
	if (p)
		g_hash_table_add(g->sel, p);
}

/* (G4_PHOTOS_TEST: where the chosen photo is on the screen, for the tests' clicks) */
static void say_where(Grid *g)
{
	GdkWindow *w = gtk_widget_get_window(g->area);
	if (!w || !g->photos)
		return;
	int ox, oy, top = (int)gtk_adjustment_get_value(g->adj);
	gdk_window_get_origin(w, &ox, &oy);
	for (guint k = 0; k < g->items->len; k++) {
		Item *it = &g_array_index(g->items, Item, k);
		if (it->kind == I_TILE && it->photo == g->cursor) {
			g_printerr("g4-photos: chosen %s at %d,%d\n", photo_name(P(g, it->photo)), ox + it->x + it->w / 2,
				   oy + it->y - top + it->h / 2);
			return;
		}
	}
}

static void changed(Grid *g)
{
	gtk_widget_queue_draw(g->area);
	if (g_getenv("G4_PHOTOS_TEST"))
		say_where(g);
	if (g->calls.changed)
		g->calls.changed(g);
}

static int index_of(Grid *g, const Photo *p)
{
	for (guint i = 0; g->photos && i < g->photos->len; i++)
		if (g->photos->pdata[i] == p)
			return (int)i;
	return -1;
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Grid *g)
{
	gtk_widget_grab_focus(w);
	if (e->type != GDK_BUTTON_PRESS && e->type != GDK_2BUTTON_PRESS)
		return TRUE;
	int top = (int)gtk_adjustment_get_value(g->adj);
	for (int i = 0; g->links && g->links[i] && i < 4; i++) {
		GdkRectangle *r = &g->link_box[i];
		if (e->button == 1 && e->x >= r->x && e->x < r->x + r->width && e->y + top >= r->y && e->y + top < r->y + r->height) {
			if (g->calls.link)
				g->calls.link(g, i);
			return TRUE;
		}
	}
	int k = item_at(g, e->x, e->y);
	Item *it = k >= 0 ? &g_array_index(g->items, Item, k) : NULL;
	if (it && (g->style == G_YEARS || g->style == G_MONTHS)) {
		if (e->button == 1 && g->calls.picked) {
			gint64 t = it->kind == I_TILE ? P(g, it->photo)->taken : it->t;
			g->calls.picked(g, t, g->style);
		}
		return TRUE;
	}
	if (!it || it->kind != I_TILE) {
		if (e->button == 1 && !(e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) && g_hash_table_size(g->sel)) {
			select_only(g, NULL);
			changed(g);
		}
		if (e->button == 3 && g->calls.menu)
			g->calls.menu(g, e);
		return TRUE;
	}
	Photo *p = P(g, it->photo);
	if (e->button == 3) {
		if (!g_hash_table_contains(g->sel, p)) {
			select_only(g, p);
			g->anchor = g->cursor = it->photo;
			changed(g);
		}
		if (g->calls.menu)
			g->calls.menu(g, e);
		return TRUE;
	}
	if (e->button != 1)
		return TRUE;
	if (e->type == GDK_2BUTTON_PRESS) {
		if (g->calls.open)
			g->calls.open(g, p);
		return TRUE;
	}
	if (e->state & GDK_SHIFT_MASK) {
		int a = MIN(g->anchor, it->photo), b = MAX(g->anchor, it->photo);
		if (!(e->state & GDK_CONTROL_MASK))
			g_hash_table_remove_all(g->sel);
		for (int i = MAX(0, a); i <= b && i < (int)g->photos->len; i++)
			g_hash_table_add(g->sel, P(g, i));
	} else if (e->state & GDK_CONTROL_MASK) {
		if (!g_hash_table_remove(g->sel, p))
			g_hash_table_add(g->sel, p);
		g->anchor = it->photo;
	} else if (g->style == G_SOURCE) {
		/* (Import's: a click chooses, or unchooses, one) */
		if (!g_hash_table_remove(g->sel, p))
			g_hash_table_add(g->sel, p);
		g->anchor = it->photo;
	} else {
		select_only(g, p);
		g->anchor = it->photo;
	}
	g->cursor = it->photo;
	changed(g);
	return TRUE;
}

static void scroll_by(Grid *g, double dy)
{
	int h = gtk_widget_get_allocated_height(g->area);
	double v = gtk_adjustment_get_value(g->adj) + dy;
	gtk_adjustment_set_value(g->adj, CLAMP(v, 0, MAX(0, g->content_h - h)));
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, Grid *g)
{
	(void)w;
	double dx, dy;
	if (e->direction == GDK_SCROLL_UP)
		scroll_by(g, -96);
	else if (e->direction == GDK_SCROLL_DOWN)
		scroll_by(g, 96);
	else if (gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy))
		scroll_by(g, dy * 48);
	return TRUE;
}

/* Keeps the cursor's photo in view. */
static void reveal(Grid *g, int i)
{
	for (guint k = 0; k < g->items->len; k++) {
		Item *it = &g_array_index(g->items, Item, k);
		if (it->kind == I_TILE && it->photo == i) {
			int h = gtk_widget_get_allocated_height(g->area), top = (int)gtk_adjustment_get_value(g->adj);
			if (it->y < top)
				gtk_adjustment_set_value(g->adj, it->y - 8);
			else if (it->y + it->h > top + h)
				gtk_adjustment_set_value(g->adj, MIN(it->y + it->h + 8 - h, MAX(0, g->content_h - h)));
			return;
		}
	}
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Grid *g)
{
	(void)w;
	int n = g->photos ? (int)g->photos->len : 0;
	guint k = e->keyval;
	int h = gtk_widget_get_allocated_height(g->area);
	if (k == GDK_KEY_Page_Down || k == GDK_KEY_Page_Up) {
		scroll_by(g, (k == GDK_KEY_Page_Down ? 1 : -1) * h * 0.9);
		return TRUE;
	}
	if (k == GDK_KEY_Home || k == GDK_KEY_End) {
		gtk_adjustment_set_value(g->adj, k == GDK_KEY_Home ? 0 : MAX(0, g->content_h - h));
		return TRUE;
	}
	if ((e->state & GDK_CONTROL_MASK) && k == GDK_KEY_a && g->style != G_YEARS && g->style != G_MONTHS) {
		for (int i = 0; i < n; i++)
			g_hash_table_add(g->sel, P(g, i));
		changed(g);
		return TRUE;
	}
	if (n && g->style != G_YEARS && g->style != G_MONTHS &&
	    (k == GDK_KEY_Left || k == GDK_KEY_Right || k == GDK_KEY_Up || k == GDK_KEY_Down)) {
		int c = g_hash_table_size(g->sel) ? g->cursor : n - 1, step = 1;
		if (k == GDK_KEY_Up || k == GDK_KEY_Down) {
			/* A row: the photos whose tiles start on the cursor's row. */
			int row_y = -1;
			step = 0;
			for (guint q = 0; q < g->items->len; q++) {
				Item *it = &g_array_index(g->items, Item, q);
				if (it->kind == I_TILE && it->photo == c)
					row_y = it->y;
			}
			for (guint q = 0; q < g->items->len; q++) {
				Item *it = &g_array_index(g->items, Item, q);
				if (it->kind == I_TILE && it->y == row_y)
					step++;
			}
			step = MAX(1, step);
		}
		c += (k == GDK_KEY_Left || k == GDK_KEY_Up ? -1 : 1) * step;
		c = CLAMP(c, 0, n - 1);
		if (e->state & GDK_SHIFT_MASK)
			g_hash_table_add(g->sel, P(g, c));
		else {
			select_only(g, P(g, c));
			g->anchor = c;
		}
		g->cursor = c;
		reveal(g, c);
		changed(g);
		return TRUE;
	}
	if ((k == GDK_KEY_Return || k == GDK_KEY_KP_Enter || k == GDK_KEY_space) && g_hash_table_size(g->sel) && g->calls.open &&
	    g->cursor >= 0 && g->cursor < n) {
		g->calls.open(g, P(g, g->cursor));
		return TRUE;
	}
	if (g->calls.key) {
		g->calls.key(g, e);
		return TRUE;
	}
	return FALSE;
}

static void on_value(GtkAdjustment *a, Grid *g)
{
	(void)a;
	gtk_widget_queue_draw(g->area);
}

static void on_size(GtkWidget *w, GdkRectangle *r, Grid *g)
{
	(void)w; (void)r;
	g->dirty = TRUE;
}

static void on_realize(GtkWidget *w, Grid *g)
{
	(void)g;
	thumbs_set_window(gtk_widget_get_window(w));
}

static void report(Grid *g)
{
	if (g->frames && g_getenv("G4_PHOTOS_TIMING"))
		g_printerr("g4-photos: %" G_GINT64_FORMAT " frames drawn, %.1f ms each on average, the slowest %.1f ms\n", g->frames,
			   g->frame_us / 1000.0 / g->frames, g->frame_max / 1000.0);
}

static void on_destroy(GtkWidget *w, Grid *g)
{
	(void)w;
	report(g);
}

/* ---- Its outside ---- */

static GSList *all_grids;

/* Tiles came: every grid draws again (a frame: those in view are cheap). */
static void tiles_ready(void)
{
	for (GSList *l = all_grids; l; l = l->next)
		gtk_widget_queue_draw(((Grid *)l->data)->area);
}

Grid *grid_new(void)
{
	Grid *g = g_new0(Grid, 1);
	all_grids = g_slist_prepend(all_grids, g);
	thumbs_ready = tiles_ready;
	g->items = g_array_new(FALSE, FALSE, sizeof(Item));
	g->sel = g_hash_table_new(NULL, NULL);
	g->zoom = 0.5;
	g->adj = gtk_adjustment_new(0, 0, 1, 40, 400, 400);
	g->area = gtk_drawing_area_new();
	gtk_widget_set_can_focus(g->area, TRUE);
	gtk_widget_add_events(g->area, GDK_BUTTON_PRESS_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK | GDK_KEY_PRESS_MASK);
	gtk_widget_set_hexpand(g->area, TRUE);
	gtk_widget_set_vexpand(g->area, TRUE);
	g_signal_connect(g->area, "draw", G_CALLBACK(on_draw), g);
	g_signal_connect(g->area, "button-press-event", G_CALLBACK(on_press), g);
	g_signal_connect(g->area, "scroll-event", G_CALLBACK(on_scroll), g);
	g_signal_connect(g->area, "key-press-event", G_CALLBACK(on_key), g);
	g_signal_connect(g->area, "size-allocate", G_CALLBACK(on_size), g);
	g_signal_connect(g->area, "realize", G_CALLBACK(on_realize), g);
	g_signal_connect(g->area, "destroy", G_CALLBACK(on_destroy), g);
	g_signal_connect(g->adj, "value-changed", G_CALLBACK(on_value), g);
	g->bar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, g->adj);
	g->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(g->box), g->area, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(g->box), g->bar, FALSE, FALSE, 0);
	return g;
}

GtkWidget *grid_widget(Grid *g)
{
	return g->box;
}

void grid_set_calls(Grid *g, const GridCalls *c)
{
	g->calls = *c;
}

void grid_set(Grid *g, GPtrArray *photos, GridStyle style, const char *title, const char *subtitle)
{
	gboolean same = g->photos == photos && g->style == style;
	if (!same || !photos) {
		g_hash_table_remove_all(g->sel);
		g->anchor = g->cursor = 0;
	} else {
		/* (the same list again, maybe grown: keep the chosen ones that are still there) */
		GHashTable *keep = g_hash_table_new(NULL, NULL);
		for (guint i = 0; i < photos->len; i++)
			if (g_hash_table_contains(g->sel, photos->pdata[i]))
				g_hash_table_add(keep, photos->pdata[i]);
		g_hash_table_destroy(g->sel);
		g->sel = keep;
	}
	g->photos = photos;
	g->style = style;
	g_free(g->title);
	g_free(g->subtitle);
	g->title = g_strdup(title);
	g->subtitle = g_strdup(subtitle);
	g->links = NULL;
	g->dirty = TRUE;
	if (!same)
		gtk_adjustment_set_value(g->adj, 0);
	gtk_widget_queue_draw(g->area);
	if (gtk_widget_get_allocated_width(g->area) > 1)
		relayout(g);
}

void grid_set_links(Grid *g, const char *const *links)
{
	g->links = links;
	gtk_widget_queue_draw(g->area);
}

void grid_set_imports(Grid *g, GPtrArray *imports)
{
	g->imports = imports;
	g->dirty = TRUE;
}

void grid_set_zoom(Grid *g, double z)
{
	/* Keep the photo at the top of the view there. */
	int top = (int)gtk_adjustment_get_value(g->adj);
	guint k = first_at(g, top);
	const Photo *keep = NULL;
	for (; k < g->items->len && !keep; k++)
		if (g_array_index(g->items, Item, k).kind == I_TILE)
			keep = P(g, g_array_index(g->items, Item, k).photo);
	g->zoom = CLAMP(z, 0, 1);
	g->dirty = TRUE;
	if (keep && top > 0)
		g->t_photo = keep;
	relayout(g);
	gtk_widget_queue_draw(g->area);
}

void grid_scroll_to_end(Grid *g)
{
	g->want_end = TRUE;
	if (gtk_widget_get_allocated_width(g->area) > 1)
		relayout(g);
	gtk_widget_queue_draw(g->area);
}

void grid_scroll_to_photo(Grid *g, const Photo *p)
{
	g->t_photo = p;
	relayout(g);
	gtk_widget_queue_draw(g->area);
}

void grid_scroll_to_time(Grid *g, gint64 t)
{
	g->t_time = MAX(1, t);
	relayout(g);
	gtk_widget_queue_draw(g->area);
}

GPtrArray *grid_selection(Grid *g)
{
	GPtrArray *a = g_ptr_array_new();
	for (guint i = 0; g->photos && i < g->photos->len; i++)
		if (g_hash_table_contains(g->sel, g->photos->pdata[i]))
			g_ptr_array_add(a, g->photos->pdata[i]);
	return a;
}

void grid_select_none(Grid *g)
{
	g_hash_table_remove_all(g->sel);
	gtk_widget_queue_draw(g->area);
}

void grid_select_these(Grid *g, GPtrArray *these)
{
	g_hash_table_remove_all(g->sel);
	for (guint i = 0; i < these->len; i++)
		g_hash_table_add(g->sel, these->pdata[i]);
	changed(g);
}

void grid_redraw(Grid *g)
{
	gtk_widget_queue_draw(g->area);
}

void grid_focus(Grid *g)
{
	gtk_widget_grab_focus(g->area);
}

gboolean grid_at_end(Grid *g)
{
	double v = gtk_adjustment_get_value(g->adj);
	return v >= gtk_adjustment_get_upper(g->adj) - gtk_adjustment_get_page_size(g->adj) - 4;
}

/* The first photo whose tile is in view. */
const Photo *grid_top_photo(Grid *g)
{
	if (!g->photos || !g->items->len)
		return NULL;
	int top = (int)gtk_adjustment_get_value(g->adj);
	for (guint k = first_at(g, top); k < g->items->len; k++) {
		Item *it = &g_array_index(g->items, Item, k);
		if (it->kind == I_TILE && it->y + it->h > top)
			return P(g, it->photo);
	}
	return NULL;
}

void grid_scroll_to_photo_top(Grid *g, const Photo *p)
{
	g->t_photo = p;
	g->t_top = TRUE;
	relayout(g);
	gtk_widget_queue_draw(g->area);
}

GridStyle grid_style(Grid *g)
{
	return g->style;
}

int grid_index_of(Grid *g, const Photo *p)
{
	return index_of(g, p);
}
