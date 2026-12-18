/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-today: Notification Center's Today view.
 *
 *   g4-today --toggle          open it, or close it if it's open (the menu bar's button)
 *   g4-today --show | --hide
 *   g4-today --notifications   open it at the Notifications tab
 *   g4-today --daemon          stay running with the panel made but hidden, so it opens
 *                              at once; asleep meanwhile (no timers, nothing read)
 *
 * With a g4-today already running (the session's --daemon), the others just ask it, over
 * the session bus (GApplication's org.freedesktop.Application on /org/g4linux/Today),
 * without starting GTK. Without one, the asking g4-today opens the panel itself and
 * quits when it closes.
 *
 * G4_TODAY_TIMING=1 says how long the panel took to be drawn after it was asked for. */
#include "today.h"

#include <locale.h>
#include <stdio.h>
#include <string.h>

static gboolean opt_toggle, opt_show, opt_hide, opt_notes, opt_daemon, opt_version;
static gint64 started;

static void act(GSimpleAction *a, GVariant *p, gpointer u)
{
	(void)p; (void)u;
	const char *name = g_action_get_name(G_ACTION(a));
	/* (the first, from main(), counts from the start; each later one from now) */
	static gboolean first = TRUE;
	if (g_getenv("G4_TODAY_TIMING") && !(first && timing_from))
		timing_from = g_get_monotonic_time();
	first = FALSE;
	if (!strcmp(name, "toggle"))
		panel_toggle();
	else if (!strcmp(name, "show"))
		panel_show();
	else if (!strcmp(name, "hide"))
		panel_hide();
	else if (!strcmp(name, "notifications")) {
		panel_show();
		panel_tab(1);
	} else if (!strcmp(name, "daemon") && !keep_running) {
		/* (a --daemon started while one opened from the menu bar was out: this one
		 * stays, then, rather than quitting when it closes) */
		keep_running = TRUE;
		g_application_hold(G_APPLICATION(app));
	}
}

static void on_startup(GApplication *a, gpointer u)
{
	(void)u;
	static const GActionEntry acts[] = {
		{.name = "toggle", .activate = act}, {.name = "show", .activate = act},
		{.name = "hide", .activate = act}, {.name = "notifications", .activate = act},
		{.name = "daemon", .activate = act},
	};
	g_action_map_add_action_entries(G_ACTION_MAP(a), acts, G_N_ELEMENTS(acts), NULL);
	gdk_set_program_class("Today");
	tset_load();
	if (keep_running) {
		g_application_hold(a);
		panel_build();
	}
}

static void on_activate(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	/* (asked with nothing: as --toggle) */
}

/* The quick way: ask the running one, without starting GTK. TRUE if it answered. */
static gboolean ask_running(const char *action)
{
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	if (!bus)
		return FALSE;
	GVariant *v = g_dbus_connection_call_sync(bus, TODAY_APP_ID, "/org/g4linux/Today", "org.freedesktop.Application",
						  "ActivateAction", g_variant_new("(sava{sv})", action, NULL, NULL), NULL,
						  G_DBUS_CALL_FLAGS_NO_AUTO_START, 2000, NULL, NULL);
	g_object_unref(bus);
	if (!v)
		return FALSE;
	g_variant_unref(v);
	return TRUE;
}

int main(int argc, char **argv)
{
	started = g_get_monotonic_time();
	setlocale(LC_ALL, "");
	/* Local files only (the forecast comes by libsoup): no GVfs, whose first use would
	 * start its daemon. Then unset, so the programs it opens have theirs. */
	g_setenv("GIO_USE_VFS", "local", TRUE);
	g_vfs_get_default();
	g_unsetenv("GIO_USE_VFS");
	g_set_prgname("g4-today");
	g_set_application_name("Today");
	static const GOptionEntry entries[] = {
		{"toggle", 0, 0, G_OPTION_ARG_NONE, &opt_toggle, "Open the panel, or close it if it's open", NULL},
		{"show", 0, 0, G_OPTION_ARG_NONE, &opt_show, "Open the panel", NULL},
		{"hide", 0, 0, G_OPTION_ARG_NONE, &opt_hide, "Close the panel", NULL},
		{"notifications", 0, 0, G_OPTION_ARG_NONE, &opt_notes, "Open it at the Notifications tab", NULL},
		{"daemon", 0, 0, G_OPTION_ARG_NONE, &opt_daemon, "Stay running, the panel made but hidden", NULL},
		{"version", 'v', 0, G_OPTION_ARG_NONE, &opt_version, "Show Today's version", NULL},
		{NULL, 0, 0, 0, NULL, NULL, NULL},
	};
	GOptionContext *ctx = g_option_context_new(NULL);
	g_option_context_set_summary(ctx, "Today: Notification Center's Today view, for G4 Linux.");
	g_option_context_add_main_entries(ctx, entries, NULL);
	GError *err = NULL;
	if (!g_option_context_parse(ctx, &argc, &argv, &err)) {
		g_printerr("g4-today: %s\n", err->message);
		return 2;
	}
	g_option_context_free(ctx);
	if (opt_version) {
		printf("Today %s (g4-today), for G4 Linux\n", TODAY_VERSION);
		return 0;
	}
	const char *action = opt_daemon ? "daemon" : opt_hide ? "hide" : opt_show ? "show" : opt_notes ? "notifications" : "toggle";
	if (ask_running(action))
		return 0;
	if (opt_hide)
		return 0;               /* nothing running: nothing to close */
	if (g_getenv("G4_TODAY_TIMING") && !opt_daemon)
		timing_from = started;
	keep_running = opt_daemon;
	app = gtk_application_new(TODAY_APP_ID, G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
	if (!g_application_register(G_APPLICATION(app), NULL, &err)) {
		g_printerr("g4-today: %s\n", err->message);
		return 1;
	}
	if (g_application_get_is_remote(G_APPLICATION(app))) {
		/* (another started meanwhile) */
		g_action_group_activate_action(G_ACTION_GROUP(app), action, NULL);
		return 0;
	}
	if (!opt_daemon)
		g_action_group_activate_action(G_ACTION_GROUP(app), action, NULL);
	int status = g_application_run(G_APPLICATION(app), 0, NULL);
	g_object_unref(app);
	return status;
}
