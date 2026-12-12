/*
 * g4-fit-wallpaper IN OUT WIDTH HEIGHT: a picture cut to the screen's shape and
 * scaled to fill it (as the wallpaper window does), saved as a JPEG. The Mac Look
 * (g4-mac-look) fits Apple's wallpapers with it.
 */
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
	if (argc != 5) {
		fprintf(stderr, "usage: g4-fit-wallpaper IN OUT WIDTH HEIGHT\n");
		return 2;
	}
	int w = atoi(argv[3]), h = atoi(argv[4]), iw, ih;
	if (w <= 0 || h <= 0 || !gdk_pixbuf_get_file_info(argv[1], &iw, &ih) || iw <= 0 || ih <= 0) {
		fprintf(stderr, "g4-fit-wallpaper: can't read %s\n", argv[1]);
		return 1;
	}
	/* Big enough to cover WIDTH x HEIGHT; JPEGs decode straight at that size. */
	double k = (double)w / iw > (double)h / ih ? (double)w / iw : (double)h / ih;
	int sw = (int)(iw * k + .999), sh = (int)(ih * k + .999);
	GError *e = NULL;
	GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(argv[1], sw, sh, FALSE, &e);
	if (!p) {
		fprintf(stderr, "g4-fit-wallpaper: %s\n", e->message);
		return 1;
	}
	sw = gdk_pixbuf_get_width(p), sh = gdk_pixbuf_get_height(p);
	GdkPixbuf *cut = gdk_pixbuf_new_subpixbuf(p, (sw - w) / 2 > 0 ? (sw - w) / 2 : 0, (sh - h) / 2 > 0 ? (sh - h) / 2 : 0,
						  w < sw ? w : sw, h < sh ? h : sh);
	char *part = g_strconcat(argv[2], ".part", NULL);
	gboolean ok = gdk_pixbuf_save(cut, part, "jpeg", &e, "quality", "92", NULL) && rename(part, argv[2]) == 0;
	if (!ok) {
		fprintf(stderr, "g4-fit-wallpaper: can't write %s\n", argv[2]);
		remove(part);
	}
	g_free(part);
	g_object_unref(cut);
	g_object_unref(p);
	return ok ? 0 : 1;
}
