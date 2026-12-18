/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The day's things: events from Calendar, reminders from Reminders.
 *
 * Events come from Calendar's helper (g4-calendar --daemon), which has them all in
 * memory already: one call on the session bus (org.g4linux.Calendar.Events). If it
 * isn't running, g4-calendar --list --tsv is asked instead, in the background.
 *
 * Reminders are read from their files (~/.local/share/g4linux/reminders: a folder per
 * list, an iCalendar VTODO per reminder), as Reminders reads them; ticking one writes
 * it back done, as Reminders does, keeping everything else in the file. */
#include "today.h"

#include <libical/ical.h>
#include <stdlib.h>
#include <string.h>
#include <glib/gstdio.h>

void tevent_free(TEvent *e)
{
	if (!e)
		return;
	g_free(e->title);
	g_free(e->place);
	g_free(e->calendar);
	g_free(e);
}

void treminder_free(TReminder *r)
{
	if (!r)
		return;
	g_free(r->path);
	g_free(r->title);
	g_free(r->list);
	g_free(r);
}

static void day_bounds(gint64 *from, gint64 *to)
{
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autoptr(GDateTime) day = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now),
							 g_date_time_get_day_of_month(now), 0, 0, 0);
	g_autoptr(GDateTime) next = g_date_time_add_days(day, 1);
	*from = g_date_time_to_unix(day);
	*to = g_date_time_to_unix(next);
}

/* ---- Events ---- */

typedef struct {
	void (*done)(GPtrArray *, gpointer);
	gpointer user;
} Ask;

static gint by_start(gconstpointer a, gconstpointer b)
{
	const TEvent *x = *(TEvent *const *)a, *y = *(TEvent *const *)b;
	if (x->allday != y->allday)
		return x->allday ? -1 : 1;
	return x->start < y->start ? -1 : x->start > y->start;
}

static void listed(GObject *src, GAsyncResult *res, gpointer data)
{
	Ask *a = data;
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)tevent_free);
	g_autofree char *text = NULL;
	if (g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &text, NULL, NULL) && text) {
		g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			g_auto(GStrv) f = g_strsplit(lines[i], "\t", 7);
			if (g_strv_length(f) < 7)
				continue;
			TEvent *e = g_new0(TEvent, 1);
			e->start = g_ascii_strtoll(f[0], NULL, 10);
			e->end = g_ascii_strtoll(f[1], NULL, 10);
			e->allday = atoi(f[2]);
			e->title = g_strdup(f[3]);
			e->place = g_strdup(f[4]);
			e->calendar = g_strdup(f[5]);
			e->color = (guint32)strtoul(f[6], NULL, 16);
			g_ptr_array_add(out, e);
		}
	}
	g_ptr_array_sort(out, by_start);
	g_debug("%u events today, from g4-calendar --list", out->len);
	a->done(out, a->user);
	g_ptr_array_unref(out);
	g_free(a);
}

/* Calendar's helper isn't running: ask the program itself. */
static void ask_program(Ask *a)
{
	gint64 from, to;
	day_bounds(&from, &to);
	g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(from);
	g_autofree char *day = g_date_time_format(d, "%Y-%m-%d");
	GError *err = NULL;
	GSubprocess *p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &err,
					  "g4-calendar", "--list", day, "--tsv", NULL);
	if (!p) {
		g_clear_error(&err);
		GPtrArray *none = g_ptr_array_new_with_free_func((GDestroyNotify)tevent_free);
		a->done(none, a->user);
		g_ptr_array_unref(none);
		g_free(a);
		return;
	}
	g_subprocess_communicate_utf8_async(p, NULL, NULL, listed, a);
	g_object_unref(p);
}

static void answered(GObject *src, GAsyncResult *res, gpointer data)
{
	Ask *a = data;
	GError *err = NULL;
	GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (!v) {
		g_clear_error(&err);
		ask_program(a);
		return;
	}
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)tevent_free);
	g_autoptr(GVariantIter) it = NULL;
	g_variant_get(v, "(a(xxbsssu))", &it);
	gint64 s, e;
	gboolean ad;
	const char *t, *pl, *cal;
	guint32 col;
	while (g_variant_iter_next(it, "(xxb&s&s&su)", &s, &e, &ad, &t, &pl, &cal, &col)) {
		TEvent *ev = g_new0(TEvent, 1);
		ev->start = s;
		ev->end = e;
		ev->allday = ad;
		ev->title = g_strdup(t);
		ev->place = g_strdup(pl);
		ev->calendar = g_strdup(cal);
		ev->color = col;
		g_ptr_array_add(out, ev);
	}
	g_variant_unref(v);
	g_ptr_array_sort(out, by_start);
	g_debug("%u events today, from Calendar's helper", out->len);
	a->done(out, a->user);
	g_ptr_array_unref(out);
	g_free(a);
}

void events_fetch(void (*done)(GPtrArray *, gpointer), gpointer user)
{
	Ask *a = g_new0(Ask, 1);
	a->done = done;
	a->user = user;
	GDBusConnection *bus = app ? g_application_get_dbus_connection(G_APPLICATION(app)) : NULL;
	if (!bus) {
		ask_program(a);
		return;
	}
	gint64 from, to;
	day_bounds(&from, &to);
	g_dbus_connection_call(bus, "org.g4linux.CalendarAlerts", "/org/g4linux/Calendar", "org.g4linux.Calendar", "Events",
			       g_variant_new("(xx)", from, to), G_VARIANT_TYPE("(a(xxbsssu))"),
			       G_DBUS_CALL_FLAGS_NO_AUTO_START, 3000, NULL, answered, a);
}

/* ---- Reminders ---- */

static char *reminders_root(void)
{
	return g_build_filename(g_get_user_data_dir(), "g4linux", "reminders", NULL);
}

static char *first_line(const char *dir, const char *name)
{
	g_autofree char *p = g_build_filename(dir, name, NULL);
	char *s = NULL;
	if (!g_file_get_contents(p, &s, NULL, NULL))
		return NULL;
	return g_strstrip(s);
}

static gint64 local_seconds(int y, int m, int d, int h, int mi, int s)
{
	g_autoptr(GDateTime) t = g_date_time_new_local(y, m, d, h, mi, s);
	return t ? g_date_time_to_unix(t) : 0;
}

static icalcomponent *first_todo(icalcomponent *root)
{
	if (!root)
		return NULL;
	if (icalcomponent_isa(root) == ICAL_VTODO_COMPONENT)
		return root;
	return icalcomponent_get_first_component(root, ICAL_VTODO_COMPONENT);
}

static gint by_due(gconstpointer a, gconstpointer b)
{
	const TReminder *x = *(TReminder *const *)a, *y = *(TReminder *const *)b;
	return x->due < y->due ? -1 : x->due > y->due;
}

GPtrArray *reminders_due(void)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)treminder_free);
	gint64 from, to, now = g_get_real_time() / G_USEC_PER_SEC;
	day_bounds(&from, &to);
	g_autofree char *root = reminders_root();
	GDir *lists = g_dir_open(root, 0, NULL);
	const char *ln;
	while (lists && (ln = g_dir_read_name(lists))) {
		if (ln[0] == '.')
			continue;
		g_autofree char *dir = g_build_filename(root, ln, NULL);
		if (!g_file_test(dir, G_FILE_TEST_IS_DIR))
			continue;
		g_autofree char *name = first_line(dir, "displayname");
		g_autofree char *colour = first_line(dir, "color");
		guint32 col = colour && colour[0] == '#' ? (guint32)strtoul(colour + 1, NULL, 16) : 0x007aff;
		GDir *d = g_dir_open(dir, 0, NULL);
		const char *fn;
		while (d && (fn = g_dir_read_name(d))) {
			if (fn[0] == '.' || !g_str_has_suffix(fn, ".ics"))
				continue;
			g_autofree char *path = g_build_filename(dir, fn, NULL);
			g_autofree char *text = NULL;
			gsize len;
			if (!g_file_get_contents(path, &text, &len, NULL) || len > 1024 * 1024)
				continue;
			/* Most aren't due: those without a DUE line aren't parsed at all. */
			if (!strstr(text, "DUE"))
				continue;
			icalcomponent *c = icalparser_parse_string(text);
			icalcomponent *t = first_todo(c);
			if (t && icalcomponent_get_first_property(t, ICAL_DUE_PROPERTY) &&
			    icalcomponent_get_status(t) != ICAL_STATUS_COMPLETED &&
			    !icalcomponent_get_first_property(t, ICAL_COMPLETED_PROPERTY)) {
				struct icaltimetype due = icalcomponent_get_due(t);
				gint64 at = 0;
				gboolean timed = !due.is_date;
				if (!icaltime_is_null_time(due) && icaltime_is_valid_time(due)) {
					if (due.is_date)
						at = local_seconds(due.year, due.month, due.day, 0, 0, 0);
					else if (due.zone)
						at = icaltime_as_timet_with_zone(due, due.zone);
					else if (icaltime_is_utc(due))
						at = icaltime_as_timet_with_zone(due, icaltimezone_get_utc_timezone());
					else
						at = local_seconds(due.year, due.month, due.day, due.hour, due.minute, due.second);
				}
				if (at && at < to) {
					TReminder *r = g_new0(TReminder, 1);
					r->path = g_strdup(path);
					const char *s = icalcomponent_get_summary(t);
					r->title = g_strdup(s && *s ? s : "Reminder");
					r->list = g_strdup(name ? name : ln);
					r->due = at;
					r->due_time = timed;
					r->late = timed ? at < now : at < from;
					r->color = col;
					g_ptr_array_add(out, r);
				}
			}
			if (c)
				icalcomponent_free(c);
		}
		if (d)
			g_dir_close(d);
	}
	if (lists)
		g_dir_close(lists);
	g_ptr_array_sort(out, by_due);
	return out;
}

/* Done (or not done again), as Reminders writes it. */
gboolean reminder_set_done(TReminder *r, gboolean done)
{
	g_autofree char *text = NULL;
	if (!g_file_get_contents(r->path, &text, NULL, NULL))
		return FALSE;
	icalcomponent *c = icalparser_parse_string(text);
	icalcomponent *t = first_todo(c);
	if (!t) {
		if (c)
			icalcomponent_free(c);
		return FALSE;
	}
	icalproperty_kind kinds[] = {ICAL_STATUS_PROPERTY, ICAL_COMPLETED_PROPERTY, ICAL_PERCENTCOMPLETE_PROPERTY};
	for (guint i = 0; i < G_N_ELEMENTS(kinds); i++) {
		icalproperty *p;
		while ((p = icalcomponent_get_first_property(t, kinds[i]))) {
			icalcomponent_remove_property(t, p);
			icalproperty_free(p);
		}
	}
	struct icaltimetype now = icaltime_current_time_with_zone(icaltimezone_get_utc_timezone());
	if (done) {
		icalcomponent_add_property(t, icalproperty_new_status(ICAL_STATUS_COMPLETED));
		icalcomponent_add_property(t, icalproperty_new_completed(now));
		icalcomponent_add_property(t, icalproperty_new_percentcomplete(100));
	} else {
		icalcomponent_add_property(t, icalproperty_new_status(ICAL_STATUS_NEEDSACTION));
	}
	icalproperty *p = icalcomponent_get_first_property(t, ICAL_LASTMODIFIED_PROPERTY);
	if (p)
		icalproperty_set_lastmodified(p, now);
	else
		icalcomponent_add_property(t, icalproperty_new_lastmodified(now));
	p = icalcomponent_get_first_property(t, ICAL_DTSTAMP_PROPERTY);
	if (p)
		icalproperty_set_dtstamp(p, now);
	char *out = icalcomponent_as_ical_string_r(c);
	gboolean ok = g_file_set_contents_full(r->path, out, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
	free(out);
	icalcomponent_free(c);
	if (ok)
		r->done = done;
	return ok;
}
