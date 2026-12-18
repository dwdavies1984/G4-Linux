/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-calculator: G4 Linux's Calculator.
 *
 *   g4-calculator [--basic | --scientific | --programmer]
 *
 * The first g4-calculator stays running; a later one brings its window to the front
 * (over D-Bus) and exits, rather than starting GTK again, which takes a second or
 * more on a G4. */
#include "calculator.h"
#include "linger.h"

#include <stdio.h>
#include <string.h>

static void usage(void)
{
	printf("Usage: g4-calculator [--basic | --scientific | --programmer]\n"
	       "A calculator: basic, scientific or for programmers, with a paper tape.\n\n"
	       "  -b, --basic        the basic calculator\n"
	       "  -s, --scientific   the scientific calculator\n"
	       "  -p, --programmer   the programmer's calculator\n"
	       "      --self-test    check the sums, and exit (no window)\n"
	       "      --version      say which version this is\n");
}

static int on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer data)
{
	(void)app;
	(void)data;
	int argc;
	char **argv = g_application_command_line_get_arguments(cl, &argc);
	int mode = -1;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "-b") || !strcmp(a, "--basic"))
			mode = MODE_BASIC;
		else if (!strcmp(a, "-s") || !strcmp(a, "--scientific"))
			mode = MODE_SCIENTIFIC;
		else if (!strcmp(a, "-p") || !strcmp(a, "--programmer"))
			mode = MODE_PROGRAMMER;
		else
			g_application_command_line_printerr(cl, "g4-calculator: unknown option %s\n", a);
	}
	g_strfreev(argv);
	calc_window_present();
	if (mode >= 0)
		calc_window_set_mode(mode);
	return 0;
}

static void on_startup(GApplication *app, gpointer data)
{
	(void)app;
	(void)data;
	gdk_set_program_class("Calculator");    /* again, in case starting GTK reset it */
	calc_startup();
}

static void on_activate(GApplication *app, gpointer data)
{
	(void)app;
	(void)data;
	calc_window_present();
}

/* Is there a session bus to find the running Calculator on? Without one, GLib would
 * try to start one (dbus-launch), which is slow and leaves it behind. */
static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			usage();
			return 0;
		}
		if (!strcmp(argv[i], "--version")) {
			printf("Calculator %s (g4-calculator), for G4 Linux\n", CALC_VERSION);
			return 0;
		}
		if (!strcmp(argv[i], "--self-test"))
			return calc_self_test();
	}
	/* WM_CLASS ("g4-calculator", "Calculator"): the menu bar calls it Calculator. */
	g_set_prgname("g4-calculator");
	g_set_application_name("Calculator");
	gdk_set_program_class("Calculator");
	gboolean unique = have_session_bus() && !g_getenv("G4_CALCULATOR_NO_UNIQUE");
	calc_app = gtk_application_new(CALC_APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE |
						    (unique ? 0 : G_APPLICATION_NON_UNIQUE));
	linger_install(calc_app, NULL);         /* open for five minutes after the last window (linger.h) */
	g_signal_connect(calc_app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(calc_app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(calc_app, "command-line", G_CALLBACK(on_command_line), NULL);
	int status = g_application_run(G_APPLICATION(calc_app), argc, argv);
	g_object_unref(calc_app);
	return status;
}
