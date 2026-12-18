/* SPDX-License-Identifier: GPL-2.0-or-later */
/* picture.h: the person's wallpaper and picture, for the lock screen (g4-lock-ui)
 * and the drift saver. As the menu bar finds it (glass.h): their choice in
 * ~/.config/g4linux/wallpaper, else G4 Linux's own; the large copy beside it for
 * screens bigger than the 12-inch's.
 *
 * Pictures are read with a limit: no more than 64 MB of file or 30 megapixels, and
 * scaled down as they're read (JPEGs decode at the smaller size), so a big photo
 * costs a G4 little. */
#pragma once

#include <cairo.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>

#define DATA "/usr/share/g4linux"

static gboolean is_picture_file(const char *path, gint64 max)
{
	struct stat st;
	return path && stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= max;
}

static char *config_file(const char *name)
{
	const char *cfg = g_getenv("XDG_CONFIG_HOME");
	if (cfg && *cfg == '/')
		return g_build_filename(cfg, "g4linux", name, NULL);
	return g_build_filename(g_get_home_dir(), ".config", "g4linux", name, NULL);
}

/* The wallpaper for a screen this size. */
static char *wallpaper_path(int w, int h)
{
	g_autofree char *note = config_file("wallpaper"), *chosen = NULL;
	char *file = NULL;
	if (g_file_get_contents(note, &chosen, NULL, NULL)) {
		g_strstrip(chosen);
		if (is_picture_file(chosen, 64 << 20))
			file = g_strdup(chosen);
	}
	static const char *first[] = {DATA "/wallpapers/aoraki-dusk.jpg", DATA "/wallpapers/split-apple.jpg", DATA "/wallpapers/tasman.jpg", DATA "/wallpapers/AltiVec.jpg"};
	for (guint i = 0; !file && i < G_N_ELEMENTS(first); i++)
		if (is_picture_file(first[i], 64 << 20))
			file = g_strdup(first[i]);
	if (file && (w > 1024 || h > 768)) {
		g_autofree char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
		char *large = g_build_filename(dir, "large", base, NULL);
		if (is_picture_file(large, 64 << 20)) {
			g_free(file);
			return large;
		}
		g_free(large);
	}
	return file;
}

typedef struct {
	int w, h;               /* the size wanted */
	gboolean cover;         /* fill it (cropping), or fit inside it */
	gboolean too_big;
} Want;

static void on_size(GdkPixbufLoader *l, int w, int h, gpointer data)
{
	Want *want = data;
	if (w <= 0 || h <= 0 || (gint64)w * h > 30000000) {
		want->too_big = TRUE;
		gdk_pixbuf_loader_set_size(l, 1, 1);
		return;
	}
	double k = want->cover ? fmax((double)want->w / w, (double)want->h / h) : fmin((double)want->w / w, (double)want->h / h);
	if (k < 1)
		gdk_pixbuf_loader_set_size(l, MAX(1, (int)ceil(w * k)), MAX(1, (int)ceil(h * k)));
}

/* A picture file, scaled down as it's read to about w x h. NULL if it can't be read
 * or is too big. */
static GdkPixbuf *load_picture(const char *path, int w, int h, gboolean cover)
{
	if (!is_picture_file(path, 64 << 20))
		return NULL;
	g_autofree char *data = NULL;
	gsize len = 0;
	if (!g_file_get_contents(path, &data, &len, NULL))
		return NULL;
	GdkPixbufLoader *l = gdk_pixbuf_loader_new();
	Want want = {w, h, cover, FALSE};
	g_signal_connect(l, "size-prepared", G_CALLBACK(on_size), &want);
	gboolean ok = gdk_pixbuf_loader_write(l, (const guchar *)data, len, NULL);
	ok = gdk_pixbuf_loader_close(l, NULL) && ok;
	GdkPixbuf *p = ok && !want.too_big ? gdk_pixbuf_loader_get_pixbuf(l) : NULL;
	if (p)
		g_object_ref(p);
	g_object_unref(l);
	return p;
}

/* A pixbuf as a cairo surface (any byte order: cairo's pixels are whole words). */
static cairo_surface_t *pixbuf_surface(GdkPixbuf *p)
{
	int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), n = gdk_pixbuf_get_n_channels(p);
	int rs = gdk_pixbuf_get_rowstride(p);
	gboolean alpha = gdk_pixbuf_get_has_alpha(p) && n == 4;
	if (gdk_pixbuf_get_bits_per_sample(p) != 8 || n < 3)
		return NULL;
	cairo_surface_t *s = cairo_image_surface_create(alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, w, h);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(s);
		return NULL;
	}
	cairo_surface_flush(s);
	const guchar *src = gdk_pixbuf_read_pixels(p);
	guchar *dst = cairo_image_surface_get_data(s);
	int ds = cairo_image_surface_get_stride(s);
	for (int y = 0; y < h; y++) {
		const guchar *a = src + y * rs;
		guint32 *d = (guint32 *)(dst + y * ds);
		for (int x = 0; x < w; x++, a += n) {
			guint32 al = alpha ? a[3] : 255;
			guint32 r = a[0] * al / 255, g = a[1] * al / 255, b = a[2] * al / 255;
			d[x] = al << 24 | r << 16 | g << 8 | b;
		}
	}
	cairo_surface_mark_dirty(s);
	return s;
}

/* The picture filling w x h, its middle kept (as the desktop shows a wallpaper). */
static cairo_surface_t *cover_surface(GdkPixbuf *p, int w, int h)
{
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cairo_t *cr = cairo_create(out);
	cairo_set_source_rgb(cr, .12, .15, .28);        /* (g4-login's, with no wallpaper) */
	cairo_paint(cr);
	cairo_surface_t *s = p ? pixbuf_surface(p) : NULL;
	if (s) {
		double pw = cairo_image_surface_get_width(s), ph = cairo_image_surface_get_height(s);
		double k = fmax(w / pw, h / ph);
		cairo_translate(cr, (w - pw * k) / 2, (h - ph * k) / 2);
		cairo_scale(cr, k, k);
		cairo_set_source_surface(cr, s, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
		cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
		cairo_paint(cr);
		cairo_surface_destroy(s);
	}
	cairo_destroy(cr);
	return out;
}

/* Blur a line of n pixels, step apart, with a box r wide each side (glass.h's). */
G_GNUC_UNUSED static void blur_line(guint32 *px, guint32 *tmp, int n, int step, int r)
{
	guint sr = 0, sg = 0, sb = 0, count = 2 * r + 1;
	for (int i = -r; i <= r; i++) {
		guint32 c = px[CLAMP(i, 0, n - 1) * step];
		sr += c >> 16 & 255; sg += c >> 8 & 255; sb += c & 255;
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

G_GNUC_UNUSED static void blur(cairo_surface_t *s, int r, int passes)
{
	cairo_surface_flush(s);
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	guint32 *px = (guint32 *)cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s) / 4;
	guint32 *tmp = g_new(guint32, MAX(w, h));
	for (int pass = 0; pass < passes; pass++) {
		for (int j = 0; j < h; j++)
			blur_line(px + j * stride, tmp, w, 1, r);
		for (int i = 0; i < w; i++)
			blur_line(px + i, tmp, h, stride, r);
	}
	g_free(tmp);
	cairo_surface_mark_dirty(s);
}
