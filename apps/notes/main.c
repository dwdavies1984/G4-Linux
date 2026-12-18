/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-notes: G4 Linux's Notes.
 *
 *   g4-notes            the Notes window (the one already open, if there is one)
 *   g4-notes --new      with a new note in it
 *
 * One Notes runs at a time: a second hands over to the first (D-Bus) and exits. */
#include "notes.h"
#include "linger.h"

#include <stdio.h>

static gboolean new_note;

static void on_startup(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	notes_startup();
}

static void on_activate(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	notes_activate();
}

static void on_shutdown(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	notes_shutdown();
}

static int on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer u)
{
	(void)u;
	GVariantDict *opts = g_application_command_line_get_options_dict(cl);
	g_application_activate(app);
	if (g_variant_dict_contains(opts, "new"))
		notes_new_note();
	return 0;
}

static gint on_local_options(GApplication *app, GVariantDict *opts, gpointer u)
{
	(void)app; (void)u;
	if (g_variant_dict_contains(opts, "version")) {
		printf("Notes %s (g4-notes), for G4 Linux\n", NOTES_VERSION);
		return 0;
	}
	return -1;
}

/* Is there a session bus to find the Notes already running? Without one, GLib would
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
	/* WM_CLASS ("g4-notes", "Notes"): the menu bar calls it Notes. */
	g_set_prgname("g4-notes");
	g_set_application_name("Notes");
	gdk_set_program_class("Notes");

	gboolean unique = have_session_bus() && !g_getenv("G4_NOTES_NO_UNIQUE");
	notes_app = gtk_application_new(NOTES_APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE |
					(unique ? G_APPLICATION_DEFAULT_FLAGS : G_APPLICATION_NON_UNIQUE));
	static const GOptionEntry options[] = {
		{"new", 'n', 0, G_OPTION_ARG_NONE, &new_note, "Start a new note", NULL},
		{"version", 'v', 0, G_OPTION_ARG_NONE, NULL, "Show Notes' version", NULL},
		{NULL, 0, 0, 0, NULL, NULL, NULL},
	};
	g_application_add_main_option_entries(G_APPLICATION(notes_app), options);
	g_application_set_option_context_summary(G_APPLICATION(notes_app),
		"Notes: G4 Linux's notes, kept in ~/.local/share/g4linux/notes.");
	g_signal_connect(notes_app, "handle-local-options", G_CALLBACK(on_local_options), NULL);
	linger_install(notes_app, notes_quit);  /* open for five minutes after the last window (linger.h) */
	g_signal_connect(notes_app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(notes_app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(notes_app, "command-line", G_CALLBACK(on_command_line), NULL);
	g_signal_connect(notes_app, "shutdown", G_CALLBACK(on_shutdown), NULL);
	int status = g_application_run(G_APPLICATION(notes_app), argc, argv);
	g_object_unref(notes_app);
	return status;
}
