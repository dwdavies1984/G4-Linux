/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The widgets, each a card as Catalina's: a small heading in capitals, and under it
 *   Calendar     today's events on a timeline around now (the hour before to three
 *                after), all-day events above it, and what's later below
 *   Reminders    those due today, and late ones, each with a ring to tick
 *   Weather      now, the day's high and low, and the next hours, from MET Norway
 *   World Clock  four clocks with hands, light by day and dark by night there
 * Clicking Calendar's or Reminders' card opens the program. */
#include "today.h"

#include <math.h>
#include <string.h>

static GPtrArray *events;               /* TEvent*, today's */
static GPtrArray *rems;                 /* TReminder* */
static GtkWidget *bodies[W_COUNT];
static GtkWidget *timeline, *clocks;

/* ---- Small things ---- */

static gboolean clock_24(void)
{
	static gint64 read_at;
	static gboolean h24;
	gint64 now = g_get_monotonic_time();
	if (read_at && now - read_at < 60 * G_USEC_PER_SEC)
		return h24;
	read_at = now;
	g_autofree char *f = g_build_filename(g_get_user_config_dir(), "g4linux", "clock", NULL), *t = NULL;
	h24 = g_file_get_contents(f, &t, NULL, NULL) && (strstr(t, "24-hour=yes") || strstr(t, "24-hour=1") || strstr(t, "24-hour=true"));
	return h24;
}

char *clock_text(gint64 t, gboolean compact)
{
	g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(t);
	int h = g_date_time_get_hour(d), m = g_date_time_get_minute(d);
	if (clock_24())
		return g_strdup_printf("%02d:%02d", h, m);
	int h12 = h % 12 ? h % 12 : 12;
	if (compact && m == 0)
		return g_strdup_printf("%d %s", h12, h < 12 ? "am" : "pm");
	return g_strdup_printf("%d:%02d %s", h12, m, h < 12 ? "am" : "pm");
}

static GtkWidget *label(const char *text, const char *cls, float xalign)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), xalign);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	if (cls)
		gtk_style_context_add_class(gtk_widget_get_style_context(l), cls);
	return l;
}

static void clear(GtkWidget *box)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(box));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
}

static void rgb(guint32 c, double *r, double *g, double *b)
{
	*r = ((c >> 16) & 255) / 255.0;
	*g = ((c >> 8) & 255) / 255.0;
	*b = (c & 255) / 255.0;
}

static const double *fg(void)
{
	static const double light[3] = {.11, .11, .12}, dark[3] = {.93, .93, .95};
	return panel_dark() ? dark : light;
}

static const double *dim(void)
{
	static const double light[3] = {.42, .42, .45}, dark[3] = {.66, .66, .70};
	return panel_dark() ? dark : light;
}

static PangoLayout *text_at(GtkWidget *w, const char *t, double px, int weight)
{
	PangoLayout *l = gtk_widget_create_pango_layout(w, t);
	const PangoFontDescription *base = pango_context_get_font_description(gtk_widget_get_pango_context(w));
	PangoFontDescription *fd = base ? pango_font_description_copy(base) : pango_font_description_new();
	pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
	pango_font_description_set_weight(fd, weight);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	return l;
}

static void open_program(const char *cmd)
{
	g_spawn_command_line_async(cmd, NULL);
	panel_hide();
}

static gboolean on_open_calendar(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (e->button == 1 && e->type == GDK_BUTTON_PRESS)
		open_program("g4-calendar --view day");
	return TRUE;
}

/* ---- Cards ---- */

GtkWidget *card_new(const char *icon, const char *title, GtkWidget **body)
{
	GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(card), "card");
	if (title) {
		GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
		gtk_style_context_add_class(gtk_widget_get_style_context(head), "card-head");
		if (icon) {
			GtkWidget *img = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU);
			gtk_image_set_pixel_size(GTK_IMAGE(img), 16);
			gtk_box_pack_start(GTK_BOX(head), img, FALSE, FALSE, 0);
		}
		g_autofree char *up = g_utf8_strup(title, -1);
		gtk_box_pack_start(GTK_BOX(head), label(up, "card-title", 0), TRUE, TRUE, 0);
		gtk_box_pack_start(GTK_BOX(card), head, FALSE, FALSE, 0);
	}
	*body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_style_context_add_class(gtk_widget_get_style_context(*body), "card-body");
	gtk_box_pack_start(GTK_BOX(card), *body, FALSE, FALSE, 0);
	return card;
}

/* ---- Calendar: the timeline ---- */

#define HOUR_H 32
#define HOURS 4

static int window_start(void)
{
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	int h = g_date_time_get_hour(now) - 1;
	return CLAMP(h, 0, 24 - HOURS);
}

static gint64 hour_at(int h)
{
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autoptr(GDateTime) t = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now),
						       g_date_time_get_day_of_month(now), MIN(h, 23), 0, 0);
	return g_date_time_to_unix(t) + (h > 23 ? 3600 : 0);
}

static gboolean draw_timeline(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double W = gtk_widget_get_allocated_width(w);
	int h0 = window_start();
	gint64 t0 = hour_at(h0), t1 = hour_at(h0 + HOURS);
	double gut = 58, top = 8;
	const double *d = dim();
	gint64 tnow = g_get_real_time() / G_USEC_PER_SEC;
	double ynow = tnow >= t0 && tnow < t1 ? top + (double)(tnow - t0) / 3600 * HOUR_H : -100;
	for (int i = 0; i <= HOURS; i++) {
		double y = floor(top + i * HOUR_H) + .5;
		cairo_set_source_rgba(cr, d[0], d[1], d[2], .35);
		cairo_set_line_width(cr, 1);
		cairo_move_to(cr, gut, y);
		cairo_line_to(cr, W, y);
		cairo_stroke(cr);
		if (i == HOURS || fabs(y - ynow) < 12)
			continue;       /* (no hour's label where now's is) */
		g_autofree char *hl = clock_text(hour_at(h0 + i), TRUE);
		PangoLayout *l = text_at(w, hl, 11, PANGO_WEIGHT_NORMAL);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		cairo_set_source_rgb(cr, d[0], d[1], d[2]);
		cairo_move_to(cr, gut - 8 - lw, y - lh / 2.0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	/* The events in the window, side by side where they overlap. */
	int n = 0;
	for (guint i = 0; events && i < events->len; i++) {
		TEvent *e = events->pdata[i];
		if (e->allday || e->end <= t0 || e->start >= t1)
			continue;
		double y1 = top + (double)(MAX(e->start, t0) - t0) / 3600 * HOUR_H;
		double y2 = top + (double)(MIN(MAX(e->end, e->start + 900), t1) - t0) / 3600 * HOUR_H;
		/* Side by side with any it overlaps (two columns at most); else the width. */
		int col = 0, overlaps = 0;
		for (guint k = 0; k < events->len; k++) {
			TEvent *o = events->pdata[k];
			if (k == i || o->allday || !(o->start < e->end && o->end > e->start))
				continue;
			overlaps++;
			if (k < i)
				col++;
		}
		double colw = (W - gut - 8) / (overlaps ? 2 : 1), x = gut + 6 + (col % 2) * colw;
		double r, g, b;
		rgb(e->color, &r, &g, &b);
		cairo_set_source_rgba(cr, r, g, b, .18);
		cairo_rectangle(cr, x, y1, colw - 4, MAX(y2 - y1, 14));
		cairo_fill(cr);
		cairo_set_source_rgb(cr, r, g, b);
		cairo_rectangle(cr, x, y1, 2.5, MAX(y2 - y1, 14));
		cairo_fill(cr);
		PangoLayout *l = text_at(w, e->title, 12, PANGO_WEIGHT_MEDIUM);
		pango_layout_set_width(l, (int)((colw - 14) * PANGO_SCALE));
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
		const double *f = fg();
		cairo_set_source_rgb(cr, f[0], f[1], f[2]);
		cairo_move_to(cr, x + 8, y1 + 1);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
		n++;
	}
	/* Now. */
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	if (now >= t0 && now < t1) {
		double y = top + (double)(now - t0) / 3600 * HOUR_H;
		cairo_set_source_rgb(cr, 1, .23, .19);
		cairo_rectangle(cr, gut, y - .75, W - gut, 1.5);
		cairo_fill(cr);
		cairo_arc(cr, gut, y, 3.5, 0, 2 * G_PI);
		cairo_fill(cr);
		g_autofree char *nt = clock_text(now, FALSE);
		PangoLayout *l = text_at(w, nt, 11, PANGO_WEIGHT_SEMIBOLD);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		cairo_move_to(cr, gut - 8 - lw, y - lh / 2.0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	(void)n;
	return TRUE;
}

static void fill_calendar(GtkWidget *body)
{
	clear(body);
	timeline = NULL;
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	int h0 = window_start();
	gint64 t1 = hour_at(h0 + HOURS);
	gboolean any = FALSE;
	for (guint i = 0; events && i < events->len; i++) {
		TEvent *e = events->pdata[i];
		if (!e->allday)
			continue;
		any = TRUE;
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		GtkWidget *dot = gtk_label_new(NULL);
		g_autofree char *mk = g_strdup_printf("<span foreground='#%06x'>●</span>", e->color & 0xffffff);
		gtk_label_set_markup(GTK_LABEL(dot), mk);
		gtk_box_pack_start(GTK_BOX(row), dot, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(row), label(e->title, "event-title", 0), TRUE, TRUE, 0);
		gtk_box_pack_end(GTK_BOX(row), label("all day", "dim", 1), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(body), row, FALSE, FALSE, 0);
	}
	gboolean timed = FALSE;
	for (guint i = 0; events && i < events->len; i++)
		timed |= !((TEvent *)events->pdata[i])->allday && ((TEvent *)events->pdata[i])->end > now;
	if (timed) {
		timeline = gtk_drawing_area_new();
		gtk_widget_set_size_request(timeline, -1, HOURS * HOUR_H + 14);
		g_signal_connect(timeline, "draw", G_CALLBACK(draw_timeline), NULL);
		gtk_box_pack_start(GTK_BOX(body), timeline, FALSE, FALSE, 0);
		any = TRUE;
	}
	/* What's later, past the timeline. */
	int later = 0;
	for (guint i = 0; events && i < events->len; i++) {
		TEvent *e = events->pdata[i];
		if (e->allday || e->start < t1)
			continue;
		if (later++ == 4)
			break;
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		g_autofree char *at = clock_text(e->start, TRUE);
		GtkWidget *tl = label(at, "dim", 1);
		gtk_widget_set_size_request(tl, 50, -1);
		gtk_box_pack_start(GTK_BOX(row), tl, FALSE, FALSE, 0);
		GtkWidget *dot = gtk_label_new(NULL);
		g_autofree char *mk = g_strdup_printf("<span foreground='#%06x'>●</span>", e->color & 0xffffff);
		gtk_label_set_markup(GTK_LABEL(dot), mk);
		gtk_box_pack_start(GTK_BOX(row), dot, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(row), label(e->title, "event-title", 0), TRUE, TRUE, 0);
		gtk_box_pack_start(GTK_BOX(body), row, FALSE, FALSE, 0);
		any = TRUE;
	}
	if (!any)
		gtk_box_pack_start(GTK_BOX(body), label(events && events->len ? "Nothing more on your calendar today." :
							"Nothing on your calendar today.", "dim", 0), FALSE, FALSE, 4);
	gtk_widget_show_all(body);
}

/* ---- Reminders ---- */

static gboolean draw_ring(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	TReminder *r = g_object_get_data(G_OBJECT(w), "rem");
	double R, G, B;
	rgb(r->color, &R, &G, &B);
	double s = MIN(gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
	cairo_arc(cr, s / 2, s / 2, s / 2 - 1.5, 0, 2 * G_PI);
	cairo_set_line_width(cr, 1.5);
	if (r->done) {
		cairo_set_source_rgb(cr, R, G, B);
		cairo_fill_preserve(cr);
		cairo_stroke(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_set_line_width(cr, 1.8);
		cairo_move_to(cr, s * .28, s * .52);
		cairo_line_to(cr, s * .44, s * .68);
		cairo_line_to(cr, s * .73, s * .34);
		cairo_stroke(cr);
	} else {
		cairo_set_source_rgba(cr, R, G, B, .9);
		cairo_stroke(cr);
	}
	return TRUE;
}

static gboolean on_ring(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->button != 1 || e->type != GDK_BUTTON_PRESS)
		return TRUE;
	GtkWidget *ring = gtk_bin_get_child(GTK_BIN(w));
	TReminder *r = g_object_get_data(G_OBJECT(ring), "rem");
	if (reminder_set_done(r, !r->done)) {
		GtkWidget *title = g_object_get_data(G_OBJECT(ring), "title");
		g_autofree char *esc = g_markup_escape_text(r->title, -1);
		g_autofree char *mk = r->done ? g_strdup_printf("<s>%s</s>", esc) : g_strdup(esc);
		gtk_label_set_markup(GTK_LABEL(title), mk);
		gtk_widget_set_opacity(title, r->done ? .55 : 1);
		gtk_widget_queue_draw(ring);
	}
	return TRUE;
}

static gboolean on_open_reminders(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (e->button == 1 && e->type == GDK_BUTTON_PRESS)
		open_program("g4-reminders");
	return TRUE;
}

static void fill_reminders(GtkWidget *body)
{
	clear(body);
	int shown = 0;
	for (guint i = 0; rems && i < rems->len && shown < 6; i++, shown++) {
		TReminder *r = rems->pdata[i];
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
		GtkWidget *ev = gtk_event_box_new();
		GtkWidget *ring = gtk_drawing_area_new();
		gtk_widget_set_size_request(ring, 17, 17);
		g_object_set_data(G_OBJECT(ring), "rem", r);
		g_signal_connect(ring, "draw", G_CALLBACK(draw_ring), NULL);
		gtk_container_add(GTK_CONTAINER(ev), ring);
		gtk_widget_set_valign(ev, GTK_ALIGN_CENTER);
		g_signal_connect(ev, "button-press-event", G_CALLBACK(on_ring), NULL);
		gtk_widget_set_tooltip_text(ev, "Completed");
		gtk_box_pack_start(GTK_BOX(row), ev, FALSE, FALSE, 0);
		GtkWidget *t = label(r->title, "event-title", 0);
		g_object_set_data(G_OBJECT(ring), "title", t);
		gtk_box_pack_start(GTK_BOX(row), t, TRUE, TRUE, 0);
		g_autofree char *when = r->late && !r->due_time ? g_strdup("Late")
				       : r->due_time ? clock_text(r->due, FALSE) : g_strdup("Today");
		GtkWidget *wl = label(when, r->late ? "late" : "dim", 1);
		gtk_box_pack_end(GTK_BOX(row), wl, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(body), row, FALSE, FALSE, 1);
	}
	if (rems && rems->len > 6) {
		g_autofree char *more = g_strdup_printf("%u more in Reminders", rems->len - 6);
		GtkWidget *ev = gtk_event_box_new();
		gtk_container_add(GTK_CONTAINER(ev), label(more, "dim", 0));
		g_signal_connect(ev, "button-press-event", G_CALLBACK(on_open_reminders), NULL);
		gtk_box_pack_start(GTK_BOX(body), ev, FALSE, FALSE, 2);
	}
	if (!rems || !rems->len)
		gtk_box_pack_start(GTK_BOX(body), label("Nothing due today.", "dim", 0), FALSE, FALSE, 4);
	gtk_widget_show_all(body);
}

/* ---- Weather ---- */

static void fill_weather(GtkWidget *body)
{
	clear(body);
	const Weather *w = weather_now();
	if (!w->have) {
		gtk_box_pack_start(GTK_BOX(body), label(g_getenv("G4_TODAY_NO_NETWORK") ? "No forecast yet." :
							"The forecast comes when there's a connection.", "dim", 0), FALSE, FALSE, 4);
		gtk_widget_show_all(body);
		return;
	}
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	GtkWidget *img = gtk_image_new_from_icon_name(weather_icon(w->symbol), GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(img), 44);
	gtk_box_pack_start(GTK_BOX(top), img, FALSE, FALSE, 0);
	g_autofree char *t = temp_words(w->now);
	gtk_box_pack_start(GTK_BOX(top), label(t, "big-temp", 0), FALSE, FALSE, 0);
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_valign(col, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(col), label(w->place, "event-title", 0), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), label(weather_words(w->symbol), "dim", 0), FALSE, FALSE, 0);
	g_autofree char *hi = temp_words(w->high), *lo = temp_words(w->low);
	g_autofree char *hl = g_strdup_printf("H %s   L %s", hi, lo);
	gtk_box_pack_start(GTK_BOX(col), label(hl, "dim", 0), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(top), col, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(body), top, FALSE, FALSE, 0);
	if (w->nhours) {
		GtkWidget *hours = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
		gtk_box_set_homogeneous(GTK_BOX(hours), TRUE);
		gtk_widget_set_margin_top(hours, 6);
		for (int i = 0; i < w->nhours; i++) {
			GtkWidget *c = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
			g_autofree char *at = clock_text(w->hours[i].t, TRUE);
			gtk_box_pack_start(GTK_BOX(c), label(at, "dim-small", .5), FALSE, FALSE, 0);
			GtkWidget *hi_img = gtk_image_new_from_icon_name(weather_icon(w->hours[i].symbol), GTK_ICON_SIZE_LARGE_TOOLBAR);
			gtk_image_set_pixel_size(GTK_IMAGE(hi_img), 22);
			gtk_box_pack_start(GTK_BOX(c), hi_img, FALSE, FALSE, 0);
			g_autofree char *ht = temp_words(w->hours[i].temp);
			gtk_box_pack_start(GTK_BOX(c), label(ht, "event-title", .5), FALSE, FALSE, 0);
			gtk_box_pack_start(GTK_BOX(hours), c, TRUE, TRUE, 0);
		}
		gtk_box_pack_start(GTK_BOX(body), hours, FALSE, FALSE, 0);
	}
	/* MET Norway's data, under its licence (CC BY 4.0): said where it's shown. */
	GtkWidget *credit = label("Forecast from MET Norway", "credit", 1);
	gtk_box_pack_start(GTK_BOX(body), credit, FALSE, FALSE, 0);
	gtk_widget_show_all(body);
}

/* ---- World Clock ---- */

static gboolean draw_clocks(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double W = gtk_widget_get_allocated_width(w);
	double cw = W / 4, R = MIN(cw / 2 - 8, 30);
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	g_autoptr(GDateTime) here = g_date_time_new_now_local();
	for (int i = 0; i < 4; i++) {
		const Place *p = place_named(tset.clocks[i]);
		if (!p)
			continue;
		g_autoptr(GTimeZone) tz = g_time_zone_new_identifier(p->tzid);
		if (!tz)
			continue;
		g_autoptr(GDateTime) t = g_date_time_new_now(tz);
		int h = g_date_time_get_hour(t), m = g_date_time_get_minute(t);
		gboolean day = h >= 6 && h < 18;
		double cx = cw * i + cw / 2, cy = R + 4;
		/* The face: white by day, dark by night, as the Mac's. (A new path: the last
		 * clock's words left the pen where they were.) */
		cairo_new_path(cr);
		cairo_arc(cr, cx, cy, R, 0, 2 * G_PI);
		if (day)
			cairo_set_source_rgb(cr, .98, .98, .98);
		else
			cairo_set_source_rgb(cr, .12, .12, .13);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .18);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		double ink = day ? .1 : .95;
		for (int k = 0; k < 12; k++) {
			double a = k * G_PI / 6;
			double r1 = R - (k % 3 ? 4 : 6), r2 = R - 2;
			cairo_set_source_rgb(cr, ink, ink, ink);
			cairo_set_line_width(cr, k % 3 ? 1 : 1.6);
			cairo_move_to(cr, cx + r1 * sin(a), cy - r1 * cos(a));
			cairo_line_to(cr, cx + r2 * sin(a), cy - r2 * cos(a));
			cairo_stroke(cr);
		}
		double ha = ((h % 12) + m / 60.0) * G_PI / 6, ma = m * G_PI / 30;
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		cairo_set_line_width(cr, 2.4);
		cairo_move_to(cr, cx, cy);
		cairo_line_to(cr, cx + R * .5 * sin(ha), cy - R * .5 * cos(ha));
		cairo_stroke(cr);
		cairo_set_line_width(cr, 1.6);
		cairo_move_to(cr, cx, cy);
		cairo_line_to(cr, cx + R * .78 * sin(ma), cy - R * .78 * cos(ma));
		cairo_stroke(cr);
		cairo_set_source_rgb(cr, 1, .58, 0);
		cairo_arc(cr, cx, cy, 2, 0, 2 * G_PI);
		cairo_fill(cr);
		/* The city, and the day and hours from here. */
		const double *f = fg(), *d = dim();
		PangoLayout *l = text_at(w, p->name, 12, PANGO_WEIGHT_MEDIUM);
		pango_layout_set_width(l, (int)((cw - 4) * PANGO_SCALE));
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
		pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
		cairo_set_source_rgb(cr, f[0], f[1], f[2]);
		cairo_move_to(cr, cw * i + 2, cy + R + 6);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
		int dd = (g_date_time_get_year(t) - g_date_time_get_year(here)) * 400 +
			 g_date_time_get_day_of_year(t) - g_date_time_get_day_of_year(here);
		/* (in hours, and minutes for the half-hour places: Adelaide's +1:30 from here) */
		int off = (int)((g_date_time_get_utc_offset(t) - g_date_time_get_utc_offset(here)) / G_TIME_SPAN_MINUTE);
		int ao = ABS(off);
		g_autofree char *hrs = ao % 60 ? g_strdup_printf("%s%d:%02d hrs", off < 0 ? "−" : "+", ao / 60, ao % 60)
					       : g_strdup_printf("%s%d hrs", off < 0 ? "−" : "+", ao / 60);
		const char *dayw = dd > 0 ? "Tomorrow" : dd < 0 ? "Yesterday" : "Today";
		g_autofree char *sub = g_strdup_printf("%s, %s", dayw, hrs);
		l = text_at(w, sub, 10.5, PANGO_WEIGHT_NORMAL);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		if (lw > cw - 2) {
			/* (too wide for its column: the day over the hours) */
			g_free(sub);
			sub = g_strdup_printf("%s\n%s", dayw, hrs);
			pango_layout_set_text(l, sub, -1);
		}
		pango_layout_set_width(l, (int)((cw - 2) * PANGO_SCALE));
		pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
		cairo_set_source_rgb(cr, d[0], d[1], d[2]);
		cairo_move_to(cr, cw * i + 1, cy + R + 22);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	(void)now;
	return TRUE;
}

static void fill_clock(GtkWidget *body)
{
	clear(body);
	clocks = gtk_drawing_area_new();
	gtk_widget_set_size_request(clocks, -1, 118);
	g_signal_connect(clocks, "draw", G_CALLBACK(draw_clocks), NULL);
	gtk_box_pack_start(GTK_BOX(body), clocks, FALSE, FALSE, 0);
	gtk_widget_show_all(body);
}

/* ---- The cards ---- */

GtkWidget *widget_card(WidgetKind k)
{
	static const char *const icons[W_COUNT] = {"x-office-calendar", "checkbox-checked-symbolic", "weather-few-clouds",
						   "preferences-system-time"};
	GtkWidget *card = card_new(icons[k], widget_name(k), &bodies[k]);
	if (k == W_CALENDAR || k == W_REMINDERS) {
		/* Clicking it (not a ring) opens the program. */
		GtkWidget *ev = gtk_event_box_new();
		gtk_event_box_set_visible_window(GTK_EVENT_BOX(ev), FALSE);
		gtk_container_add(GTK_CONTAINER(ev), card);
		g_signal_connect(ev, "button-press-event", G_CALLBACK(k == W_CALENDAR ? on_open_calendar : on_open_reminders), NULL);
		return ev;
	}
	return card;
}

/* A short summary of what a card shows, to skip refilling one that hasn't changed. */
static char *events_key(GPtrArray *a)
{
	GString *k = g_string_new("");
	for (guint i = 0; a && i < a->len; i++) {
		TEvent *e = a->pdata[i];
		g_string_append_printf(k, "%" G_GINT64_FORMAT ",%" G_GINT64_FORMAT ",%d,%s,%x;", e->start, e->end, e->allday, e->title, e->color);
	}
	/* (and the hour: the timeline's window moves with it) */
	g_string_append_printf(k, "@%d", (int)(g_get_real_time() / G_USEC_PER_SEC / 3600));
	return g_string_free(k, FALSE);
}

static char *rems_key(GPtrArray *a)
{
	GString *k = g_string_new("");
	for (guint i = 0; a && i < a->len; i++) {
		TReminder *r = a->pdata[i];
		g_string_append_printf(k, "%s,%" G_GINT64_FORMAT ",%d,%d;", r->title, r->due, r->late, r->done);
	}
	return g_string_free(k, FALSE);
}

static char *last_events_key, *last_rems_key;
static gint64 last_weather;
static char *last_weather_place;
static gboolean last_units;

void widgets_update(GPtrArray *ev, GPtrArray *rm)
{
	if (ev) {
		if (events)
			g_ptr_array_unref(events);
		events = g_ptr_array_ref(ev);
	}
	if (rm) {
		/* (the rows hold the reminders they show: the list stays while they do) */
		g_autofree char *k = rems_key(rm);
		if (g_strcmp0(k, last_rems_key) || !bodies[W_REMINDERS] ||
		    !g_object_get_data(G_OBJECT(bodies[W_REMINDERS]), "filled")) {
			if (rems)
				g_ptr_array_unref(rems);
			rems = g_ptr_array_ref(rm);
		} else {
			rm = NULL;      /* unchanged: nothing to do */
		}
	}
	if (bodies[W_CALENDAR] && ev) {
		g_autofree char *k = events_key(ev);
		if (g_strcmp0(k, last_events_key) || !g_object_get_data(G_OBJECT(bodies[W_CALENDAR]), "filled")) {
			fill_calendar(bodies[W_CALENDAR]);
			g_object_set_data(G_OBJECT(bodies[W_CALENDAR]), "filled", GINT_TO_POINTER(1));
			g_free(last_events_key);
			last_events_key = g_steal_pointer(&k);
		}
	}
	if (bodies[W_REMINDERS] && rm) {
		g_autofree char *k = rems_key(rm);
		if (g_strcmp0(k, last_rems_key) || !g_object_get_data(G_OBJECT(bodies[W_REMINDERS]), "filled")) {
			fill_reminders(bodies[W_REMINDERS]);
			g_object_set_data(G_OBJECT(bodies[W_REMINDERS]), "filled", GINT_TO_POINTER(1));
			g_free(last_rems_key);
			last_rems_key = g_steal_pointer(&k);
		}
	}
	const Weather *w = weather_now();
	if (bodies[W_WEATHER] && (w->fetched != last_weather || g_strcmp0(w->place, last_weather_place) ||
				  last_units != tset.fahrenheit || !g_object_get_data(G_OBJECT(bodies[W_WEATHER]), "filled"))) {
		fill_weather(bodies[W_WEATHER]);
		g_object_set_data(G_OBJECT(bodies[W_WEATHER]), "filled", GINT_TO_POINTER(1));
		last_weather = w->fetched;
		g_free(last_weather_place);
		last_weather_place = g_strdup(w->place);
		last_units = tset.fahrenheit;
	}
	if (bodies[W_CLOCK] && !clocks)
		fill_clock(bodies[W_CLOCK]);
}

void widgets_reset(void)
{
	memset(bodies, 0, sizeof bodies);
	timeline = clocks = NULL;
}

void widgets_tick(void)
{
	if (timeline)
		gtk_widget_queue_draw(timeline);
	if (clocks)
		gtk_widget_queue_draw(clocks);
}
