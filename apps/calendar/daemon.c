/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-calendar --daemon: Calendar's helper, started with the session. It has no window.
 *
 * Alerts: at each event's alert time it sends a notification (through
 * org.freedesktop.Notifications, which G4 Linux's menu bar shows), with Snooze (five
 * minutes) and Show (opens Calendar at the event). An alert missed while the Mac was
 * off or asleep is given when it's back, if the event hasn't ended. The time of the
 * last look is kept in ~/.local/state/g4linux/calendar-alerts.ini, so nothing is said
 * twice or skipped across a logout.
 *
 * Reminders' alerts too: built with Reminders' alerts library (libg4reminders, the
 * usual way: see the Makefile), it gives them as well, so one helper does both. (If
 * g4-reminders --daemon is running already, it leaves them to that.)
 *
 * Sync: every account's calendars and address books are synced in the background at
 * its interval (Settings, Accounts), whether Calendar and Contacts are open or not;
 * they leave it to this helper while it runs. Only one helper runs at a time (it owns a name on the session bus). */
#include "cal.h"

#include <stdlib.h>
#include <string.h>

#define LATE_LIMIT (24 * 3600)          /* a missed alert is given up to a day late */
#define SNOOZE (5 * 60)
#define LOOK_AHEAD (15 * DAY)           /* alerts up to two weeks before an event */

#ifdef WITH_REMINDERS
#include <reminder-alerts.h>
#endif

static GDBusConnection *bus;
static GKeyFile *state;
static char *state_path;
static gint64 last_look;
static guint timer, sync_id;
static GHashTable *shown;               /* notification id -> "uid\tstart" */
static SyncTarget target, ctarget;     /* calendars, and Contacts' address books */
static gint64 last_sync;

static gint64 now_s(void) { return g_get_real_time() / G_USEC_PER_SEC; }

static void state_save(void)
{
	g_autofree char *dir = g_path_get_dirname(state_path);
	g_mkdir_with_parents(dir, 0700);
	g_key_file_set_int64(state, "Alerts", "last-look", last_look);
	gsize len;
	g_autofree char *data = g_key_file_to_data(state, &len, NULL);
	g_file_set_contents_full(state_path, data, len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
}

/* ---- Saying it ---- */

/* An alert to say again at a time: kept under a name that's safe as a key. */
static void snooze(const char *what, gint64 at)
{
	g_autofree char *key = g_compute_checksum_for_string(G_CHECKSUM_SHA1, what, -1);
	g_autofree char *when = g_strdup_printf("%" G_GINT64_FORMAT, at);
	const char *v[2] = {when, what};
	g_key_file_set_string_list(state, "Snoozed", key, v, 2);
	state_save();
}

static char *when_words(gint64 s, gint64 e, gboolean allday)
{
	gint64 today = day_floor(now_s());
	gint64 day = day_floor(s);
	g_autofree char *dayw = day == today ? g_strdup("Today") : day == add_days(today, 1) ? g_strdup("Tomorrow") : fmt_date(s);
	if (allday)
		return g_strdup_printf("%s, all day", dayw);
	g_autofree char *a = fmt_time(s), *b = fmt_time(e);
	return e > s ? g_strdup_printf("%s, %s to %s", dayw, a, b) : g_strdup_printf("%s, %s", dayw, a);
}

static void on_notified(GObject *src, GAsyncResult *res, gpointer data)
{
	char *key = data;
	GError *err = NULL;
	GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (!v) {
		g_printerr("g4-calendar: no notifications yet: %s\n", err->message);
		g_error_free(err);
		/* Say it again shortly (the menu bar may still be starting). */
		snooze(key, now_s() + 30);
		g_free(key);
		return;
	}
	guint32 id;
	g_variant_get(v, "(u)", &id);
	g_variant_unref(v);
	g_hash_table_replace(shown, GUINT_TO_POINTER(id), key);
}

static void say(const char *uid, gint64 start, const char *title, const char *loc, gint64 s, gint64 e, gboolean allday)
{
	if (!bus)
		return;
	g_autofree char *when = when_words(s, e, allday);
	g_autofree char *w = g_markup_escape_text(when, -1);
	g_autofree char *l = loc && *loc ? g_markup_escape_text(loc, -1) : NULL;
	g_autofree char *body = l ? g_strdup_printf("%s\n%s", w, l) : g_strdup(w);
	const char *actions[] = {"default", "Show", "snooze", "Snooze", NULL};
	GVariantBuilder hints;
	g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&hints, "{sv}", "desktop-entry", g_variant_new_string("g4-calendar"));
	g_variant_builder_add(&hints, "{sv}", "urgency", g_variant_new_byte(1));
	g_dbus_connection_call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
			       "org.freedesktop.Notifications", "Notify",
			       g_variant_new("(susss^asa{sv}i)", "Calendar", 0u, "g4-calendar", title && *title ? title : "Event",
					     body, actions, &hints, 0),
			       G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, on_notified,
			       g_strdup_printf("%s\t%" G_GINT64_FORMAT "\t%s\t%" G_GINT64_FORMAT "\t%d\t%s", uid, start,
					       title ? title : "", e, allday, loc ? loc : ""));
}

/* ---- When ---- */

typedef struct {
	gint64 from, to;        /* say what falls in (from, to] */
	gint64 next;            /* the next one after to */
	int said;
} Look;

static void consider(Look *lk, const Occ *o, gint64 fire)
{
	if (fire > lk->from && fire <= lk->to) {
		/* Not if it's long past and the event is over. */
		if (lk->to - fire > LATE_LIMIT || (o->end < lk->to && lk->to - fire > 3600))
			return;
		say(o->ev->uid, o->start, o->summary ? o->summary : o->ev->summary, o->location, o->start, o->end, o->allday);
		lk->said++;
	} else if (fire > lk->to && (!lk->next || fire < lk->next)) {
		lk->next = fire;
	}
}

static void alarms_of(Look *lk, const Occ *o)
{
	Event *e = o->ev;
	if (e->cal->birthdays) {
		if (settings.alert_birthday != -1)
			consider(lk, o, o->start - (gint64)settings.alert_birthday * 60);
		return;
	}
	icalcomponent *comp = o->comp ? o->comp : event_master(e);
	if (!comp)
		return;
	for (icalcomponent *a = icalcomponent_get_first_component(comp, ICAL_VALARM_COMPONENT); a;
	     a = icalcomponent_get_next_component(comp, ICAL_VALARM_COMPONENT)) {
		icalproperty *act = icalcomponent_get_first_property(a, ICAL_ACTION_PROPERTY);
		if (act && icalproperty_get_action(act) != ICAL_ACTION_DISPLAY && icalproperty_get_action(act) != ICAL_ACTION_AUDIO)
			continue;
		icalproperty *tp = icalcomponent_get_first_property(a, ICAL_TRIGGER_PROPERTY);
		if (!tp)
			continue;
		struct icaltriggertype t = icalproperty_get_trigger(tp);
		gint64 fire;
		if (!icaltime_is_null_time(t.time)) {
			fire = ical_time(t.time, NULL, NULL);
		} else {
			icalparameter *rel = icalproperty_get_first_parameter(tp, ICAL_RELATED_PARAMETER);
			gboolean end = rel && icalparameter_get_related(rel) == ICAL_RELATED_END;
			fire = (end ? o->end : o->start) + icaldurationtype_as_int(t.duration);
		}
		/* Apple marks alerts already dealt with on another device. */
		icalproperty *ack = icalcomponent_get_first_property(a, ICAL_ACKNOWLEDGED_PROPERTY);
		if (ack && ical_time(icalproperty_get_acknowledged(ack), NULL, NULL) >= fire)
			continue;
		consider(lk, o, fire);
	}
}

static gboolean look(gpointer u);

static void schedule(gint64 next)
{
	if (timer)
		g_source_remove(timer);
	gint64 wait = next ? next - now_s() : 60;
	/* At most a minute between looks: a changed clock, or a Mac woken from sleep, is
	 * caught within a minute. */
	timer = g_timeout_add_seconds((guint)CLAMP(wait, 1, 60), look, NULL);
}

static gboolean look(gpointer u)
{
	(void)u;
	timer = 0;
	settings_load();
	gint64 now = now_s();
	Look lk = {.from = last_look, .to = now};
	if (now > last_look) {
		/* Only events with alerts are worked through (most have none: on a G4 that's
		 * the difference between a moment's work each minute and none to speak of). */
		gint64 from = last_look - DAY, to = now + LOOK_AHEAD;
		g_autoptr(GArray) occ = g_array_new(FALSE, TRUE, sizeof(Occ));
		for (guint i = 0; i < calendars->len; i++) {
			Calendar *c = calendars->pdata[i];
			if (c->birthdays && settings.alert_birthday == -1)
				continue;
			for (guint k = 0; k < c->events->len; k++) {
				Event *e = c->events->pdata[k];
				/* (repeating events are few: an occurrence changed on its own may have an
				 * alert its series hasn't) */
				if (!e->alarm && !c->birthdays && !e->recurs)
					continue;
				if (e->recurs || c->birthdays) {
					if (e->start < to && (e->last == G_MAXINT64 || e->last + (e->end - e->start) + 2 * DAY >= from))
						event_occurrences(e, from, to, occ);
				} else if (e->start < to && e->end >= from) {
					Occ o = {.ev = e, .start = e->start, .end = e->end, .summary = e->summary,
						 .location = e->location, .allday = e->allday};
					g_array_append_val(occ, o);
				}
			}
		}
		for (guint i = 0; i < occ->len; i++)
			alarms_of(&lk, &g_array_index(occ, Occ, i));
		last_look = now;
	}
	/* Snoozed ones. */
	g_auto(GStrv) keys = g_key_file_get_keys(state, "Snoozed", NULL, NULL);
	for (int i = 0; keys && keys[i]; i++) {
		gsize n = 0;
		g_auto(GStrv) v = g_key_file_get_string_list(state, "Snoozed", keys[i], &n, NULL);
		if (n < 2) {
			g_key_file_remove_key(state, "Snoozed", keys[i], NULL);
			continue;
		}
		gint64 at = g_ascii_strtoll(v[0], NULL, 10);
		if (at > now) {
			if (!lk.next || at < lk.next)
				lk.next = at;
			continue;
		}
		g_auto(GStrv) f = g_strsplit(v[1], "\t", 6);
		if (g_strv_length(f) >= 6)
			say(f[0], g_ascii_strtoll(f[1], NULL, 10), f[2], f[5], g_ascii_strtoll(f[1], NULL, 10),
			    g_ascii_strtoll(f[3], NULL, 10), atoi(f[4]));
		g_key_file_remove_key(state, "Snoozed", keys[i], NULL);
	}
	state_save();
	schedule(lk.next);
	return G_SOURCE_REMOVE;
}

/* ---- What the person did with a notification ---- */

static void on_signal(GDBusConnection *c, const char *sender, const char *path, const char *iface,
		      const char *signal, GVariant *params, gpointer u)
{
	(void)c; (void)sender; (void)path; (void)iface; (void)u;
	guint32 id;
	if (!strcmp(signal, "NotificationClosed")) {
		guint32 why;
		g_variant_get(params, "(uu)", &id, &why);
		g_hash_table_remove(shown, GUINT_TO_POINTER(id));
		return;
	}
	if (strcmp(signal, "ActionInvoked"))
		return;
	const char *key;
	g_variant_get(params, "(u&s)", &id, &key);
	const char *what = g_hash_table_lookup(shown, GUINT_TO_POINTER(id));
	if (!what)
		return;
	g_auto(GStrv) f = g_strsplit(what, "\t", 6);
	if (!strcmp(key, "snooze")) {
		/* (Tests may shorten it.) */
		const char *t = g_getenv("G4_CALENDAR_SNOOZE_SECONDS");
		gint64 wait = t && atoi(t) > 0 ? atoi(t) : SNOOZE;
		snooze(what, now_s() + wait);
		schedule(now_s() + wait);
	} else if (!strcmp(key, "default") && f[0] && f[1]) {
		g_autofree char *q = g_shell_quote(f[0]);
		g_autofree char *cmd = g_strdup_printf("g4-calendar --show %s --at %s", q, f[1]);
		g_spawn_command_line_async(cmd, NULL);
	}
	g_dbus_connection_call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
			       "org.freedesktop.Notifications", "CloseNotification", g_variant_new("(u)", id),
			       NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

/* ---- What's on: for Notification Center's Today (g4-today) ----
 *
 * org.g4linux.Calendar.Events(x from, x to) on /org/g4linux/Calendar: the shown
 * calendars' occurrences overlapping [from, to) (seconds since 1970), sorted, as
 * (start, end, all-day, title, place, calendar, colour 0xRRGGBB). The helper has every
 * event in memory already, so asking costs Today nothing to read. */

static const char CAL_XML[] =
	"<node><interface name='org.g4linux.Calendar'>"
	"<method name='Events'><arg type='x' direction='in'/><arg type='x' direction='in'/>"
	"<arg type='a(xxbsssu)' direction='out'/></method>"
	"</interface></node>";

static void cal_call(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *method,
		     GVariant *args, GDBusMethodInvocation *inv, gpointer u)
{
	(void)c; (void)sender; (void)path; (void)iface; (void)u;
	if (strcmp(method, "Events")) {
		g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD, "No such method");
		return;
	}
	gint64 from, to;
	g_variant_get(args, "(xx)", &from, &to);
	if (to <= from || to - from > 400 * DAY) {
		g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, "A stretch of up to 400 days");
		return;
	}
	settings_load();
	for (guint i = 0; i < calendars->len; i++) {
		Calendar *cal = calendars->pdata[i];
		cal->visible = !g_hash_table_contains(settings.hidden, cal->id) && (!cal->birthdays || settings.birthdays);
	}
	g_autoptr(GArray) occ = store_range(from, to, FALSE);
	GVariantBuilder b;
	g_variant_builder_init(&b, G_VARIANT_TYPE("a(xxbsssu)"));
	for (guint i = 0; i < occ->len; i++) {
		Occ *o = &g_array_index(occ, Occ, i);
		g_variant_builder_add(&b, "(xxbsssu)", o->start, o->end, o->allday, o->summary ? o->summary : "",
				      o->location ? o->location : "", o->ev->cal->name, o->ev->cal->color);
	}
	g_dbus_method_invocation_return_value(inv, g_variant_new("(a(xxbsssu))", &b));
}

static void cal_register(GDBusConnection *c)
{
	static const GDBusInterfaceVTable vt = {cal_call, NULL, NULL, {0}};
	g_autoptr(GDBusNodeInfo) info = g_dbus_node_info_new_for_xml(CAL_XML, NULL);
	g_autoptr(GError) err = NULL;
	if (!g_dbus_connection_register_object(c, "/org/g4linux/Calendar", info->interfaces[0], &vt, NULL, NULL, &err))
		g_printerr("g4-calendar: %s\n", err->message);
}

/* ---- Sync, and changes ---- */

static void synced(SyncResult *r, gpointer u)
{
	(void)u;
	if (r->changed->len || r->removed->len)
		store_rescan();
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, r->errors);
	while (g_hash_table_iter_next(&it, &k, &v))
		g_printerr("g4-calendar: sync: %s\n", (char *)v);
	schedule(0);
}

/* Address books synced: the Birthdays calendar may have changed. */
static void contacts_synced(SyncResult *r, gpointer u)
{
	(void)u;
	if (r->changed->len || r->removed->len) {
		Calendar *b = store_find_id("birthdays");
		if (b)
			birthdays_load(b);
	}
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, r->errors);
	while (g_hash_table_iter_next(&it, &k, &v))
		g_printerr("g4-calendar: contacts sync: %s\n", (char *)v);
	schedule(0);
}

static gboolean sync_tick(gpointer u)
{
	(void)u;
	g_autoptr(GPtrArray) accs = accounts_load();
	int every = 0;
	gboolean cals = FALSE, books = FALSE;
	for (guint i = 0; i < accs->len; i++) {
		Account *a = accs->pdata[i];
		gboolean c = a->calendars && *a->caldav, b = a->contacts && *a->carddav;
		cals |= c;
		books |= b;
		if ((c || b) && a->refresh && (!every || a->refresh < every))
			every = a->refresh;
	}
	gint64 now = now_s();
	if (every && now - last_sync >= every * 60 && !sync_running()) {
		last_sync = now;
		if (cals)
			sync_start(&target, NULL, FALSE, synced, NULL);
		if (books)
			sync_start(&ctarget, NULL, FALSE, contacts_synced, NULL);
	}
	return G_SOURCE_CONTINUE;
}

static void store_changed(void)
{
	schedule(0);
}

static void on_name_acquired(GDBusConnection *c, const char *name, gpointer u)
{
	(void)name; (void)u;
	bus = c;
	g_dbus_connection_signal_subscribe(bus, "org.freedesktop.Notifications", "org.freedesktop.Notifications",
					   NULL, "/org/freedesktop/Notifications", NULL, G_DBUS_SIGNAL_FLAGS_NONE,
					   on_signal, NULL, NULL);
	store_load_now();
	store_watch(store_changed);
	cal_register(c);
	look(NULL);
#ifdef WITH_REMINDERS
	reminder_alerts_start(bus);
#endif
	sync_id = g_timeout_add_seconds(60, sync_tick, NULL);
	/* The first sync at the first tick, a minute after login, when the network's up. */
	last_sync = 0;
}

static void on_name_lost(GDBusConnection *c, const char *name, gpointer u)
{
	(void)c; (void)name; (void)u;
	/* Another helper is running (or there's no session bus): leave it to that one. */
	exit(0);
}

int daemon_main(void)
{
	state = g_key_file_new();
	state_path = g_build_filename(g_get_user_state_dir(), "g4linux", "calendar-alerts.ini", NULL);
	g_key_file_load_from_file(state, state_path, G_KEY_FILE_NONE, NULL);
	gint64 now = now_s();
	GError *e = NULL;
	last_look = g_key_file_get_int64(state, "Alerts", "last-look", &e);
	if (e || last_look > now) {
		last_look = now;
		g_clear_error(&e);
	}
	last_look = MAX(last_look, now - LATE_LIMIT);
	shown = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
	target = (SyncTarget){.kind = DAV_CALDAV, .component = "VEVENT", .root = vdir_root(DAV_CALDAV)};
	ctarget = (SyncTarget){.kind = DAV_CARDDAV, .root = vdir_root(DAV_CARDDAV)};
	g_bus_own_name(G_BUS_TYPE_SESSION, ALERTS_BUS_NAME, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, NULL,
		       on_name_acquired, on_name_lost, NULL, NULL);
	GMainLoop *loop = g_main_loop_new(NULL, FALSE);
	g_main_loop_run(loop);
	return 0;
}

gboolean daemon_running(void)
{
	static gint64 asked;
	static gboolean answer;
	gint64 now = g_get_monotonic_time();
	if (asked && now - asked < 60 * G_USEC_PER_SEC)
		return answer;
	asked = now;
	GDBusConnection *c = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	if (!c)
		return answer = FALSE;
	GVariant *v = g_dbus_connection_call_sync(c, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
						  "NameHasOwner", g_variant_new("(s)", ALERTS_BUS_NAME), G_VARIANT_TYPE("(b)"),
						  G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL);
	answer = FALSE;
	if (v) {
		g_variant_get(v, "(b)", &answer);
		g_variant_unref(v);
	}
	g_object_unref(c);
	return answer;
}
