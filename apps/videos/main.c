/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-videos: Videos, G4 Linux's video player (QuickTime Player's spirit) and its library
 * (the TV app's).
 *
 *   g4-videos                        the library
 *   g4-videos FILE...                each in a player window
 *   g4-videos --thumbnail IN OUT N   (thumbs.c's helper) a frame of IN, N pixels, to OUT
 *   g4-videos --self-test            check the times' words, where-you-stopped, names
 *   g4-videos --discs                what the drives hold (a DVD, an audio CD), as the
 *                                    library sees it
 *
 * G4_VIDEOS_TIMING=1 says how long it took to show or start playing, which renderer it
 * chose, and, as each player closes, how its frames went.
 */
#include "videos.h"

#include <glib/gstdio.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

GtkApplication *app;
gint64 timing_from;

static int passed, failed;

static void check(gboolean ok, const char *what)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (ok)
		passed++;
	else
		failed++;
}

static int self_test(void)
{
	g_autofree char *a = time_words(65, FALSE), *b = time_words(3723, FALSE), *c = time_words(59.6, TRUE);
	check(!strcmp(a, "1:05") && !strcmp(b, "1:02:03") && !strcmp(c, "0:01:00"), "Times in words: 1:05, 1:02:03");
	g_autofree char *disc = g_dir_make_tmp("g4-videos-dvd-XXXXXX", NULL);
	g_autofree char *ts = g_build_filename(disc, "VIDEO_TS", NULL);
	g_mkdir(ts, 0755);
	check(is_dvd(disc) && is_dvd(ts) && is_dvd("/dev/sr0") && !is_dvd("/tmp"), "A DVD: a disc, or a folder with VIDEO_TS");
	g_rmdir(ts);
	g_rmdir(disc);
	check(is_video_name("Screen Recording 2026-12-15 at 19.42.10.mp4") && is_video_name("DVD.VOB") && !is_video_name("memo.opus") &&
		      is_audio_name("Memo 1.opus") && !is_video_name(".hidden.mp4"),
	      "Videos and sound known by their names");
	g_autofree char *dir = g_dir_make_tmp("g4-videos-test-XXXXXX", NULL);
	g_setenv("XDG_DATA_HOME", dir, TRUE);
	g_autofree char *file = g_build_filename(dir, "film.mp4", NULL);
	g_file_set_contents(file, "x", 1, NULL);
	store_seen(file, 100, 1);
	store_set_position(file, 1234.5, 3600);
	check(store_resume_at(file) == 1234.5, "Where you stopped is kept");
	store_set_position(file, 3590, 3600);
	check(store_resume_at(file) == 0 && store_get(file)->finished, "Stopped near the end: finished, and from the start next time");
	store_set_position(file, 4, 3600);
	check(store_resume_at(file) == 0, "Stopped in the first ten seconds: from the start");
	store_set_position(file, 600, 3600);
	store_save();
	g_autofree char *saved = NULL;
	g_autofree char *info = store_info_file();
	check(g_file_get_contents(info, &saved, NULL, NULL) && strstr(saved, "position=600"), "...written down");
	store_seen(file, 200, 1);
	check(store_resume_at(file) == 0, "The file changed: from the start");
	g_autofree char *th = thumbs_cache_file("/home/someone/Videos/A film.mp4", TRUE);
	g_autofree char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, "file:///home/someone/Videos/A%20film.mp4", -1);
	check(th && strstr(th, md5) && strstr(th, "/thumbnails/large/"), "Thumbnails named as Files and Photos name them");
	/* (this run's own scratch: only what it made) */
	g_remove(info);
	g_autofree char *d1 = g_path_get_dirname(info), *d2 = g_path_get_dirname(d1);
	g_rmdir(d1);
	g_rmdir(d2);
	g_remove(file);
	g_rmdir(dir);
	printf("%d passed, %d failed\n", passed, failed);
	return failed ? 1 : 0;
}

static void on_startup(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	/* mpv refuses to start unless numbers are read the C way (a point for decimals);
	 * GTK has just set the person's own (en_NZ's is a point too, but not everyone's). */
	setlocale(LC_NUMERIC, "C");
	gdk_set_program_class("Videos");
	vset_load();
	store_load();
	thumbs_init();
	videos_menus_install();
}

static void on_activate(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	library_show();
}

static void on_open(GApplication *a, GFile **files, int n, const char *hint, gpointer u)
{
	(void)a; (void)hint; (void)u;
	for (int i = 0; i < n; i++) {
		/* (a file's path; an address, a cdda:// disc, as it's written) */
		g_autofree char *path = g_file_get_path(files[i]);
		g_autofree char *uri = path ? NULL : g_file_get_uri(files[i]);
		if (path || uri)
			player_open(path ? path : uri);
	}
}

int main(int argc, char **argv)
{
	if (g_getenv("G4_VIDEOS_TIMING"))
		timing_from = g_get_monotonic_time();
	setlocale(LC_ALL, "");
	if (argc == 5 && !strcmp(argv[1], "--thumbnail")) {
		setlocale(LC_NUMERIC, "C");   /* (mpv asks for it) */
		return thumbnail_main(argv[2], argv[3], atoi(argv[4]));
	}
	if (argc == 2 && !strcmp(argv[1], "--self-test"))
		return self_test();
	if (argc == 2 && !strcmp(argv[1], "--discs")) {
		/* (what the drives hold, as the library sees it) */
		g_autoptr(GPtrArray) d = disc_list();
		for (guint i = 0; i < d->len; i++) {
			Disc *x = d->pdata[i];
			printf("%s\t%s\t%s\n", x->dev, x->kind == DISC_DVD ? "DVD" : "audio CD", x->label);
		}
		if (!d->len)
			printf("no disc\n");
		return 0;
	}
	if (argc == 2 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-v"))) {
		printf("Videos %s (g4-videos), for G4 Linux\n", VIDEOS_VERSION);
		return 0;
	}
	/* Local files only: no GVfs, whose first use would start its daemon. Then unset, so
	 * the programs it opens have theirs. */
	g_setenv("GIO_USE_VFS", "local", TRUE);
	g_vfs_get_default();
	g_unsetenv("GIO_USE_VFS");
	g_set_prgname("g4-videos");
	g_set_application_name("Videos");
	app = gtk_application_new(VIDEOS_APP_ID, G_APPLICATION_HANDLES_OPEN);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
	int status = g_application_run(G_APPLICATION(app), argc, argv);
	store_save();
	g_object_unref(app);
	return status;
}
