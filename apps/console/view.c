/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The messages, as Console shows them: Type (a dot, red for an error, yellow for a
 * warning), Time, Process and Message, one row each in a fixed-width face, the rows
 * banded. Drawn here, not with a list widget: only the rows in sight are drawn, so a log
 * of fifty thousand lines scrolls as one of fifty. Its own scroll bar (a window can't be
 * tall enough for every row). At the bottom, it stays at the bottom as messages come. */
#include "console.h"
#include <string.h>

#define HEADER 24

typedef struct {
	GtkWidget *box, *area, *bar;
	GtkAdjustment *adj;
	Source *src;
	GArray *rows;            /* guint: indices of src->entries */
	int sel;                 /* a row, or -1 */
	int row_h, cw, time_chars;
	gboolean follow;
	void (*on_select)(GtkWidget *v, gpointer data);
	gpointer data;
} View;

static View *view_of(GtkWidget *w)
{
	return g_object_get_data(G_OBJECT(w), "view");
}

static void metrics(View *v)
{
	PangoLayout *l = gtk_widget_create_pango_layout(v->area, "0000000000");
	PangoFontDescription *d = pango_font_description_from_string("JetBrains Mono 11px");
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	v->cw = MAX(w / 10, 5);
	v->row_h = h + 7;
	g_object_unref(l);
}

static int visible_rows(View *v)
{
	int h = gtk_widget_get_allocated_height(v->area) - HEADER;
	return MAX(h / MAX(v->row_h, 1), 1);
}

static void update_adj(View *v)
{
	int n = v->rows ? (int)v->rows->len : 0, page = visible_rows(v);
	gtk_adjustment_configure(v->adj, v->follow ? MAX(n - page, 0) : MIN(gtk_adjustment_get_value(v->adj), MAX(n - page, 0)), 0, n,
				 1, MAX(page - 1, 1), page);
}

static void cell(cairo_t *cr, PangoLayout *l, const char *s, int len, double x, double y, int width)
{
	if (len <= 0 || width <= 4)
		return;
	pango_layout_set_text(l, s, len);
	pango_layout_set_width(l, width * PANGO_SCALE);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, l);
}

static gboolean draw(GtkWidget *a, cairo_t *cr, View *v)
{
	int W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a);
	GtkStyleContext *sc = gtk_widget_get_style_context(a);
	GdkRGBA fg, quiet, accent;
	gtk_style_context_get_color(sc, GTK_STATE_FLAG_NORMAL, &fg);
	if (!gtk_style_context_lookup_color(sc, "g4_text_secondary", &quiet)) {
		quiet = fg;
		quiet.alpha = .6;
	}
	if (!gtk_style_context_lookup_color(sc, "g4_accent", &accent))
		gdk_rgba_parse(&accent, "#0a6ed1");
	gtk_render_background(sc, cr, 0, 0, W, H);
	int tx = 46, tw = v->cw * MAX(v->time_chars, 8) + 14, px = tx + tw, pw = v->cw * 14 + 14, mx = px + pw;
	/* the column heads */
	PangoLayout *head = gtk_widget_create_pango_layout(a, NULL);
	PangoFontDescription *hd = pango_font_description_from_string("Inter 12px");
	pango_layout_set_font_description(head, hd);
	pango_font_description_free(hd);
	cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, .035);
	cairo_rectangle(cr, 0, 0, W, HEADER);
	cairo_fill(cr);
	cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, .12);
	cairo_rectangle(cr, 0, HEADER - 1, W, 1);
	cairo_fill(cr);
	gdk_cairo_set_source_rgba(cr, &fg);
	const char *heads[] = {"Type", "Time", "Process", "Message"};
	int hx[] = {4, tx, px, mx};
	for (int i = 0; i < 4; i++) {
		pango_layout_set_text(head, heads[i], -1);
		cairo_move_to(cr, hx[i] + 2, 5);
		pango_cairo_show_layout(cr, head);
	}
	g_object_unref(head);
	if (!v->src || !v->rows || !v->src->entries)
		return TRUE;
	PangoLayout *l = gtk_widget_create_pango_layout(a, NULL);
	PangoFontDescription *d = pango_font_description_from_string("JetBrains Mono 11px");
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	int top = (int)gtk_adjustment_get_value(v->adj), n = visible_rows(v) + 1;
	cairo_save(cr);
	cairo_rectangle(cr, 0, HEADER, W, H - HEADER);
	cairo_clip(cr);
	for (int r = 0; r < n && top + r < (int)v->rows->len; r++) {
		int row = top + r;
		Entry *e = &g_array_index(v->src->entries, Entry, g_array_index(v->rows, guint, row));
		const char *s = (const char *)v->src->text->data + e->start;
		double y = HEADER + r * v->row_h;
		gboolean sel = row == v->sel;
		if (sel) {
			gdk_cairo_set_source_rgba(cr, &accent);
			cairo_rectangle(cr, 0, y, W, v->row_h);
			cairo_fill(cr);
		} else if (row % 2) {
			cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, .035);
			cairo_rectangle(cr, 0, y, W, v->row_h);
			cairo_fill(cr);
		}
		if (e->level) {
			if (sel)
				cairo_set_source_rgb(cr, 1, 1, 1);
			else if (e->level == 'E')
				cairo_set_source_rgb(cr, .93, .27, .24);
			else
				cairo_set_source_rgb(cr, .98, .72, .13);
			cairo_arc(cr, 20, y + v->row_h / 2.0, 3.5, 0, 2 * G_PI);
			cairo_fill(cr);
		}
		double ty = y + 3.5;
		if (sel)
			cairo_set_source_rgb(cr, 1, 1, 1);
		else
			gdk_cairo_set_source_rgba(cr, &quiet);
		cell(cr, l, s + e->time_at, e->time_len, tx, ty, tw - 10);
		if (!sel)
			gdk_cairo_set_source_rgba(cr, &fg);
		cell(cr, l, s + e->proc_at, e->proc_len, px, ty, pw - 10);
		cell(cr, l, s + e->msg_at, (int)e->len - e->msg_at, mx, ty, W - mx - 8);
	}
	cairo_restore(cr);
	g_object_unref(l);
	return TRUE;
}

static void select_row(View *v, int row)
{
	if (!v->rows || !v->rows->len)
		return;
	row = CLAMP(row, 0, (int)v->rows->len - 1);
	v->sel = row;
	int top = (int)gtk_adjustment_get_value(v->adj), page = visible_rows(v);
	if (row < top)
		gtk_adjustment_set_value(v->adj, row);
	else if (row >= top + page)
		gtk_adjustment_set_value(v->adj, row - page + 1);
	gtk_widget_queue_draw(v->area);
	if (v->on_select)
		v->on_select(v->box, v->data);
}

static gboolean on_press(GtkWidget *a, GdkEventButton *e, View *v)
{
	gtk_widget_grab_focus(a);
	if (e->button != 1 || e->y < HEADER || !v->rows)
		return FALSE;
	int row = (int)gtk_adjustment_get_value(v->adj) + (int)(e->y - HEADER) / v->row_h;
	if (row < (int)v->rows->len) {
		v->follow = FALSE;
		select_row(v, row);
	}
	return TRUE;
}

static gboolean on_scroll(GtkWidget *a, GdkEventScroll *e, View *v)
{
	(void)a;
	double dy = 0;
	if (e->direction == GDK_SCROLL_UP)
		dy = -3;
	else if (e->direction == GDK_SCROLL_DOWN)
		dy = 3;
	else if (e->direction == GDK_SCROLL_SMOOTH)
		dy = e->delta_y * 3;
	gtk_adjustment_set_value(v->adj, gtk_adjustment_get_value(v->adj) + dy);
	return TRUE;
}

static gboolean on_key(GtkWidget *a, GdkEventKey *e, View *v)
{
	(void)a;
	int page = visible_rows(v), n = v->rows ? (int)v->rows->len : 0;
	if (!n)
		return FALSE;
	if ((e->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)) && e->keyval == GDK_KEY_c && v->sel >= 0) {
		Entry *en = &g_array_index(v->src->entries, Entry, g_array_index(v->rows, guint, v->sel));
		char *t = g_strndup((const char *)v->src->text->data + en->start, en->len);
		gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), t, -1);
		g_free(t);
		return TRUE;
	}
	switch (e->keyval) {
	case GDK_KEY_Up: select_row(v, v->sel < 0 ? n - 1 : v->sel - 1); break;
	case GDK_KEY_Down: select_row(v, v->sel + 1); break;
	case GDK_KEY_Page_Up: select_row(v, MAX(v->sel, 0) - page); break;
	case GDK_KEY_Page_Down: select_row(v, v->sel + page); break;
	case GDK_KEY_Home: select_row(v, 0); break;
	case GDK_KEY_End: select_row(v, n - 1); break;
	default: return FALSE;
	}
	v->follow = v->sel == n - 1;
	return TRUE;
}

static void on_value(GtkAdjustment *adj, View *v)
{
	double max = gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj);
	v->follow = gtk_adjustment_get_value(adj) >= max - .5;
	gtk_widget_queue_draw(v->area);
}

static void on_alloc(GtkWidget *a, GdkRectangle *r, View *v)
{
	(void)a;
	(void)r;
	update_adj(v);
}

static void on_style(GtkWidget *a, View *v)
{
	(void)a;
	metrics(v);
	update_adj(v);
}

GtkWidget *logview_new(void)
{
	View *v = g_new0(View, 1);
	v->sel = -1;
	v->follow = TRUE;
	v->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(v->box, "logview");
	g_object_set_data_full(G_OBJECT(v->box), "view", v, g_free);
	v->area = gtk_drawing_area_new();
	gtk_widget_set_can_focus(v->area, TRUE);
	gtk_widget_add_events(v->area, GDK_BUTTON_PRESS_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK | GDK_KEY_PRESS_MASK);
	g_signal_connect(v->area, "draw", G_CALLBACK(draw), v);
	g_signal_connect(v->area, "button-press-event", G_CALLBACK(on_press), v);
	g_signal_connect(v->area, "scroll-event", G_CALLBACK(on_scroll), v);
	g_signal_connect(v->area, "key-press-event", G_CALLBACK(on_key), v);
	g_signal_connect(v->area, "size-allocate", G_CALLBACK(on_alloc), v);
	g_signal_connect(v->area, "style-updated", G_CALLBACK(on_style), v);
	gtk_box_pack_start(GTK_BOX(v->box), v->area, TRUE, TRUE, 0);
	v->adj = gtk_adjustment_new(0, 0, 0, 1, 10, 10);
	g_signal_connect(v->adj, "value-changed", G_CALLBACK(on_value), v);
	v->bar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, v->adj);
	gtk_box_pack_start(GTK_BOX(v->box), v->bar, FALSE, FALSE, 0);
	metrics(v);
	return v->box;
}

void logview_set(GtkWidget *w, Source *s, GArray *rows)
{
	View *v = view_of(w);
	v->src = s;
	v->rows = rows;
	v->sel = -1;
	v->follow = TRUE;
	v->time_chars = 0;
	for (guint i = 0; rows && i < rows->len && i < 2000; i++) {
		Entry *e = &g_array_index(s->entries, Entry, g_array_index(rows, guint, rows->len - 1 - i));
		v->time_chars = MAX(v->time_chars, e->time_len);
	}
	update_adj(v);
	gtk_widget_queue_draw(v->area);
	if (v->on_select)
		v->on_select(w, v->data);
}

void logview_grew(GtkWidget *w)
{
	View *v = view_of(w);
	if (v->rows && v->rows->len) {
		Entry *e = &g_array_index(v->src->entries, Entry, g_array_index(v->rows, guint, v->rows->len - 1));
		v->time_chars = MAX(v->time_chars, e->time_len);
	}
	update_adj(v);
	gtk_widget_queue_draw(v->area);
}

int logview_selected(GtkWidget *w)
{
	View *v = view_of(w);
	return v->sel >= 0 && v->rows && v->sel < (int)v->rows->len ? (int)g_array_index(v->rows, guint, v->sel) : -1;
}

void logview_follow(GtkWidget *w)
{
	View *v = view_of(w);
	v->follow = TRUE;
	update_adj(v);
	gtk_widget_queue_draw(v->area);
}

void logview_on_select(GtkWidget *w, void (*cb)(GtkWidget *v, gpointer data), gpointer data)
{
	View *v = view_of(w);
	v->on_select = cb;
	v->data = data;
}
