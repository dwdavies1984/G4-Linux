/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Reminders' window, laid out as the Mac's: on the left the search, the four smart
 * lists as tiles (Today, Scheduled, All, Flagged) and My Lists; on the right the list's
 * name, big and in its colour, and its reminders, each with a round checkbox, its
 * title (typed straight in), and a line under it for when it's due and its notes. The
 * "i" on a reminder opens the rest: notes, the day and time, priority, flag, list.
 *
 * Every change is written at once. Changes made elsewhere (the alerts' "Completed",
 * a sync) are read when they happen, unless a title is being typed: then after. */
#include "reminders.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"
#include "g4glass.h"
#include "g4frame.h"

#define FRAME_ROW 40            /* the top row: the lights over the sidebar, + over the list (g4frame.h) */

#include <gtk/gtk.h>
#include <stdlib.h>
#include <string.h>

typedef enum { V_TODAY, V_SCHEDULED, V_ALL, V_FLAGGED, V_LIST, V_SEARCH } View;

static const char *const smart_names[4] = {"Today", "Scheduled", "All", "Flagged"};
static const char *const smart_colours[4] = {"#009ddc", "#e03a3e", "#5b6470", "#f5821f"};

typedef struct {
	Reminder *r;
	GtkWidget *row, *ring, *entry, *sub, *flag, *info;
	gboolean show_list;
} Item;

typedef struct {
	GtkApplication *app;
	GtkWindow *win;
	GtkWidget *search, *tile[4], *tile_count[4], *lists;
	GtkWidget *title, *count, *items, *stack, *empty;
	View view;
	List *list;
	gboolean show_completed, filling, reload_wanted, popover_open;
	guint going;                    /* ticked reminders leaving the list in a moment */
} Win;

static Win w;

static void refresh(const char *select);
static void fill_items(const char *select, gboolean focus_it);
static Item *selected_item(void);

/* ---- Small things ---- */

static void add_class(GtkWidget *wd, const char *c) { gtk_style_context_add_class(gtk_widget_get_style_context(wd), c); }

static void rgba_of(const char *hex, GdkRGBA *c)
{
	if (!hex || !gdk_rgba_parse(c, hex))
		gdk_rgba_parse(c, "#009ddc");
}

static gint64 now(void) { return g_get_real_time() / G_USEC_PER_SEC; }

static gint64 local_time(int y, int mo, int d, int h, int mi)
{
	g_autoptr(GDateTime) t = g_date_time_new_local(y, mo, d, h, mi, 0);
	return t ? g_date_time_to_unix(t) : 0;
}

static gint64 today_midnight(void)
{
	g_autoptr(GDateTime) n = g_date_time_new_now_local();
	return local_time(g_date_time_get_year(n), g_date_time_get_month(n), g_date_time_get_day_of_month(n), 0, 0);
}

static const char *view_colour(void)
{
	if (w.view == V_LIST && w.list)
		return w.list->colour;
	if (w.view <= V_FLAGGED)
		return smart_colours[w.view];
	return "#5b6470";
}

/* The reminder whose title has the keyboard, if one does. */
static Item *focused_item(void)
{
	GtkWidget *f = gtk_window_get_focus(w.win);
	if (!f || !GTK_IS_ENTRY(f) || !gtk_widget_is_ancestor(f, w.items))
		return NULL;
	GtkWidget *row = gtk_widget_get_ancestor(f, GTK_TYPE_LIST_BOX_ROW);
	Item *it = row ? g_object_get_data(G_OBJECT(row), "item") : NULL;
	return it && it->r ? it : NULL;
}

/* A title being typed and not yet kept (or the info open): changes from elsewhere
 * wait for it. */
static gboolean busy(void)
{
	if (w.popover_open)
		return TRUE;
	Item *it = focused_item();
	return it && (it->r->unsaved || g_strcmp0(gtk_entry_get_text(GTK_ENTRY(it->entry)), it->r->title));
}

static void update_counts(void);
static void fill_lists(void);

/* The counts in the sidebar, after a change. */
static void update_side(void)
{
	update_counts();
	fill_lists();
}

static gboolean ask_yes(const char *what, const char *why, const char *yes)
{
	GtkWidget *m = gtk_message_dialog_new(w.win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s", what);
	if (why)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", why);
	gtk_window_set_title(GTK_WINDOW(m), "Reminders");
	gtk_dialog_add_button(GTK_DIALOG(m), "_Cancel", GTK_RESPONSE_CANCEL);
	add_class(gtk_dialog_add_button(GTK_DIALOG(m), yes, GTK_RESPONSE_ACCEPT), "destructive-action");
	gtk_dialog_set_default_response(GTK_DIALOG(m), GTK_RESPONSE_ACCEPT);
	int r = gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
	return r == GTK_RESPONSE_ACCEPT;
}

/* ---- Which reminders a view shows ---- */

static gboolean matches(Reminder *r, const char *q)
{
	if (!q || !*q)
		return TRUE;
	g_autofree char *hay = g_utf8_casefold(r->title ? r->title : "", -1);
	g_autofree char *notes = g_utf8_casefold(r->notes ? r->notes : "", -1);
	g_autofree char *needle = g_utf8_casefold(q, -1);
	return strstr(hay, needle) || strstr(notes, needle);
}

static gboolean in_view(Reminder *r, View v, List *l, gboolean completed)
{
	if (r->done && !completed && v != V_SEARCH)
		return FALSE;
	switch (v) {
	case V_TODAY: return !r->done && reminder_is_today(r);
	case V_SCHEDULED: return r->due != 0;
	case V_ALL: return TRUE;
	case V_FLAGGED: return r->flagged;
	case V_LIST: return r->list == l;
	case V_SEARCH: return matches(r, gtk_entry_get_text(GTK_ENTRY(w.search)));
	}
	return FALSE;
}

static int count_of(View v, List *l)
{
	int n = 0;
	GPtrArray *all = rem_reminders();
	for (guint i = 0; i < all->len; i++)
		n += in_view(all->pdata[i], v, l, FALSE);
	return n;
}

static gint by_due(gconstpointer a, gconstpointer b)
{
	const Reminder *x = *(Reminder **)a, *y = *(Reminder **)b;
	gint64 dx = x->due + (x->due_time ? 0 : 9 * 3600), dy = y->due + (y->due_time ? 0 : 9 * 3600);
	return dx < dy ? -1 : dx > dy;
}

/* ---- Drawing: the ring, the flag, a list's badge ---- */

static gboolean draw_ring(GtkWidget *da, cairo_t *cr, Item *it)
{
	int wd = gtk_widget_get_allocated_width(da), ht = gtk_widget_get_allocated_height(da);
	double cx = wd / 2.0, cy = ht / 2.0, r = 9;
	GdkRGBA c, fg;
	rgba_of(it->r->list->colour, &c);
	GtkStyleContext *sc = gtk_widget_get_style_context(da);
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
	cairo_set_line_width(cr, 1.3);
	if (it->r->done) {
		gdk_cairo_set_source_rgba(cr, &c);
		cairo_arc(cr, cx, cy, r - .65, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_arc(cr, cx, cy, r - 3.6, 0, 2 * G_PI);
		cairo_fill(cr);
	} else {
		fg.alpha *= .38;
		gdk_cairo_set_source_rgba(cr, &fg);
		cairo_arc(cr, cx, cy, r - .65, 0, 2 * G_PI);
		cairo_stroke(cr);
	}
	return TRUE;
}

static void flag_path(cairo_t *cr, double x, double y, double s)
{
	cairo_move_to(cr, x + s * .18, y + s * .95);
	cairo_line_to(cr, x + s * .18, y + s * .08);
	cairo_line_to(cr, x + s * .88, y + s * .08);
	cairo_line_to(cr, x + s * .7, y + s * .31);
	cairo_line_to(cr, x + s * .88, y + s * .55);
	cairo_line_to(cr, x + s * .18, y + s * .55);
}

static gboolean draw_flag(GtkWidget *da, cairo_t *cr, gpointer on)
{
	int s = MIN(gtk_widget_get_allocated_width(da), gtk_widget_get_allocated_height(da));
	GdkRGBA c;
	rgba_of(smart_colours[V_FLAGGED], &c);
	gdk_cairo_set_source_rgba(cr, &c);
	flag_path(cr, (gtk_widget_get_allocated_width(da) - s) / 2.0, (gtk_widget_get_allocated_height(da) - s) / 2.0, s);
	cairo_set_line_width(cr, 1.3);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (on && GPOINTER_TO_INT(on) == 2) {
		/* The info's button: filled when flagged, an outline when not. */
		GtkWidget *b = gtk_widget_get_parent(da);
		if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(b))) {
			GtkStyleContext *sc = gtk_widget_get_style_context(da);
			gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &c);
			c.alpha *= .5;
			gdk_cairo_set_source_rgba(cr, &c);
			cairo_stroke(cr);
			return TRUE;
		}
	}
	cairo_fill_preserve(cr);
	cairo_stroke(cr);
	return TRUE;
}

/* The info button's mark: an "i" in a ring, in the highlight colour. */
static gboolean draw_i(GtkWidget *da, cairo_t *cr, gpointer u)
{
	(void)u;
	int wd = gtk_widget_get_allocated_width(da), ht = gtk_widget_get_allocated_height(da);
	double cx = wd / 2.0, cy = ht / 2.0, r = MIN(wd, ht) / 2.0 - 1;
	GdkRGBA c;
	if (!gtk_style_context_lookup_color(gtk_widget_get_style_context(da), "theme_selected_bg_color", &c))
		gdk_rgba_parse(&c, "#0a78f0");
	gdk_cairo_set_source_rgba(cr, &c);
	cairo_set_line_width(cr, 1.2);
	cairo_arc(cr, cx, cy, r, 0, 2 * G_PI);
	cairo_stroke(cr);
	cairo_arc(cr, cx, cy - r * .48, 1.1, 0, 2 * G_PI);
	cairo_fill(cr);
	cairo_set_line_width(cr, 1.6);
	cairo_move_to(cr, cx, cy - r * .12);
	cairo_line_to(cr, cx, cy + r * .55);
	cairo_stroke(cr);
	return TRUE;
}

/* A list's badge: a circle in its colour, with a list's dots and lines in it; or a
 * smart list's (a calendar, a clock, a tray, a flag), white on its colour. */
static gboolean draw_badge(GtkWidget *da, cairo_t *cr, gpointer data)
{
	const char *colour = g_object_get_data(G_OBJECT(da), "colour");
	int kind = GPOINTER_TO_INT(data);       /* 0-3: a smart list; 4: a list */
	gboolean inverse = g_object_get_data(G_OBJECT(da), "inverse") != NULL;
	int wd = gtk_widget_get_allocated_width(da), ht = gtk_widget_get_allocated_height(da);
	double s = MIN(wd, ht), cx = wd / 2.0, cy = ht / 2.0, r = s / 2.0;
	GdkRGBA c, white = {1, 1, 1, 1};
	rgba_of(colour, &c);
	gdk_cairo_set_source_rgba(cr, inverse ? &white : &c);
	cairo_arc(cr, cx, cy, r, 0, 2 * G_PI);
	cairo_fill(cr);
	gdk_cairo_set_source_rgba(cr, inverse ? &c : &white);
	cairo_set_line_width(cr, MAX(1.4, s / 14));
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	double u = s / 24.0;
	switch (kind) {
	case 0:         /* Today: a calendar page */
		cairo_rectangle(cr, cx - 6 * u, cy - 5 * u, 12 * u, 11 * u);
		cairo_stroke(cr);
		cairo_rectangle(cr, cx - 6 * u, cy - 5 * u, 12 * u, 3 * u);
		cairo_fill(cr);
		break;
	case 1:         /* Scheduled: a clock */
		cairo_arc(cr, cx, cy, 6.5 * u, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, cx, cy - 4 * u);
		cairo_line_to(cr, cx, cy);
		cairo_line_to(cr, cx + 3 * u, cy + 1.5 * u);
		cairo_stroke(cr);
		break;
	case 2:         /* All: a tray */
		cairo_move_to(cr, cx - 6.5 * u, cy - 1 * u);
		cairo_line_to(cr, cx - 6.5 * u, cy + 5 * u);
		cairo_line_to(cr, cx + 6.5 * u, cy + 5 * u);
		cairo_line_to(cr, cx + 6.5 * u, cy - 1 * u);
		cairo_move_to(cr, cx - 6.5 * u, cy - 1 * u);
		cairo_line_to(cr, cx - 3 * u, cy - 1 * u);
		cairo_line_to(cr, cx - 2 * u, cy + 1.5 * u);
		cairo_line_to(cr, cx + 2 * u, cy + 1.5 * u);
		cairo_line_to(cr, cx + 3 * u, cy - 1 * u);
		cairo_line_to(cr, cx + 6.5 * u, cy - 1 * u);
		cairo_move_to(cr, cx - 4.5 * u, cy - 6 * u);
		cairo_line_to(cr, cx + 4.5 * u, cy - 6 * u);
		cairo_stroke(cr);
		break;
	case 3:         /* Flagged */
		flag_path(cr, cx - 6 * u, cy - 6.5 * u, 13 * u);
		cairo_fill(cr);
		break;
	default:        /* a list: three dots and lines */
		for (int i = -1; i <= 1; i++) {
			cairo_arc(cr, cx - 4 * u, cy + i * 4.2 * u, 1.3 * u, 0, 2 * G_PI);
			cairo_fill(cr);
			cairo_move_to(cr, cx - 1 * u, cy + i * 4.2 * u);
			cairo_line_to(cr, cx + 5.5 * u, cy + i * 4.2 * u);
			cairo_stroke(cr);
		}
	}
	return TRUE;
}

static GtkWidget *badge(int kind, const char *colour, int size)
{
	GtkWidget *da = gtk_drawing_area_new();
	gtk_widget_set_size_request(da, size, size);
	g_object_set_data_full(G_OBJECT(da), "colour", g_strdup(colour), g_free);
	g_signal_connect(da, "draw", G_CALLBACK(draw_badge), GINT_TO_POINTER(kind));
	gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
	return da;
}

/* ---- A reminder's row ---- */

static void item_update(Item *it)
{
	Reminder *r = it->r;
	GString *m = g_string_new("");
	if (r->priority > 0) {
		const char *marks = r->priority <= 4 ? "!!!" : r->priority == 5 ? "!!" : "!";
		g_string_append_printf(m, "<span foreground=\"%s\" weight=\"bold\">%s</span> ", r->list->colour, marks);
	}
	g_autofree char *due = reminder_due_text(r);
	if (due) {
		g_autofree char *esc = g_markup_escape_text(due, -1);
		if (reminder_overdue(r))
			g_string_append_printf(m, "<span foreground=\"#d9251c\">%s</span>", esc);
		else
			g_string_append(m, esc);
	}
	if (it->show_list) {
		g_autofree char *esc = g_markup_escape_text(r->list->name, -1);
		g_string_append_printf(m, "%s%s", m->len ? "  ·  " : "", esc);
	}
	if (r->notes && *r->notes) {
		g_autofree char *first = g_strndup(r->notes, strcspn(r->notes, "\n"));
		g_autofree char *esc = g_markup_escape_text(first, -1);
		g_string_append_printf(m, "%s%s", m->len ? "\n" : "", esc);
	}
	gtk_label_set_markup(GTK_LABEL(it->sub), m->str);
	gtk_widget_set_visible(it->sub, m->len > 0);
	g_string_free(m, TRUE);
	gtk_widget_set_visible(it->flag, r->flagged);
	gtk_widget_queue_draw(it->ring);
}

/* The title typed in: kept, or (a new one left empty) the reminder dropped. */
static gboolean commit(Item *it)
{
	Reminder *r = it->r;
	g_autofree char *t = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(it->entry))));
	if (!*t) {
		if (r->unsaved) {
			rem_reminder_delete(r);
			it->r = NULL;
			return FALSE;
		}
		gtk_entry_set_text(GTK_ENTRY(it->entry), r->title);
		return TRUE;
	}
	if (r->unsaved || g_strcmp0(t, r->title)) {
		g_free(r->title);
		r->title = g_strdup(t);
		rem_reminder_save(r);
		update_side();
	}
	return TRUE;
}

static gboolean later_refresh(gpointer u)
{
	(void)u;
	if (!busy())
		refresh(NULL);
	return G_SOURCE_REMOVE;
}

static void on_entry_focus_in(GtkWidget *e, GdkEvent *ev, Item *it)
{
	(void)e; (void)ev;
	if (!w.filling)
		gtk_list_box_select_row(GTK_LIST_BOX(w.items), GTK_LIST_BOX_ROW(it->row));
}

static gboolean on_entry_focus_out(GtkWidget *e, GdkEvent *ev, Item *it)
{
	(void)e; (void)ev;
	if (w.filling || !it->r)
		return FALSE;
	if (gtk_widget_get_toplevel(GTK_WIDGET(e)) != GTK_WIDGET(w.win))
		return FALSE;
	if (!commit(it)) {
		/* The empty new one goes (after this event: its row is the one leaving). */
		g_idle_add(later_refresh, NULL);
		return FALSE;
	}
	if (w.reload_wanted)
		g_idle_add(later_refresh, NULL);
	return FALSE;
}

static void new_reminder_after(Reminder *after);

static void on_entry_activate(GtkEntry *e, Item *it)
{
	(void)e;
	if (!it->r)
		return;
	gboolean kept = commit(it);
	Reminder *r = it->r;
	/* Return makes the next one, as on the Mac; on an empty one, it stops. */
	if (kept)
		new_reminder_after(r);
	else
		refresh(NULL);
}

static gboolean finish_ticked(gpointer u)
{
	(void)u;
	w.going = 0;
	if (!busy())
		refresh(NULL);
	return G_SOURCE_REMOVE;
}

static void set_done(Reminder *r, gboolean done)
{
	r->done = done;
	r->done_at = done ? now() : 0;
	rem_reminder_save(r);
	if (!done)
		return;
	/* Done with it, done with its subtasks. */
	g_autoptr(GPtrArray) subs = rem_subtasks(r);
	for (guint i = 0; i < subs->len; i++)
		if (!((Reminder *)subs->pdata[i])->done)
			set_done(subs->pdata[i], TRUE);
}

static gboolean on_ring_press(GtkWidget *wd, GdkEventButton *e, Item *it)
{
	(void)wd;
	if (e->button != 1 || e->type != GDK_BUTTON_PRESS || !it->r)
		return FALSE;
	if (it->r->unsaved && !commit(it)) {
		refresh(NULL);
		return TRUE;
	}
	set_done(it->r, !it->r->done);
	item_update(it);
	update_side();
	/* A ticked one stays a moment, then leaves (unless completed ones are shown). */
	if (w.going)
		g_source_remove(w.going);
	w.going = g_timeout_add(w.show_completed ? 10 : 1200, finish_ticked, NULL);
	return TRUE;
}

/* ---- The info: everything else about a reminder ---- */

typedef struct {
	Item *it;
	GtkWidget *day, *time, *date_button, *calendar, *hour, *minute, *notes, *flag;
	gboolean setting;
} Info;

static void info_save(Info *in)
{
	rem_reminder_save(in->it->r);
	item_update(in->it);
	update_side();
}

static void info_dates(Info *in)
{
	Reminder *r = in->it->r;
	in->setting = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(in->day), r->due != 0);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(in->time), r->due != 0 && r->due_time);
	gtk_widget_set_sensitive(in->date_button, r->due != 0);
	gtk_widget_set_sensitive(in->hour, r->due && r->due_time);
	gtk_widget_set_sensitive(in->minute, r->due && r->due_time);
	gint64 t = r->due ? r->due : today_midnight() + 9 * 3600;
	g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(t);
	g_autofree char *label = g_date_time_format(d, "%a %-e %b %Y");
	gtk_button_set_label(GTK_BUTTON(in->date_button), label);
	gtk_calendar_select_month(GTK_CALENDAR(in->calendar), g_date_time_get_month(d) - 1, g_date_time_get_year(d));
	gtk_calendar_select_day(GTK_CALENDAR(in->calendar), g_date_time_get_day_of_month(d));
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(in->hour), r->due_time ? g_date_time_get_hour(d) : 9);
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(in->minute), r->due_time ? g_date_time_get_minute(d) : 0);
	in->setting = FALSE;
}

/* The reminder's due date and time, from the info's boxes. */
static void info_read_dates(Info *in)
{
	Reminder *r = in->it->r;
	if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(in->day))) {
		r->due = 0;
		r->due_time = FALSE;
		return;
	}
	guint y, m, d;
	gtk_calendar_get_date(GTK_CALENDAR(in->calendar), &y, &m, &d);
	r->due_time = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(in->time));
	int h = r->due_time ? gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(in->hour)) : 0;
	int mi = r->due_time ? gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(in->minute)) : 0;
	r->due = local_time((int)y, (int)m + 1, (int)d, h, mi);
}

static void on_day_toggled(GtkToggleButton *b, Info *in)
{
	if (in->setting)
		return;
	Reminder *r = in->it->r;
	if (gtk_toggle_button_get_active(b) && !r->due) {
		r->due = today_midnight();
		r->due_time = FALSE;
	} else if (!gtk_toggle_button_get_active(b)) {
		r->due = 0;
		r->due_time = FALSE;
	}
	info_dates(in);
	info_save(in);
}

static void on_time_toggled(GtkToggleButton *b, Info *in)
{
	if (in->setting)
		return;
	Reminder *r = in->it->r;
	if (gtk_toggle_button_get_active(b)) {
		/* A time asked for: the next whole hour, today if no day was set. */
		gint64 day = r->due ? r->due : today_midnight();
		g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(day);
		g_autoptr(GDateTime) n = g_date_time_new_now_local();
		int h = g_date_time_get_hour(n) + 1;
		if (h > 23 || day > now())
			h = 9;
		r->due = local_time(g_date_time_get_year(d), g_date_time_get_month(d), g_date_time_get_day_of_month(d), h, 0);
		r->due_time = TRUE;
	} else if (r->due) {
		g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(r->due);
		r->due = local_time(g_date_time_get_year(d), g_date_time_get_month(d), g_date_time_get_day_of_month(d), 0, 0);
		r->due_time = FALSE;
	}
	info_dates(in);
	info_save(in);
}

static void on_date_chosen(GtkCalendar *c, Info *in)
{
	(void)c;
	if (in->setting)
		return;
	info_read_dates(in);
	info_dates(in);
	info_save(in);
}

static void on_spin(GtkSpinButton *s, Info *in)
{
	(void)s;
	if (in->setting)
		return;
	info_read_dates(in);
	info_save(in);
}

static gboolean two_digits(GtkSpinButton *s, gpointer u)
{
	(void)u;
	char buf[8];
	g_snprintf(buf, sizeof buf, "%02d", gtk_spin_button_get_value_as_int(s));
	gtk_entry_set_text(GTK_ENTRY(s), buf);
	return TRUE;
}

static void on_priority(GtkComboBox *c, Info *in)
{
	static const int values[4] = {0, 9, 5, 1};
	int i = gtk_combo_box_get_active(c);
	in->it->r->priority = values[CLAMP(i, 0, 3)];
	info_save(in);
}

static void on_list_chosen(GtkComboBox *c, Info *in)
{
	const char *id = gtk_combo_box_get_active_id(c);
	List *l = rem_list_by_id(id);
	if (l && l != in->it->r->list) {
		rem_reminder_move(in->it->r, l);
		/* A subtask moved alone is a subtask no more. */
		if (in->it->r->parent) {
			g_free(in->it->r->parent);
			in->it->r->parent = NULL;
		}
		info_save(in);
	}
}

static void on_flag_toggled(GtkToggleButton *b, Info *in)
{
	in->it->r->flagged = gtk_toggle_button_get_active(b);
	gtk_widget_queue_draw(gtk_bin_get_child(GTK_BIN(b)));
	info_save(in);
}

static void on_info_closed(GtkPopover *p, Info *in)
{
	Reminder *r = in->it->r;
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(in->notes));
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(b, &s, &e);
	g_autofree char *notes = gtk_text_buffer_get_text(b, &s, &e, FALSE);
	if (g_strcmp0(notes, r->notes)) {
		g_free(r->notes);
		r->notes = g_strdup(notes);
		info_save(in);
	}
	w.popover_open = FALSE;
	g_autofree char *uid = g_strdup(r->uid);
	g_free(in);
	gtk_widget_destroy(GTK_WIDGET(p));
	refresh(uid);
}

static GtkWidget *info_label(const char *s)
{
	GtkWidget *l = gtk_label_new(s);
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	add_class(l, "info-label");
	return l;
}

static void show_info(Item *it)
{
	if (!it || !it->r)
		return;
	if (it->r->unsaved && !commit(it)) {
		refresh(NULL);
		return;
	}
	Reminder *r = it->r;
	Info *in = g_new0(Info, 1);
	in->it = it;
	GtkWidget *pop = gtk_popover_new(it->info);
	gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_RIGHT);
	add_class(pop, "rem-info-pop");
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 7);
	gtk_grid_set_column_spacing(GTK_GRID(g), 10);
	gtk_container_set_border_width(GTK_CONTAINER(g), 14);

	GtkWidget *t = gtk_label_new(*r->title ? r->title : "New Reminder");
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_label_set_line_wrap(GTK_LABEL(t), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(t), 28);
	add_class(t, "info-title");
	gtk_widget_set_hexpand(t, TRUE);
	in->flag = gtk_toggle_button_new();
	GtkWidget *fda = gtk_drawing_area_new();
	gtk_widget_set_size_request(fda, 14, 14);
	g_signal_connect(fda, "draw", G_CALLBACK(draw_flag), GINT_TO_POINTER(2));
	gtk_container_add(GTK_CONTAINER(in->flag), fda);
	gtk_widget_set_tooltip_text(in->flag, "Flag");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(in->flag), r->flagged);
	gtk_widget_set_valign(in->flag, GTK_ALIGN_START);
	gtk_widget_set_halign(in->flag, GTK_ALIGN_END);
	g_signal_connect(in->flag, "toggled", G_CALLBACK(on_flag_toggled), in);
	gtk_grid_attach(GTK_GRID(g), t, 0, 0, 2, 1);
	gtk_grid_attach(GTK_GRID(g), in->flag, 2, 0, 1, 1);

	in->notes = gtk_text_view_new();
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(in->notes), GTK_WRAP_WORD_CHAR);
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(in->notes)), r->notes ? r->notes : "", -1);
	GtkWidget *nsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(nsw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(nsw), GTK_SHADOW_IN);
	gtk_widget_set_size_request(nsw, 260, 54);
	gtk_container_add(GTK_CONTAINER(nsw), in->notes);
	gtk_widget_set_tooltip_text(nsw, "Notes");
	gtk_grid_attach(GTK_GRID(g), nsw, 0, 1, 3, 1);
	gtk_grid_attach(GTK_GRID(g), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), 0, 2, 3, 1);

	gtk_grid_attach(GTK_GRID(g), info_label("remind me"), 0, 3, 1, 1);
	in->day = gtk_check_button_new_with_label("On a Day");
	in->date_button = gtk_menu_button_new();
	in->calendar = gtk_calendar_new();
	GtkWidget *cpop = gtk_popover_new(in->date_button);
	gtk_container_set_border_width(GTK_CONTAINER(cpop), 6);
	gtk_container_add(GTK_CONTAINER(cpop), in->calendar);
	gtk_widget_show(in->calendar);
	gtk_menu_button_set_popover(GTK_MENU_BUTTON(in->date_button), cpop);
	GtkWidget *dayrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_box_pack_start(GTK_BOX(dayrow), in->day, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(dayrow), in->date_button, FALSE, FALSE, 0);
	gtk_grid_attach(GTK_GRID(g), dayrow, 1, 3, 2, 1);

	in->time = gtk_check_button_new_with_label("At a Time");
	in->hour = gtk_spin_button_new_with_range(0, 23, 1);
	in->minute = gtk_spin_button_new_with_range(0, 59, 5);
	for (GtkWidget **s = (GtkWidget *[]){in->hour, in->minute, NULL}; *s; s++) {
		gtk_spin_button_set_wrap(GTK_SPIN_BUTTON(*s), TRUE);
		gtk_entry_set_width_chars(GTK_ENTRY(*s), 2);
		g_signal_connect(*s, "output", G_CALLBACK(two_digits), NULL);
	}
	GtkWidget *timerow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	gtk_box_pack_start(GTK_BOX(timerow), in->time, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(timerow), in->minute, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(timerow), gtk_label_new(":"), FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(timerow), in->hour, FALSE, FALSE, 0);
	gtk_grid_attach(GTK_GRID(g), timerow, 1, 4, 2, 1);
	gtk_grid_attach(GTK_GRID(g), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), 0, 5, 3, 1);

	gtk_grid_attach(GTK_GRID(g), info_label("priority"), 0, 6, 1, 1);
	GtkWidget *pri = gtk_combo_box_text_new();
	for (const char **p = (const char *[]){"None", "Low", "Medium", "High", NULL}; *p; p++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(pri), *p);
	gtk_combo_box_set_active(GTK_COMBO_BOX(pri), !r->priority ? 0 : r->priority >= 6 ? 1 : r->priority == 5 ? 2 : 3);
	g_signal_connect(pri, "changed", G_CALLBACK(on_priority), in);
	gtk_widget_set_halign(pri, GTK_ALIGN_START);
	gtk_grid_attach(GTK_GRID(g), pri, 1, 6, 2, 1);

	gtk_grid_attach(GTK_GRID(g), info_label("list"), 0, 7, 1, 1);
	GtkWidget *lc = gtk_combo_box_text_new();
	GPtrArray *ls = rem_lists();
	for (guint i = 0; i < ls->len; i++)
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(lc), ((List *)ls->pdata[i])->id, ((List *)ls->pdata[i])->name);
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(lc), r->list->id);
	g_signal_connect(lc, "changed", G_CALLBACK(on_list_chosen), in);
	gtk_widget_set_halign(lc, GTK_ALIGN_START);
	gtk_grid_attach(GTK_GRID(g), lc, 1, 7, 2, 1);

	info_dates(in);
	g_signal_connect(in->day, "toggled", G_CALLBACK(on_day_toggled), in);
	g_signal_connect(in->time, "toggled", G_CALLBACK(on_time_toggled), in);
	g_signal_connect(in->calendar, "day-selected", G_CALLBACK(on_date_chosen), in);
	g_signal_connect(in->hour, "value-changed", G_CALLBACK(on_spin), in);
	g_signal_connect(in->minute, "value-changed", G_CALLBACK(on_spin), in);
	g_signal_connect(pop, "closed", G_CALLBACK(on_info_closed), in);
	gtk_container_add(GTK_CONTAINER(pop), g);
	gtk_widget_show_all(g);
	w.popover_open = TRUE;
	gtk_popover_popup(GTK_POPOVER(pop));
}

static void on_info_clicked(GtkButton *b, Item *it)
{
	(void)b;
	gtk_list_box_select_row(GTK_LIST_BOX(w.items), GTK_LIST_BOX_ROW(it->row));
	show_info(it);
}

/* ---- Commands on the chosen reminder ---- */

static Item *selected_item(void)
{
	GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(w.items));
	Item *it = row ? g_object_get_data(G_OBJECT(row), "item") : NULL;
	return it && it->r ? it : NULL;
}

static void cmd_info(void) { show_info(selected_item()); }

static void cmd_flag(void)
{
	Item *it = selected_item();
	if (!it || (it->r->unsaved && !commit(it)))
		return;
	it->r->flagged = !it->r->flagged;
	rem_reminder_save(it->r);
	item_update(it);
	update_side();
}

static void cmd_complete(void)
{
	Item *it = selected_item();
	if (!it)
		return;
	GdkEventButton e = {.type = GDK_BUTTON_PRESS, .button = 1};
	on_ring_press(it->ring, &e, it);
}

static void cmd_delete(void)
{
	Item *it = selected_item();
	if (!it)
		return;
	g_autoptr(GPtrArray) subs = rem_subtasks(it->r);
	if (subs->len) {
		g_autofree char *what = g_strdup_printf("Delete “%s” and its %u subtask%s?", it->r->title, subs->len,
							subs->len == 1 ? "" : "s");
		if (!ask_yes(what, NULL, "_Delete"))
			return;
	}
	/* The one after it is chosen next. */
	int i = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(it->row));
	GtkListBoxRow *next = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.items), i + 1);
	if (!next && i > 0)
		next = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.items), i - 1);
	Item *ni = next ? g_object_get_data(G_OBJECT(next), "item") : NULL;
	g_autofree char *select = ni && ni->r ? g_strdup(ni->r->uid) : NULL;
	w.filling = TRUE;
	rem_reminder_delete(it->r);
	it->r = NULL;
	w.filling = FALSE;
	refresh(select);
}

/* Make the chosen reminder a subtask of the one above it (one level, as the Mac). */
static void cmd_indent(void)
{
	Item *it = selected_item();
	if (!it || (it->r->unsaved && !commit(it)))
		return;
	int i = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(it->row));
	Reminder *above = NULL;
	for (int k = i - 1; k >= 0 && !above; k--) {
		Item *o = g_object_get_data(G_OBJECT(gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.items), k)), "item");
		if (o && o->r && !o->r->parent && o->r->list == it->r->list)
			above = o->r;
	}
	g_autoptr(GPtrArray) subs = rem_subtasks(it->r);
	if (!above || it->r->parent || subs->len)
		return;
	it->r->parent = g_strdup(above->uid);
	rem_reminder_save(it->r);
	refresh(it->r->uid);
}

static void cmd_outdent(void)
{
	Item *it = selected_item();
	if (!it || !it->r->parent)
		return;
	g_free(it->r->parent);
	it->r->parent = NULL;
	rem_reminder_save(it->r);
	refresh(it->r->uid);
}

/* A new reminder: in the list shown (Reminders, in a smart list), due today in Today,
 * flagged in Flagged, a subtask after a subtask. */
static void new_reminder_after(Reminder *after)
{
	List *l = w.view == V_LIST && w.list ? w.list : after ? after->list : rem_default_list();
	Reminder *r = rem_reminder_new(l, "");
	if (w.view == V_TODAY || w.view == V_SCHEDULED)
		r->due = today_midnight();
	if (w.view == V_FLAGGED)
		r->flagged = TRUE;
	if (after && after->parent && after->list == l)
		r->parent = g_strdup(after->parent);
	fill_items(r->uid, TRUE);
}

static void cmd_new_reminder(void)
{
	if (w.view == V_SEARCH) {
		gtk_entry_set_text(GTK_ENTRY(w.search), "");
	}
	Item *it = selected_item();
	if (it && it->r->unsaved)
		return;
	new_reminder_after(NULL);
}

/* ---- Lists ---- */

typedef struct {
	GtkWidget *entry;
	char *colour;
} ListDialog;

static void on_swatch(GtkToggleButton *b, ListDialog *d)
{
	if (gtk_toggle_button_get_active(b)) {
		g_free(d->colour);
		d->colour = g_strdup(g_object_get_data(G_OBJECT(b), "colour"));
	}
}

/* A list's name and colour, asked for; FALSE if cancelled. */
static gboolean ask_list(const char *title, const char *ok, char **name, char **colour)
{
	GtkWidget *dlg = gtk_dialog_new_with_buttons(title, w.win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						     "_Cancel", GTK_RESPONSE_CANCEL, ok, GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
	ListDialog d = {gtk_entry_new(), g_strdup(*colour)};
	gtk_entry_set_text(GTK_ENTRY(d.entry), *name);
	gtk_entry_set_activates_default(GTK_ENTRY(d.entry), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(d.entry), 26);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_container_set_border_width(GTK_CONTAINER(box), 14);
	GtkWidget *l = gtk_label_new("Name:");
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), d.entry, FALSE, FALSE, 0);
	l = gtk_label_new("Colour:");
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
	GtkWidget *sw = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GSList *group = NULL;
	for (int i = 0; i < N_COLOURS; i++) {
		GtkWidget *b = gtk_radio_button_new(group);
		group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(b));
		gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(b), FALSE);
		gtk_container_add(GTK_CONTAINER(b), badge(4, rem_colours[i], 20));
		gtk_widget_set_tooltip_text(b, rem_colour_names[i]);
		g_object_set_data(G_OBJECT(b), "colour", (gpointer)rem_colours[i]);
		add_class(b, "swatch");
		if (!g_ascii_strcasecmp(rem_colours[i], *colour))
			gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), TRUE);
		g_signal_connect(b, "toggled", G_CALLBACK(on_swatch), &d);
		gtk_box_pack_start(GTK_BOX(sw), b, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(box), sw, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), box);
	gtk_widget_show_all(box);
	gboolean ok_ = FALSE;
	if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
		char *n = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(d.entry))));
		if (*n) {
			g_free(*name);
			g_free(*colour);
			*name = n;
			*colour = g_strdup(d.colour);
			ok_ = TRUE;
		} else {
			g_free(n);
		}
	}
	g_free(d.colour);
	gtk_widget_destroy(dlg);
	return ok_;
}

static void show_view(View v, List *l);

static void cmd_new_list(void)
{
	char *name = g_strdup("New List"), *colour = g_strdup(rem_colours[(rem_lists()->len + 4) % N_COLOURS]);
	if (ask_list("New List", "_Make", &name, &colour)) {
		List *l = rem_list_new(name, colour);
		show_view(V_LIST, l);
	}
	g_free(name);
	g_free(colour);
}

static void edit_list(List *l)
{
	char *name = g_strdup(l->name), *colour = g_strdup(l->colour);
	if (ask_list("Rename List", "_Save", &name, &colour)) {
		rem_list_rename(l, name);
		rem_list_set_colour(l, colour);
		refresh(NULL);
	}
	g_free(name);
	g_free(colour);
}

static void delete_list(List *l)
{
	int n = 0;
	GPtrArray *all = rem_reminders();
	for (guint i = 0; i < all->len; i++)
		n += ((Reminder *)all->pdata[i])->list == l;
	g_autofree char *what = g_strdup_printf("Delete the list “%s”?", l->name);
	g_autofree char *why = n ? g_strdup_printf("Its %d reminder%s will be deleted too.", n, n == 1 ? "" : "s") : NULL;
	if (!ask_yes(what, why, "_Delete"))
		return;
	rem_list_delete(l);
	if (!rem_lists()->len)
		rem_default_list();
	show_view(V_TODAY, NULL);
}

/* ---- Filling the window ---- */

static void tile_select(void)
{
	for (int i = 0; i < 4; i++) {
		GtkStyleContext *sc = gtk_widget_get_style_context(w.tile[i]);
		if (w.view == (View)i)
			gtk_style_context_add_class(sc, "selected");
		else
			gtk_style_context_remove_class(sc, "selected");
		GtkWidget *b = g_object_get_data(G_OBJECT(w.tile[i]), "badge");
		g_object_set_data(G_OBJECT(b), "inverse", w.view == (View)i ? GINT_TO_POINTER(1) : NULL);
		gtk_widget_queue_draw(b);
	}
}

static void update_counts(void)
{
	for (int i = 0; i < 4; i++) {
		char n[16];
		g_snprintf(n, sizeof n, "%d", count_of(i, NULL));
		gtk_label_set_text(GTK_LABEL(w.tile_count[i]), n);
	}
}

static void fill_lists(void)
{
	w.filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w.lists));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	GPtrArray *ls = rem_lists();
	for (guint i = 0; i < ls->len; i++) {
		List *l = ls->pdata[i];
		GtkWidget *row = gtk_list_box_row_new();
		g_object_set_data(G_OBJECT(row), "list", l);
		GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
		gtk_box_pack_start(GTK_BOX(h), badge(4, l->colour, 22), FALSE, FALSE, 0);
		GtkWidget *name = gtk_label_new(l->name);
		gtk_label_set_xalign(GTK_LABEL(name), 0);
		gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
		gtk_box_pack_start(GTK_BOX(h), name, TRUE, TRUE, 0);
		char n[16];
		g_snprintf(n, sizeof n, "%d", count_of(V_LIST, l));
		GtkWidget *c = gtk_label_new(n);
		add_class(c, "list-count");
		gtk_box_pack_end(GTK_BOX(h), c, FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(row), h);
		gtk_widget_show_all(row);
		gtk_list_box_insert(GTK_LIST_BOX(w.lists), row, -1);
		if (w.view == V_LIST && w.list == l)
			gtk_list_box_select_row(GTK_LIST_BOX(w.lists), GTK_LIST_BOX_ROW(row));
	}
	if (w.view != V_LIST)
		gtk_list_box_unselect_all(GTK_LIST_BOX(w.lists));
	w.filling = FALSE;
}

static Item *item_new(Reminder *r, int depth, gboolean show_list)
{
	Item *it = g_new0(Item, 1);
	it->r = r;
	it->show_list = show_list;
	it->row = gtk_list_box_row_new();
	g_object_set_data_full(G_OBJECT(it->row), "item", it, g_free);
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_widget_set_margin_start(h, 18 + depth * 30);
	GtkWidget *eb = gtk_event_box_new();
	it->ring = gtk_drawing_area_new();
	gtk_widget_set_size_request(it->ring, 24, 24);
	g_signal_connect(it->ring, "draw", G_CALLBACK(draw_ring), it);
	gtk_container_add(GTK_CONTAINER(eb), it->ring);
	gtk_widget_set_valign(eb, GTK_ALIGN_START);
	gtk_widget_set_margin_top(eb, 4);
	g_signal_connect(eb, "button-press-event", G_CALLBACK(on_ring_press), it);
	gtk_box_pack_start(GTK_BOX(h), eb, FALSE, FALSE, 0);

	GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	add_class(line, "rem-line");
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
	it->entry = gtk_entry_new();
	add_class(it->entry, "rem-entry");
	gtk_entry_set_has_frame(GTK_ENTRY(it->entry), FALSE);
	gtk_entry_set_text(GTK_ENTRY(it->entry), r->title ? r->title : "");
	g_signal_connect(it->entry, "activate", G_CALLBACK(on_entry_activate), it);
	g_signal_connect(it->entry, "focus-in-event", G_CALLBACK(on_entry_focus_in), it);
	g_signal_connect(it->entry, "focus-out-event", G_CALLBACK(on_entry_focus_out), it);
	it->sub = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(it->sub), 0);
	gtk_label_set_ellipsize(GTK_LABEL(it->sub), PANGO_ELLIPSIZE_END);
	gtk_label_set_lines(GTK_LABEL(it->sub), 2);
	add_class(it->sub, "rem-sub");
	gtk_widget_set_no_show_all(it->sub, TRUE);
	gtk_box_pack_start(GTK_BOX(v), it->entry, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), it->sub, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(line), v, TRUE, TRUE, 0);
	it->flag = gtk_drawing_area_new();
	gtk_widget_set_size_request(it->flag, 13, 13);
	gtk_widget_set_valign(it->flag, GTK_ALIGN_START);
	gtk_widget_set_margin_top(it->flag, 5);
	g_signal_connect(it->flag, "draw", G_CALLBACK(draw_flag), NULL);
	gtk_widget_set_no_show_all(it->flag, TRUE);
	gtk_box_pack_start(GTK_BOX(line), it->flag, FALSE, FALSE, 0);
	it->info = gtk_button_new();
	GtkWidget *ida = gtk_drawing_area_new();
	gtk_widget_set_size_request(ida, 16, 16);
	g_signal_connect(ida, "draw", G_CALLBACK(draw_i), NULL);
	gtk_container_add(GTK_CONTAINER(it->info), ida);
	gtk_button_set_relief(GTK_BUTTON(it->info), GTK_RELIEF_NONE);
	gtk_widget_set_tooltip_text(it->info, "Show Info");
	gtk_widget_set_focus_on_click(it->info, FALSE);
	gtk_widget_set_valign(it->info, GTK_ALIGN_START);
	add_class(it->info, "rem-info");
	g_signal_connect(it->info, "clicked", G_CALLBACK(on_info_clicked), it);
	gtk_box_pack_end(GTK_BOX(line), it->info, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(h), line, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(it->row), h);
	gtk_widget_show_all(it->row);
	item_update(it);
	return it;
}

static void items_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)u;
	const char *g = g_object_get_data(G_OBJECT(row), "group");
	const char *pg = before ? g_object_get_data(G_OBJECT(before), "group") : NULL;
	if (!g || !g_strcmp0(g, pg)) {
		if (gtk_list_box_row_get_header(row))
			gtk_list_box_row_set_header(row, NULL);
		return;
	}
	const char *colour = g_object_get_data(G_OBJECT(row), "group-colour");
	g_autofree char *esc = g_markup_escape_text(g, -1);
	g_autofree char *m = colour ? g_strdup_printf("<span foreground=\"%s\">%s</span>", colour, esc) : g_strdup(esc);
	GtkWidget *l = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(l), m);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	add_class(l, "group-heading");
	gtk_list_box_row_set_header(row, l);
}

static void add_row(Reminder *r, int depth, gboolean show_list, const char *group, const char *group_colour,
		    const char *select, GtkWidget **pick)
{
	Item *it = item_new(r, depth, show_list);
	if (group)
		g_object_set_data_full(G_OBJECT(it->row), "group", g_strdup(group), g_free);
	if (group_colour)
		g_object_set_data_full(G_OBJECT(it->row), "group-colour", g_strdup(group_colour), g_free);
	gtk_list_box_insert(GTK_LIST_BOX(w.items), it->row, -1);
	if (select && !g_strcmp0(select, r->uid))
		*pick = it->row;
}

/* A list's reminders in order, each followed by its subtasks. */
static void add_list_rows(List *l, gboolean completed, const char *group, const char *select, GtkWidget **pick,
			  int *n)
{
	GPtrArray *all = rem_reminders();
	for (guint i = 0; i < all->len; i++) {
		Reminder *r = all->pdata[i];
		if (r->list != l || (r->done && !completed))
			continue;
		Reminder *p = r->parent ? rem_find(r->parent) : NULL;
		if (p && p->list == l && (!p->done || completed))
			continue;       /* it comes under its parent */
		add_row(r, 0, FALSE, group, group ? l->colour : NULL, select, pick);
		(*n)++;
		g_autoptr(GPtrArray) subs = rem_subtasks(r);
		for (guint k = 0; k < subs->len; k++) {
			Reminder *s = subs->pdata[k];
			if (s->list != l || (s->done && !completed))
				continue;
			add_row(s, 1, FALSE, group, group ? l->colour : NULL, select, pick);
			(*n)++;
		}
	}
}

static void fill_items(const char *select, gboolean focus_it)
{
	w.filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w.items));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);

	/* The heading: the list's name in its colour, and how many are left. */
	const char *colour = view_colour();
	g_autofree char *name = NULL;
	if (w.view == V_LIST && w.list)
		name = g_strdup(w.list->name);
	else if (w.view == V_SEARCH)
		name = g_strdup_printf("Results for “%s”", gtk_entry_get_text(GTK_ENTRY(w.search)));
	else
		name = g_strdup(smart_names[w.view]);
	g_autofree char *esc = g_markup_escape_text(name, -1);
	g_autofree char *m = g_strdup_printf("<span foreground=\"%s\">%s</span>", colour, esc);
	gtk_label_set_markup(GTK_LABEL(w.title), m);

	GtkWidget *pick = NULL;
	int n = 0;
	gboolean completed = w.show_completed;
	GPtrArray *all = rem_reminders();
	if (w.view == V_LIST && w.list) {
		add_list_rows(w.list, completed, NULL, select, &pick, &n);
	} else if (w.view == V_ALL || w.view == V_SEARCH) {
		GPtrArray *ls = rem_lists();
		for (guint i = 0; i < ls->len; i++) {
			List *l = ls->pdata[i];
			if (w.view == V_ALL) {
				add_list_rows(l, completed, l->name, select, &pick, &n);
				continue;
			}
			for (guint k = 0; k < all->len; k++) {
				Reminder *r = all->pdata[k];
				if (r->list == l && in_view(r, V_SEARCH, NULL, TRUE)) {
					add_row(r, 0, FALSE, l->name, l->colour, select, &pick);
					n++;
				}
			}
		}
	} else {
		g_autoptr(GPtrArray) shown = g_ptr_array_new();
		for (guint i = 0; i < all->len; i++)
			if (in_view(all->pdata[i], w.view, NULL, completed))
				g_ptr_array_add(shown, all->pdata[i]);
		if (w.view != V_FLAGGED)
			g_ptr_array_sort(shown, by_due);
		for (guint i = 0; i < shown->len; i++) {
			Reminder *r = shown->pdata[i];
			g_autofree char *group = NULL;
			if (w.view == V_SCHEDULED) {
				/* By day: "Today", "Tomorrow", then the date. */
				gboolean t = r->due_time;
				r->due_time = FALSE;
				group = reminder_due_text(r);
				r->due_time = t;
				if (r->due < today_midnight()) {
					g_free(group);
					group = g_strdup("Overdue");
				}
			}
			add_row(r, 0, TRUE, group, NULL, select, &pick);
			n++;
		}
	}
	char count[16];
	g_snprintf(count, sizeof count, "%d", w.view == V_SEARCH ? n : w.view == V_LIST ? count_of(V_LIST, w.list) : count_of(w.view, NULL));
	g_autofree char *cm = g_strdup_printf("<span foreground=\"%s\">%s</span>", colour, count);
	gtk_label_set_markup(GTK_LABEL(w.count), cm);
	gtk_label_set_text(GTK_LABEL(w.empty), w.view == V_SEARCH ? "No Results" : count_of(V_ALL, NULL) ? "All Done" : "No Reminders");
	gtk_stack_set_visible_child_name(GTK_STACK(w.stack), n ? "items" : "empty");
	if (pick) {
		gtk_list_box_select_row(GTK_LIST_BOX(w.items), GTK_LIST_BOX_ROW(pick));
		Item *it = g_object_get_data(G_OBJECT(pick), "item");
		if (focus_it) {
			gtk_widget_grab_focus(it->entry);
			gtk_editable_set_position(GTK_EDITABLE(it->entry), -1);
		}
	}
	w.filling = FALSE;
}

static void refresh(const char *select)
{
	Item *it = select ? NULL : selected_item();
	g_autofree char *keep = select ? g_strdup(select) : it ? g_strdup(it->r->uid) : NULL;
	/* A title that had the keyboard has it again after. */
	Item *fi = focused_item();
	gboolean refocus = fi && keep && !g_strcmp0(fi->r->uid, keep);
	if (w.reload_wanted) {
		w.reload_wanted = FALSE;
		/* Rows are rebuilt below, so nothing holds a reminder that may go. */
		w.filling = TRUE;
		GList *kids = gtk_container_get_children(GTK_CONTAINER(w.items));
		for (GList *k = kids; k; k = k->next)
			gtk_widget_destroy(k->data);
		g_list_free(kids);
		w.filling = FALSE;
		rem_reload();
		if (w.list && !g_ptr_array_find(rem_lists(), w.list, NULL)) {
			w.view = V_TODAY;
			w.list = NULL;
		}
	}
	tile_select();
	update_counts();
	fill_lists();
	fill_items(keep, refocus);
}

static void show_view(View v, List *l)
{
	if (busy() && !w.popover_open)
		gtk_widget_grab_focus(GTK_WIDGET(w.lists));     /* the title typed is kept first */
	w.view = v;
	w.list = l;
	if (v != V_SEARCH && *gtk_entry_get_text(GTK_ENTRY(w.search))) {
		w.filling = TRUE;
		gtk_entry_set_text(GTK_ENTRY(w.search), "");
		w.filling = FALSE;
	}
	refresh(NULL);
}

static void on_files_changed(gpointer u)
{
	(void)u;
	w.reload_wanted = TRUE;
	if (!busy())
		refresh(NULL);
}

/* ---- Sidebar events ---- */

static void on_tile(GtkButton *b, gpointer u)
{
	(void)b;
	show_view(GPOINTER_TO_INT(u), NULL);
}

static void on_list_row(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb; (void)u;
	if (w.filling || !row)
		return;
	List *l = g_object_get_data(G_OBJECT(row), "list");
	if (l && !(w.view == V_LIST && w.list == l))
		show_view(V_LIST, l);
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)u;
	if (w.filling)
		return;
	if (*gtk_entry_get_text(GTK_ENTRY(e))) {
		w.view = V_SEARCH;
		w.list = NULL;
		refresh(NULL);
	} else if (w.view == V_SEARCH) {
		show_view(V_TODAY, NULL);
	}
}

static void on_edit_list_item(GtkMenuItem *i, List *l) { (void)i; edit_list(l); }
static void on_delete_list_item(GtkMenuItem *i, List *l) { (void)i; delete_list(l); }

static void popup(GtkWidget *m, GdkEvent *e)
{
	gtk_widget_show_all(m);
	g_signal_connect(m, "deactivate", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(m), e);
}

static GtkWidget *mitem(GtkWidget *menu, const char *label, GCallback cb, gpointer data)
{
	GtkWidget *i = gtk_menu_item_new_with_mnemonic(label);
	if (cb)
		g_signal_connect(i, "activate", cb, data);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	return i;
}

static void line(GtkWidget *menu) { gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new()); }

static gboolean on_lists_press(GtkWidget *lb, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 3)
		return FALSE;
	GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(lb), (int)e->y);
	List *l = row ? g_object_get_data(G_OBJECT(row), "list") : NULL;
	GtkWidget *m = gtk_menu_new();
	mitem(m, "New List…", G_CALLBACK(cmd_new_list), NULL);
	if (l) {
		line(m);
		mitem(m, "Rename List…", G_CALLBACK(on_edit_list_item), l);
		mitem(m, "Delete List…", G_CALLBACK(on_delete_list_item), l);
	}
	popup(m, (GdkEvent *)e);
	return TRUE;
}

static gboolean on_items_press(GtkWidget *lb, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 3)
		return FALSE;
	GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(lb), (int)e->y);
	Item *it = row ? g_object_get_data(G_OBJECT(row), "item") : NULL;
	if (!it || !it->r)
		return FALSE;
	gtk_list_box_select_row(GTK_LIST_BOX(lb), row);
	GtkWidget *m = gtk_menu_new();
	mitem(m, "Show Info", G_CALLBACK(cmd_info), NULL);
	mitem(m, it->r->flagged ? "Unflag" : "Flag", G_CALLBACK(cmd_flag), NULL);
	mitem(m, it->r->done ? "Mark as Not Completed" : "Mark as Completed", G_CALLBACK(cmd_complete), NULL);
	line(m);
	gtk_widget_set_sensitive(mitem(m, "Indent (Make a Subtask)", G_CALLBACK(cmd_indent), NULL), !it->r->parent);
	gtk_widget_set_sensitive(mitem(m, "Outdent", G_CALLBACK(cmd_outdent), NULL), it->r->parent != NULL);
	line(m);
	mitem(m, "Delete", G_CALLBACK(cmd_delete), NULL);
	popup(m, (GdkEvent *)e);
	return TRUE;
}

/* A click on the empty space below the reminders starts a new one, as on the Mac. */
static gboolean on_blank_press(GtkWidget *wd, GdkEventButton *e, gpointer u)
{
	(void)wd; (void)u;
	if (e->type == GDK_BUTTON_PRESS && e->button == 1 && w.view != V_SEARCH) {
		cmd_new_reminder();
		return TRUE;
	}
	return FALSE;
}

/* ---- Menus and keys ---- */

static void cmd_find(void) { gtk_widget_grab_focus(w.search); }
static void cmd_close(void) { gtk_window_close(w.win); }

/* View > Show Completed: the reminders done, as well, in every list */
static void set_completed(gboolean on)
{
	w.show_completed = on;
	GAction *a = g_action_map_lookup_action(G_ACTION_MAP(w.app), "show-completed");
	if (a)
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(on));
	refresh(NULL);
}

static void view_today(void) { show_view(V_TODAY, NULL); }
static void view_scheduled(void) { show_view(V_SCHEDULED, NULL); }
static void view_all(void) { show_view(V_ALL, NULL); }
static void view_flagged(void) { show_view(V_FLAGGED, NULL); }

/* ---- The menu bar's menus (g4menu.h): each item an action of Reminders' ---- */

#define ACTION(name, cmd) \
	static void act_##name(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; cmd(); }
ACTION(new_reminder, cmd_new_reminder)
ACTION(new_list, cmd_new_list)
ACTION(close, cmd_close)
ACTION(info, cmd_info)
ACTION(flag, cmd_flag)
ACTION(complete, cmd_complete)
ACTION(indent, cmd_indent)
ACTION(outdent, cmd_outdent)
ACTION(delete, cmd_delete)
ACTION(find, cmd_find)
ACTION(today, view_today)
ACTION(scheduled, view_scheduled)
ACTION(all, view_all)
ACTION(flagged, view_flagged)

static void act_completed(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	set_completed(g_variant_get_boolean(v));
}

static const GActionEntry actions[] = {
	{"new-reminder", act_new_reminder, NULL, NULL, NULL, {0}}, {"new-list", act_new_list, NULL, NULL, NULL, {0}},
	{"close", act_close, NULL, NULL, NULL, {0}}, {"quit", act_close, NULL, NULL, NULL, {0}},
	{"show-info", act_info, NULL, NULL, NULL, {0}}, {"flag", act_flag, NULL, NULL, NULL, {0}},
	{"mark-completed", act_complete, NULL, NULL, NULL, {0}},
	{"indent", act_indent, NULL, NULL, NULL, {0}}, {"outdent", act_outdent, NULL, NULL, NULL, {0}},
	{"delete", act_delete, NULL, NULL, NULL, {0}}, {"find", act_find, NULL, NULL, NULL, {0}},
	{"today", act_today, NULL, NULL, NULL, {0}}, {"scheduled", act_scheduled, NULL, NULL, NULL, {0}},
	{"all", act_all, NULL, NULL, NULL, {0}}, {"flagged", act_flagged, NULL, NULL, NULL, {0}},
	{"show-completed", NULL, NULL, "false", act_completed, {0}},
};

static const G4Menu menu[] = {
	{"Reminders", NULL, NULL},
	{"Hide Reminders", "app.hide", "<Primary>h"}, {"-", NULL, NULL},
	{"Quit Reminders", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Reminder", "app.new-reminder", "<Primary>n"}, {"New List…", "app.new-list", "<Primary><Shift>n"},
	{"-", NULL, NULL}, {"Close", "app.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL},
	{"Show Info", "app.show-info", "<Primary>i"}, {"Flag", "app.flag", "<Primary><Shift>f"},
	{"Mark as Completed", "app.mark-completed", "<Primary><Shift>c"}, {"-", NULL, NULL},
	{"Indent Reminder", "app.indent", "<Primary>bracketright"},
	{"Outdent Reminder", "app.outdent", "<Primary>bracketleft"}, {"-", NULL, NULL},
	{"Delete", "app.delete", "<Primary>BackSpace"}, {"-", NULL, NULL}, {"Find", "app.find", "<Primary>f"},
	{"View", NULL, NULL},
	{"Today", "app.today", "<Primary>1"}, {"Scheduled", "app.scheduled", "<Primary>2"},
	{"All", "app.all", "<Primary>3"}, {"Flagged", "app.flagged", "<Primary>4"}, {"-", NULL, NULL},
	{"Show Completed", "app.show-completed", NULL},
};

static void menus_install(void)
{
	g_action_map_add_action_entries(G_ACTION_MAP(w.app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(w.app, menu, G_N_ELEMENTS(menu));
	g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(w.app), "show-completed")),
				  g_variant_new_boolean(w.show_completed));
}

static guint plain_key(GdkEventKey *e)
{
	guint kv = 0;
	GdkKeymap *km = gdk_keymap_get_for_display(gdk_window_get_display(e->window));
	if (!gdk_keymap_translate_keyboard_state(km, e->hardware_keycode, 0, e->group, &kv, NULL, NULL, NULL))
		kv = e->keyval;
	return gdk_keyval_to_lower(kv);
}

static gboolean on_key(GtkWidget *wd, GdkEventKey *e, gpointer u)
{
	(void)wd; (void)u;
	GdkModifierType m = e->state;
	gboolean cmd = (m & (GDK_SUPER_MASK | GDK_MOD4_MASK)) != 0, ctrl = (m & GDK_CONTROL_MASK) != 0;
	gboolean shift = (m & GDK_SHIFT_MASK) != 0;
	GtkWidget *f = gtk_window_get_focus(w.win);
	gboolean in_entry = f && GTK_IS_ENTRY(f);
	if (!(cmd || ctrl) || (m & GDK_MOD1_MASK)) {
		if ((e->keyval == GDK_KEY_Delete || e->keyval == GDK_KEY_BackSpace) && !in_entry && selected_item()) {
			cmd_delete();
			return TRUE;
		}
		if (e->keyval == GDK_KEY_Escape && f == w.search && *gtk_entry_get_text(GTK_ENTRY(w.search))) {
			gtk_entry_set_text(GTK_ENTRY(w.search), "");
			return TRUE;
		}
		return FALSE;
	}
	switch (plain_key(e)) {
	case GDK_KEY_n: shift ? cmd_new_list() : cmd_new_reminder(); break;
	case GDK_KEY_f: shift ? cmd_flag() : cmd_find(); break;
	case GDK_KEY_c: if (!shift) return FALSE; cmd_complete(); break;
	case GDK_KEY_i: cmd_info(); break;
	case GDK_KEY_bracketright: cmd_indent(); break;
	case GDK_KEY_bracketleft: cmd_outdent(); break;
	case GDK_KEY_BackSpace: cmd_delete(); break;
	case GDK_KEY_w: case GDK_KEY_q: cmd_close(); break;
	case GDK_KEY_1: view_today(); break;
	case GDK_KEY_2: view_scheduled(); break;
	case GDK_KEY_3: view_all(); break;
	case GDK_KEY_4: view_flagged(); break;
	default: return FALSE;
	}
	return TRUE;
}

/* ---- Settings: ~/.config/g4linux/reminders.ini ---- */

static int set_w = 780, set_h = 560;
static char *set_list;
static int set_view = V_TODAY;

static char *settings_path(void) { return g_build_filename(g_get_user_config_dir(), "g4linux", "reminders.ini", NULL); }

static void settings_load(void)
{
	g_autofree char *path = settings_path();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL))
		return;
	int v;
	GError *e = NULL;
	if ((v = g_key_file_get_integer(k, "Reminders", "width", &e)) >= 400 && !e)
		set_w = v;
	g_clear_error(&e);
	if ((v = g_key_file_get_integer(k, "Reminders", "height", &e)) >= 300 && !e)
		set_h = v;
	g_clear_error(&e);
	v = g_key_file_get_integer(k, "Reminders", "view", &e);
	if (!e && v >= V_TODAY && v <= V_LIST)
		set_view = v;
	g_clear_error(&e);
	set_list = g_key_file_get_string(k, "Reminders", "list", NULL);
	w.show_completed = g_key_file_get_boolean(k, "Reminders", "show-completed", NULL);
}

static void settings_save(void)
{
	g_autofree char *path = settings_path();
	g_autofree char *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) k = g_key_file_new();
	int ww, hh;
	gtk_window_get_size(w.win, &ww, &hh);
	g_key_file_set_integer(k, "Reminders", "width", ww);
	g_key_file_set_integer(k, "Reminders", "height", hh);
	g_key_file_set_integer(k, "Reminders", "view", w.view == V_SEARCH ? V_TODAY : w.view);
	if (w.list)
		g_key_file_set_string(k, "Reminders", "list", w.list->id);
	g_key_file_set_boolean(k, "Reminders", "show-completed", w.show_completed);
	g_key_file_save_to_file(k, path, NULL);
}

static gboolean on_delete_event(GtkWidget *wd, GdkEvent *e, gpointer u)
{
	(void)wd; (void)e; (void)u;
	/* A title being typed is kept. */
	Item *it = selected_item();
	if (it && it->r && gtk_widget_has_focus(it->entry))
		commit(it);
	settings_save();
	return FALSE;
}

/* ---- Building it ---- */

/* Reminders' own looks; the sidebar, its headings and its foot are the theme's (.g4-sidebar...). */
static const char css[] =
	".rem-window .g4-sidebar list row { min-height: 32px; padding: 0 10px 0 16px; }\n"
	".rem-window .g4-sidebar entry.search { margin: 0 12px; }\n"
	".rem-window .rem-tile { background-color: alpha(@g4_text, .07); background-image: none; border: none;"
	"  border-radius: 9px; padding: 6px 9px 5px; box-shadow: none; }\n"
	".rem-window .rem-tile:hover { background-color: alpha(@g4_text, .11); }\n"
	".rem-window .rem-tile .tile-count { font-size: 155%; font-weight: bold; }\n"
	".rem-window .rem-tile .tile-name { font-weight: 600; color: @g4_text_secondary; }\n"
	".rem-window .rem-tile.selected label { color: #ffffff; }\n"
	".rem-window .tile-0.selected { background-color: #009ddc; }\n"
	".rem-window .tile-1.selected { background-color: #e03a3e; }\n"
	".rem-window .tile-2.selected { background-color: #5b6470; }\n"
	".rem-window .tile-3.selected { background-color: #f5821f; }\n"
	".rem-window .g4-sidebar-heading.list-heading { padding: 14px 20px 4px; }\n"
	".rem-window .list-count { color: @g4_text_secondary; }\n"
	".rem-window .g4-sidebar-footer { padding: 6px 10px 8px; }\n"
	".rem-window .rem-title { font-size: 210%; font-weight: bold; }\n"
	".rem-window .rem-count { font-size: 210%; }\n"
	".rem-window .rem-header { padding: 0 20px 4px 24px; }\n"
	".rem-window .rem-items { background-color: transparent; }\n"
	".rem-window .rem-items row { padding: 0; }\n"
	".rem-window .rem-items row:hover { background-color: transparent; }\n"
	".rem-window .rem-items row:selected, .rem-window .rem-items row:selected:backdrop { background-color: alpha(@g4_text, .06); color: @g4_text; }\n"
	".rem-window .rem-line { border-bottom: 1px solid @g4_separator; padding: 5px 10px 6px 2px; }\n"
	".rem-window entry.rem-entry { border: none; background: transparent; box-shadow: none; padding: 0; min-height: 20px; }\n"
	".rem-window .rem-sub { font-size: 90%; color: @g4_text_secondary; }\n"
	".rem-window .rem-info { opacity: 0; padding: 0 3px; min-height: 16px; }\n"
	".rem-window .rem-items row:hover .rem-info, .rem-window .rem-items row:selected .rem-info { opacity: 1; }\n"
	".rem-window .rem-info image { color: @g4_accent; }\n"
	".rem-window .group-heading { font-weight: bold; font-size: 112%; padding: 16px 24px 4px; }\n"
	".rem-window .rem-empty { color: @g4_text_tertiary; font-size: 140%; }\n"
	".rem-window menubar { padding: 0; box-shadow: none; border-bottom: 1px solid @g4_separator; }\n"
	".rem-window menubar > menuitem { padding: 2px 9px; }\n"
	".rem-info-pop .info-title { font-weight: bold; font-size: 115%; }\n"
	".rem-info-pop .info-label { color: @g4_text_secondary; }\n"
	".swatch { padding: 3px; border-radius: 50%; }\n";

/* Add List's glyph, as the Mac's: a plus in a grey disc. */
static gboolean draw_add_glyph(GtkWidget *wd, cairo_t *cr, gpointer u)
{
	(void)u;
	GtkStyleContext *sc = gtk_widget_get_style_context(wd);
	GdkRGBA c;
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &c);
	gdk_cairo_set_source_rgba(cr, &c);
	cairo_arc(cr, 8, 8, 7.5, 0, 2 * G_PI);
	cairo_fill(cr);
	GdkRGBA bg;
	if (!gtk_style_context_lookup_color(sc, "g4_sidebar", &bg))
		bg = (GdkRGBA){1, 1, 1, 1};
	gdk_cairo_set_source_rgba(cr, &bg);
	cairo_set_line_width(cr, 1.6);
	cairo_move_to(cr, 8, 4);
	cairo_line_to(cr, 8, 12);
	cairo_move_to(cr, 4, 8);
	cairo_line_to(cr, 12, 8);
	cairo_stroke(cr);
	return TRUE;
}

static GtkWidget *tile(int i)
{
	GtkWidget *b = gtk_button_new();
	add_class(b, "rem-tile");
	char cls[16];
	g_snprintf(cls, sizeof cls, "tile-%d", i);
	add_class(b, cls);
	gtk_widget_set_focus_on_click(b, FALSE);
	GtkWidget *g = gtk_grid_new();
	GtkWidget *bd = badge(i, smart_colours[i], 24);
	g_object_set_data(G_OBJECT(b), "badge", bd);
	gtk_widget_set_halign(bd, GTK_ALIGN_START);
	w.tile_count[i] = gtk_label_new("0");
	add_class(w.tile_count[i], "tile-count");
	gtk_widget_set_halign(w.tile_count[i], GTK_ALIGN_END);
	gtk_widget_set_hexpand(w.tile_count[i], TRUE);
	GtkWidget *name = gtk_label_new(smart_names[i]);
	add_class(name, "tile-name");
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_grid_attach(GTK_GRID(g), bd, 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), w.tile_count[i], 1, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), name, 0, 1, 2, 1);
	gtk_container_add(GTK_CONTAINER(b), g);
	g_signal_connect(b, "clicked", G_CALLBACK(on_tile), GINT_TO_POINTER(i));
	return b;
}

static void build(void)
{
	GtkWidget *win = gtk_application_window_new(w.app);
	w.win = GTK_WINDOW(win);
	gtk_window_set_title(w.win, "Reminders");
	gtk_window_set_default_size(w.win, set_w, set_h);
	add_class(win, "rem-window");
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

	/* The sidebar: search, the smart lists, My Lists, Add List. */
	GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(side, "g4-sidebar");      /* (the one widget that paints it: glass may frost it) */
	gtk_widget_set_size_request(side, 236, -1);
	gtk_box_pack_start(GTK_BOX(side), g4_frame_lights_space(FRAME_ROW), FALSE, FALSE, 0);
	w.search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(w.search), "Search");
	g_signal_connect(w.search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_start(GTK_BOX(side), w.search, FALSE, FALSE, 0);
	GtkWidget *tiles = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(tiles), 8);
	gtk_grid_set_column_spacing(GTK_GRID(tiles), 8);
	gtk_grid_set_column_homogeneous(GTK_GRID(tiles), TRUE);
	gtk_widget_set_margin_start(tiles, 12);
	gtk_widget_set_margin_end(tiles, 12);
	gtk_widget_set_margin_top(tiles, 12);
	for (int i = 0; i < 4; i++) {
		w.tile[i] = tile(i);
		gtk_grid_attach(GTK_GRID(tiles), w.tile[i], i % 2, i / 2, 1, 1);
	}
	gtk_box_pack_start(GTK_BOX(side), tiles, FALSE, FALSE, 0);
	GtkWidget *mine = gtk_label_new("My Lists");
	gtk_label_set_xalign(GTK_LABEL(mine), 0);
	add_class(mine, "list-heading");
	add_class(mine, "g4-sidebar-heading");
	gtk_box_pack_start(GTK_BOX(side), mine, FALSE, FALSE, 0);
	w.lists = gtk_list_box_new();
	g_signal_connect(w.lists, "row-selected", G_CALLBACK(on_list_row), NULL);
	g_signal_connect(w.lists, "button-press-event", G_CALLBACK(on_lists_press), NULL);
	GtkWidget *lsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(lsw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(lsw), w.lists);
	gtk_box_pack_start(GTK_BOX(side), lsw, TRUE, TRUE, 0);
	GtkWidget *add = gtk_button_new_with_label("Add List");
	GtkWidget *glyph = gtk_drawing_area_new();
	gtk_widget_set_size_request(glyph, 16, 16);
	g_signal_connect(glyph, "draw", G_CALLBACK(draw_add_glyph), NULL);
	gtk_button_set_image(GTK_BUTTON(add), glyph);
	gtk_button_set_always_show_image(GTK_BUTTON(add), TRUE);
	gtk_button_set_relief(GTK_BUTTON(add), GTK_RELIEF_NONE);
	gtk_widget_set_halign(add, GTK_ALIGN_START);
	g_signal_connect_swapped(add, "clicked", G_CALLBACK(cmd_new_list), NULL);
	GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(foot, "g4-sidebar-footer");
	gtk_box_pack_start(GTK_BOX(foot), add, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(side), foot, FALSE, FALSE, 0);

	/* The reminders: a + at the top, the heading, the list. */
	GtkWidget *pane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(pane, "rem-pane");
	add_class(pane, "g4-content");
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_size_request(top, -1, FRAME_ROW);
	GtkWidget *plus = gtk_button_new_from_icon_name("list-add-symbolic", GTK_ICON_SIZE_BUTTON);
	gtk_widget_set_tooltip_text(plus, "New reminder");
	gtk_widget_set_focus_on_click(plus, FALSE);
	gtk_widget_set_valign(plus, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_end(plus, 14);
	g_signal_connect_swapped(plus, "clicked", G_CALLBACK(cmd_new_reminder), NULL);
	gtk_box_pack_end(GTK_BOX(top), plus, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pane), top, FALSE, FALSE, 0);
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	add_class(head, "rem-header");
	w.title = gtk_label_new("");
	add_class(w.title, "rem-title");
	gtk_label_set_xalign(GTK_LABEL(w.title), 0);
	gtk_label_set_ellipsize(GTK_LABEL(w.title), PANGO_ELLIPSIZE_END);
	w.count = gtk_label_new("");
	add_class(w.count, "rem-count");
	gtk_box_pack_start(GTK_BOX(head), w.title, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(head), w.count, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pane), head, FALSE, FALSE, 0);

	w.items = gtk_list_box_new();
	add_class(w.items, "rem-items");
	gtk_list_box_set_header_func(GTK_LIST_BOX(w.items), items_header, NULL, NULL);
	g_signal_connect(w.items, "button-press-event", G_CALLBACK(on_items_press), NULL);
	GtkWidget *ibox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(ibox), w.items, FALSE, FALSE, 0);
	GtkWidget *blank = gtk_event_box_new();
	gtk_widget_set_size_request(blank, -1, 60);
	g_signal_connect(blank, "button-press-event", G_CALLBACK(on_blank_press), NULL);
	gtk_box_pack_start(GTK_BOX(ibox), blank, TRUE, TRUE, 0);
	GtkWidget *isw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(isw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(isw), ibox);
	w.empty = gtk_label_new("");
	add_class(w.empty, "rem-empty");
	GtkWidget *eb = gtk_event_box_new();
	gtk_container_add(GTK_CONTAINER(eb), w.empty);
	g_signal_connect(eb, "button-press-event", G_CALLBACK(on_blank_press), NULL);
	w.stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(w.stack), isw, "items");
	gtk_stack_add_named(GTK_STACK(w.stack), eb, "empty");
	gtk_box_pack_start(GTK_BOX(pane), w.stack, TRUE, TRUE, 0);

	GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_paned_pack1(GTK_PANED(paned), side, FALSE, FALSE);
	gtk_paned_pack2(GTK_PANED(paned), pane, TRUE, FALSE);
	gtk_box_pack_start(GTK_BOX(box), paned, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(win), box);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete_event), NULL);
	g4_glass_attach(w.win, side);
	g4_frame_integrate(w.win, side, FRAME_ROW);
	gtk_widget_show_all(box);
}

/* Open at a reminder (g4-reminders --show UID, from its alert). */
static void show_uid(const char *uid)
{
	Reminder *r = rem_find(uid);
	if (!r)
		return;
	if (r->done && !w.show_completed)
		set_completed(TRUE);
	w.view = V_LIST;
	w.list = r->list;
	refresh(uid);
}

/* ---- Tests: G4_REMINDERS_TEST="step,step,..." a step every 0.6 s ---- */

static char **test_steps;
static int test_at;

static gboolean test_step(gpointer u)
{
	(void)u;
	const char *s = test_steps[test_at];
	if (!s) {
		g_strfreev(test_steps);
		return G_SOURCE_REMOVE;
	}
	test_at++;
	g_printerr("test: %s\n", s);
	Item *it = selected_item();
	if (g_str_has_prefix(s, "list=")) {
		/* list=Name:colour: a new list. */
		g_auto(GStrv) p = g_strsplit(s + 5, ":", 2);
		show_view(V_LIST, rem_list_new(p[0], p[1] ? p[1] : rem_colours[4]));
	} else if (g_str_has_prefix(s, "go=")) {
		const char *v = s + 3;
		GPtrArray *ls = rem_lists();
		if (g_ascii_isdigit(*v))
			show_view(V_LIST, atoi(v) < (int)ls->len ? ls->pdata[atoi(v)] : NULL);
		else
			show_view(!strcmp(v, "today") ? V_TODAY : !strcmp(v, "scheduled") ? V_SCHEDULED
				  : !strcmp(v, "all") ? V_ALL : V_FLAGGED, NULL);
	} else if (g_str_has_prefix(s, "add=")) {
		cmd_new_reminder();
		it = selected_item();
		if (it) {
			g_autofree char *t = g_strdelimit(g_strdup(s + 4), "_", ' ');
			gtk_entry_set_text(GTK_ENTRY(it->entry), t);
			commit(it);
			item_update(it);
		}
	} else if (g_str_has_prefix(s, "due=") && it) {
		/* due=DAYS[@HH:MM]: so many days from today, at a time or all day. */
		int days = atoi(s + 4), h = -1, mi = 0;
		const char *at = strchr(s, '@');
		if (at)
			sscanf(at + 1, "%d:%d", &h, &mi);
		g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(today_midnight() + days * 86400 + 7200);
		it->r->due = local_time(g_date_time_get_year(d), g_date_time_get_month(d),
					g_date_time_get_day_of_month(d), h < 0 ? 0 : h, mi);
		it->r->due_time = h >= 0;
		rem_reminder_save(it->r);
		item_update(it);
	} else if (g_str_has_prefix(s, "duein=") && it) {
		it->r->due = now() + atoi(s + 6);
		it->r->due_time = TRUE;
		rem_reminder_save(it->r);
		item_update(it);
	} else if (g_str_has_prefix(s, "notes=") && it) {
		g_free(it->r->notes);
		it->r->notes = g_strdelimit(g_strdup(s + 6), "_", ' ');
		rem_reminder_save(it->r);
		item_update(it);
	} else if (g_str_has_prefix(s, "priority=") && it) {
		it->r->priority = atoi(s + 9);
		rem_reminder_save(it->r);
		item_update(it);
	} else if (g_str_has_prefix(s, "pick=")) {
		GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.items), atoi(s + 5));
		if (row)
			gtk_list_box_select_row(GTK_LIST_BOX(w.items), row);
	} else if (!strcmp(s, "flag")) cmd_flag();
	else if (!strcmp(s, "done")) cmd_complete();
	else if (!strcmp(s, "indent")) cmd_indent();
	else if (!strcmp(s, "info")) cmd_info();
	else if (!strcmp(s, "delete")) cmd_delete();
	else if (!strcmp(s, "completed")) set_completed(!w.show_completed);
	else if (!strcmp(s, "unfocus")) gtk_widget_grab_focus(w.lists);
	else if (g_str_has_prefix(s, "search=")) gtk_entry_set_text(GTK_ENTRY(w.search), s + 7);
	else if (!strcmp(s, "quit")) cmd_close();
	return G_SOURCE_CONTINUE;
}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win,
 * and under any other theme no window of ours goes black for want of a name. */
static void g4_colour_fallback(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		gboolean have = g_file_test(f, G_FILE_TEST_EXISTS);
		if (have) {
			GtkCssProvider *p = gtk_css_provider_new();
			if (gtk_css_provider_load_from_path(p, f, NULL))
				gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
									  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
			g_object_unref(p);
		}
		g_free(f);
		if (have)
			return;
	}
}

static void on_startup(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	gdk_set_program_class("Reminders");
	gtk_window_set_default_icon_name("g4-reminders");
	settings_load();
	rem_load();
	rem_default_list();
	g4_colour_fallback();
	GtkCssProvider *p = gtk_css_provider_new();
	gtk_css_provider_load_from_data(p, css, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(p);
	menus_install();
	build();
	w.view = set_view;
	w.list = set_view == V_LIST ? rem_list_by_id(set_list) : NULL;
	if (w.view == V_LIST && !w.list)
		w.view = V_TODAY;
	refresh(NULL);
	gtk_window_set_focus(w.win, NULL);
	rem_watch(G_CALLBACK(on_files_changed), NULL);
	const char *test = g_getenv("G4_REMINDERS_TEST");
	if (test && *test) {
		test_steps = g_strsplit(test, ",", -1);
		g_timeout_add(600, test_step, NULL);
	}
}

static int on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer u)
{
	(void)u;
	GVariantDict *opts = g_application_command_line_get_options_dict(cl);
	const char *uid = NULL;
	g_variant_dict_lookup(opts, "show", "&s", &uid);
	g_application_activate(app);
	if (uid)
		show_uid(uid);
	return 0;
}

static void on_activate(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	static gboolean shown;
	gtk_window_present(w.win);
	/* Nothing chosen at first (not the search). */
	if (!shown)
		gtk_window_set_focus(w.win, NULL);
	shown = TRUE;
}

static gint on_local_options(GApplication *app, GVariantDict *opts, gpointer u)
{
	(void)app; (void)u;
	if (g_variant_dict_contains(opts, "version")) {
		g_print("Reminders %s (g4-reminders), for G4 Linux\n", REMINDERS_VERSION);
		return 0;
	}
	return -1;
}

static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int reminders_app_run(int argc, char **argv)
{
	g_set_prgname("g4-reminders");
	g_set_application_name("Reminders");
	gdk_set_program_class("Reminders");
	gboolean unique = have_session_bus() && !g_getenv("G4_REMINDERS_NO_UNIQUE");
	w.app = gtk_application_new(REMINDERS_APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE |
				    (unique ? G_APPLICATION_DEFAULT_FLAGS : G_APPLICATION_NON_UNIQUE));
	static const GOptionEntry options[] = {
		{"show", 0, 0, G_OPTION_ARG_STRING, NULL, "Open at the reminder with this UID", "UID"},
		{"daemon", 0, 0, G_OPTION_ARG_NONE, NULL, "Give reminders' alerts, with no window (for the session)", NULL},
		{"version", 'v', 0, G_OPTION_ARG_NONE, NULL, "Show Reminders' version", NULL},
		{NULL, 0, 0, 0, NULL, NULL, NULL},
	};
	g_application_add_main_option_entries(G_APPLICATION(w.app), options);
	g_application_set_option_context_summary(G_APPLICATION(w.app),
		"Reminders: G4 Linux's reminders, kept in ~/.local/share/g4linux/reminders.");
	g_signal_connect(w.app, "handle-local-options", G_CALLBACK(on_local_options), NULL);
	g_signal_connect(w.app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(w.app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(w.app, "command-line", G_CALLBACK(on_command_line), NULL);
	int status = g_application_run(G_APPLICATION(w.app), argc, argv);
	g_object_unref(w.app);
	return status;
}
