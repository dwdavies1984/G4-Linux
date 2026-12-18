/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-terminal: G4 Linux's Terminal.
 *
 * The first g4-terminal stays running and draws every Terminal window; each later one
 * passes its command line, working directory and environment to it (the "open"
 * action, over D-Bus) and exits, which takes a moment where starting GTK and VTE
 * afresh would take a second or more on a G4. */
#include "terminal.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

GtkApplication *term_app;
gint64 term_started;

static void on_open(GSimpleAction *action, GVariant *v, gpointer data)
{
	(void)action; (void)data;
	char **argv = NULL, **env = NULL;
	char *cwd = NULL;
	g_variant_get(v, "(^aay^ay^aay)", &argv, &cwd, &env);
	g_autoptr(GError) err = NULL;
	Request *r = request_parse(argv, &err);
	if (r)
		term_open(r, cwd, env);
	else
		g_printerr("g4-terminal: %s\n", err->message);
	request_free(r);
	g_strfreev(argv);
	g_strfreev(env);
	g_free(cwd);
}

static void on_startup(GApplication *app, gpointer data)
{
	(void)app; (void)data;
	term_startup();
}

/* Started some other way (D-Bus activation): a window, as Terminal opens with. */
static void on_activate(GApplication *app, gpointer data)
{
	(void)app; (void)data;
	if (!term_has_windows()) {
		g_auto(GStrv) env = g_get_environ();
		term_new_window(g_get_home_dir(), env);
	}
}

/* Is there a session bus to find the running Terminal on? Without one, GLib would try
 * to start one (dbus-launch), which is slow and leaves it behind. */
static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int main(int argc, char **argv)
{
	(void)argc;
	term_started = g_get_monotonic_time();
	g_autoptr(GError) err = NULL;
	profiles_init();
	Request *r = request_parse(argv + 1, &err);
	if (!r) {
		fprintf(stderr, "g4-terminal: %s\n", err->message);
		return 2;
	}
	if (r->help || r->version) {
		if (r->help)
			print_usage();
		else
			printf("Terminal %s (g4-terminal), for G4 Linux\n", TERM_VERSION);
		request_free(r);
		return 0;
	}
	gboolean unique = !r->non_unique && have_session_bus();
	request_free(r);

	/* WM_CLASS ("g4-terminal", "Terminal"): the menu bar calls it Terminal. (Set
	 * again once GTK has started, in term_startup, in case starting resets it.) */
	g_set_prgname("g4-terminal");
	g_set_application_name("Terminal");
	gdk_set_program_class("Terminal");
	term_app = gtk_application_new(TERM_APP_ID,
				       unique ? G_APPLICATION_DEFAULT_FLAGS : G_APPLICATION_NON_UNIQUE);
	GSimpleAction *open = g_simple_action_new("open", G_VARIANT_TYPE("(aayayaay)"));
	g_signal_connect(open, "activate", G_CALLBACK(on_open), NULL);
	g_action_map_add_action(G_ACTION_MAP(term_app), G_ACTION(open));
	g_object_unref(open);
	g_signal_connect(term_app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(term_app, "activate", G_CALLBACK(on_activate), NULL);

	if (!g_application_register(G_APPLICATION(term_app), NULL, &err)) {
		fprintf(stderr, "g4-terminal: %s\n", err->message);
		return 1;
	}

	g_autofree char *cwd = g_get_current_dir();
	g_auto(GStrv) env = g_get_environ();
	g_action_group_activate_action(G_ACTION_GROUP(term_app), "open",
				       g_variant_new("(^aay^ay^aay)", argv + 1, cwd, env));

	if (g_application_get_is_remote(G_APPLICATION(term_app))) {
		/* The running Terminal has it: see that the message has gone, and finish
		 * (leaving the D-Bus name to it: no unregistering). */
		GDBusConnection *bus = g_application_get_dbus_connection(G_APPLICATION(term_app));
		if (bus)
			g_dbus_connection_flush_sync(bus, NULL, NULL);
		return 0;
	}
	int status = g_application_run(G_APPLICATION(term_app), 0, NULL);
	g_object_unref(term_app);
	return status;
}
