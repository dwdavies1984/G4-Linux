/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Day and Week: the days side by side, the hours down the side, all-day events in a
 * strip at the top, and the red line for now. One drawing area, scrolled by hand (so
 * the day names and the all-day strip stay put and line up with the columns).
 *
 * Drag on an empty stretch to make an event; drag an event to move it, or its bottom
 * edge to change when it ends (to the quarter hour); double-click to make one or to
 * open one. In the all-day strip, drag across days for an all-day event. */
#include "cal.h"

#include <math.h>
#include <string.h>

#define GUTTER 58
#define HEAD 30
#define ROW 20                          /* an all-day row */
#define MAX_ROWS 4
#define SNAP 15                         /* minutes */
#define EDGE 6                          /* pixels at an event's foot that resize it */

typedef struct {
	Occ occ;
	GdkRectangle r;
	gboolean allday;
} Box;

typedef enum { DRAG_NONE, DRAG_CREATE, DRAG_MOVE, DRAG_RESIZE, DRAG_DAYS, DRAG_DAYS_MOVE } DragMode;

typedef struct {
	GtkWidget *box, *area, *bar;
	GtkAdjustment *adj;
	gint64 first;
	int ndays;
	GArray *occ;
	GArray *boxes;
	double hour_h;
	int rows;
	double pending_hour;            /* scroll there once laid out (NAN: nothing pending) */
	DragMode drag;
	double px, py;
	gboolean moved;
	Occ dragged;
	int press_day, press_min;       /* where the press was: day index, minutes */
	int cur_day, cur_min;
	gint64 ghost_s, ghost_e;
} Grid;

static Grid *grid_of(GtkWidget *w)
{
	return g_object_get_data(G_OBJECT(w), "grid");
}

/* ---- Helpers shared by the views ---- */

void round_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
	r = MIN(r, MIN(w, h) / 2);
	if (r <= 0) {
		cairo_rectangle(cr, x, y, w, h);
		return;
	}
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

void event_ink(guint32 color, gboolean sel, EventInk *ink)
{
	double c[3];
	color_rgb(color, &c[0], &c[1], &c[2]);
	const Palette *p = palette_now();
	gboolean dk = is_dark();
	for (int i = 0; i < 3; i++) {
		ink->bar[i] = c[i];
		if (sel) {
			ink->fill[i] = c[i] * (dk ? 0.85 : 1);
			ink->text[i] = 1;
			ink->dim[i] = 0.92;
		} else if (dk) {
			ink->fill[i] = c[i] * 0.32 + p->bg[i] * 0.68;
			ink->text[i] = c[i] * 0.55 + 0.45;
			ink->dim[i] = c[i] * 0.45 + 0.35;
		} else {
			ink->fill[i] = c[i] * 0.22 + p->bg[i] * 0.78;
			ink->text[i] = c[i] * 0.52;
			ink->dim[i] = c[i] * 0.62;
		}
	}
}

PangoLayout *layout_text(GtkWidget *w, const char *text, double px, int weight)
{
	PangoLayout *l = gtk_widget_create_pango_layout(w, text);
	const PangoFontDescription *base = pango_context_get_font_description(gtk_widget_get_pango_context(w));
	PangoFontDescription *fd = base ? pango_font_description_copy(base) : pango_font_description_new();
	pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
	pango_font_description_set_weight(fd, weight);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	return l;
}

void show_layout(cairo_t *cr, PangoLayout *l, double x, double y, const double rgb[3])
{
	cairo_set_source_rgb(cr, rgb[0], rgb[1], rgb[2]);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, l);
}

/* ---- The context menu ---- */

static Occ menu_occ;
static GtkWidget *menu_widget;
static GdkRectangle menu_at;

static void menu_open(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	editor_open(menu_widget, &menu_at, &menu_occ, FALSE);
}

static void menu_delete(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	if (delete_occ(GTK_WINDOW(main_window), &menu_occ)) {
		window_select(NULL);
		window_refresh();
		window_sync(FALSE);
	}
}

static void menu_move(GtkMenuItem *i, gpointer u)
{
	(void)i;
	Calendar *to = u;
	GError *err = NULL;
	if (!event_move_to(menu_occ.ev, to, &err)) {
		window_status(err->message, TRUE);
		g_error_free(err);
		return;
	}
	window_select(NULL);
	window_refresh();
	window_sync(FALSE);
}

static void menu_contact(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	g_autofree char *q = g_shell_quote(menu_occ.ev->uid);
	g_autofree char *cmd = g_strdup_printf("g4-contacts --show %s", q);
	g_spawn_command_line_async(cmd, NULL);
}

void event_menu(GtkWidget *w, GdkEvent *e, const Occ *o, const GdkRectangle *at)
{
	menu_occ = *o;
	menu_widget = w;
	menu_at = *at;
	GtkWidget *m = gtk_menu_new();
	GtkWidget *i;
	if (o->ev->cal->birthdays) {
		i = gtk_menu_item_new_with_label("Show in Contacts");
		g_signal_connect(i, "activate", G_CALLBACK(menu_contact), NULL);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
	} else {
		i = gtk_menu_item_new_with_label("Open");
		g_signal_connect(i, "activate", G_CALLBACK(menu_open), NULL);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
	}
	if (calendar_writable(o->ev->cal)) {
		GtkWidget *sub = gtk_menu_new();
		for (guint k = 0; k < calendars->len; k++) {
			Calendar *c = calendars->pdata[k];
			if (!calendar_writable(c))
				continue;
			GtkWidget *ci = gtk_check_menu_item_new_with_label(c->name);
			gtk_check_menu_item_set_draw_as_radio(GTK_CHECK_MENU_ITEM(ci), TRUE);
			gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(ci), c == o->ev->cal);
			if (c != o->ev->cal)
				g_signal_connect(ci, "activate", G_CALLBACK(menu_move), c);
			gtk_menu_shell_append(GTK_MENU_SHELL(sub), ci);
		}
		i = gtk_menu_item_new_with_label("Calendar");
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(i), sub);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
		i = gtk_menu_item_new_with_label("Delete");
		g_signal_connect(i, "activate", G_CALLBACK(menu_delete), NULL);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
	}
	gtk_widget_show_all(m);
	gtk_menu_attach_to_widget(GTK_MENU(m), w, NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(m), e);
}

/* ---- Layout ---- */

static int top_y(Grid *g)
{
	return HEAD + g->rows * ROW + 8;
}

static double col_w(Grid *g)
{
	return (gtk_widget_get_allocated_width(g->area) - GUTTER) / (double)g->ndays;
}

static double col_x(Grid *g, int i)
{
	return GUTTER + i * col_w(g);
}

static gboolean long_event(const Occ *o)
{
	return o->allday || o->end - o->start >= DAY;
}

static void reload(Grid *g)
{
	if (g->occ)
		g_array_unref(g->occ);
	g->occ = store_range(g->first, add_days(g->first, g->ndays), FALSE);
	/* All-day rows needed: lanes of the long events. */
	int lane_end[64];
	int lanes = 0;
	for (guint i = 0; i < g->occ->len; i++) {
		Occ *o = &g_array_index(g->occ, Occ, i);
		if (!long_event(o))
			continue;
		int a = MAX(0, day_diff(g->first, o->start));
		int b = MIN(g->ndays - 1, day_diff(g->first, o->end - 1));
		int l = 0;
		while (l < lanes && lane_end[l] >= a)
			l++;
		if (l == lanes && lanes < 64)
			lanes++;
		if (l < 64)
			lane_end[l] = b;
	}
	g->rows = CLAMP(lanes, 1, MAX_ROWS);
}

static void update_adj(Grid *g)
{
	int h = gtk_widget_get_allocated_height(g->area);
	double view = MAX(h - top_y(g), 40);
	g->hour_h = MAX(view / settings.hours_shown, 22);
	double total = g->hour_h * 24;
	double v = gtk_adjustment_get_value(g->adj), to = CLAMP(v, 0, MAX(total - view, 0));
	/* (Only when something changed: this runs at every drawing, and a changed adjustment
	 * has the scroll bar drawn again, and with it this.) */
	if (to != v || gtk_adjustment_get_upper(g->adj) != total || gtk_adjustment_get_page_size(g->adj) != view ||
	    gtk_adjustment_get_step_increment(g->adj) != g->hour_h / 2)
		gtk_adjustment_configure(g->adj, to, 0, total, g->hour_h / 2, view * 0.9, view);
	if (!isnan(g->pending_hour) && h > 1) {
		gtk_adjustment_set_value(g->adj, CLAMP(g->pending_hour * g->hour_h, 0, MAX(total - view, 0)));
		g->pending_hour = NAN;
	}
}

/* A time on a day column from a y position in the window. */
static int min_at(Grid *g, double y)
{
	double content = y - top_y(g) + gtk_adjustment_get_value(g->adj);
	int m = (int)(content / g->hour_h * 60);
	m = (int)(floor(m / (double)SNAP) * SNAP);
	return CLAMP(m, 0, 24 * 60 - SNAP);
}

static int day_at_x(Grid *g, double x)
{
	int d = (int)((x - GUTTER) / col_w(g));
	return CLAMP(d, 0, g->ndays - 1);
}

/* ---- Drawing ---- */

typedef struct {
	Occ *o;
	int y1, y2;                     /* minutes */
	int col, ncols;
} Item;

static gint item_order(gconstpointer a, gconstpointer b)
{
	const Item *x = a, *y = b;
	if (x->y1 != y->y1)
		return x->y1 - y->y1;
	return (y->y2 - y->y1) - (x->y2 - x->y1);
}

/* Columns for overlapping events, as Calendar does: side by side within each cluster. */
static void lay_out(GArray *items)
{
	g_array_sort(items, item_order);
	guint start = 0;
	int cluster_end = -1;
	int col_end[32];
	int ncols = 0;
	for (guint i = 0; i <= items->len; i++) {
		Item *it = i < items->len ? &g_array_index(items, Item, i) : NULL;
		if (!it || it->y1 >= cluster_end) {
			for (guint k = start; k < i; k++)
				g_array_index(items, Item, k).ncols = MAX(ncols, 1);
			if (!it)
				break;
			start = i;
			ncols = 0;
			cluster_end = -1;
		}
		int c = 0;
		while (c < ncols && col_end[c] > it->y1)
			c++;
		if (c == ncols && ncols < 32)
			ncols++;
		c = MIN(c, 31);
		col_end[c] = it->y2;
		it->col = c;
		cluster_end = MAX(cluster_end, it->y2);
	}
}

static void draw_event_box(Grid *g, cairo_t *cr, Occ *o, double x, double y, double w, double h, gboolean allday)
{
	gboolean sel = selected.ev == o->ev && selected.start == o->start;
	EventInk ink;
	event_ink(o->ev->cal->color, sel, &ink);
	cairo_save(cr);
	round_rect(cr, x, y, w, h, 3);
	cairo_set_source_rgb(cr, ink.fill[0], ink.fill[1], ink.fill[2]);
	cairo_fill_preserve(cr);
	cairo_clip(cr);
	if (!sel) {
		cairo_set_source_rgb(cr, ink.bar[0], ink.bar[1], ink.bar[2]);
		cairo_rectangle(cr, x, y, 3, h);
		cairo_fill(cr);
	}
	const char *title = o->summary ? o->summary : "New Event";
	if (allday) {
		PangoLayout *l = layout_text(g->area, title, 12, PANGO_WEIGHT_SEMIBOLD);
		pango_layout_set_width(l, (int)((w - 10) * PANGO_SCALE));
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
		show_layout(cr, l, x + 7, y + 2, ink.text);
		g_object_unref(l);
	} else {
		g_autofree char *t = fmt_time(o->start);
		double ty = y + 2;
		gboolean room = h >= 30;
		if (room) {
			PangoLayout *lt = layout_text(g->area, t, 11, PANGO_WEIGHT_NORMAL);
			show_layout(cr, lt, x + 6, ty, ink.dim);
			g_object_unref(lt);
			ty += 13;
		}
		PangoLayout *l = layout_text(g->area, title, 12, PANGO_WEIGHT_BOLD);
		pango_layout_set_width(l, (int)((w - 9) * PANGO_SCALE));
		pango_layout_set_wrap(l, PANGO_WRAP_WORD);
		int lines = MAX(1, (int)((y + h - ty - 2) / 15));
		pango_layout_set_height(l, -lines);
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
		show_layout(cr, l, x + 6, ty, ink.text);
		int lh;
		pango_layout_get_pixel_size(l, NULL, &lh);
		g_object_unref(l);
		if (o->location && ty + lh + 14 < y + h) {
			PangoLayout *ll = layout_text(g->area, o->location, 11, PANGO_WEIGHT_NORMAL);
			pango_layout_set_width(ll, (int)((w - 9) * PANGO_SCALE));
			pango_layout_set_ellipsize(ll, PANGO_ELLIPSIZE_END);
			show_layout(cr, ll, x + 6, ty + lh, ink.dim);
			g_object_unref(ll);
		}
	}
	cairo_restore(cr);
	Box b = {.occ = *o, .r = {(int)x, (int)y, (int)w, (int)h}, .allday = allday};
	g_array_append_val(g->boxes, b);
}

static void draw_ghost(Grid *g, cairo_t *cr, double x, double y, double w, double h, const char *label)
{
	Calendar *c = store_default_calendar();
	EventInk ink;
	event_ink(c ? c->color : palette[4], FALSE, &ink);
	round_rect(cr, x, y, w, h, 3);
	cairo_set_source_rgba(cr, ink.bar[0], ink.bar[1], ink.bar[2], 0.35);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, ink.bar[0], ink.bar[1], ink.bar[2], 0.9);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	if (label) {
		PangoLayout *l = layout_text(g->area, label, 11, PANGO_WEIGHT_SEMIBOLD);
		pango_layout_set_width(l, (int)((w - 8) * PANGO_SCALE));
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
		show_layout(cr, l, x + 5, y + 2, ink.text);
		g_object_unref(l);
	}
}

static gboolean is_ghost_of(Grid *g, const Occ *o)
{
	return (g->drag == DRAG_MOVE || g->drag == DRAG_RESIZE || g->drag == DRAG_DAYS_MOVE) && g->moved &&
	       g->dragged.ev == o->ev && g->dragged.start == o->start;
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	Grid *g = grid_of(w);
	if (!g->occ)
		reload(g);
	update_adj(g);
	g_array_set_size(g->boxes, 0);
	const Palette *p = palette_now();
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	double cw = col_w(g);
	int ty = top_y(g);
	double scroll = gtk_adjustment_get_value(g->adj);
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	gint64 today = day_floor(now);

	cairo_set_source_rgb(cr, p->bg[0], p->bg[1], p->bg[2]);
	cairo_paint(cr);
	/* Weekends shaded. */
	for (int i = 0; i < g->ndays; i++) {
		int wd = weekday(add_days(g->first, i));
		if (g->ndays > 1 && (wd == 0 || wd == 6)) {
			cairo_set_source_rgb(cr, p->weekend[0], p->weekend[1], p->weekend[2]);
			cairo_rectangle(cr, col_x(g, i), HEAD, cw, H - HEAD);
			cairo_fill(cr);
		}
	}
	/* The day names. */
	for (int i = 0; i < g->ndays; i++) {
		gint64 day = add_days(g->first, i);
		int y, m, d;
		ymd(day, &y, &m, &d);
		gboolean is_today = day == today;
		g_autofree char *name = g_strdup_printf("%s ", g->ndays == 1 ? day_name(weekday(day)) : day_abbr(weekday(day)));
		g_autofree char *num = g_strdup_printf("%d", d);
		PangoLayout *ln = layout_text(w, name, 15, PANGO_WEIGHT_NORMAL);
		PangoLayout *lnum = layout_text(w, num, 15, is_today ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL);
		int nw, nh, dw, dh;
		pango_layout_get_pixel_size(ln, &nw, &nh);
		pango_layout_get_pixel_size(lnum, &dw, &dh);
		double total = nw + dw + (is_today ? 8 : 0);
		double x = g->ndays == 1 ? GUTTER + 10 : col_x(g, i) + (cw - total) / 2;
		const double *ink = (weekday(day) == 0 || weekday(day) == 6) && g->ndays > 1 ? p->dim : p->fg;
		show_layout(cr, ln, x, (HEAD - nh) / 2.0, ink);
		double nx = x + nw;
		if (is_today) {
			double r = MAX(dw, dh) / 2.0 + 3;
			cairo_set_source_rgb(cr, p->today[0], p->today[1], p->today[2]);
			cairo_arc(cr, nx + 4 + dw / 2.0, HEAD / 2.0, r, 0, 2 * G_PI);
			cairo_fill(cr);
			const double white[3] = {1, 1, 1};
			show_layout(cr, lnum, nx + 4, (HEAD - dh) / 2.0, white);
		} else {
			show_layout(cr, lnum, nx, (HEAD - dh) / 2.0, ink);
		}
		g_object_unref(ln);
		g_object_unref(lnum);
	}
	/* The all-day strip. */
	cairo_set_source_rgb(cr, p->line[0], p->line[1], p->line[2]);
	cairo_rectangle(cr, GUTTER, HEAD - 1, W - GUTTER, 1);
	cairo_fill(cr);
	PangoLayout *ad = layout_text(w, "all-day", 11, PANGO_WEIGHT_NORMAL);
	int aw, ah;
	pango_layout_get_pixel_size(ad, &aw, &ah);
	show_layout(cr, ad, GUTTER - 8 - aw, HEAD + 3, p->gutter_text);
	g_object_unref(ad);
	{
		int lane_end[64];
		int lanes = 0, hidden = 0;
		for (guint i = 0; i < g->occ->len; i++) {
			Occ *o = &g_array_index(g->occ, Occ, i);
			if (!long_event(o))
				continue;
			int a = MAX(0, day_diff(g->first, o->start));
			int b = MIN(g->ndays - 1, day_diff(g->first, o->end - 1));
			int l = 0;
			while (l < lanes && lane_end[l] >= a)
				l++;
			if (l == lanes && lanes < 64)
				lanes++;
			if (l < 64)
				lane_end[l] = b;
			if (l >= g->rows) {
				hidden++;
				continue;
			}
			if (is_ghost_of(g, o))
				continue;
			draw_event_box(g, cr, o, col_x(g, a) + 2, HEAD + 3 + l * ROW, (b - a + 1) * cw - 4, ROW - 2, TRUE);
		}
		if (hidden) {
			g_autofree char *more = g_strdup_printf("+%d", hidden);
			PangoLayout *lm = layout_text(w, more, 11, PANGO_WEIGHT_SEMIBOLD);
			show_layout(cr, lm, 8, HEAD + 3 + ROW, p->dim);
			g_object_unref(lm);
		}
	}
	if (g->drag == DRAG_DAYS && g->moved) {
		int a = MIN(g->press_day, g->cur_day), b = MAX(g->press_day, g->cur_day);
		draw_ghost(g, cr, col_x(g, a) + 2, HEAD + 3, (b - a + 1) * cw - 4, ROW - 2, "New Event");
	}
	if (g->drag == DRAG_DAYS_MOVE && g->moved) {
		int len = MAX(1, day_diff(g->dragged.start, g->dragged.end - (g->dragged.allday ? 1 : 0)) + 1);
		int a = CLAMP(day_diff(g->first, g->dragged.start) + g->cur_day - g->press_day, 0, g->ndays - 1);
		int b = MIN(a + len - 1, g->ndays - 1);
		draw_ghost(g, cr, col_x(g, a) + 2, HEAD + 3, (b - a + 1) * cw - 4, ROW - 2, g->dragged.summary);
	}
	cairo_set_source_rgb(cr, p->strong_line[0], p->strong_line[1], p->strong_line[2]);
	cairo_rectangle(cr, 0, ty - 2, W, 2);
	cairo_fill(cr);

	/* The hours, clipped below the strip. */
	cairo_save(cr);
	cairo_rectangle(cr, 0, ty, W, H - ty);
	cairo_clip(cr);
	cairo_translate(cr, 0, ty - scroll);
	int now_min = minute_of_day(now);
	int today_i = day_diff(g->first, today);
	gboolean now_here = today_i >= 0 && today_i < g->ndays;
	for (int h = 0; h <= 24; h++) {
		double y = floor(h * g->hour_h) + 0.5;
		cairo_set_source_rgb(cr, p->line[0], p->line[1], p->line[2]);
		cairo_set_line_width(cr, 1);
		cairo_move_to(cr, GUTTER - 4, y);
		cairo_line_to(cr, W, y);
		cairo_stroke(cr);
		if (h == 0 || h == 24 || (now_here && abs(now_min - h * 60) < 12))
			continue;
		g_autofree char *label = fmt_hour(h);
		PangoLayout *l = layout_text(w, label, 11, PANGO_WEIGHT_NORMAL);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		show_layout(cr, l, GUTTER - 9 - lw, y - lh / 2.0, p->gutter_text);
		g_object_unref(l);
	}
	for (int i = 0; i <= g->ndays; i++) {
		double x = floor(col_x(g, i)) + 0.5;
		cairo_set_source_rgb(cr, p->line[0], p->line[1], p->line[2]);
		cairo_move_to(cr, x, 0);
		cairo_line_to(cr, x, 24 * g->hour_h);
		cairo_stroke(cr);
	}
	/* The events, a day at a time. */
	for (int i = 0; i < g->ndays; i++) {
		gint64 ds = add_days(g->first, i), de = add_days(ds, 1);
		g_autoptr(GArray) items = g_array_new(FALSE, TRUE, sizeof(Item));
		for (guint k = 0; k < g->occ->len; k++) {
			Occ *o = &g_array_index(g->occ, Occ, k);
			if (long_event(o) || is_ghost_of(g, o))
				continue;
			if (!(o->end > o->start ? o->start < de && o->end > ds : o->start >= ds && o->start < de))
				continue;
			Item it = {.o = o};
			it.y1 = o->start <= ds ? 0 : minute_of_day(o->start);
			it.y2 = o->end >= de ? 24 * 60 : minute_of_day(o->end);
			if (it.y2 < it.y1 + 20)
				it.y2 = MIN(it.y1 + 20, 24 * 60);
			g_array_append_val(items, it);
		}
		lay_out(items);
		double x0 = col_x(g, i) + 1, cwid = cw - 3;
		for (guint k = 0; k < items->len; k++) {
			Item *it = &g_array_index(items, Item, k);
			double sub = cwid / it->ncols;
			double y1 = it->y1 / 60.0 * g->hour_h + 1, y2 = it->y2 / 60.0 * g->hour_h - 1;
			draw_event_box(g, cr, it->o, x0 + it->col * sub, y1, sub - (it->ncols > 1 ? 2 : 0), MAX(y2 - y1, 14), FALSE);
			/* (boxes are in content coordinates: move them to the window's) */
			Box *b = &g_array_index(g->boxes, Box, g->boxes->len - 1);
			b->r.y += ty - (int)scroll;
		}
	}
	/* Dragging: the event as it would be. */
	if (g->moved && (g->drag == DRAG_CREATE || g->drag == DRAG_MOVE || g->drag == DRAG_RESIZE)) {
		int d = day_diff(g->first, g->ghost_s);
		int m1 = minute_of_day(g->ghost_s);
		int m2 = day_diff(g->ghost_s, g->ghost_e) > 0 ? 24 * 60 : minute_of_day(g->ghost_e);
		if (d >= 0 && d < g->ndays && m2 > m1) {
			g_autofree char *a = fmt_time(g->ghost_s), *b = fmt_time(g->ghost_e);
			g_autofree char *label = g->drag == DRAG_CREATE ? g_strdup_printf("New Event  %s – %s", a, b)
									: g_strdup_printf("%s – %s  %s", a, b, g->dragged.summary ? g->dragged.summary : "");
			draw_ghost(g, cr, col_x(g, d) + 2, m1 / 60.0 * g->hour_h + 1, cw - 5, (m2 - m1) / 60.0 * g->hour_h - 2, label);
		}
	}
	/* Now. */
	if (now_here) {
		double y = now_min / 60.0 * g->hour_h;
		cairo_set_source_rgba(cr, p->now[0], p->now[1], p->now[2], 0.35);
		cairo_rectangle(cr, GUTTER, y - 0.5, W - GUTTER, 1);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, p->now[0], p->now[1], p->now[2]);
		cairo_rectangle(cr, col_x(g, today_i), y - 1, cw, 2);
		cairo_fill(cr);
		cairo_arc(cr, col_x(g, today_i), y, 4.5, 0, 2 * G_PI);
		cairo_fill(cr);
		g_autofree char *t = fmt_time_full(now);
		PangoLayout *l = layout_text(w, t, 11, PANGO_WEIGHT_SEMIBOLD);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		show_layout(cr, l, GUTTER - 9 - lw, y - lh / 2.0, p->now);
		g_object_unref(l);
	}
	cairo_restore(cr);

	/* A popover asked for on the selected event, now it's drawn. */
	if (want_editor && selected.ev) {
		for (guint i = 0; i < g->boxes->len; i++) {
			Box *b = &g_array_index(g->boxes, Box, i);
			if (b->occ.ev == selected.ev && b->occ.start == selected.start) {
				want_editor = FALSE;
				Occ o = b->occ;
				GdkRectangle r = b->r;
				r.y = MAX(r.y, ty);
				r.height = MIN(r.height, H - r.y);
				editor_open(w, &r, &o, FALSE);
				break;
			}
		}
	}
	return TRUE;
}

/* ---- Pointer ---- */

static Box *box_at(Grid *g, double x, double y)
{
	for (int i = (int)g->boxes->len - 1; i >= 0; i--) {
		Box *b = &g_array_index(g->boxes, Box, i);
		if (!b->allday && y < top_y(g))
			continue;
		if (x >= b->r.x && x < b->r.x + b->r.width && y >= b->r.y && y < b->r.y + b->r.height)
			return b;
	}
	return NULL;
}

static void open_new(Grid *g, Event *e)
{
	if (!e)
		return;
	window_refresh();
	Occ o = {.ev = e, .start = e->start, .end = e->end, .summary = e->summary, .allday = e->allday};
	window_select(&o);
	want_editor = TRUE;
	gtk_widget_queue_draw(g->area);
	window_sync(FALSE);
}

static Calendar *calendar_for_new(void)
{
	return store_default_calendar();
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	Grid *g = grid_of(w);
	gtk_widget_grab_focus(w);
	int ty = top_y(g);
	if (e->y < HEAD) {
		if (e->button == 1 && e->type == GDK_BUTTON_PRESS && e->x > GUTTER && g->ndays > 1)
			window_go(add_days(g->first, day_at_x(g, e->x)), VIEW_DAY);
		return TRUE;
	}
	Box *b = box_at(g, e->x, e->y);
	if (e->button == 3) {
		if (b) {
			window_select(&b->occ);
			Occ o = b->occ;
			GdkRectangle r = b->r;
			event_menu(w, (GdkEvent *)e, &o, &r);
		}
		return TRUE;
	}
	if (e->button != 1)
		return FALSE;
	gboolean allday_strip = e->y < ty;
	if (e->type == GDK_2BUTTON_PRESS) {
		g->drag = DRAG_NONE;
		if (b) {
			Occ o = b->occ;
			GdkRectangle r = b->r;
			window_select(&o);
			if (o.ev->cal->birthdays) {
				g_autofree char *q = g_shell_quote(o.ev->uid);
				g_autofree char *cmd = g_strdup_printf("g4-contacts --show %s", q);
				g_spawn_command_line_async(cmd, NULL);
				return TRUE;
			}
			editor_open(w, &r, &o, FALSE);
			return TRUE;
		}
		gint64 day = add_days(g->first, day_at_x(g, e->x));
		if (allday_strip) {
			open_new(g, event_new(calendar_for_new(), day, add_days(day, 1), TRUE, "New Event"));
		} else {
			int m = min_at(g, e->y) / 30 * 30;
			gint64 s = day_at(day, m);
			open_new(g, event_new(calendar_for_new(), s, s + 3600, FALSE, "New Event"));
		}
		return TRUE;
	}
	if (e->type != GDK_BUTTON_PRESS)
		return FALSE;
	g->px = e->x;
	g->py = e->y;
	g->moved = FALSE;
	g->press_day = g->cur_day = day_at_x(g, e->x);
	g->press_min = g->cur_min = allday_strip ? 0 : min_at(g, e->y);
	if (b) {
		window_select(&b->occ);
		g->dragged = b->occ;
		if (!calendar_writable(b->occ.ev->cal))
			g->drag = DRAG_NONE;
		else if (b->allday)
			g->drag = DRAG_DAYS_MOVE;
		else if (e->y >= b->r.y + b->r.height - EDGE)
			g->drag = DRAG_RESIZE;
		else
			g->drag = DRAG_MOVE;
		return TRUE;
	}
	window_select(NULL);
	g->drag = allday_strip ? DRAG_DAYS : DRAG_CREATE;
	return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)u;
	Grid *g = grid_of(w);
	if (g->drag == DRAG_NONE) {
		Box *b = box_at(g, e->x, e->y);
		GdkWindow *gw = gtk_widget_get_window(w);
		const char *cursor = b && !b->allday && calendar_writable(b->occ.ev->cal) &&
				     e->y >= b->r.y + b->r.height - EDGE ? "ns-resize" : NULL;
		GdkCursor *c = cursor ? gdk_cursor_new_from_name(gdk_window_get_display(gw), cursor) : NULL;
		gdk_window_set_cursor(gw, c);
		if (c)
			g_object_unref(c);
		return FALSE;
	}
	if (!g->moved && fabs(e->x - g->px) < 4 && fabs(e->y - g->py) < 4)
		return TRUE;
	g->moved = TRUE;
	g->cur_day = day_at_x(g, e->x);
	if (g->drag == DRAG_CREATE || g->drag == DRAG_MOVE || g->drag == DRAG_RESIZE) {
		/* Near the edges, scroll. */
		int ty = top_y(g), H = gtk_widget_get_allocated_height(w);
		if (e->y < ty + 10)
			gtk_adjustment_set_value(g->adj, gtk_adjustment_get_value(g->adj) - g->hour_h / 4);
		else if (e->y > H - 10)
			gtk_adjustment_set_value(g->adj, gtk_adjustment_get_value(g->adj) + g->hour_h / 4);
		g->cur_min = min_at(g, MAX(e->y, ty));
	}
	gint64 day = add_days(g->first, g->cur_day);
	switch (g->drag) {
	case DRAG_CREATE: {
		gint64 pday = add_days(g->first, g->press_day);
		int a = MIN(g->press_min, g->cur_min), b = MAX(g->press_min, g->cur_min) + SNAP;
		g->ghost_s = day_at(pday, a);
		g->ghost_e = day_at(pday, b);
		break;
	}
	case DRAG_MOVE: {
		gint64 len = g->dragged.end - g->dragged.start;
		int start_min = g->dragged.start < add_days(g->first, 0) ? 0 : minute_of_day(g->dragged.start);
		int m = start_min + g->cur_min - g->press_min;
		m = CLAMP(m, 0, 24 * 60 - SNAP);
		m = m / SNAP * SNAP;
		g->ghost_s = day_at(day, m);
		g->ghost_e = g->ghost_s + len;
		break;
	}
	case DRAG_RESIZE: {
		gint64 sday = day_floor(g->dragged.start);
		int m = MAX(g->cur_min + SNAP, minute_of_day(g->dragged.start) + SNAP);
		g->ghost_s = g->dragged.start;
		g->ghost_e = day_at(sday, m);
		break;
	}
	default:
		break;
	}
	gtk_widget_queue_draw(w);
	return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u; (void)e;
	Grid *g = grid_of(w);
	DragMode mode = g->drag;
	g->drag = DRAG_NONE;
	if (!g->moved) {
		gtk_widget_queue_draw(w);
		return TRUE;
	}
	g->moved = FALSE;
	switch (mode) {
	case DRAG_CREATE:
		open_new(g, event_new(calendar_for_new(), g->ghost_s, g->ghost_e, FALSE, "New Event"));
		break;
	case DRAG_DAYS: {
		int a = MIN(g->press_day, g->cur_day), b = MAX(g->press_day, g->cur_day);
		open_new(g, event_new(calendar_for_new(), add_days(g->first, a), add_days(g->first, b + 1), TRUE, "New Event"));
		break;
	}
	case DRAG_MOVE:
	case DRAG_RESIZE:
		if (g->ghost_s != g->dragged.start || g->ghost_e != g->dragged.end) {
			Occ o = g->dragged;
			move_occ(GTK_WINDOW(main_window), &o, g->ghost_s, g->ghost_e, FALSE);
		}
		break;
	case DRAG_DAYS_MOVE: {
		int shift = g->cur_day - g->press_day;
		if (shift) {
			Occ o = g->dragged;
			gint64 ns = add_days(o.start, shift), ne = add_days(o.end, shift);
			move_occ(GTK_WINDOW(main_window), &o, ns, ne, o.allday);
		}
		break;
	}
	default:
		break;
	}
	gtk_widget_queue_draw(w);
	return TRUE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, gpointer u)
{
	(void)u;
	Grid *g = grid_of(w);
	double dx = 0, dy = 0;
	if (e->direction == GDK_SCROLL_UP)
		dy = -1;
	else if (e->direction == GDK_SCROLL_DOWN)
		dy = 1;
	else if (e->direction == GDK_SCROLL_SMOOTH)
		gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
	gtk_adjustment_set_value(g->adj, gtk_adjustment_get_value(g->adj) + dy * g->hour_h * 0.75);
	return TRUE;
}

static void on_adj(GtkAdjustment *a, gpointer u)
{
	(void)a;
	Grid *g = u;
	gtk_widget_queue_draw(g->area);
}

static void grid_free(gpointer data)
{
	Grid *g = data;
	if (g->occ)
		g_array_unref(g->occ);
	g_array_unref(g->boxes);
	g_free(g);
}

GtkWidget *grid_new(void)
{
	Grid *g = g_new0(Grid, 1);
	g->ndays = 7;
	g->rows = 1;
	g->pending_hour = settings.day_start;
	g->boxes = g_array_new(FALSE, TRUE, sizeof(Box));
	g->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	g->area = gtk_drawing_area_new();
	gtk_widget_set_can_focus(g->area, TRUE);
	gtk_widget_add_events(g->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
					   GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
	g->adj = gtk_adjustment_new(0, 0, 1, 1, 1, 1);
	g->bar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, g->adj);
	g_object_set_data_full(G_OBJECT(g->box), "grid", g, grid_free);
	g_object_set_data(G_OBJECT(g->area), "grid", g);
	g_signal_connect(g->area, "draw", G_CALLBACK(on_draw), NULL);
	g_signal_connect(g->area, "button-press-event", G_CALLBACK(on_press), NULL);
	g_signal_connect(g->area, "button-release-event", G_CALLBACK(on_release), NULL);
	g_signal_connect(g->area, "motion-notify-event", G_CALLBACK(on_motion), NULL);
	g_signal_connect(g->area, "scroll-event", G_CALLBACK(on_scroll), NULL);
	g_signal_connect(g->adj, "value-changed", G_CALLBACK(on_adj), g);
	gtk_box_pack_start(GTK_BOX(g->box), g->area, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(g->box), g->bar, FALSE, FALSE, 0);
	return g->box;
}

void grid_set(GtkWidget *w, gint64 first_day, int days)
{
	Grid *g = grid_of(w);
	g->first = first_day;
	g->ndays = days;
	reload(g);
	gtk_widget_queue_draw(g->area);
}

/* Is the red line for now on the screen: today among the days shown, and its time
 * within the hours scrolled to? (Each minute the window redraws for it only then.) */
gboolean grid_now_visible(GtkWidget *w)
{
	Grid *g = grid_of(w);
	if (!g || !gtk_widget_get_mapped(g->area))
		return FALSE;
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	int d = day_diff(g->first, day_floor(now));
	if (d < 0 || d >= g->ndays)
		return FALSE;
	double y = minute_of_day(now) / 60.0 * g->hour_h, top = gtk_adjustment_get_value(g->adj);
	return y >= top - 12 && y <= top + gtk_adjustment_get_page_size(g->adj) + 12;
}

void grid_scroll_to_hour(GtkWidget *w, double hour)
{
	Grid *g = grid_of(w);
	if (hour == -1) {
		hour = settings.day_start;
	} else if (hour == -2) {
		gint64 now = g_get_real_time() / G_USEC_PER_SEC;
		int d = day_diff(g->first, now);
		/* The working day, unless now is outside it: then now, near the top. */
		double nh = minute_of_day(now) / 60.0;
		hour = settings.day_start;
		if (d >= 0 && d < g->ndays && (nh < settings.day_start + 0.5 || nh > settings.day_start + settings.hours_shown - 2))
			hour = MAX(nh - 1.5, 0);
	}
	g->pending_hour = MAX(hour, 0);
	gtk_widget_queue_draw(g->area);
}
