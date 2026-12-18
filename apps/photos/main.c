/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-photos: Photos, G4 Linux's photo library.
 *
 *   g4-photos                    the library
 *   g4-photos --import FOLDER    Import, from a camera's card (or any folder)
 *   g4-photos --index            bring the index up to date, then quit (no window)
 *   g4-photos --self-test        check EXIF in both byte orders, the thumbnail cache's
 *                                names (Files'), turning without loss, the index
 *
 * G4_PHOTOS_TIMING=1 says how long the grid took to show, how long indexing took, and,
 * at the end, how long frames took to draw.
 */
#include "photos.h"
#include "db.h"

#include <glib/gstdio.h>
#include <locale.h>
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static gboolean opt_self_test, opt_version, opt_index;



/* ---- The self-test ---- */

static int passed, failed;

static void check(gboolean ok, const char *what)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (ok)
		passed++;
	else
		failed++;
}

static void w16(guint8 *b, gsize at, guint v, gboolean be)
{
	b[at + (be ? 0 : 1)] = (guint8)(v >> 8);
	b[at + (be ? 1 : 0)] = (guint8)v;
}

static void w32(guint8 *b, gsize at, guint32 v, gboolean be)
{
	for (int i = 0; i < 4; i++)
		b[at + (be ? i : 3 - i)] = (guint8)(v >> (24 - 8 * i));
}

static void entry(guint8 *b, gsize at, guint tag, guint type, guint32 count, guint32 value, gboolean be)
{
	w16(b, at, tag, be);
	w16(b, at + 2, type, be);
	w32(b, at + 4, count, be);
	if (type == 3 && count == 1) {
		w16(b, at + 8, value, be);   /* (a short, left-justified in the field) */
		b[at + 10] = b[at + 11] = 0;
	} else
		w32(b, at + 8, value, be);
}

static void rat(guint8 *b, gsize at, guint32 n, guint32 d, gboolean be)
{
	w32(b, at, n, be);
	w32(b, at + 4, d, be);
}

/* A camera's EXIF, as a Canon (II) or a Nikon (MM) writes it. */
static gsize make_tiff(guint8 *b, gboolean be)
{
	memset(b, 0, 400);
	b[0] = b[1] = be ? 'M' : 'I';
	w16(b, 2, 42, be);
	w32(b, 4, 8, be);
	w16(b, 8, 5, be);
	entry(b, 10, 0x010F, 2, 6, 74, be);
	entry(b, 22, 0x0110, 2, 15, 80, be);
	entry(b, 34, 0x0112, 3, 1, 6, be);
	entry(b, 46, 0x8769, 4, 1, 96, be);
	entry(b, 58, 0x8825, 4, 1, 262, be);
	memcpy(b + 74, "Canon", 6);
	memcpy(b + 80, "EOS 5D Mark IV", 15);
	w16(b, 96, 7, be);
	entry(b, 98, 0x829A, 5, 1, 186, be);
	entry(b, 110, 0x829D, 5, 1, 194, be);
	entry(b, 122, 0x8827, 3, 1, 200, be);
	entry(b, 134, 0x9003, 2, 20, 210, be);
	entry(b, 146, 0x9011, 2, 7, 230, be);
	entry(b, 158, 0x920A, 5, 1, 202, be);
	entry(b, 170, 0xA434, 2, 24, 238, be);
	rat(b, 186, 1, 250, be);
	rat(b, 194, 56, 10, be);
	rat(b, 202, 35, 1, be);
	memcpy(b + 210, "2026:12:17 09:41:05", 20);
	memcpy(b + 230, "+13:00", 7);
	memcpy(b + 238, "EF24-70mm f/2.8L II USM", 24);
	w16(b, 262, 6, be);
	entry(b, 264, 1, 2, 2, 0, be);
	b[272] = 'S';
	entry(b, 276, 2, 5, 3, 340, be);
	entry(b, 288, 3, 2, 2, 0, be);
	b[296] = 'E';
	entry(b, 300, 4, 5, 3, 364, be);
	entry(b, 312, 5, 1, 1, 0, be);
	b[320] = 0;
	entry(b, 324, 6, 5, 1, 388, be);
	rat(b, 340, 36, 1, be);
	rat(b, 348, 50, 1, be);
	rat(b, 356, 5460, 100, be);
	rat(b, 364, 174, 1, be);
	rat(b, 372, 45, 1, be);
	rat(b, 380, 4790, 100, be);
	rat(b, 388, 12, 1, be);
	return 396;
}

static gboolean near(double a, double b)
{
	return fabs(a - b) < 1e-4;
}

/* A JPEG with that EXIF, its pixels w x h. */
static char *jpeg_with_exif(const char *dir, const char *name, int w, int h, gboolean be)
{
	g_autoptr(GdkPixbuf) pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, w, h);
	guchar *px = gdk_pixbuf_get_pixels(pb);
	int rs = gdk_pixbuf_get_rowstride(pb);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			guchar *p = px + y * rs + x * 3;
			p[0] = x < w / 2 ? 230 : 20;   /* red at the left, blue at the right */
			p[1] = 30;
			p[2] = x < w / 2 ? 20 : 230;
		}
	g_autofree char *plain = g_build_filename(dir, "plain.jpg", NULL);
	if (!gdk_pixbuf_save(pb, plain, "jpeg", NULL, "quality", "90", NULL))
		return NULL;
	g_autofree char *data = NULL;
	gsize n;
	if (!g_file_get_contents(plain, &data, &n, NULL) || n < 4)
		return NULL;
	guint8 tiff[400];
	gsize tn = make_tiff(tiff, be);
	GByteArray *out = g_byte_array_new();
	g_byte_array_append(out, (const guint8 *)"\xFF\xD8\xFF\xE1", 4);
	guint len = (guint)(2 + 6 + tn);
	guint8 l[2] = {(guint8)(len >> 8), (guint8)len};
	g_byte_array_append(out, l, 2);
	g_byte_array_append(out, (const guint8 *)"Exif\0\0", 6);
	g_byte_array_append(out, tiff, (guint)tn);
	g_byte_array_append(out, (const guint8 *)data + 2, (guint)(n - 2));
	char *f = g_build_filename(dir, name, NULL);
	g_file_set_contents(f, (const char *)out->data, out->len, NULL);
	g_byte_array_unref(out);
	g_remove(plain);
	return f;
}

static int self_test(void)
{
	g_autofree char *dir = g_dir_make_tmp("g4-photos-test-XXXXXX", NULL);
	g_autoptr(GDateTime) want = g_date_time_new_utc(2026, 12, 16, 20, 41, 5);
	for (int be = 0; be < 2; be++) {
		guint8 t[400];
		gsize n = make_tiff(t, be);
		Exif x = {0};
		const char *order = be ? "big-endian (MM, as Nikon's)" : "little-endian (II, as Canon's)";
		g_autofree char *what = g_strdup_printf("EXIF %s: camera, lens, exposure, time and zone, place", order);
		gboolean ok = exif_parse_tiff(t, n, &x, 0) && !strcmp(x.make, "Canon") && !strcmp(x.model, "EOS 5D Mark IV") &&
			      !strcmp(x.lens, "EF24-70mm f/2.8L II USM") && x.orient == 6 && near(x.exposure, 0.004) &&
			      near(x.fnumber, 5.6) && x.iso == 200 && near(x.focal, 35) && x.taken == g_date_time_to_unix(want) &&
			      x.has_gps && near(x.lat, -(36 + 50 / 60.0 + 54.6 / 3600)) && near(x.lon, 174 + 45 / 60.0 + 47.9 / 3600) &&
			      near(x.alt, 12) && x.orient_at == 42 && x.orient_be == be;
		check(ok, what);
	}
	{
		guint8 t[400];
		make_tiff(t, FALSE);
		check(!exif_parse_tiff(t, 7, &(Exif){0}, 0), "EXIF cut short: refused, not read past its end");
		Exif x = {0};
		w32(t, 4, 100000, FALSE);   /* (its first directory far past the end) */
		check(exif_parse_tiff(t, 396, &x, 0) && !x.make[0] && x.taken == 0, "EXIF pointing outside itself: nothing read from there");
	}
	g_autofree char *e1 = exif_exposure_words(1 / 250.0), *e2 = exif_exposure_words(2);
	g_autofree char *pl = exif_place_words(-36.8485, 174.7633);
	check(!strcmp(e1, "1/250 s") && !strcmp(e2, "2 s") && !strcmp(pl, "36.8485° S, 174.7633° E"), "Info's words: exposure and place");
	gboolean round = TRUE;
	for (int o = 1; o <= 8; o++) {
		int r = o;
		for (int k = 0; k < 4; k++)
			r = orient_turned_left(r);
		round &= r == o && orient_turned_left(o) != o;
	}
	check(round, "Four turns left bring every orientation back");

	/* The thumbnail cache: named as Files names them (the MD5 of the file: URI). */
	g_autofree char *tf = thumbs_cache_file("/home/someone/Pictures/A trip/IMG 1.JPG", FALSE);
	g_autofree char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, "file:///home/someone/Pictures/A%20trip/IMG%201.JPG", -1);
	g_autofree char *want_tf = g_strdup_printf("%s/thumbnails/normal/%s.png", g_get_user_cache_dir(), md5);
	check(!g_strcmp0(tf, want_tf), "Thumbnails named as Files names them: ~/.cache/thumbnails/normal/MD5(URI).png");

	/* A real JPEG: its head read, decoded at a fraction, turned without loss. */
	for (int be = 0; be < 2; be++) {
		g_autofree char *f = jpeg_with_exif(dir, be ? "nikon.jpg" : "canon.jpg", 64, 48, be);
		Exif x;
		check(f && exif_read(f, &x) && x.w == 64 && x.h == 48 && x.orient == 6 && !strcmp(x.model, "EOS 5D Mark IV"),
		      be ? "A JPEG's head (MM): size from its frame, EXIF from APP1" : "A JPEG's head (II): size from its frame, EXIF from APP1");
		GdkPixbuf *pb = f ? picture_load(f, 6, 24, 24) : NULL;
		/* Shown turned (orientation 6): 48 x 64 upright, fitted in 24: 18 x 24. */
		check(pb && gdk_pixbuf_get_width(pb) == 18 && gdk_pixbuf_get_height(pb) == 24, "Decoded at a fraction, turned upright, fitted");
		if (pb) {
			/* Turned a quarter right: the left half (red) is now at the top. */
			const guchar *p = gdk_pixbuf_read_pixels(pb);
			check(p[0] > 150 && p[2] < 100, "...the right way up: the picture's left is at the top");
			g_object_unref(pb);
		}
		g_autofree char *jt = g_find_program_in_path("jpegtran");
		if (f && jt) {
			GError *err = NULL;
			gboolean ok = rotate_file(f, &err);
			Exif y;
			ok = ok && exif_read(f, &y);
			check(ok && y.orient == 1 && y.w == 64 && y.h == 48 && !strcmp(y.model, "EOS 5D Mark IV"),
			      "Rotate Left by jpegtran: upright now (orientation 1), the EXIF kept");
			g_clear_error(&err);
		}
	}

	/* The index. */
	g_autofree char *dbf = g_build_filename(dir, "library.db", NULL);
	g_setenv("G4_PHOTOS_DB", dbf, TRUE);
	GError *err = NULL;
	gboolean ok = db_open(&err);
	check(ok, "The index opens (SQLite, WAL)");
	if (ok) {
		Db *d = db_thread_open();
		Exif x = {0};
		x.w = 4000;
		x.h = 3000;
		x.orient = 8;
		x.taken = 1797480000;
		db_begin(d);
		db_put(d, "/p/one.jpg", 100, 5000, &x);
		x.taken = 1797400000;
		db_put(d, "/p/two.jpg", 100, 7000, &x);
		db_commit(d);
		GPtrArray *lib = db_library();
		Photo *first = lib->len == 2 ? lib->pdata[0] : NULL;
		check(first && !strcmp(first->path, "/p/two.jpg") && first->w == 3000 && first->h == 4000,
		      "The library comes oldest first, sized as shown (turned)");
		if (first) {
			db_set_favourite(first->id, TRUE);
			gint64 al = db_album_new("Wallpapers");
			db_album_add(al, first->id);
			db_album_add(al, first->id);
			GArray *ids = db_album_photos(al);
			g_autoptr(GPtrArray) albums = db_albums();
			check(ids->len == 1 && albums->len == 1 && ((Album *)albums->pdata[0])->count == 1, "Albums: added once, counted");
			g_array_unref(ids);
			db_set_deleted(first->id, "two.jpg", 5);
			GPtrArray *gone = db_deleted();
			GPtrArray *lib2 = db_library();
			check(gone->len == 1 && lib2->len == 1 && !strcmp(((Photo *)gone->pdata[0])->trash, "two.jpg"),
			      "Recently Deleted: out of the library, its name in the Trash kept");
			g_ptr_array_unref(gone);
			g_ptr_array_unref(lib2);
			GArray *same = db_same_size(d, 7000);
			check(same->len == 0, "Duplicates: a deleted photo isn't one");
			g_array_unref(same);
			db_set_deleted(first->id, NULL, 0);
			GPtrArray *lib3 = db_library();
			Photo *back = lib3->len == 2 ? lib3->pdata[0] : NULL;
			check(back && back->fav, "Recovered: back, still a favourite");
			g_ptr_array_unref(lib3);
			gint64 imp = db_import_begin(d, "EOS_DIGITAL");
			x.taken = 1797490000;
			gint64 nid = db_put_full(d, "/p/three.jpg", 100, 9000, &x, imp, "abc");
			db_import_end(d, imp, 1);
			g_autofree char *h = db_hash(d, nid);
			g_autoptr(GPtrArray) ims = db_imports();
			check(nid && !g_strcmp0(h, "abc") && ims->len == 1 && ((Import *)ims->pdata[0])->count == 1,
			      "An import: its photos marked, its hash kept");
		}
		g_ptr_array_unref(lib);
		db_thread_close(d);
		db_close();
	}
	g_clear_error(&err);
	/* (this run's own scratch folder, and only what it made there) */
	GDir *gd = g_dir_open(dir, 0, NULL);
	const char *fn;
	while (gd && (fn = g_dir_read_name(gd))) {
		g_autofree char *f = g_build_filename(dir, fn, NULL);
		g_remove(f);
	}
	if (gd)
		g_dir_close(gd);
	g_rmdir(dir);
	printf("%d passed, %d failed\n", passed, failed);
	return failed ? 1 : 0;
}

/* ---- Indexing alone ---- */

static GMainLoop *index_loop;

static int index_only(void)
{
	GError *err = NULL;
	if (!db_open(&err)) {
		g_printerr("g4-photos: %s\n", err->message);
		return 1;
	}
	index_loop = g_main_loop_new(NULL, FALSE);
	scan_start();
	g_main_loop_run(index_loop);
	printf("%d photos in the library\n", db_count());
	db_close();
	return 0;
}

/* (scan.c's calls, when there's no window) */
void index_finished(void)
{
	if (index_loop)
		g_main_loop_quit(index_loop);
}

/* ---- The program ---- */

static void on_activate(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	if (main_window)
		gtk_window_present(GTK_WINDOW(main_window));
}

static void on_startup(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	if (timing_from)
		g_printerr("g4-photos: GTK started %d ms after starting\n", (int)((g_get_monotonic_time() - timing_from) / 1000));
	GError *err = NULL;
	if (!db_open(&err)) {
		GtkWidget *d = gtk_message_dialog_new(NULL, 0, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", err->message);
		gtk_dialog_run(GTK_DIALOG(d));
		gtk_widget_destroy(d);
		g_error_free(err);
		g_application_quit(G_APPLICATION(app));
		return;
	}
	gdk_set_program_class("Photos");
	g_unsetenv("GDK_GL");
	pset_load();
	thumbs_init();
	window_new();
}

static int on_command_line(GApplication *a, GApplicationCommandLine *cl, gpointer u)
{
	(void)u;
	GVariantDict *o = g_application_command_line_get_options_dict(cl);
	const char *imp = NULL;
	g_variant_dict_lookup(o, "import", "^&ay", &imp);
	g_application_activate(a);
	if (imp && main_window) {
		g_autoptr(GFile) f = g_application_command_line_create_file_for_arg(cl, imp);
		g_autofree char *path = g_file_get_path(f);
		if (path)
			window_import(path);
	}
	return 0;
}

static void on_shutdown(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	db_close();
}

int main(int argc, char **argv)
{
	if (g_getenv("G4_PHOTOS_TIMING"))
		timing_from = g_get_monotonic_time();
	setlocale(LC_ALL, "");
	/* Big buffers (a photo decoded for the viewer, a megabyte or two) straight from the
	 * system and straight back, rather than left in the heap after; and two heaps, not
	 * one a thread: what's freed is given back, so the memory is what's in view. */
	mallopt(M_MMAP_THRESHOLD, 256 * 1024);
	mallopt(M_ARENA_MAX, 2);
	/* No OpenGL: GDK otherwise loads the GL driver (megabytes, and time) only to choose
	 * among visuals; Photos draws with cairo. Unset once GTK has started (on_startup). */
	g_setenv("GDK_GL", "disable", FALSE);
	/* Local files only: no GVfs, whose first use would start its daemon. Then unset, so
	 * the programs it opens have theirs. */
	g_setenv("GIO_USE_VFS", "local", TRUE);
	g_vfs_get_default();
	g_unsetenv("GIO_USE_VFS");
	g_set_prgname("g4-photos");
	g_set_application_name("Photos");
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--self-test"))
			opt_self_test = TRUE;
		else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-v"))
			opt_version = TRUE;
		else if (!strcmp(argv[i], "--index"))
			opt_index = TRUE;
		else if (!strcmp(argv[i], "--thumbs-bench") && i + 1 < argc) {
			/* (how long thumbnails take: the newest N) */
			GError *err = NULL;
			if (!db_open(&err))
				return 1;
			GPtrArray *lib = db_library();
			thumbs_bench(lib, atoi(argv[i + 1]));
			g_ptr_array_unref(lib);
			db_close();
			return 0;
		}
	}
	if (opt_version) {
		printf("Photos %s (g4-photos), for G4 Linux\n", PHOTOS_VERSION);
		return 0;
	}
	if (opt_self_test)
		return self_test();
	if (opt_index)
		return index_only();
	app = gtk_application_new(PHOTOS_APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE);
	static const GOptionEntry entries[] = {
		{"import", 'i', 0, G_OPTION_ARG_FILENAME, NULL, "Import from a camera’s card (or any folder)", "FOLDER"},
		{"index", 0, 0, G_OPTION_ARG_NONE, NULL, "Bring the index up to date, then quit", NULL},
		{"self-test", 0, 0, G_OPTION_ARG_NONE, NULL, "Check EXIF, thumbnails' names, turning and the index", NULL},
		{"version", 'v', 0, G_OPTION_ARG_NONE, NULL, "Show Photos' version", NULL},
		{NULL, 0, 0, 0, NULL, NULL, NULL},
	};
	g_application_add_main_option_entries(G_APPLICATION(app), entries);
	g_application_set_option_context_summary(G_APPLICATION(app), "Photos: your pictures, by year, month and day.");
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);
	g_signal_connect(app, "shutdown", G_CALLBACK(on_shutdown), NULL);
	int status = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return status;
}
