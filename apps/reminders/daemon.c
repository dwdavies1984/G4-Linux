/* g4-reminders --daemon: says when reminders are due. Started with the session, it
 * keeps no window: it reads the reminders, watches their folders for changes, and at
 * each one's time sends a notification (org.freedesktop.Notifications, which G4
 * Linux's menu bar shows) with buttons to mark it done or be reminded in an hour.
 * Clicking the notification opens Reminders at it.
 *
 * What it has said is kept in ~/.local/state/g4linux/reminders.ini, so a reminder is
 * said once, not again at the next login; one missed while the Mac was off is said
 * at the next login, up to a week late. Only one runs at a time (it owns a bus name). */
#include "reminders.h"

#include <string.h>

#define DAEMON_NAME "org.g4linux.Reminders.Daemon"
#define LATE_LIMIT (7 * 24 * 3600)      /* missed by more than this: not said */
#define SNOOZE (60 * 60)

static GDBusConnection *bus;
static GKeyFile *state;
static char *state_path;
static guint timer;
static GHashTable *shown;               /* notification id -> uid */
static GMainLoop *loop;

static gint64 now(void) { return g_get_real_time() / G_USEC_PER_SEC; }

static void state_save(void)
{
	g_autofree char *dir = g_path_get_dirname(state_path);
	g_mkdir_with_parents(dir, 0700);
	g_key_file_save_to_file(state, state_path, NULL);
}

/* When to say it: its time, or an hour after "Later" was asked for that time. */
static gint64 when_to_say(Reminder *r)
{
	gint64 at = reminder_alarm(r);
	if (!at)
		return 0;
	gint64 for_ = g_key_file_get_int64(state, r->uid, "snoozed-for", NULL);
	gint64 until = g_key_file_get_int64(state, r->uid, "snooze", NULL);
	return for_ == at && until > 0 ? until : at;
}

static void schedule(void);

static void on_notified(GObject *src, GAsyncResult *res, gpointer data)
{
	char *uid = data;
	GError *e = NULL;
	GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &e);
	if (!v) {
		/* No notifications yet (the menu bar still starting): try again soon. */
		g_printerr("g4-reminders: can't notify yet: %s\n", e->message);
		g_clear_error(&e);
		g_key_file_remove_key(state, uid, "said", NULL);
		state_save();
		g_free(uid);
		if (!timer)
			timer = g_timeout_add_seconds(30, (GSourceFunc)(void (*)(void))schedule, NULL);
		return;
	}
	guint32 id;
	g_variant_get(v, "(u)", &id);
	g_variant_unref(v);
	g_hash_table_insert(shown, GUINT_TO_POINTER(id), uid);
}

static void say(Reminder *r, gint64 at)
{
	g_key_file_set_int64(state, r->uid, "said", at);
	state_save();
	g_autofree char *due = reminder_due_text(r);
	GString *body = g_string_new("");
	if (due) {
		g_autofree char *esc = g_markup_escape_text(due, -1);
		g_string_append(body, esc);
	}
	if (r->notes && *r->notes) {
		g_autofree char *first = g_strndup(r->notes, strcspn(r->notes, "\n"));
		g_autofree char *esc = g_markup_escape_text(first, -1);
		if (body->len)
			g_string_append_c(body, '\n');
		g_string_append(body, esc);
	}
	const char *actions[] = {"default", "Show", "done", "Completed", "later", "In an Hour", NULL};
	GVariantBuilder hints;
	g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&hints, "{sv}", "desktop-entry", g_variant_new_string("g4-reminders"));
	g_variant_builder_add(&hints, "{sv}", "category", g_variant_new_string("reminder"));
	g_variant_builder_add(&hints, "{sv}", "urgency", g_variant_new_byte(1));
	/* It stays until it's seen to, as the Mac's reminders do. */
	g_dbus_connection_call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
			       "org.freedesktop.Notifications", "Notify",
			       g_variant_new("(susss^asa{sv}i)", "Reminders", 0u, "g4-reminders",
					     *r->title ? r->title : "Reminder", body->str, actions, &hints, 0),
			       G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, on_notified, g_strdup(r->uid));
	g_string_free(body, TRUE);
}

static gboolean on_timer(gpointer u)
{
	(void)u;
	timer = 0;
	schedule();
	return G_SOURCE_REMOVE;
}

/* Say what's due now, and set the timer for the next. */
static void schedule(void)
{
	if (timer)
		g_source_remove(timer);
	timer = 0;
	gint64 t = now(), next = 0;
	GPtrArray *all = store_reminders();
	for (guint i = 0; i < all->len; i++) {
		Reminder *r = all->pdata[i];
		gint64 at = when_to_say(r);
		if (!at)
			continue;
		if (at <= t) {
			gint64 said = g_key_file_get_int64(state, r->uid, "said", NULL);
			if (said < at && t - at < LATE_LIMIT)
				say(r, at);
		} else if (!next || at < next) {
			next = at;
		}
	}
	/* At most a minute between looks: a clock changed, or a Mac woken from sleep,
	 * is caught up within a minute. */
	gint64 wait = next ? MIN(next - t, 60) : 60;
	timer = g_timeout_add_seconds((guint)MAX(wait, 1), on_timer, NULL);
}

static void forget_gone(void)
{
	/* What it said of reminders that have gone, or been done, is forgotten. */
	gsize n;
	g_auto(GStrv) groups = g_key_file_get_groups(state, &n);
	gboolean changed = FALSE;
	for (gsize i = 0; i < n; i++) {
		Reminder *r = store_find(groups[i]);
		if (!r || r->done) {
			g_key_file_remove_group(state, groups[i], NULL);
			changed = TRUE;
		}
	}
	if (changed)
		state_save();
}

static void on_changed(gpointer u)
{
	(void)u;
	forget_gone();
	schedule();
}

static void close_note(guint32 id)
{
	g_dbus_connection_call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
			       "org.freedesktop.Notifications", "CloseNotification", g_variant_new("(u)", id),
			       NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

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
	const char *uid = g_hash_table_lookup(shown, GUINT_TO_POINTER(id));
	Reminder *r = uid ? store_find(uid) : NULL;
	if (!r)
		return;
	if (!strcmp(key, "done")) {
		r->done = TRUE;
		r->done_at = now();
		store_reminder_save(r);
		forget_gone();
	} else if (!strcmp(key, "later")) {
		g_key_file_set_int64(state, r->uid, "snoozed-for", reminder_alarm(r));
		g_key_file_set_int64(state, r->uid, "snooze", now() + SNOOZE);
		state_save();
	} else if (!strcmp(key, "default")) {
		g_autofree char *quoted = g_shell_quote(r->uid);
		g_autofree char *cmd = g_strdup_printf("g4-reminders --show %s", quoted);
		g_spawn_command_line_async(cmd, NULL);
	}
	close_note(id);
	schedule();
}

static void on_name_lost(GDBusConnection *c, const char *name, gpointer u)
{
	(void)c; (void)name; (void)u;
	/* Another is running already (or the bus has gone): leave it to that one. */
	g_main_loop_quit(loop);
}

static void on_name_acquired(GDBusConnection *c, const char *name, gpointer u)
{
	(void)name; (void)u;
	bus = c;
	g_dbus_connection_signal_subscribe(bus, "org.freedesktop.Notifications", "org.freedesktop.Notifications",
					   NULL, "/org/freedesktop/Notifications", NULL, G_DBUS_SIGNAL_FLAGS_NONE,
					   on_signal, NULL, NULL);
	store_load();
	forget_gone();
	store_watch(G_CALLBACK(on_changed), NULL);
	schedule();
}

int daemon_run(void)
{
	state = g_key_file_new();
	state_path = g_build_filename(g_get_user_state_dir(), "g4linux", "reminders.ini", NULL);
	g_key_file_load_from_file(state, state_path, G_KEY_FILE_NONE, NULL);
	shown = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
	loop = g_main_loop_new(NULL, FALSE);
	g_bus_own_name(G_BUS_TYPE_SESSION, DAEMON_NAME, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, NULL,
		       on_name_acquired, on_name_lost, NULL, NULL);
	g_main_loop_run(loop);
	return 0;
}
