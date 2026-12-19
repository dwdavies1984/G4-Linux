/* SPDX-License-Identifier: GPL-2.0-or-later */
/* New mail, told: a notification through the desktop's notification service
 * (org.freedesktop.Notifications, which g4-shell provides) for messages arriving in an
 * Inbox, and the unread count for the Dock's badge, sent as the launcher-entry signal
 * docks understand (com.canonical.Unity.LauncherEntry: g4-shell has to listen for it).
 *
 * A notification shows who it's from and the subject, never the message's text.
 * Clicking it opens the message. */
#include "mail.h"

static GDBusConnection *bus;
static GHashTable *shown;     /* notification id -> message id */
static int last_badge = -1;

static void on_action(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *signal,
		      GVariant *params, gpointer u)
{
	(void)c;
	(void)sender;
	(void)path;
	(void)iface;
	(void)u;
	if (strcmp(signal, "ActionInvoked"))
		return;
	guint32 id;
	const char *action;
	g_variant_get(params, "(u&s)", &id, &action);
	gint64 *msg = g_hash_table_lookup(shown, GUINT_TO_POINTER(id));
	if (!msg)
		return;
	if (main_window)
		gtk_window_present(main_window);
	window_select_message(*msg);
}

void notify_init(void)
{
	bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	shown = g_hash_table_new_full(NULL, NULL, NULL, g_free);
	if (bus)
		g_dbus_connection_signal_subscribe(bus, "org.freedesktop.Notifications", "org.freedesktop.Notifications",
						   "ActionInvoked", "/org/freedesktop/Notifications", NULL,
						   G_DBUS_SIGNAL_FLAGS_NONE, on_action, NULL, NULL);
}

typedef struct {
	gint64 msg;
} Pending;

static void on_notified(GObject *src, GAsyncResult *res, gpointer u)
{
	Pending *p = u;
	GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	if (r) {
		guint32 id;
		g_variant_get(r, "(u)", &id);
		if (p->msg) {
			gint64 *m = g_new(gint64, 1);
			*m = p->msg;
			g_hash_table_insert(shown, GUINT_TO_POINTER(id), m);
		}
		g_variant_unref(r);
	}
	g_free(p);
}

static void send_note(const char *summary, const char *body, gint64 msg)
{
	if (!bus)
		return;
	GVariantBuilder actions, hints;
	g_variant_builder_init(&actions, G_VARIANT_TYPE("as"));
	g_variant_builder_add(&actions, "s", "default");
	g_variant_builder_add(&actions, "s", "Show");
	g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&hints, "{sv}", "desktop-entry", g_variant_new_string("g4-mail"));
	g_variant_builder_add(&hints, "{sv}", "category", g_variant_new_string("email.arrived"));
	/* the service shows bold, italic and underline only: anything else is text */
	char *b = g_markup_escape_text(body ? body : "", -1);
	char *s = g_strdup(summary ? summary : "");
	Pending *p = g_new0(Pending, 1);
	p->msg = msg;
	/* Mail's own picture (its launcher's), as Calendar's banners have Calendar's: a one-colour
	 * envelope (mail-unread) drawn dark is all but lost on the Dark banner. */
	g_dbus_connection_call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
			       "org.freedesktop.Notifications", "Notify",
			       g_variant_new("(susssasa{sv}i)", APP_NAME, (guint32)0, "mail-client", s, b, &actions, &hints, -1),
			       G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 3000, NULL, on_notified, p);
	g_free(b);
	g_free(s);
}

void notify_new_mail(Account *a, GArray *ids)
{
	(void)a;
	char *pref = setting_str("notifications", "inbox");
	gboolean on = g_strcmp0(pref, "none");
	g_free(pref);
	if (!on || !ids || !ids->len)
		return;
	if (ids->len > 3) {
		/* a flood: one notification for all of them */
		GString *who = g_string_new(NULL);
		for (guint i = 0; i < ids->len && i < 3; i++) {
			Msg *m = store_msg(ui_db, g_array_index(ids, gint64, i));
			if (m)
				g_string_append_printf(who, "%s%s", who->len ? ", " : "", m->from_name && *m->from_name ? m->from_name : m->from_addr);
			msg_free(m);
		}
		char *sum = g_strdup_printf("%u new messages", ids->len);
		char *body = g_strdup_printf("From %s and others", who->str);
		send_note(sum, body, g_array_index(ids, gint64, 0));
		g_free(sum);
		g_free(body);
		g_string_free(who, TRUE);
		return;
	}
	for (guint i = 0; i < ids->len; i++) {
		Msg *m = store_msg(ui_db, g_array_index(ids, gint64, i));
		if (!m)
			continue;
		send_note(m->from_name && *m->from_name ? m->from_name : m->from_addr, m->subject && *m->subject ? m->subject : "(No Subject)",
			  m->id);
		msg_free(m);
	}
}

void notify_badge(int unread)
{
	if (!bus || unread == last_badge)
		return;
	last_badge = unread;
	GVariantBuilder props;
	g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&props, "{sv}", "count", g_variant_new_int64(unread));
	g_variant_builder_add(&props, "{sv}", "count-visible", g_variant_new_boolean(unread > 0));
	g_dbus_connection_emit_signal(bus, NULL, "/org/g4linux/Mail/launcher", "com.canonical.Unity.LauncherEntry", "Update",
				      g_variant_new("(sa{sv})", "application://g4-mail.desktop", &props), NULL);
	g_dbus_connection_flush_sync(bus, NULL, NULL);
}
