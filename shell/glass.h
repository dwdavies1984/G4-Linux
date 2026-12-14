/*
 * The wallpaper, and frosted glass made from it. Shared by g4-shell and
 * g4-login; include it after the screen's size, SW and SH.
 */
/* The wallpaper to start with: Tasman, G4 Linux's own (else the newest Mac's, where a
 * personal build has it, or Silk). */
static const char *default_wallpaper(void)
{
	static const char *first[] = {DATA "/wallpapers/tasman.jpg", DATA "/wallpapers/26-Tahoe.jpg", DATA "/wallpapers/silk.jpg",
				      DATA "/wallpapers/PowerBook-G4.jpg"};
	for (guint i = 0; i < G_N_ELEMENTS(first); i++)
		if (g_file_test(first[i], G_FILE_TEST_EXISTS))
			return first[i];
	return first[0];
}

static cairo_surface_t *wall;

/* A wallpaper at the size this screen wants: the large copy (large/NAME,
 * 1680x1260) beside it for screens bigger than the 12-inch's 1024x768. */
static char *picture_for_screen(const char *file)
{
	if (SW <= 1024 && SH <= 768)
		return g_strdup(file);
	g_autofree char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
	char *large = g_build_filename(dir, "large", base, NULL);
	if (g_file_test(large, G_FILE_TEST_EXISTS))
		return large;
	g_free(large);
	return g_strdup(file);
}

static cairo_surface_t *picture(const char *file)
{
	g_autofree char *best = picture_for_screen(file);
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file(best, NULL);
	if (!p)
		return NULL;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SW, SH);
	cairo_t *cr = cairo_create(s);
	double w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), k = MAX(SW / w, SH / h);
	cairo_translate(cr, (SW - w * k) / 2, (SH - h * k) / 2);
	cairo_scale(cr, k, k);
	gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	return s;
}

/* Blur a line of n pixels, step apart, with a box r wide each side. */
static void blur_line(guint32 *px, guint32 *tmp, int n, int step, int r)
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

/* The wallpaper behind a rectangle, frosted. *light says how bright it is, 0 to 1. */
static cairo_surface_t *frost(int x, int y, int w, int h, int r, double *light)
{
	int m = 3 * r, W = w + 2 * m, H = h + 2 * m;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
	cairo_t *cr = cairo_create(s);
	if (wall) {
		cairo_set_source_surface(cr, wall, m - x, m - y);
		cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	} else {
		cairo_set_source_rgb(cr, .12, .15, .28);
	}
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_flush(s);
	guint32 *px = (guint32 *)cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s) / 4;
	guint32 *tmp = g_new(guint32, MAX(W, H));
	for (int pass = 0; pass < 3; pass++) {
		for (int j = 0; j < H; j++)
			blur_line(px + j * stride, tmp, W, 1, r);
		for (int i = 0; i < W; i++)
			blur_line(px + i, tmp, H, stride, r);
	}
	g_free(tmp);
	double sum = 0;
	for (int j = m; j < H - m; j += 2)
		for (int i = m; i < W - m; i += 4) {
			guint32 c = px[j * stride + i];
			sum += .299 * (c >> 16 & 255) + .587 * (c >> 8 & 255) + .114 * (c & 255);
		}
	if (light)
		*light = sum / (((h + 1) / 2) * ((w + 3) / 4)) / 255;
	cairo_surface_mark_dirty(s);
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cr = cairo_create(out);
	cairo_set_source_surface(cr, s, -m, -m);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(s);
	return out;
}

G_GNUC_UNUSED static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

/* Cut a window to a rounded rectangle. */
G_GNUC_UNUSED static void cut(GdkWindow *win, int w, int h, int r)
{
	cairo_region_t *reg = cairo_region_create();
	for (int y = 0; y < h; y++) {
		double dy = y < r ? r - y - .5 : y >= h - r ? y - (h - r) + .5 : 0;
		int in = dy > 0 ? (int)floor(r - sqrt(r * r - dy * dy)) : 0;
		cairo_rectangle_int_t q = {in, y, w - 2 * in, 1};
		cairo_region_union_rectangle(reg, &q);
	}
	gdk_window_shape_combine_region(win, reg, 0, 0);
	cairo_region_destroy(reg);
}
