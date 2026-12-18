/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-text: G4 Linux's Text.
 *
 *   g4-text [FILE...]    opens each file in its own window; with none, a new document
 *
 * The first g4-text stays running and draws every window; each later one hands its
 * files to it over D-Bus (GApplication's "open") and exits. */
#include "text.h"
#include "linger.h"

#include <stdio.h>

GtkApplication *text_app;
gint64 text_started;

static void on_startup(GApplication *app, gpointer data)
{
	(void)app; (void)data;
	text_startup();
}

static void on_activate(GApplication *app, gpointer data)
{
	(void)app; (void)data;
	text_new_window();
}

static void on_open(GApplication *app, GFile **files, gint n, const char *hint, gpointer data)
{
	(void)app; (void)hint; (void)data;
	for (int i = 0; i < n; i++)
		text_open(files[i]);
}

static gint on_local_options(GApplication *app, GVariantDict *opts, gpointer data)
{
	(void)app; (void)data;
	if (g_variant_dict_contains(opts, "version")) {
		printf("Text %s (g4-text), for G4 Linux\n", TEXT_VERSION);
		return 0;
	}
	return -1;
}

/* Is there a session bus to find the running Text on? Without one, GLib would try to
 * start one (dbus-launch), which is slow and leaves it behind. */
static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int main(int argc, char **argv)
{
	text_started = g_get_monotonic_time();
	/* WM_CLASS ("g4-text", "Text"): the menu bar calls it Text. (Set again once GTK
	 * has started, in text_startup, in case starting resets it.) */
	g_set_prgname("g4-text");
	g_set_application_name("Text");
	gdk_set_program_class("Text");

	gboolean unique = have_session_bus() && !g_getenv("G4_TEXT_NO_UNIQUE");
	text_app = gtk_application_new(TEXT_APP_ID, G_APPLICATION_HANDLES_OPEN |
				       (unique ? G_APPLICATION_DEFAULT_FLAGS : G_APPLICATION_NON_UNIQUE));
	static const GOptionEntry options[] = {
		{"version", 'v', 0, G_OPTION_ARG_NONE, NULL, "Show Text's version", NULL},
		{NULL, 0, 0, 0, NULL, NULL, NULL},
	};
	g_application_add_main_option_entries(G_APPLICATION(text_app), options);
	g_application_set_option_context_parameter_string(G_APPLICATION(text_app), "[FILE…]");
	g_application_set_option_context_summary(G_APPLICATION(text_app),
		"Text: G4 Linux's text editor. Opens each FILE in its own window (a FILE that\n"
		"doesn't exist yet is made when saved); with none, a new document.");
	g_signal_connect(text_app, "handle-local-options", G_CALLBACK(on_local_options), NULL);
	linger_install(text_app, text_quit);    /* open for five minutes after the last window (linger.h) */
	g_signal_connect(text_app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(text_app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(text_app, "open", G_CALLBACK(on_open), NULL);
	int status = g_application_run(G_APPLICATION(text_app), argc, argv);
	g_object_unref(text_app);
	return status;
}
