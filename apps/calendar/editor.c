/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The event's popover, as Catalina's: the title (and the calendar's colour beside it),
 * the place, then when it starts and ends, whether it repeats, an alert, and notes.
 * Changes are kept when it closes; for a repeating event, Calendar asks whether they're
 * for this occurrence only or for this and those after. */
#include "cal.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
	GtkWidget *pop, *title, *loc, *allday, *sdate, *stime, *edate, *etime;
	GtkWidget *repeat, *rend, *rcount, *runtil, *alert, *notes, *calbtn, *calsw, *del, *rend_label;
	GtkWidget *notes_hint;
	Occ occ;
	gboolean is_new, readonly, gone, filling;
	Calendar *cal;                  /* chosen in the popover */
	RepeatRule rule0;
	int alert0;
	char *title0, *loc0, *notes0;
	gboolean allday0;
} Ed;

static Ed *ed;

gboolean editor_is_open(void)
{
	return ed != NULL;
}

void editor_event_gone(Event *e)
{
	if (ed && ed->occ.ev == e) {
		ed->gone = TRUE;
		gtk_popover_popdown(GTK_POPOVER(ed->pop));
	}
}

void editor_close(void)
{
	if (ed)
		gtk_popover_popdown(GTK_POPOVER(ed->pop));
}

/* ---- Asking ---- */

int ask_scope(GtkWindow *parent, gboolean deleting)
{
	GtkWidget *m = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_QUESTION,
					      GTK_BUTTONS_NONE, deleting ? "You're deleting an event that repeats."
									 : "You're changing an event that repeats.");
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), deleting ?
		"Do you want to delete only this occurrence, or this and all that follow?" :
		"Do you want to change only this occurrence, or this and all that follow?");
	gtk_dialog_add_button(GTK_DIALOG(m), "Cancel", GTK_RESPONSE_CANCEL);
	gtk_dialog_add_button(GTK_DIALOG(m), deleting ? "Delete All Future Events" : "All Future Events", 2);
	gtk_dialog_add_button(GTK_DIALOG(m), deleting ? "Delete Only This Event" : "Only This Event", 1);
	gtk_dialog_set_default_response(GTK_DIALOG(m), 1);
	int r = gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
	return r == 1 ? SCOPE_ONE : r == 2 ? SCOPE_FUTURE : -1;
}

gboolean delete_occ(GtkWindow *parent, Occ *o)
{
	if (!o->ev || !calendar_writable(o->ev->cal))
		return FALSE;
	int scope = SCOPE_ALL;
	if (o->ev->recurs) {
		scope = ask_scope(parent, TRUE);
		if (scope < 0)
			return FALSE;
	}
	GError *err = NULL;
	if (!occ_delete(o, scope, &err)) {
		window_status(err ? err->message : "The event couldn't be deleted.", TRUE);
		g_clear_error(&err);
		return FALSE;
	}
	return TRUE;
}

/* Set a VEVENT's start and end (DTEND, not DURATION). */
static void set_span(icalcomponent *c, gint64 s, gint64 e, gboolean allday)
{
	icalproperty *p;
	while ((p = icalcomponent_get_first_property(c, ICAL_DURATION_PROPERTY))) {
		icalcomponent_remove_property(c, p);
		icalproperty_free(p);
	}
	p = icalcomponent_get_first_property(c, ICAL_DTSTART_PROPERTY);
	if (p)
		set_prop_time(p, s, allday);
	else
		icalcomponent_add_property(c, new_time_prop(ICAL_DTSTART_PROPERTY, s, allday));
	p = icalcomponent_get_first_property(c, ICAL_DTEND_PROPERTY);
	if (p)
		set_prop_time(p, e, allday);
	else
		icalcomponent_add_property(c, new_time_prop(ICAL_DTEND_PROPERTY, e, allday));
}

/* The times a change asks for, for the VEVENT changed: for the master of a series,
 * moved by as much as the occurrence was. */
static void place(icalcomponent *target, Occ *o, Event *e, gint64 ns, gint64 ne, gboolean allday, gboolean is_master)
{
	if (is_master && e->recurs && o->rid) {
		gint64 shift = ns - o->start;
		gint64 ms = e->start, len = ne - ns;
		gint64 s2;
		if (allday || o->allday)
			s2 = add_days(day_floor(ms), day_diff(o->start, ns));
		else
			s2 = ms + shift;
		set_span(target, s2, allday ? add_days(day_floor(s2), MAX(1, day_diff(ns, ne))) : s2 + len, allday);
		return;
	}
	set_span(target, ns, ne, allday);
}

void move_occ(GtkWindow *parent, Occ *o, gint64 ns, gint64 ne, gboolean allday)
{
	Event *e = o->ev;
	if (!e || !calendar_writable(e->cal))
		return;
	int scope = SCOPE_ALL;
	if (e->recurs) {
		scope = ask_scope(parent, FALSE);
		if (scope < 0) {
			window_refresh();
			return;
		}
	}
	undo_begin();
	undo_mark(e);
	Event *split = NULL;
	icalcomponent *c = occ_target(o, scope, &split);
	if (!c) {
		undo_end();
		return;
	}
	gboolean master = !split && scope != SCOPE_ONE;
	if (split)
		set_span(c, ns, ne, allday);
	else
		place(c, o, e, ns, ne, allday, master);
	if (!allday)
		ensure_vtimezone(event_root(e));
	GError *err = NULL;
	if (!event_save(e, &err) || (split && !event_save(split, &err))) {
		window_status(err->message, TRUE);
		g_error_free(err);
	}
	undo_end();
	window_select(NULL);
	window_refresh();
	window_sync(FALSE);
}

/* ---- Reading the fields ---- */

static gboolean read_when(GtkWidget *date, GtkWidget *time, gboolean allday, gint64 *out)
{
	int y, m, d, mins = 0;
	if (!parse_date(gtk_entry_get_text(GTK_ENTRY(date)), &y, &m, &d))
		return FALSE;
	if (allday) {
		*out = day_start(y, m, d);
		return TRUE;
	}
	if (!parse_time(gtk_entry_get_text(GTK_ENTRY(time)), &mins))
		return FALSE;
	*out = day_at(day_start(y, m, d), mins);
	return TRUE;
}

static char *notes_text(Ed *e)
{
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(e->notes));
	GtkTextIter a, z;
	gtk_text_buffer_get_bounds(b, &a, &z);
	return gtk_text_buffer_get_text(b, &a, &z, FALSE);
}

static void set_text_prop(icalcomponent *c, icalproperty_kind k, const char *v)
{
	icalproperty *p;
	while ((p = icalcomponent_get_first_property(c, k))) {
		icalcomponent_remove_property(c, p);
		icalproperty_free(p);
	}
	if (!v || !*v)
		return;
	if (k == ICAL_SUMMARY_PROPERTY)
		icalcomponent_add_property(c, icalproperty_new_summary(v));
	else if (k == ICAL_LOCATION_PROPERTY)
		icalcomponent_add_property(c, icalproperty_new_location(v));
	else
		icalcomponent_add_property(c, icalproperty_new_description(v));
}

static const int timed_alerts[] = {-1, 0, 5, 10, 15, 30, 60, 120, 1440, 2880, 10080};
static const int allday_alerts[] = {-1, -540, 900, 2340, 9540};

static int alert_chosen(Ed *e)
{
	const char *id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->alert));
	return id ? atoi(id) : -1;
}

static void fill_alerts(Ed *e, gboolean allday, int now)
{
	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(e->alert));
	const int *list = allday ? allday_alerts : timed_alerts;
	int n = allday ? (int)G_N_ELEMENTS(allday_alerts) : (int)G_N_ELEMENTS(timed_alerts);
	gboolean found = FALSE;
	for (int i = 0; i < n; i++) {
		char id[16];
		g_snprintf(id, sizeof id, "%d", list[i]);
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e->alert), id, alert_words(list[i], allday));
		found |= list[i] == now;
	}
	if (!found) {
		char id[16];
		g_snprintf(id, sizeof id, "%d", now);
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e->alert), id, alert_words(now, allday));
	}
	char id[16];
	g_snprintf(id, sizeof id, "%d", now);
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(e->alert), id);
}

static void commit(Ed *e)
{
	if (e->readonly || e->gone || !e->occ.ev)
		return;
	Occ o = e->occ;
	Event *ev = o.ev;
	gboolean allday = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e->allday));
	gint64 ns = o.start, ne = o.end;
	gint64 s, en;
	if (read_when(e->sdate, e->stime, allday, &s))
		ns = s;
	else if (allday != o.allday)
		ns = allday ? day_floor(o.start) : day_at(day_floor(o.start), 9 * 60);
	if (read_when(e->edate, e->etime, allday, &en))
		ne = allday ? add_days(en, 1) : en;
	else if (allday != o.allday)
		ne = allday ? add_days(ns, 1) : ns + 3600;
	if (ne < ns)
		ne = allday ? add_days(ns, 1) : ns + (o.end - o.start);
	if (allday && ne <= ns)
		ne = add_days(ns, 1);
	const char *title = gtk_entry_get_text(GTK_ENTRY(e->title));
	const char *loc = gtk_entry_get_text(GTK_ENTRY(e->loc));
	g_autofree char *notes = notes_text(e);
	int alert = alert_chosen(e);
	RepeatRule rule = e->rule0;
	int rp = gtk_combo_box_get_active(GTK_COMBO_BOX(e->repeat));
	if (rp >= 0 && rp <= REPEAT_YEARLY)
		rule.repeat = rp;
	if (rule.repeat != REPEAT_NONE && rule.repeat != REPEAT_CUSTOM) {
		rule.ends = gtk_combo_box_get_active(GTK_COMBO_BOX(e->rend));
		rule.count = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e->rcount));
		int y, m, d;
		if (rule.ends == ENDS_UNTIL && parse_date(gtk_entry_get_text(GTK_ENTRY(e->runtil)), &y, &m, &d))
			rule.until = day_start(y, m, d);
		else if (rule.ends == ENDS_UNTIL)
			rule.ends = ENDS_NEVER;
	}
	gboolean times = ns != o.start || ne != o.end || allday != o.allday;
	gboolean text = g_strcmp0(title, e->title0) || g_strcmp0(loc, e->loc0) || g_strcmp0(notes, e->notes0);
	gboolean rule_changed = rule.repeat != e->rule0.repeat || rule.ends != e->rule0.ends ||
				(rule.ends == ENDS_COUNT && rule.count != e->rule0.count) ||
				(rule.ends == ENDS_UNTIL && rule.until != e->rule0.until);
	gboolean alert_changed = alert != e->alert0;
	gboolean moved_cal = e->cal && e->cal != ev->cal;
	if (!times && !text && !rule_changed && !alert_changed && !moved_cal)
		return;
	int scope = SCOPE_ALL;
	if (ev->recurs && !rule_changed && (times || text || alert_changed)) {
		scope = ask_scope(GTK_WINDOW(main_window), FALSE);
		if (scope < 0)
			return;
	}
	undo_begin();
	undo_mark(ev);
	Event *split = NULL;
	icalcomponent *c = rule_changed ? event_master(ev) : occ_target(&o, scope, &split);
	if (!c) {
		undo_end();
		return;
	}
	if (text) {
		set_text_prop(c, ICAL_SUMMARY_PROPERTY, title);
		set_text_prop(c, ICAL_LOCATION_PROPERTY, loc);
		set_text_prop(c, ICAL_DESCRIPTION_PROPERTY, notes);
	}
	if (times) {
		gboolean master = !split && (scope != SCOPE_ONE || !ev->recurs || rule_changed);
		if (split)
			set_span(c, ns, ne, allday);
		else
			place(c, &o, ev, ns, ne, allday, master);
	}
	if (rule_changed)
		rule_set(c, &rule, allday);
	if (alert_changed || (times && allday != o.allday && alert != -1))
		event_set_alert(c, alert, allday);
	if (!allday)
		ensure_vtimezone(event_root(ev));
	GError *err = NULL;
	if (!event_save(ev, &err) || (split && !event_save(split, &err))) {
		window_status(err->message, TRUE);
		g_clear_error(&err);
	}
	if (moved_cal && !event_move_to(split ? split : ev, e->cal, &err)) {
		window_status(err->message, TRUE);
		g_clear_error(&err);
	}
	undo_end();
	window_select(NULL);
	window_refresh();
	window_sync(FALSE);
}

/* ---- The popover's parts ---- */

static void on_closed(GtkPopover *p, gpointer u)
{
	(void)p; (void)u;
	Ed *e = ed;
	ed = NULL;
	if (e) {
		commit(e);
		g_free(e->title0);
		g_free(e->loc0);
		g_free(e->notes0);
		gtk_widget_destroy(e->pop);
		g_free(e);
	}
}

static void set_date_text(GtkWidget *entry, gint64 t)
{
	g_autofree char *s = fmt_date_short(t);
	gtk_entry_set_text(GTK_ENTRY(entry), s);
}

static void set_time_text(GtkWidget *entry, gint64 t)
{
	g_autofree char *s = fmt_time_full(t);
	gtk_entry_set_text(GTK_ENTRY(entry), s);
}

static void tidy_time(GtkWidget *entry)
{
	int m;
	if (parse_time(gtk_entry_get_text(GTK_ENTRY(entry)), &m))
		set_time_text(entry, day_at(day_floor(g_get_real_time() / G_USEC_PER_SEC), m));
}

static gboolean on_time_focus_out(GtkWidget *w, GdkEvent *ev, gpointer u)
{
	(void)ev; (void)u;
	tidy_time(w);
	return FALSE;
}

/* Up and down arrows: a quarter of an hour. */
static gboolean on_time_key(GtkWidget *w, GdkEventKey *k, gpointer u)
{
	(void)u;
	if (k->keyval != GDK_KEY_Up && k->keyval != GDK_KEY_Down)
		return FALSE;
	int m;
	if (!parse_time(gtk_entry_get_text(GTK_ENTRY(w)), &m))
		m = 9 * 60;
	m = ((m / 15) + (k->keyval == GDK_KEY_Up ? 1 : -1)) * 15;
	m = (m + 24 * 60) % (24 * 60);
	set_time_text(w, day_at(day_floor(g_get_real_time() / G_USEC_PER_SEC), m));
	return TRUE;
}

/* Starting later moves the end with it, keeping the length. */
static void on_start_changed(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	if (!ed || ed->filling)
		return;
	gboolean allday = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ed->allday));
	gint64 s, en;
	if (!read_when(ed->sdate, ed->stime, allday, &s) || !read_when(ed->edate, ed->etime, allday, &en))
		return;
	gint64 len = ed->occ.end - ed->occ.start;
	if (en < s || (allday && en < s)) {
		ed->filling = TRUE;
		gint64 ne = allday ? s : s + len;
		set_date_text(ed->edate, ne);
		if (!allday)
			set_time_text(ed->etime, ne);
		ed->filling = FALSE;
	}
}

static void on_allday(GtkToggleButton *b, gpointer u)
{
	(void)u;
	if (!ed)
		return;
	gboolean on = gtk_toggle_button_get_active(b);
	gtk_widget_set_visible(ed->stime, !on);
	gtk_widget_set_visible(ed->etime, !on);
	int now = alert_chosen(ed);
	fill_alerts(ed, on, now == -1 ? -1 : on ? -540 : 15);
}

static void on_repeat(GtkComboBox *c, gpointer u)
{
	(void)u;
	if (!ed)
		return;
	int r = gtk_combo_box_get_active(c);
	gboolean on = r > REPEAT_NONE && r <= REPEAT_YEARLY;
	gtk_widget_set_visible(ed->rend, on);
	gtk_widget_set_visible(ed->rend_label, on);
	int ends = gtk_combo_box_get_active(GTK_COMBO_BOX(ed->rend));
	gtk_widget_set_visible(ed->rcount, on && ends == ENDS_COUNT);
	gtk_widget_set_visible(ed->runtil, on && ends == ENDS_UNTIL);
}

static void on_rend(GtkComboBox *c, gpointer u)
{
	on_repeat(GTK_COMBO_BOX(ed->repeat), u);
	(void)c;
}

/* A little calendar from the date field's icon. */
static void on_day_chosen(GtkCalendar *cal, gpointer u)
{
	GtkWidget *entry = u;
	guint y, m, d;
	gtk_calendar_get_date(cal, &y, &m, &d);
	set_date_text(entry, day_start((int)y, (int)m + 1, (int)d));
	GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(cal), GTK_TYPE_POPOVER);
	if (pop)
		gtk_popover_popdown(GTK_POPOVER(pop));
}

static void on_date_icon(GtkEntry *entry, GtkEntryIconPosition pos, GdkEvent *ev, gpointer u)
{
	(void)pos; (void)ev; (void)u;
	GtkWidget *pop = gtk_popover_new(GTK_WIDGET(entry));
	GtkWidget *cal = gtk_calendar_new();
	int y, m, d;
	if (parse_date(gtk_entry_get_text(entry), &y, &m, &d)) {
		gtk_calendar_select_month(GTK_CALENDAR(cal), m - 1, y);
		gtk_calendar_select_day(GTK_CALENDAR(cal), d);
	}
	g_signal_connect(cal, "day-selected-double-click", G_CALLBACK(on_day_chosen), entry);
	g_signal_connect(cal, "day-selected", G_CALLBACK(on_day_chosen), entry);
	gtk_container_set_border_width(GTK_CONTAINER(pop), 6);
	gtk_container_add(GTK_CONTAINER(pop), cal);
	gtk_widget_show_all(pop);
	gtk_popover_popup(GTK_POPOVER(pop));
}

static GtkWidget *date_entry(void)
{
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_width_chars(GTK_ENTRY(e), 10);
	gtk_entry_set_icon_from_icon_name(GTK_ENTRY(e), GTK_ENTRY_ICON_SECONDARY, "pan-down-symbolic");
	gtk_entry_set_icon_tooltip_text(GTK_ENTRY(e), GTK_ENTRY_ICON_SECONDARY, "Choose a date");
	g_signal_connect(e, "icon-press", G_CALLBACK(on_date_icon), NULL);
	return e;
}

static GtkWidget *time_entry(void)
{
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_width_chars(GTK_ENTRY(e), 8);
	g_signal_connect(e, "focus-out-event", G_CALLBACK(on_time_focus_out), NULL);
	g_signal_connect(e, "key-press-event", G_CALLBACK(on_time_key), NULL);
	return e;
}

static GtkWidget *key_label(const char *t)
{
	GtkWidget *l = gtk_label_new(t);
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), "key");
	return l;
}

static gboolean draw_swatch(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	if (!ed || !ed->cal)
		return FALSE;
	double r, g, b;
	color_rgb(ed->cal->color, &r, &g, &b);
	round_rect(cr, 1, 1, gtk_widget_get_allocated_width(w) - 2, gtk_widget_get_allocated_height(w) - 2, 3);
	cairo_set_source_rgb(cr, r, g, b);
	cairo_fill(cr);
	return TRUE;
}

static void on_cal_chosen(GtkMenuItem *i, gpointer u)
{
	(void)i;
	if (!ed)
		return;
	ed->cal = u;
	gtk_widget_queue_draw(ed->calsw);
	gtk_widget_set_tooltip_text(ed->calbtn, ed->cal->name);
}

static GtkWidget *calendar_button(Ed *e)
{
	GtkWidget *b = gtk_menu_button_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	e->calsw = gtk_drawing_area_new();
	gtk_widget_set_size_request(e->calsw, 13, 13);
	gtk_widget_set_valign(e->calsw, GTK_ALIGN_CENTER);
	g_signal_connect(e->calsw, "draw", G_CALLBACK(draw_swatch), NULL);
	gtk_box_pack_start(GTK_BOX(box), e->calsw, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gtk_image_new_from_icon_name("pan-down-symbolic", GTK_ICON_SIZE_MENU), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(b), box);
	gtk_widget_set_valign(b, GTK_ALIGN_START);
	gtk_widget_set_tooltip_text(b, e->cal ? e->cal->name : "");
	GtkWidget *m = gtk_menu_new();
	for (guint i = 0; i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (!calendar_writable(c))
			continue;
		GtkWidget *mi = gtk_menu_item_new_with_label(c->name);
		g_signal_connect(mi, "activate", G_CALLBACK(on_cal_chosen), c);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), mi);
	}
	gtk_widget_show_all(m);
	gtk_menu_button_set_popup(GTK_MENU_BUTTON(b), m);
	gtk_widget_set_sensitive(b, !e->readonly);
	return b;
}

static void on_title_activate(GtkEntry *entry, gpointer u)
{
	(void)entry; (void)u;
	editor_close();
}

static void on_delete_clicked(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (!ed)
		return;
	Occ o = ed->occ;
	ed->gone = TRUE;                /* nothing to keep */
	gtk_popover_popdown(GTK_POPOVER(ed->pop));
	if (delete_occ(GTK_WINDOW(main_window), &o)) {
		window_select(NULL);
		window_refresh();
		window_sync(FALSE);
	}
}

static void on_show_contact(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (!ed)
		return;
	g_autofree char *q = g_shell_quote(ed->occ.ev->uid);
	g_autofree char *cmd = g_strdup_printf("g4-contacts --show %s", q);
	g_spawn_command_line_async(cmd, NULL);
	editor_close();
}

static void notes_changed(GtkTextBuffer *b, gpointer u)
{
	(void)u;
	if (ed)
		gtk_widget_set_visible(ed->notes_hint, gtk_text_buffer_get_char_count(b) == 0);
}

static GtkWidget *section(void)
{
	GtkWidget *s = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(s), "section");
	return s;
}

void editor_open(GtkWidget *relative, const GdkRectangle *at, Occ *o, gboolean is_new)
{
	if (ed)
		editor_close();
	if (!o || !o->ev)
		return;
	Event *ev = o->ev;
	icalcomponent *comp = o->comp ? o->comp : (ev->cal->birthdays ? NULL : event_master(ev));
	Ed *e = g_new0(Ed, 1);
	ed = e;
	e->occ = *o;
	e->is_new = is_new;
	e->readonly = !calendar_writable(ev->cal);
	e->cal = ev->cal;
	e->title0 = g_strdup(o->summary ? o->summary : "");
	const char *loc = comp ? icalcomponent_get_location(comp) : NULL;
	const char *desc = comp ? icalcomponent_get_description(comp) : NULL;
	e->loc0 = g_strdup(loc ? loc : "");
	e->notes0 = g_strdup(desc ? desc : "");
	e->alert0 = comp ? event_alert(comp) : -1;
	icalcomponent *master = ev->cal->birthdays ? NULL : event_master(ev);
	rule_get(master, &e->rule0);
	e->allday0 = o->allday;

	e->pop = gtk_popover_new(relative);
	gtk_style_context_add_class(gtk_widget_get_style_context(e->pop), "editor");
	gtk_popover_set_pointing_to(GTK_POPOVER(e->pop), at);
	gtk_popover_set_position(GTK_POPOVER(e->pop), GTK_POS_RIGHT);
	gtk_popover_set_constrain_to(GTK_POPOVER(e->pop), GTK_POPOVER_CONSTRAINT_WINDOW);
	g_signal_connect(e->pop, "closed", G_CALLBACK(on_closed), NULL);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_size_request(box, 330, -1);

	/* Title and calendar. */
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_container_set_border_width(GTK_CONTAINER(top), 10);
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	e->title = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e->title), e->title0);
	gtk_entry_set_placeholder_text(GTK_ENTRY(e->title), "New Event");
	gtk_style_context_add_class(gtk_widget_get_style_context(e->title), "title-entry");
	gtk_style_context_add_class(gtk_widget_get_style_context(e->title), "plain");
	g_signal_connect(e->title, "activate", G_CALLBACK(on_title_activate), NULL);
	gtk_box_pack_start(GTK_BOX(row), e->title, TRUE, TRUE, 0);
	e->calbtn = calendar_button(e);
	if (!ev->cal->birthdays)
		gtk_box_pack_end(GTK_BOX(row), e->calbtn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(top), row, FALSE, FALSE, 0);
	e->loc = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e->loc), e->loc0);
	gtk_entry_set_placeholder_text(GTK_ENTRY(e->loc), "Add Location");
	gtk_style_context_add_class(gtk_widget_get_style_context(e->loc), "plain");
	if (!ev->cal->birthdays)
		gtk_box_pack_start(GTK_BOX(top), e->loc, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), top, FALSE, FALSE, 0);

	/* When. */
	GtkWidget *when = section();
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 6);
	gtk_grid_set_column_spacing(GTK_GRID(g), 8);
	e->allday = gtk_check_button_new_with_label("All-day");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(e->allday), o->allday);
	gtk_grid_attach(GTK_GRID(g), key_label("all-day:"), 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), e->allday, 1, 0, 2, 1);
	e->sdate = date_entry();
	e->stime = time_entry();
	e->edate = date_entry();
	e->etime = time_entry();
	e->filling = TRUE;
	set_date_text(e->sdate, o->start);
	set_time_text(e->stime, o->start);
	set_date_text(e->edate, o->allday ? add_days(o->end, -1) : o->end);
	set_time_text(e->etime, o->end);
	e->filling = FALSE;
	g_signal_connect(e->sdate, "changed", G_CALLBACK(on_start_changed), NULL);
	g_signal_connect(e->stime, "changed", G_CALLBACK(on_start_changed), NULL);
	gtk_grid_attach(GTK_GRID(g), key_label("starts:"), 0, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), e->sdate, 1, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), e->stime, 2, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), key_label("ends:"), 0, 2, 1, 1);
	gtk_grid_attach(GTK_GRID(g), e->edate, 1, 2, 1, 1);
	gtk_grid_attach(GTK_GRID(g), e->etime, 2, 2, 1, 1);
	e->repeat = gtk_combo_box_text_new();
	static const char *const reps[] = {"None", "Every Day", "Every Week", "Every Month", "Every Year", "Custom"};
	for (int i = 0; i < 6; i++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(e->repeat), reps[i]);
	gtk_combo_box_set_active(GTK_COMBO_BOX(e->repeat), e->rule0.repeat);
	gtk_grid_attach(GTK_GRID(g), key_label("repeat:"), 0, 3, 1, 1);
	gtk_grid_attach(GTK_GRID(g), e->repeat, 1, 3, 2, 1);
	GtkWidget *rbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	e->rend = gtk_combo_box_text_new();
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(e->rend), "Never");
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(e->rend), "After");
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(e->rend), "On Date");
	gtk_combo_box_set_active(GTK_COMBO_BOX(e->rend), e->rule0.ends);
	e->rcount = gtk_spin_button_new_with_range(1, 999, 1);
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(e->rcount), e->rule0.count ? e->rule0.count : 10);
	e->runtil = date_entry();
	set_date_text(e->runtil, e->rule0.until ? e->rule0.until : add_months(o->start, 3));
	gtk_box_pack_start(GTK_BOX(rbox), e->rend, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(rbox), e->rcount, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(rbox), e->runtil, FALSE, FALSE, 0);
	e->rend_label = key_label("end repeat:");
	gtk_grid_attach(GTK_GRID(g), e->rend_label, 0, 4, 1, 1);
	gtk_grid_attach(GTK_GRID(g), rbox, 1, 4, 2, 1);
	e->alert = gtk_combo_box_text_new();
	fill_alerts(e, o->allday, e->alert0);
	gtk_grid_attach(GTK_GRID(g), key_label("alert:"), 0, 5, 1, 1);
	gtk_grid_attach(GTK_GRID(g), e->alert, 1, 5, 2, 1);
	gtk_box_pack_start(GTK_BOX(when), g, FALSE, FALSE, 0);
	if (ev->cal->birthdays) {
		g_autofree char *span = fmt_span(o->start, o->end, TRUE);
		GtkWidget *l = gtk_label_new(span);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
		gtk_widget_set_margin_start(l, 14);
		gtk_widget_set_margin_bottom(l, 8);
	} else {
		gtk_box_pack_start(GTK_BOX(box), when, FALSE, FALSE, 0);
	}

	/* Notes. */
	GtkWidget *ns = section();
	GtkWidget *ov = gtk_overlay_new();
	e->notes = gtk_text_view_new();
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(e->notes), GTK_WRAP_WORD_CHAR);
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(e->notes)), e->notes0, -1);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(sw), 48);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), 120);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sw), TRUE);
	gtk_container_add(GTK_CONTAINER(sw), e->notes);
	gtk_container_add(GTK_CONTAINER(ov), sw);
	e->notes_hint = gtk_label_new("Add Notes");
	gtk_style_context_add_class(gtk_widget_get_style_context(e->notes_hint), "dim-label");
	gtk_widget_set_halign(e->notes_hint, GTK_ALIGN_START);
	gtk_widget_set_valign(e->notes_hint, GTK_ALIGN_START);
	gtk_widget_set_no_show_all(e->notes_hint, TRUE);
	gtk_overlay_add_overlay(GTK_OVERLAY(ov), e->notes_hint);
	gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(ov), e->notes_hint, TRUE);
	g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(e->notes)), "changed", G_CALLBACK(notes_changed), NULL);
	gtk_box_pack_start(GTK_BOX(ns), ov, FALSE, FALSE, 0);
	if (!ev->cal->birthdays)
		gtk_box_pack_start(GTK_BOX(box), ns, FALSE, FALSE, 0);

	/* The foot. */
	GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(foot), "section");
	if (ev->cal->birthdays) {
		GtkWidget *b = gtk_button_new_with_label("Show in Contacts");
		g_signal_connect(b, "clicked", G_CALLBACK(on_show_contact), NULL);
		gtk_box_pack_end(GTK_BOX(foot), b, FALSE, FALSE, 0);
	} else if (!e->readonly) {
		e->del = gtk_button_new_with_label("Delete");
		gtk_style_context_add_class(gtk_widget_get_style_context(e->del), "destructive-action");
		g_signal_connect(e->del, "clicked", G_CALLBACK(on_delete_clicked), NULL);
		gtk_box_pack_start(GTK_BOX(foot), e->del, FALSE, FALSE, 0);
	} else {
		GtkWidget *l = gtk_label_new("This calendar can't be changed.");
		gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
		gtk_box_pack_start(GTK_BOX(foot), l, FALSE, FALSE, 0);
	}
	if (o->rid && ev->recurs && !ev->cal->birthdays) {
		const char *w = event_rule_words(ev);
		GtkWidget *l = gtk_label_new(w ? w : "Repeats");
		gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
		gtk_box_pack_end(GTK_BOX(foot), l, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(box), foot, FALSE, FALSE, 0);

	if (e->readonly) {
		GtkWidget *ws[] = {e->title, e->loc, e->allday, e->sdate, e->stime, e->edate, e->etime, e->repeat,
				   e->rend, e->rcount, e->runtil, e->alert};
		for (guint i = 0; i < G_N_ELEMENTS(ws); i++)
			gtk_widget_set_sensitive(ws[i], FALSE);
		gtk_text_view_set_editable(GTK_TEXT_VIEW(e->notes), FALSE);
	}
	if (e->rule0.repeat == REPEAT_CUSTOM)
		gtk_widget_set_sensitive(e->repeat, FALSE);

	g_signal_connect(e->allday, "toggled", G_CALLBACK(on_allday), NULL);
	g_signal_connect(e->repeat, "changed", G_CALLBACK(on_repeat), NULL);
	g_signal_connect(e->rend, "changed", G_CALLBACK(on_rend), NULL);
	gtk_container_add(GTK_CONTAINER(e->pop), box);
	gtk_widget_show_all(box);
	gtk_widget_set_visible(e->stime, !o->allday);
	gtk_widget_set_visible(e->etime, !o->allday);
	gtk_widget_set_visible(e->notes_hint, !*e->notes0);
	on_repeat(GTK_COMBO_BOX(e->repeat), NULL);
	gtk_popover_popup(GTK_POPOVER(e->pop));
	gtk_widget_grab_focus(e->title);
	if (is_new || !strcmp(e->title0, "New Event"))
		gtk_editable_select_region(GTK_EDITABLE(e->title), 0, -1);
	else
		gtk_editable_set_position(GTK_EDITABLE(e->title), -1);
}
