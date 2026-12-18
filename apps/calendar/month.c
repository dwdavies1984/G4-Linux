/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Month: the weeks of a month, each day a box with its number at the top right and
 * its events listed (all-day ones as bars across the days they span). Drag an event to
 * another day to move it there; double-click a day for a new all-day event. */
#include "cal.h"

#include <math.h>
#include <string.h>

#define HEAD 24
#define LINE 17

typedef struct {
	Occ occ;
	GdkRectangle r;
	gint64 more_day;                /* a "N more" line: the day it's for */
} Hit;

typedef struct {
	GtkWidget *area;
	gint64 month_start, first;      /* the 1st, and the first day shown */
	int rows;
	GArray *occ;
	GArray *hits;
	gboolean pressed, moved;
	double px, py;
	Occ dragged;
	int press_cell, cur_cell;
	double scroll_acc;
} Month;

static Month *month_of(GtkWidget *w)
{
	return g_object_get_data(G_OBJECT(w), "month");
}

static void reload(Month *mo)
{
	if (mo->occ)
		g_array_unref(mo->occ);
	mo->occ = store_range(mo->first, add_days(mo->first, mo->rows * 7), FALSE);
}

static void cell_rect(Month *mo, int cell, double *x, double *y, double *w, double *h)
{
	double W = gtk_widget_get_allocated_width(mo->area), H = gtk_widget_get_allocated_height(mo->area);
	*w = W / 7;
	*h = (H - HEAD) / mo->rows;
	*x = (cell % 7) * *w;
	*y = HEAD + (cell / 7) * *h;
}

static int cell_at(Month *mo, double x, double y)
{
	double W = gtk_widget_get_allocated_width(mo->area), H = gtk_widget_get_allocated_height(mo->area);
	int c = CLAMP((int)(x / (W / 7)), 0, 6);
	int r = CLAMP((int)((y - HEAD) / ((H - HEAD) / mo->rows)), 0, mo->rows - 1);
	return r * 7 + c;
}

static gboolean multi(const Occ *o)
{
	return o->allday || o->end - o->start >= DAY;
}

static void add_hit(Month *mo, const Occ *o, double x, double y, double w, double h, gint64 more)
{
	Hit hit = {.r = {(int)x, (int)y, (int)w, (int)h}, .more_day = more};
	if (o)
		hit.occ = *o;
	g_array_append_val(mo->hits, hit);
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	Month *mo = month_of(w);
	if (!mo->occ)
		reload(mo);
	g_array_set_size(mo->hits, 0);
	const Palette *p = palette_now();
	double W = gtk_widget_get_allocated_width(w);
	cairo_set_source_rgb(cr, p->bg[0], p->bg[1], p->bg[2]);
	cairo_paint(cr);
	gint64 now = g_get_real_time() / G_USEC_PER_SEC, today = day_floor(now);
	int cm, cy, cd;
	ymd(mo->month_start, &cy, &cm, &cd);

	/* The day names. */
	for (int c = 0; c < 7; c++) {
		PangoLayout *l = layout_text(w, day_abbr(first_weekday() + c), 12, PANGO_WEIGHT_NORMAL);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		show_layout(cr, l, (c + 1) * W / 7 - lw - 8, (HEAD - lh) / 2.0, p->dim);
		g_object_unref(l);
	}
	double cw, ch, cx, cyy;
	cell_rect(mo, 0, &cx, &cyy, &cw, &ch);
	int max_lines = MAX(1, (int)((ch - 24) / LINE));

	for (int r = 0; r < mo->rows; r++) {
		gint64 ws = add_days(mo->first, r * 7);
		/* Shading and lines. */
		for (int c = 0; c < 7; c++) {
			int cell = r * 7 + c;
			gint64 day = add_days(ws, c);
			cell_rect(mo, cell, &cx, &cyy, &cw, &ch);
			int wd = weekday(day);
			int y, m, d;
			ymd(day, &y, &m, &d);
			if (wd == 0 || wd == 6 || m != cm) {
				cairo_set_source_rgb(cr, p->weekend[0], p->weekend[1], p->weekend[2]);
				cairo_rectangle(cr, cx, cyy, cw, ch);
				cairo_fill(cr);
			}
			/* Each cell's top and left edges: one line between neighbours. */
			cairo_set_source_rgb(cr, p->line[0], p->line[1], p->line[2]);
			cairo_set_line_width(cr, 1);
			cairo_move_to(cr, floor(cx) + 0.5, floor(cyy + ch));
			cairo_line_to(cr, floor(cx) + 0.5, floor(cyy) + 0.5);
			cairo_line_to(cr, floor(cx + cw), floor(cyy) + 0.5);
			cairo_stroke(cr);
			g_autofree char *num = d == 1 ? g_strdup_printf("%d %s", d, month_abbr(m)) : g_strdup_printf("%d", d);
			gboolean is_today = day == today;
			PangoLayout *l = layout_text(w, num, 13, is_today || d == 1 ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL);
			int lw, lh;
			pango_layout_get_pixel_size(l, &lw, &lh);
			double nx = cx + cw - lw - 8, ny = cyy + 4;
			if (is_today) {
				double rad = MAX(lw, lh) / 2.0 + 3;
				cairo_set_source_rgb(cr, p->today[0], p->today[1], p->today[2]);
				if (lw > lh + 4)
					round_rect(cr, nx - 5, ny - 1, lw + 10, lh + 2, (lh + 2) / 2.0);
				else
					cairo_arc(cr, nx + lw / 2.0, ny + lh / 2.0, rad, 0, 2 * G_PI);
				cairo_fill(cr);
				const double white[3] = {1, 1, 1};
				show_layout(cr, l, nx, ny, white);
			} else {
				show_layout(cr, l, nx, ny, m == cm ? p->fg : p->dim);
			}
			g_object_unref(l);
		}
		/* The bars: all-day and long events, in lanes across the week. */
		gint64 we = add_days(ws, 7);
		int lane_end[32];
		int lanes = 0;
		int used[7] = {0};
		int hidden[7] = {0};
		for (guint i = 0; i < mo->occ->len; i++) {
			Occ *o = &g_array_index(mo->occ, Occ, i);
			if (!multi(o) || !(o->start < we && o->end > ws))
				continue;
			int a = MAX(0, day_diff(ws, o->start)), b = MIN(6, day_diff(ws, o->end - 1));
			int l = 0;
			while (l < lanes && lane_end[l] >= a)
				l++;
			if (l == lanes && lanes < 32)
				lanes++;
			l = MIN(l, 31);
			lane_end[l] = b;
			if (l >= max_lines - 1) {
				for (int c = a; c <= b; c++)
					hidden[c]++;
				continue;
			}
			for (int c = a; c <= b; c++)
				used[c] = MAX(used[c], l + 1);
			cell_rect(mo, r * 7 + a, &cx, &cyy, &cw, &ch);
			double bx = cx + 3, by = cyy + 22 + l * LINE, bw = (b - a + 1) * cw - 6;
			gboolean sel = selected.ev == o->ev && selected.start == o->start;
			EventInk ink;
			event_ink(o->ev->cal->color, sel, &ink);
			round_rect(cr, bx, by, bw, LINE - 2, 3);
			cairo_set_source_rgb(cr, ink.fill[0], ink.fill[1], ink.fill[2]);
			cairo_fill(cr);
			PangoLayout *t = layout_text(w, o->summary ? o->summary : "New Event", 11.5, PANGO_WEIGHT_SEMIBOLD);
			pango_layout_set_width(t, (int)((bw - 10) * PANGO_SCALE));
			pango_layout_set_ellipsize(t, PANGO_ELLIPSIZE_END);
			show_layout(cr, t, bx + 6, by, ink.text);
			g_object_unref(t);
			add_hit(mo, o, bx, by, bw, LINE - 2, 0);
		}
		/* Each day's timed events. */
		for (int c = 0; c < 7; c++) {
			gint64 ds = add_days(ws, c), de = add_days(ds, 1);
			cell_rect(mo, r * 7 + c, &cx, &cyy, &cw, &ch);
			int line = used[c];
			int extra = hidden[c];
			GPtrArray *list = g_ptr_array_new();
			for (guint i = 0; i < mo->occ->len; i++) {
				Occ *o = &g_array_index(mo->occ, Occ, i);
				if (multi(o) || !(o->end > o->start ? o->start < de && o->end > ds : o->start >= ds && o->start < de))
					continue;
				g_ptr_array_add(list, o);
			}
			for (guint i = 0; i < list->len; i++) {
				Occ *o = list->pdata[i];
				gboolean last_room = line == max_lines - 1 && i + 1 < list->len;
				if (line >= max_lines || last_room) {
					extra += list->len - i;
					break;
				}
				double ly = cyy + 22 + line * LINE;
				gboolean sel = selected.ev == o->ev && selected.start == o->start;
				EventInk ink;
				event_ink(o->ev->cal->color, sel, &ink);
				if (sel) {
					round_rect(cr, cx + 3, ly, cw - 6, LINE - 2, 3);
					cairo_set_source_rgb(cr, ink.fill[0], ink.fill[1], ink.fill[2]);
					cairo_fill(cr);
				}
				cairo_set_source_rgb(cr, ink.bar[0], ink.bar[1], ink.bar[2]);
				if (sel)
					cairo_set_source_rgb(cr, 1, 1, 1);
				cairo_arc(cr, cx + 10, ly + (LINE - 2) / 2.0, 3.5, 0, 2 * G_PI);
				cairo_fill(cr);
				g_autofree char *t = fmt_time(o->start);
				PangoLayout *lt = layout_text(w, t, 11, PANGO_WEIGHT_NORMAL);
				int tw, th;
				pango_layout_get_pixel_size(lt, &tw, &th);
				gboolean show_time = cw > 150;
				if (show_time)
					show_layout(cr, lt, cx + cw - tw - 7, ly + 1, sel ? ink.text : p->dim);
				g_object_unref(lt);
				PangoLayout *l = layout_text(w, o->summary ? o->summary : "New Event", 11.5, PANGO_WEIGHT_NORMAL);
				pango_layout_set_width(l, (int)((cw - 24 - (show_time ? tw + 6 : 0)) * PANGO_SCALE));
				pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
				show_layout(cr, l, cx + 18, ly, sel ? ink.text : p->fg);
				g_object_unref(l);
				add_hit(mo, o, cx + 3, ly, cw - 6, LINE - 2, 0);
				line++;
			}
			g_ptr_array_free(list, TRUE);
			if (extra) {
				double ly = cyy + 22 + MIN(line, max_lines - 1) * LINE;
				g_autofree char *more = g_strdup_printf("%d more…", extra);
				PangoLayout *l = layout_text(w, more, 11, PANGO_WEIGHT_SEMIBOLD);
				show_layout(cr, l, cx + 18, ly, p->dim);
				g_object_unref(l);
				add_hit(mo, NULL, cx + 3, ly, cw - 6, LINE - 2, ds);
			}
		}
	}
	/* Dragging an event to another day. */
	if (mo->pressed && mo->moved && mo->dragged.ev) {
		cell_rect(mo, mo->cur_cell, &cx, &cyy, &cw, &ch);
		EventInk ink;
		event_ink(mo->dragged.ev->cal->color, FALSE, &ink);
		round_rect(cr, cx + 3, cyy + 2, cw - 6, ch - 4, 4);
		cairo_set_source_rgba(cr, ink.bar[0], ink.bar[1], ink.bar[2], 0.18);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, ink.bar[0], ink.bar[1], ink.bar[2], 0.8);
		cairo_stroke(cr);
	}
	if (want_editor && selected.ev) {
		for (guint i = 0; i < mo->hits->len; i++) {
			Hit *h = &g_array_index(mo->hits, Hit, i);
			if (h->occ.ev == selected.ev && h->occ.start == selected.start) {
				want_editor = FALSE;
				Occ o = h->occ;
				GdkRectangle rr = h->r;
				editor_open(w, &rr, &o, FALSE);
				break;
			}
		}
	}
	return TRUE;
}

static Hit *hit_at(Month *mo, double x, double y)
{
	for (int i = (int)mo->hits->len - 1; i >= 0; i--) {
		Hit *h = &g_array_index(mo->hits, Hit, i);
		if (x >= h->r.x && x < h->r.x + h->r.width && y >= h->r.y && y < h->r.y + h->r.height)
			return h;
	}
	return NULL;
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	Month *mo = month_of(w);
	gtk_widget_grab_focus(w);
	if (e->y < HEAD)
		return TRUE;
	Hit *h = hit_at(mo, e->x, e->y);
	int cell = cell_at(mo, e->x, e->y);
	gint64 day = add_days(mo->first, cell);
	if (e->button == 3) {
		if (h && h->occ.ev) {
			window_select(&h->occ);
			Occ o = h->occ;
			GdkRectangle r = h->r;
			event_menu(w, (GdkEvent *)e, &o, &r);
		}
		return TRUE;
	}
	if (e->button != 1)
		return FALSE;
	if (h && !h->occ.ev) {
		window_go(h->more_day, VIEW_DAY);
		return TRUE;
	}
	if (e->type == GDK_2BUTTON_PRESS) {
		mo->pressed = FALSE;
		if (h) {
			Occ o = h->occ;
			GdkRectangle r = h->r;
			if (o.ev->cal->birthdays)
				return TRUE;
			editor_open(w, &r, &o, FALSE);
			return TRUE;
		}
		Event *ev = event_new(store_default_calendar(), day, add_days(day, 1), TRUE, "New Event");
		if (ev) {
			window_refresh();
			Occ o = {.ev = ev, .start = ev->start, .end = ev->end, .summary = ev->summary, .allday = TRUE};
			window_select(&o);
			want_editor = TRUE;
			gtk_widget_queue_draw(w);
			window_sync(FALSE);
		}
		return TRUE;
	}
	if (e->type != GDK_BUTTON_PRESS)
		return FALSE;
	/* The day's number: go to the day. */
	double cx, cy, cw, ch;
	cell_rect(mo, cell, &cx, &cy, &cw, &ch);
	if (!h && e->y < cy + 20 && e->x > cx + cw - 50) {
		window_go(day, VIEW_DAY);
		return TRUE;
	}
	mo->pressed = TRUE;
	mo->moved = FALSE;
	mo->px = e->x;
	mo->py = e->y;
	mo->press_cell = mo->cur_cell = cell;
	memset(&mo->dragged, 0, sizeof mo->dragged);
	if (h) {
		window_select(&h->occ);
		if (calendar_writable(h->occ.ev->cal))
			mo->dragged = h->occ;
	} else {
		window_select(NULL);
	}
	return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)u;
	Month *mo = month_of(w);
	if (!mo->pressed || !mo->dragged.ev)
		return FALSE;
	if (!mo->moved && fabs(e->x - mo->px) < 5 && fabs(e->y - mo->py) < 5)
		return TRUE;
	mo->moved = TRUE;
	mo->cur_cell = cell_at(mo, e->x, MAX(e->y, HEAD));
	gtk_widget_queue_draw(w);
	return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u; (void)e;
	Month *mo = month_of(w);
	gboolean was = mo->pressed && mo->moved && mo->dragged.ev;
	mo->pressed = FALSE;
	mo->moved = FALSE;
	if (was && mo->cur_cell != mo->press_cell) {
		int shift = mo->cur_cell - mo->press_cell;
		Occ o = mo->dragged;
		move_occ(GTK_WINDOW(main_window), &o, add_days(o.start, shift), add_days(o.end, shift), o.allday);
	}
	gtk_widget_queue_draw(w);
	return TRUE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, gpointer u)
{
	(void)u;
	Month *mo = month_of(w);
	double dy = 0, dx = 0;
	if (e->direction == GDK_SCROLL_UP)
		dy = -1;
	else if (e->direction == GDK_SCROLL_DOWN)
		dy = 1;
	else if (e->direction == GDK_SCROLL_SMOOTH)
		gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
	mo->scroll_acc += dy;
	if (fabs(mo->scroll_acc) >= 1) {
		int y, m, d;
		ymd(mo->month_start, &y, &m, &d);
		window_go(day_start(y, m + (mo->scroll_acc > 0 ? 1 : -1), 1), VIEW_MONTH);
		mo->scroll_acc = 0;
	}
	return TRUE;
}

static void month_free(gpointer data)
{
	Month *mo = data;
	if (mo->occ)
		g_array_unref(mo->occ);
	g_array_unref(mo->hits);
	g_free(mo);
}

GtkWidget *month_new(void)
{
	Month *mo = g_new0(Month, 1);
	mo->hits = g_array_new(FALSE, TRUE, sizeof(Hit));
	mo->rows = 5;
	mo->area = gtk_drawing_area_new();
	gtk_widget_set_can_focus(mo->area, TRUE);
	gtk_widget_add_events(mo->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
					    GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
	g_object_set_data_full(G_OBJECT(mo->area), "month", mo, month_free);
	g_signal_connect(mo->area, "draw", G_CALLBACK(on_draw), NULL);
	g_signal_connect(mo->area, "button-press-event", G_CALLBACK(on_press), NULL);
	g_signal_connect(mo->area, "button-release-event", G_CALLBACK(on_release), NULL);
	g_signal_connect(mo->area, "motion-notify-event", G_CALLBACK(on_motion), NULL);
	g_signal_connect(mo->area, "scroll-event", G_CALLBACK(on_scroll), NULL);
	return mo->area;
}

void month_set(GtkWidget *w, gint64 day)
{
	Month *mo = month_of(w);
	int y, m, d;
	ymd(day, &y, &m, &d);
	mo->month_start = day_start(y, m, 1);
	mo->first = week_start_of(mo->month_start);
	int lead = day_diff(mo->first, mo->month_start);
	mo->rows = (lead + days_in_month(y, m) + 6) / 7;
	reload(mo);
	gtk_widget_queue_draw(w);
}
