/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Year: twelve little months, each day shaded by how much is on (yellow, orange, red,
 * as Catalina's); click a day to go to it, a month's name to see the month. And the
 * little month under the sidebar's calendars, with its own arrows. */
#include "cal.h"

#include <string.h>

/* One month's days in a grid of 7 columns and 6 rows from (x, y), each cell cw by ch.
 * counts: events on each day of the month (or NULL). hl: the days to mark, as the
 * sidebar's month marks the view's. */
static void draw_days(GtkWidget *w, cairo_t *cr, double x, double y, double cw, double ch, int year, int month,
		      const int *counts, gint64 hl_from, gint64 hl_to, double px, gboolean show_others)
{
	const Palette *p = palette_now();
	gint64 first = day_start(year, month, 1);
	gint64 start = week_start_of(first);
	gint64 today = day_floor(g_get_real_time() / G_USEC_PER_SEC);
	/* The weekday letters. */
	for (int c = 0; c < 7; c++) {
		char letter[2] = {day_abbr(first_weekday() + c)[0], 0};
		PangoLayout *l = layout_text(w, letter, px * 0.9, PANGO_WEIGHT_SEMIBOLD);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		show_layout(cr, l, x + c * cw + (cw - lw) / 2, y + (ch - lh) / 2, p->dim);
		g_object_unref(l);
	}
	/* The highlight behind the view's days, in rows. */
	for (int i = 0; i < 42; i++) {
		gint64 day = add_days(start, i);
		if (!(hl_from && day >= hl_from && day < hl_to))
			continue;
		int r = i / 7, c = i % 7;
		cairo_set_source_rgba(cr, p->fg[0], p->fg[1], p->fg[2], 0.10);
		round_rect(cr, x + c * cw + 1, y + (r + 1) * ch + 1, cw - 2, ch - 2, MIN(cw, ch) / 2 - 1);
		cairo_fill(cr);
	}
	for (int i = 0; i < 42; i++) {
		gint64 day = add_days(start, i);
		int yy, m, d;
		ymd(day, &yy, &m, &d);
		gboolean in = m == month;
		if (!in && !show_others)
			continue;
		int r = i / 7, c = i % 7;
		double cx = x + c * cw + cw / 2, cy = y + (r + 1) * ch + ch / 2;
		double rad = MIN(cw, ch) / 2 - 1;
		const double *ink = in ? p->fg : p->dim;
		const double white[3] = {1, 1, 1};
		if (day == today) {
			cairo_set_source_rgb(cr, p->today[0], p->today[1], p->today[2]);
			cairo_arc(cr, cx, cy, rad, 0, 2 * G_PI);
			cairo_fill(cr);
			ink = white;
		} else if (in && counts && counts[d - 1]) {
			int n = counts[d - 1];
			/* Yellow, orange, red: one, two or three, four or more. */
			if (n == 1)
				cairo_set_source_rgba(cr, 1, 0.80, 0, 0.42);
			else if (n <= 3)
				cairo_set_source_rgba(cr, 1, 0.58, 0, 0.55);
			else
				cairo_set_source_rgba(cr, 1, 0.23, 0.19, 0.62);
			cairo_arc(cr, cx, cy, rad, 0, 2 * G_PI);
			cairo_fill(cr);
		}
		g_autofree char *num = g_strdup_printf("%d", d);
		PangoLayout *l = layout_text(w, num, px, day == today ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		show_layout(cr, l, cx - lw / 2.0, cy - lh / 2.0, ink);
		g_object_unref(l);
	}
}

/* The day under a point of a month drawn by draw_days, or 0. */
static gint64 day_under(double x, double y, double cw, double ch, int year, int month, double mx, double my)
{
	int c = (int)((mx - x) / cw), r = (int)((my - y) / ch) - 1;
	if (c < 0 || c > 6 || r < 0 || r > 5)
		return 0;
	gint64 start = week_start_of(day_start(year, month, 1));
	return add_days(start, r * 7 + c);
}

/* ---- Year ---- */

typedef struct {
	GtkWidget *area;
	int year;
	int counts[12][31];
	gboolean counted;
} Year;

static Year *year_of(GtkWidget *w)
{
	return g_object_get_data(G_OBJECT(w), "year");
}

static void count(Year *yr)
{
	gint64 from = day_start(yr->year, 1, 1);
	int n = day_diff(from, day_start(yr->year + 1, 1, 1));
	int *all = g_new0(int, n);
	store_day_counts(from, n, all);
	memset(yr->counts, 0, sizeof yr->counts);
	int i = 0;
	for (int m = 1; m <= 12; m++)
		for (int d = 1; d <= days_in_month(yr->year, m); d++)
			yr->counts[m - 1][d - 1] = i < n ? all[i++] : 0;
	g_free(all);
	yr->counted = TRUE;
}

/* Where each month goes. */
static void year_layout(Year *yr, int m, double *x, double *y, double *bw, double *bh, int *cols)
{
	double W = gtk_widget_get_allocated_width(yr->area), H = gtk_widget_get_allocated_height(yr->area);
	*cols = W >= 720 ? 4 : 3;
	int rows = 12 / *cols;
	*bw = (W - 20) / *cols;
	*bh = (H - 10) / rows;
	*x = 10 + ((m - 1) % *cols) * *bw;
	*y = 4 + ((m - 1) / *cols) * *bh;
}

static gboolean year_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	Year *yr = year_of(w);
	if (!yr->counted)
		count(yr);
	const Palette *p = palette_now();
	cairo_set_source_rgb(cr, p->bg[0], p->bg[1], p->bg[2]);
	cairo_paint(cr);
	int ty, tm, td;
	ymd(g_get_real_time() / G_USEC_PER_SEC, &ty, &tm, &td);
	for (int m = 1; m <= 12; m++) {
		double x, y, bw, bh;
		int cols;
		year_layout(yr, m, &x, &y, &bw, &bh, &cols);
		double cw = (bw - 24) / 7, ch = (bh - 34) / 7;
		double px = CLAMP(ch * 0.52, 9, 13);
		PangoLayout *l = layout_text(w, month_name(m), px + 4, PANGO_WEIGHT_SEMIBOLD);
		show_layout(cr, l, x + 12, y + 4, yr->year == ty && m == tm ? p->today : p->fg);
		g_object_unref(l);
		draw_days(w, cr, x + 12, y + 28, cw, ch, yr->year, m, yr->counts[m - 1], 0, 0, px, FALSE);
	}
	return TRUE;
}

static gboolean year_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	Year *yr = year_of(w);
	if (e->button != 1)
		return FALSE;
	for (int m = 1; m <= 12; m++) {
		double x, y, bw, bh;
		int cols;
		year_layout(yr, m, &x, &y, &bw, &bh, &cols);
		if (e->x < x || e->x >= x + bw || e->y < y || e->y >= y + bh)
			continue;
		if (e->y < y + 26) {
			window_go(day_start(yr->year, m, 1), VIEW_MONTH);
			return TRUE;
		}
		double cw = (bw - 24) / 7, ch = (bh - 34) / 7;
		gint64 day = day_under(x + 12, y + 28, cw, ch, yr->year, m, e->x, e->y);
		int dy, dm, dd;
		if (day) {
			ymd(day, &dy, &dm, &dd);
			if (dm == m)
				window_go(day, VIEW_DAY);
		}
		return TRUE;
	}
	return TRUE;
}

static gboolean year_scroll(GtkWidget *w, GdkEventScroll *e, gpointer u)
{
	(void)u;
	Year *yr = year_of(w);
	int dir = e->direction == GDK_SCROLL_UP ? -1 : e->direction == GDK_SCROLL_DOWN ? 1 : 0;
	if (e->direction == GDK_SCROLL_SMOOTH) {
		double dx, dy;
		gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
		dir = dy > 0.5 ? 1 : dy < -0.5 ? -1 : 0;
	}
	if (dir)
		window_go(day_start(yr->year + dir, 1, 1), VIEW_YEAR);
	return TRUE;
}

GtkWidget *year_new(void)
{
	Year *yr = g_new0(Year, 1);
	yr->area = gtk_drawing_area_new();
	gtk_widget_add_events(yr->area, GDK_BUTTON_PRESS_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
	g_object_set_data_full(G_OBJECT(yr->area), "year", yr, g_free);
	g_signal_connect(yr->area, "draw", G_CALLBACK(year_draw), NULL);
	g_signal_connect(yr->area, "button-press-event", G_CALLBACK(year_press), NULL);
	g_signal_connect(yr->area, "scroll-event", G_CALLBACK(year_scroll), NULL);
	return yr->area;
}

void year_set(GtkWidget *w, int year)
{
	Year *yr = year_of(w);
	yr->year = year;
	yr->counted = FALSE;
	gtk_widget_queue_draw(w);
}

/* ---- The sidebar's month ---- */

#define MINI_W 196
#define MINI_HEAD 28

typedef struct {
	GtkWidget *area;
	int year, month;
	gint64 view;            /* the view's day, to mark */
} Mini;

static Mini *mini_of(GtkWidget *w)
{
	return g_object_get_data(G_OBJECT(w), "mini");
}

static void mini_geom(Mini *mi, double *x, double *y, double *cw, double *ch)
{
	double W = gtk_widget_get_allocated_width(mi->area);
	*cw = (W - 16) / 7;
	*ch = 21;
	*x = 8;
	*y = MINI_HEAD;
}

static void mark_range(gint64 *from, gint64 *to)
{
	switch (settings.view) {
	case VIEW_DAY:
		*from = day_floor(view_date);
		*to = add_days(*from, 1);
		break;
	case VIEW_WEEK:
		*from = week_start_of(view_date);
		*to = add_days(*from, 7);
		break;
	default:
		*from = *to = 0;
	}
}

static gboolean mini_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	Mini *mi = mini_of(w);
	const Palette *p = palette_now();
	double W = gtk_widget_get_allocated_width(w);
	g_autofree char *head = g_strdup_printf("%s %d", month_name(mi->month), mi->year);
	PangoLayout *l = layout_text(w, head, 13, PANGO_WEIGHT_SEMIBOLD);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	show_layout(cr, l, (W - lw) / 2, (MINI_HEAD - lh) / 2 + 2, p->fg);
	g_object_unref(l);
	/* The arrows. */
	cairo_set_source_rgb(cr, p->dim[0], p->dim[1], p->dim[2]);
	cairo_set_line_width(cr, 1.6);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	double my = MINI_HEAD / 2.0 + 2;
	cairo_move_to(cr, 18, my - 5);
	cairo_line_to(cr, 13, my);
	cairo_line_to(cr, 18, my + 5);
	cairo_move_to(cr, W - 18, my - 5);
	cairo_line_to(cr, W - 13, my);
	cairo_line_to(cr, W - 18, my + 5);
	cairo_stroke(cr);
	double x, y, cw, ch;
	mini_geom(mi, &x, &y, &cw, &ch);
	gint64 from, to;
	mark_range(&from, &to);
	draw_days(w, cr, x, y, cw, ch, mi->year, mi->month, NULL, from, to, 11.5, TRUE);
	return TRUE;
}

static gboolean mini_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	Mini *mi = mini_of(w);
	if (e->button != 1 || e->type != GDK_BUTTON_PRESS)
		return FALSE;
	double W = gtk_widget_get_allocated_width(w);
	if (e->y < MINI_HEAD) {
		int dir = e->x < 36 ? -1 : e->x > W - 36 ? 1 : 0;
		if (dir) {
			mi->month += dir;
			if (mi->month < 1) {
				mi->month = 12;
				mi->year--;
			} else if (mi->month > 12) {
				mi->month = 1;
				mi->year++;
			}
			gtk_widget_queue_draw(w);
		}
		return TRUE;
	}
	double x, y, cw, ch;
	mini_geom(mi, &x, &y, &cw, &ch);
	gint64 day = day_under(x, y, cw, ch, mi->year, mi->month, e->x, e->y);
	if (day)
		window_go(day, settings.view == VIEW_YEAR ? VIEW_DAY : settings.view);
	return TRUE;
}

GtkWidget *mini_new(void)
{
	Mini *mi = g_new0(Mini, 1);
	mi->area = gtk_drawing_area_new();
	gtk_widget_set_size_request(mi->area, MINI_W, MINI_HEAD + 7 * 21 + 10);
	gtk_widget_add_events(mi->area, GDK_BUTTON_PRESS_MASK);
	g_object_set_data_full(G_OBJECT(mi->area), "mini", mi, g_free);
	g_signal_connect(mi->area, "draw", G_CALLBACK(mini_draw), NULL);
	g_signal_connect(mi->area, "button-press-event", G_CALLBACK(mini_press), NULL);
	return mi->area;
}

void mini_set(GtkWidget *w, gint64 day)
{
	Mini *mi = mini_of(w);
	int y, m, d;
	ymd(day, &y, &m, &d);
	mi->year = y;
	mi->month = m;
	mi->view = day;
	gtk_widget_queue_draw(w);
}
