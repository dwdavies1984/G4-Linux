/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Frosted glass for the panel, made as the menu bar and Dock make theirs (shell/glass.h):
 * the wallpaper behind it, blurred. So it needs no compositor, and costs a G4 nothing
 * to draw: it's worked out once for each wallpaper and screen size and kept in
 * ~/.cache/g4linux (a few tens of KB), and from then on just read. */
#include "today.h"

#include <string.h>
#include <sys/stat.h>
#include <glib/gstdio.h>

#define DATA "/usr/share/g4linux"
#define BLUR 18

static char *wallpaper(void)
{
	g_autofree char *f = g_build_filename(g_get_user_config_dir(), "g4linux", "wallpaper", NULL);
	char *chosen = NULL;
	if (g_file_get_contents(f, &chosen, NULL, NULL)) {
		g_strstrip(chosen);
		if (g_file_test(chosen, G_FILE_TEST_EXISTS))
			return chosen;
		g_free(chosen);
	}
	static const char *first[] = {DATA "/wallpapers/aoraki-dusk.jpg", DATA "/wallpapers/split-apple.jpg", DATA "/wallpapers/tasman.jpg", DATA "/wallpapers/AltiVec.jpg"};
	for (guint i = 0; i < G_N_ELEMENTS(first); i++)
		if (g_file_test(first[i], G_FILE_TEST_EXISTS))
			return g_strdup(first[i]);
	return NULL;
}

/* The large copy (large/NAME) on screens bigger than the 12-inch's, as the shell. */
static char *for_screen(const char *file, int sw, int sh)
{
	if (sw <= 1024 && sh <= 768)
		return g_strdup(file);
	g_autofree char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
	char *large = g_build_filename(dir, "large", base, NULL);
	if (g_file_test(large, G_FILE_TEST_EXISTS))
		return large;
	g_free(large);
	return g_strdup(file);
}

static void blur_line(guint32 *px, guint32 *tmp, int n, int step, int r)
{
	guint sr = 0, sg = 0, sb = 0, count = 2 * r + 1;
	for (int i = -r; i <= r; i++) {
		guint32 c = px[CLAMP(i, 0, n - 1) * step];
		sr += c >> 16 & 255;
		sg += c >> 8 & 255;
		sb += c & 255;
	}
	for (int i = 0; i < n; i++) {
		tmp[i] = sr / count << 16 | sg / count << 8 | sb / count;
		guint32 out = px[CLAMP(i - r, 0, n - 1) * step], in = px[CLAMP(i + r + 1, 0, n - 1) * step];
		sr += (in >> 16 & 255) - (out >> 16 & 255);
		sg += (in >> 8 & 255) - (out >> 8 & 255);
		sb += (in & 255) - (out & 255);
	}
	for (int i = 0; i < n; i++)
		px[i * step] = tmp[i];
}

static cairo_surface_t *make(const char *file, int sw, int sh, int x, int y, int w, int h)
{
	int m = 3 * BLUR, W = w + 2 * m, H = h + 2 * m;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
	cairo_t *cr = cairo_create(s);
	g_autofree char *best = file ? for_screen(file, sw, sh) : NULL;
	g_autoptr(GdkPixbuf) p = best ? gdk_pixbuf_new_from_file(best, NULL) : NULL;
	if (p) {
		/* Scaled to cover the screen, as the shell does, then the part behind us. */
		double pw = gdk_pixbuf_get_width(p), ph = gdk_pixbuf_get_height(p), k = MAX(sw / pw, sh / ph);
		cairo_translate(cr, m - x + (sw - pw * k) / 2, m - y + (sh - ph * k) / 2);
		cairo_scale(cr, k, k);
		gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
		cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	} else {
		cairo_set_source_rgb(cr, .35, .45, .58);
	}
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_flush(s);
	guint32 *px = (guint32 *)(void *)cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s) / 4;
	guint32 *tmp = g_new(guint32, MAX(W, H));
	for (int pass = 0; pass < 3; pass++) {
		for (int j = 0; j < H; j++)
			blur_line(px + j * stride, tmp, W, 1, BLUR);
		for (int i = 0; i < W; i++)
			blur_line(px + i, tmp, H, stride, BLUR);
	}
	g_free(tmp);
	cairo_surface_mark_dirty(s);
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cr = cairo_create(out);
	cairo_set_source_surface(cr, s, -m, -m);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(s);
	return out;
}

cairo_surface_t *glass_get(int x, int y, int w, int h)
{
	/* The whole screen's size (the wallpaper covers it, as the shell scales it). */
	GdkWindow *root = gdk_get_default_root_window();
	int sw = gdk_window_get_width(root), sh = gdk_window_get_height(root);
	g_autofree char *file = wallpaper();
	GStatBuf st = {0};
	if (file)
		g_stat(file, &st);
	g_autofree char *key = g_strdup_printf("%s|%lld|%lld|%dx%d|%d,%d,%dx%d|%d", file ? file : "", (long long)st.st_mtime,
					       (long long)st.st_size, sw, sh, x, y, w, h, BLUR);
	g_autofree char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, key, -1);
	g_autofree char *dir = g_build_filename(g_get_user_cache_dir(), "g4linux", NULL);
	g_autofree char *name = g_strdup_printf("today-glass-%.12s.png", sum);
	g_autofree char *path = g_build_filename(dir, name, NULL);
	cairo_surface_t *s = cairo_image_surface_create_from_png(path);
	if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS && cairo_image_surface_get_width(s) == w &&
	    cairo_image_surface_get_height(s) == h)
		return s;
	cairo_surface_destroy(s);
	s = make(file, sw, sh, x, y, w, h);
	/* Only one kept: another wallpaper's (or screen's) goes. */
	g_mkdir_with_parents(dir, 0700);
	GDir *d = g_dir_open(dir, 0, NULL);
	const char *n;
	while (d && (n = g_dir_read_name(d)))
		if (g_str_has_prefix(n, "today-glass-")) {
			g_autofree char *old = g_build_filename(dir, n, NULL);
			g_unlink(old);
		}
	if (d)
		g_dir_close(d);
	cairo_surface_write_to_png(s, path);
	return s;
}
