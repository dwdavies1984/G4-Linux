/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-archive: G4 Linux's Archive Utility.
 *
 *   g4-archive ARCHIVE...              expand each, beside itself
 *   g4-archive --compress PATH...      make a .zip of them, beside them
 *   g4-archive                         choose archives to expand (or things to compress)
 *
 * The first g4-archive stays running until its last job is done, and each later one
 * hands it its command line (over D-Bus) and exits, so archives opened together from
 * Files share one progress window. */
#include "arc.h"

#include <glib-unix.h>
#include <langinfo.h>
#include <signal.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>

GtkApplication *arc_app;

static void usage(void)
{
	printf("Usage: g4-archive [--compress] PATH...\n"
	       "Expand archives beside themselves, or compress files and folders into a .zip.\n\n"
	       "  -c, --compress   make a .zip of the PATHs (one item: NAME.zip; several: Archive.zip)\n"
	       "  -x, --expand     expand the archives (what happens without either)\n"
	       "      --version    say which version this is\n\n"
	       "Reads zip, tar (.tar.gz, .tgz, .tar.bz2, .tar.xz, .tar.zst, .tar.lz4), 7z, RAR, cpio,\n"
	       "ISO, cab, LHA, xar and single compressed files (.gz, .bz2, .xz, .zst, .lz4, .Z);\n"
	       "the classic Mac's StuffIt 1.5 to 5 (.sit, .sea), Compact Pro (.cpt), BinHex (.hqx),\n"
	       "MacBinary (.bin), AppleSingle and HFS disk images (DiskCopy 4.2 .image, .img, .dsk,\n"
	       ".toast), keeping resource forks in \"._\" files; modern disk images (.dmg) with 7-Zip;\n"
	       "StuffIt X (.sitx) with The Unarchiver's unar%s.\n", have_unar() ? "" : " (not installed)");
}

static int on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer data)
{
	(void)app;
	(void)data;
	int argc;
	char **argv = g_application_command_line_get_arguments(cl, &argc);
	GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
	gboolean compress = FALSE, opts = TRUE;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (opts && !strcmp(a, "--")) {
			opts = FALSE;
		} else if (opts && (!strcmp(a, "-c") || !strcmp(a, "--compress"))) {
			compress = TRUE;
		} else if (opts && (!strcmp(a, "-x") || !strcmp(a, "--expand"))) {
			compress = FALSE;
		} else if (opts && a[0] == '-' && a[1]) {
			g_application_command_line_printerr(cl, "g4-archive: unknown option %s\n", a);
		} else {
			g_autoptr(GFile) f = g_application_command_line_create_file_for_arg(cl, a);
			char *p = g_file_get_path(f);
			if (p && (g_file_test(p, G_FILE_TEST_EXISTS) || g_file_test(p, G_FILE_TEST_IS_SYMLINK)))
				g_ptr_array_add(paths, p);
			else {
				g_application_command_line_printerr(cl, "g4-archive: %s: no such file\n", a);
				g_free(p);
			}
		}
	}
	if (!paths->len && compress) {
		arc_compress_dialog();
	} else if (!paths->len && argc <= 1) {
		arc_open_dialog();
	} else if (compress && paths->len) {
		g_ptr_array_add(paths, NULL);
		arc_add_job(job_new(JOB_COMPRESS, (char **)paths->pdata));
	} else {
		for (guint i = 0; i < paths->len; i++) {
			char *one[] = {paths->pdata[i], NULL};
			arc_add_job(job_new(JOB_EXPAND, one));
		}
	}
	g_ptr_array_unref(paths);
	g_strfreev(argv);
	return 0;
}

static gboolean on_signal(gpointer data)
{
	(void)data;
	arc_stop_all();
	return G_SOURCE_CONTINUE;
}

static void on_startup(GApplication *app, gpointer data)
{
	(void)app;
	(void)data;
	gdk_set_program_class("Archive Utility");     /* again, in case starting GTK reset it */
	arc_startup();
	/* Logging out (or kill) stops the jobs, which take their half-made folders with them. */
	g_unix_signal_add(SIGTERM, on_signal, NULL);
	g_unix_signal_add(SIGINT, on_signal, NULL);
	g_unix_signal_add(SIGHUP, on_signal, NULL);
}

/* Started some other way (D-Bus activation): as with nothing to open. */
static void on_activate(GApplication *app, gpointer data)
{
	(void)app;
	(void)data;
	arc_open_dialog();
}

/* Is there a session bus to find the running Archive Utility on? Without one, GLib
 * would try to start one (dbus-launch), which is slow and leaves it behind. */
static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int main(int argc, char **argv)
{
	for (int i = 1; i < argc && strcmp(argv[i], "--"); i++) {
		if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			usage();
			return 0;
		}
		if (!strcmp(argv[i], "--version")) {
			printf("Archive Utility %s (g4-archive), for G4 Linux\n", ARC_VERSION);
			return 0;
		}
	}
	/* Names in archives are turned into the system's, which is UTF-8 on G4 Linux;
	 * started without a locale (from a script, say), still UTF-8. */
	setlocale(LC_ALL, "");
	if (strcmp(nl_langinfo(CODESET), "UTF-8"))
		setlocale(LC_CTYPE, "C.UTF-8");
	/* WM_CLASS ("g4-archive", "Archive Utility"): the menu bar calls it Archive Utility. */
	g_set_prgname("g4-archive");
	g_set_application_name("Archive Utility");
	gdk_set_program_class("Archive Utility");
	gboolean unique = have_session_bus() && !g_getenv("G4_ARCHIVE_NO_UNIQUE");
	arc_app = gtk_application_new(ARC_APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE |
					      (unique ? 0 : G_APPLICATION_NON_UNIQUE));
	g_signal_connect(arc_app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(arc_app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(arc_app, "command-line", G_CALLBACK(on_command_line), NULL);
	int status = g_application_run(G_APPLICATION(arc_app), argc, argv);
	g_object_unref(arc_app);
	return status;
}
