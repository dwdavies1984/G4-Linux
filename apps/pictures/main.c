/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-pictures: G4 Linux's picture viewer.
 *
 *   g4-pictures [--fullscreen | --slideshow | --markup] [FILE | FOLDER]...
 *
 * A PDF opens in a window of its own, as Preview's (the PDF part, pdf.so, is loaded
 * then, and only then).
 *
 * The first g4-pictures stays running and shows every Pictures window; each later one
 * passes its command line to it (over D-Bus) and exits, which takes a moment where
 * starting GTK afresh would take a second or more on a G4. */
#include "pictures.h"

#include <stdio.h>
#include <string.h>

GtkApplication *pics_app;
gint64 pics_started;

static void usage(void)
{
	printf("Usage: g4-pictures [--fullscreen | --slideshow | --markup] [FILE | FOLDER]...\n"
	       "Show pictures and PDFs. One picture opens with the others in its folder beside it.\n\n"
	       "  -f, --fullscreen   start in full screen\n"
	       "  -s, --slideshow    start a slideshow\n"
	       "  -m, --markup       open straight into Markup (draw, write, sign, crop, turn)\n"
	       "      --version      say which version this is\n");
}

static int on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer data)
{
	(void)app;
	(void)data;
	int argc;
	char **argv = g_application_command_line_get_arguments(cl, &argc);
	GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
	gboolean full = FALSE, slides = FALSE, markup = FALSE, opts = TRUE;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (opts && !strcmp(a, "--")) {
			opts = FALSE;
		} else if (opts && (!strcmp(a, "-f") || !strcmp(a, "--fullscreen"))) {
			full = TRUE;
		} else if (opts && (!strcmp(a, "-s") || !strcmp(a, "--slideshow"))) {
			slides = TRUE;
		} else if (opts && (!strcmp(a, "-m") || !strcmp(a, "--markup"))) {
			markup = TRUE;
		} else if (opts && a[0] == '-' && a[1]) {
			g_application_command_line_printerr(cl, "g4-pictures: unknown option %s\n", a);
		} else {
			g_ptr_array_add(files, g_application_command_line_create_file_for_arg(cl, a));
		}
	}
	pics_open(files, full, slides, markup);
	g_ptr_array_unref(files);
	g_strfreev(argv);
	return 0;
}

static void on_startup(GApplication *app, gpointer data)
{
	(void)app;
	(void)data;
	gdk_set_program_class("Pictures");    /* again, in case starting GTK reset it */
	settings_load();
	pics_startup();
}

/* Started some other way (D-Bus activation): the Open dialog, as with no files. */
static void on_activate(GApplication *app, gpointer data)
{
	(void)app;
	(void)data;
	if (!pics_has_windows())
		pics_open_dialog(NULL);
}

/* Is there a session bus to find the running Pictures on? Without one, GLib would try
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
	pics_started = g_get_monotonic_time();
	for (int i = 1; i < argc && strcmp(argv[i], "--"); i++) {
		if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			usage();
			return 0;
		}
		if (!strcmp(argv[i], "--version")) {
			printf("Pictures %s (g4-pictures), for G4 Linux\n", PICS_VERSION);
			return 0;
		}
	}
	/* WM_CLASS ("g4-pictures", "Pictures"): the menu bar calls it Pictures. */
	g_set_prgname("g4-pictures");
	g_set_application_name("Pictures");
	gdk_set_program_class("Pictures");
	gboolean unique = have_session_bus() && !g_getenv("G4_PICTURES_NO_UNIQUE");
	pics_app = gtk_application_new(PICS_APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE |
						     (unique ? 0 : G_APPLICATION_NON_UNIQUE));
	g_signal_connect(pics_app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(pics_app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(pics_app, "command-line", G_CALLBACK(on_command_line), NULL);
	int status = g_application_run(G_APPLICATION(pics_app), argc, argv);
	g_object_unref(pics_app);
	return status;
}
