/* SPDX-License-Identifier: GPL-2.0-or-later */
/* draw.c: Disk Utility's own pictures, drawn so they look the same in any theme: the
 * toolbar's glyphs, each kind of disk in colour (the details' big icon) and in outline
 * (the sidebar's, as Catalina draws them), and the program's icon. */
#include "diskutil.h"
#include <math.h>
#include <string.h>

void set_rgb(cairo_t *cr, guint32 c, double a)
{
	cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
}

guint32 theme_rgb(const char *name, guint32 fallback)
{
	GtkWidgetPath *path = gtk_widget_path_new();
	gtk_widget_path_append_type(path, GTK_TYPE_WINDOW);
	GtkStyleContext *sc = gtk_style_context_new();
	gtk_style_context_set_path(sc, path);
	gtk_style_context_set_screen(sc, gdk_screen_get_default());
	GdkRGBA c;
	guint32 v = fallback;
	if (gtk_style_context_lookup_color(sc, name, &c))
		v = ((guint32)(c.red * 255 + .5) << 16) | ((guint32)(c.green * 255 + .5) << 8) | (guint32)(c.blue * 255 + .5);
	g_object_unref(sc);
	gtk_widget_path_unref(path);
	return v;
}

void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	r = MIN(r, MIN(w, h) / 2);
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

double text_at(GtkWidget *w, cairo_t *cr, const char *s, double x, double y, int px, int weight, guint32 c, double align, double maxw)
{
	PangoLayout *l = gtk_widget_create_pango_layout(w, s);
	PangoFontDescription *d = pango_font_description_from_string("Inter");
	pango_font_description_set_absolute_size(d, px * PANGO_SCALE);
	pango_font_description_set_weight(d, weight);
	pango_layout_set_font_description(l, d);
	if (maxw > 0) {
		pango_layout_set_width(l, (int)(maxw * PANGO_SCALE));
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	}
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	set_rgb(cr, c, 1);
	cairo_move_to(cr, round(x - align * lw), round(y));
	pango_cairo_show_layout(cr, l);
	pango_font_description_free(d);
	g_object_unref(l);
	return lw;
}

/* ---- Glyphs: in a square at (x, y), s across, in one colour ---- */

static void arrow_head(cairo_t *cr, double x, double y, double ang, double len)
{
	cairo_move_to(cr, x + len * cos(ang + 2.5), y + len * sin(ang + 2.5));
	cairo_line_to(cr, x, y);
	cairo_line_to(cr, x + len * cos(ang - 2.5), y + len * sin(ang - 2.5));
}

static void disk_shape(cairo_t *cr, double x, double y, double w, double h)
{
	rounded(cr, x, y, w, h, h * 0.22);
}

void draw_glyph(cairo_t *cr, Glyph g, double x, double y, double s, guint32 colour)
{
	cairo_save(cr);
	cairo_translate(cr, x, y);
	cairo_scale(cr, s, s);
	set_rgb(cr, colour, 1);
	cairo_set_line_width(cr, 1.5 / s * (s > 20 ? 1.1 : 1));
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	switch (g) {
	case GLYPH_FIRST_AID:
		/* A pulse across a heart-shaped beat: checking the disk's health */
		cairo_arc(cr, .5, .5, .40, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, .16, .53);
		cairo_line_to(cr, .33, .53);
		cairo_line_to(cr, .41, .33);
		cairo_line_to(cr, .52, .72);
		cairo_line_to(cr, .60, .45);
		cairo_line_to(cr, .66, .53);
		cairo_line_to(cr, .84, .53);
		cairo_stroke(cr);
		break;
	case GLYPH_PARTITION:
		cairo_arc(cr, .5, .5, .40, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, .5, .1);
		cairo_line_to(cr, .5, .5);
		cairo_line_to(cr, .5 + .40 * cos(0.45), .5 + .40 * sin(0.45));
		cairo_stroke(cr);
		break;
	case GLYPH_ERASE: {
		/* An eraser, rubbing out a line */
		cairo_save(cr);
		cairo_translate(cr, .5, .44);
		cairo_rotate(cr, -0.7);
		rounded(cr, -.32, -.13, .64, .26, .05);
		cairo_stroke(cr);
		cairo_move_to(cr, -.08, -.13);
		cairo_line_to(cr, -.08, .13);
		cairo_stroke(cr);
		cairo_restore(cr);
		cairo_move_to(cr, .18, .86);
		cairo_line_to(cr, .86, .86);
		cairo_stroke(cr);
		break;
	}
	case GLYPH_RESTORE:
		cairo_arc_negative(cr, .5, .52, .32, -0.6, -G_PI * 1.55);
		cairo_stroke(cr);
		arrow_head(cr, .5 + .32 * cos(-0.6), .52 + .32 * sin(-0.6), -0.6 + G_PI / 2 + G_PI, .14);
		cairo_stroke(cr);
		cairo_move_to(cr, .5, .52);
		cairo_line_to(cr, .5, .36);
		cairo_stroke(cr);
		break;
	case GLYPH_BURN:
		/* A disc, and a spark: burning it */
		cairo_arc(cr, .46, .54, .36, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_arc(cr, .46, .54, .08, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_save(cr);
		cairo_translate(cr, .8, .2);
		for (int i = 0; i < 4; i++) {
			cairo_move_to(cr, 0, 0);
			cairo_line_to(cr, .15 * cos(i * G_PI / 2), .15 * sin(i * G_PI / 2));
		}
		cairo_stroke(cr);
		cairo_restore(cr);
		break;
	case GLYPH_MOUNT:
	case GLYPH_UNMOUNT: {
		/* A capsule with an arrow: into it (mount) or up out of it (unmount) */
		rounded(cr, .22, .08, .56, .84, .28);
		cairo_stroke(cr);
		double ay = g == GLYPH_UNMOUNT ? .30 : .62, by = g == GLYPH_UNMOUNT ? .58 : .34;
		cairo_move_to(cr, .5, by);
		cairo_line_to(cr, .5, ay);
		cairo_stroke(cr);
		arrow_head(cr, .5, ay, g == GLYPH_UNMOUNT ? -G_PI / 2 : G_PI / 2, .13);
		cairo_stroke(cr);
		cairo_move_to(cr, .36, g == GLYPH_UNMOUNT ? .72 : .74);
		cairo_line_to(cr, .64, g == GLYPH_UNMOUNT ? .72 : .74);
		cairo_stroke(cr);
		break;
	}
	case GLYPH_EJECT:
		cairo_move_to(cr, .5, .2);
		cairo_line_to(cr, .84, .58);
		cairo_line_to(cr, .16, .58);
		cairo_close_path(cr);
		cairo_fill(cr);
		rounded(cr, .16, .7, .68, .11, .03);
		cairo_fill(cr);
		break;
	case GLYPH_INFO:
		cairo_arc(cr, .5, .5, .40, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_arc(cr, .5, .3, .055, 0, 2 * G_PI);
		cairo_fill(cr);
		cairo_move_to(cr, .42, .44);
		cairo_line_to(cr, .52, .44);
		cairo_line_to(cr, .52, .72);
		cairo_move_to(cr, .42, .72);
		cairo_line_to(cr, .62, .72);
		cairo_stroke(cr);
		break;
	case GLYPH_NEW_IMAGE:
	case GLYPH_OPEN_IMAGE:
		/* A disk image: a sheet with a disk on it; with + (new) or an arrow in (open) */
		cairo_move_to(cr, .2, .1);
		cairo_line_to(cr, .62, .1);
		cairo_line_to(cr, .8, .28);
		cairo_line_to(cr, .8, .9);
		cairo_line_to(cr, .2, .9);
		cairo_close_path(cr);
		cairo_stroke(cr);
		disk_shape(cr, .3, .52, .4, .2);
		cairo_stroke(cr);
		if (g == GLYPH_NEW_IMAGE) {
			cairo_move_to(cr, .5, .24);
			cairo_line_to(cr, .5, .42);
			cairo_move_to(cr, .41, .33);
			cairo_line_to(cr, .59, .33);
			cairo_stroke(cr);
		} else {
			cairo_move_to(cr, .5, .2);
			cairo_line_to(cr, .5, .42);
			cairo_stroke(cr);
			arrow_head(cr, .5, .42, G_PI / 2, .1);
			cairo_stroke(cr);
		}
		break;
	case GLYPH_SIDEBAR:
		rounded(cr, .1, .2, .8, .6, .08);
		cairo_stroke(cr);
		cairo_move_to(cr, .38, .2);
		cairo_line_to(cr, .38, .8);
		cairo_stroke(cr);
		break;
	case GLYPH_LOCK:
		rounded(cr, .2, .44, .6, .46, .08);
		cairo_fill(cr);
		cairo_set_line_width(cr, 2.2 / s);
		cairo_arc(cr, .5, .42, .2, G_PI, 0);
		cairo_line_to(cr, .7, .48);
		cairo_move_to(cr, .3, .48);
		cairo_line_to(cr, .3, .42);
		cairo_stroke(cr);
		break;
	}
	cairo_restore(cr);
}

static gboolean glyph_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	Glyph g = (Glyph)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "glyph"));
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w), s = MIN(W, H);
	GdkRGBA fg;
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
	guint32 c = ((guint32)(fg.red * 255) << 16) | ((guint32)(fg.green * 255) << 8) | (guint32)(fg.blue * 255);
	draw_glyph(cr, g, (W - s) / 2, (H - s) / 2, s, c);
	return FALSE;
}

GtkWidget *glyph_new(Glyph g, int size)
{
	GtkWidget *w = gtk_drawing_area_new();
	gtk_widget_set_size_request(w, size, size);
	g_object_set_data(G_OBJECT(w), "glyph", GINT_TO_POINTER(g));
	g_signal_connect(w, "draw", G_CALLBACK(glyph_draw), NULL);
	return w;
}

void glyph_set(GtkWidget *w, Glyph g)
{
	g_object_set_data(G_OBJECT(w), "glyph", GINT_TO_POINTER(g));
	gtk_widget_queue_draw(w);
}

/* ---- Disks in colour ---- */

static void vgrad(cairo_t *cr, double y0, double y1, guint32 a, guint32 b)
{
	cairo_pattern_t *p = cairo_pattern_create_linear(0, y0, 0, y1);
	cairo_pattern_add_color_stop_rgb(p, 0, ((a >> 16) & 255) / 255.0, ((a >> 8) & 255) / 255.0, (a & 255) / 255.0);
	cairo_pattern_add_color_stop_rgb(p, 1, ((b >> 16) & 255) / 255.0, ((b >> 8) & 255) / 255.0, (b & 255) / 255.0);
	cairo_set_source(cr, p);
	cairo_pattern_destroy(p);
}

/* A drive as Catalina draws its disks: a box seen from a little above, its top in the
 * disk's colour and its front a darker band with a light. */
static void hard_disk(cairo_t *cr, guint32 top0, guint32 top1, guint32 front0, guint32 front1)
{
	/* (in a 1 x 1 square) */
	rounded(cr, .1, .2, .8, .62, .08);
	vgrad(cr, .2, .82, top0, top1);
	cairo_fill_preserve(cr);
	set_rgb(cr, 0x000000, .22);
	cairo_set_line_width(cr, .012);
	cairo_stroke(cr);
	/* The front */
	cairo_save(cr);
	rounded(cr, .1, .2, .8, .62, .08);
	cairo_clip(cr);
	cairo_rectangle(cr, .1, .66, .8, .16);
	vgrad(cr, .66, .82, front0, front1);
	cairo_fill(cr);
	set_rgb(cr, 0xffffff, .35);
	cairo_rectangle(cr, .1, .66, .8, .008);
	cairo_fill(cr);
	cairo_restore(cr);
	/* Its light */
	cairo_arc(cr, .79, .74, .022, 0, 2 * G_PI);
	set_rgb(cr, 0x34c759, 1);
	cairo_fill(cr);
	/* A gloss along the top */
	rounded(cr, .13, .225, .74, .08, .04);
	set_rgb(cr, 0xffffff, .35);
	cairo_fill(cr);
}

static void stick(cairo_t *cr)
{
	/* The connector */
	rounded(cr, .38, .06, .24, .2, .02);
	vgrad(cr, .06, .26, 0xeeeef0, 0xb8b8be);
	cairo_fill_preserve(cr);
	set_rgb(cr, 0x000000, .25);
	cairo_set_line_width(cr, .01);
	cairo_stroke(cr);
	cairo_rectangle(cr, .43, .11, .05, .05);
	cairo_rectangle(cr, .52, .11, .05, .05);
	set_rgb(cr, 0x55555a, 1);
	cairo_fill(cr);
	/* The body */
	rounded(cr, .3, .24, .4, .68, .08);
	vgrad(cr, .24, .92, 0x4a5160, 0x262a33);
	cairo_fill_preserve(cr);
	set_rgb(cr, 0x000000, .3);
	cairo_stroke(cr);
	rounded(cr, .36, .62, .28, .06, .03);
	set_rgb(cr, 0x0a78f0, 1);
	cairo_fill(cr);
	rounded(cr, .33, .27, .1, .6, .05);
	set_rgb(cr, 0xffffff, .12);
	cairo_fill(cr);
}

static void card(cairo_t *cr)
{
	cairo_move_to(cr, .22, .1);
	cairo_line_to(cr, .66, .1);
	cairo_line_to(cr, .8, .24);
	cairo_line_to(cr, .8, .9);
	cairo_line_to(cr, .22, .9);
	cairo_close_path(cr);
	vgrad(cr, .1, .9, 0x3d6fb6, 0x23467c);
	cairo_fill_preserve(cr);
	set_rgb(cr, 0x000000, .3);
	cairo_set_line_width(cr, .01);
	cairo_stroke(cr);
	for (int i = 0; i < 5; i++) {
		rounded(cr, .27 + i * .09, .14, .05, .13, .01);
		set_rgb(cr, 0xe8c264, 1);
		cairo_fill(cr);
	}
	rounded(cr, .28, .5, .46, .3, .03);
	set_rgb(cr, 0xffffff, .9);
	cairo_fill(cr);
	rounded(cr, .33, .58, .3, .05, .02);
	set_rgb(cr, 0x23467c, .55);
	cairo_fill(cr);
}

static void disc(cairo_t *cr)
{
	cairo_pattern_t *p = cairo_pattern_create_radial(.5, .5, .08, .5, .5, .42);
	cairo_pattern_add_color_stop_rgb(p, 0, .93, .93, .95);
	cairo_pattern_add_color_stop_rgb(p, .5, .82, .83, .87);
	cairo_pattern_add_color_stop_rgb(p, 1, .9, .91, .93);
	cairo_arc(cr, .5, .5, .42, 0, 2 * G_PI);
	cairo_set_source(cr, p);
	cairo_fill(cr);
	cairo_pattern_destroy(p);
	/* The rainbow a disc throws */
	static const guint32 bands[] = {0xff6b6b, 0xffd166, 0x5ce1a0, 0x4ea8ff, 0xb388ff};
	cairo_set_line_width(cr, .05);
	for (int i = 0; i < 5; i++) {
		set_rgb(cr, bands[i], .28);
		cairo_arc(cr, .5, .5, .2 + i * .045, -2.2, -1.1);
		cairo_stroke(cr);
		cairo_arc(cr, .5, .5, .2 + i * .045, 0.9, 2.0);
		cairo_stroke(cr);
	}
	cairo_arc(cr, .5, .5, .42, 0, 2 * G_PI);
	set_rgb(cr, 0x000000, .25);
	cairo_set_line_width(cr, .012);
	cairo_stroke(cr);
	cairo_arc(cr, .5, .5, .1, 0, 2 * G_PI);
	set_rgb(cr, 0xc4c5ca, 1);
	cairo_fill(cr);
	cairo_arc(cr, .5, .5, .05, 0, 2 * G_PI);
	set_rgb(cr, 0xffffff, 1);
	cairo_fill(cr);
	cairo_arc(cr, .5, .5, .05, 0, 2 * G_PI);
	set_rgb(cr, 0x000000, .25);
	cairo_stroke(cr);
}

static void slot_drive(cairo_t *cr)
{
	rounded(cr, .1, .32, .8, .36, .06);
	vgrad(cr, .32, .68, 0xe9e9ec, 0xb9b9bf);
	cairo_fill_preserve(cr);
	set_rgb(cr, 0x000000, .22);
	cairo_set_line_width(cr, .012);
	cairo_stroke(cr);
	rounded(cr, .2, .47, .6, .05, .025);
	set_rgb(cr, 0x2a2a2e, 1);
	cairo_fill(cr);
	cairo_arc(cr, .8, .6, .02, 0, 2 * G_PI);
	set_rgb(cr, 0x34c759, 1);
	cairo_fill(cr);
}

static void image(cairo_t *cr)
{
	rounded(cr, .14, .1, .72, .8, .07);
	vgrad(cr, .1, .9, 0xffffff, 0xe7e7ea);
	cairo_fill_preserve(cr);
	set_rgb(cr, 0x000000, .25);
	cairo_set_line_width(cr, .012);
	cairo_stroke(cr);
	cairo_save(cr);
	cairo_translate(cr, .25, .3);
	cairo_scale(cr, .5, .5);
	hard_disk(cr, 0xe4e4e8, 0xbcbcc2, 0x9a9aa1, 0x77777e);
	cairo_restore(cr);
}

void draw_disk_icon(cairo_t *cr, const Item *it, double x, double y, double s)
{
	const Item *d = item_disk(it);
	cairo_save(cr);
	cairo_translate(cr, x, y);
	cairo_scale(cr, s, s);
	switch (d ? d->media : MEDIA_INTERNAL) {
	case MEDIA_INTERNAL:
		hard_disk(cr, 0xf0f0f2, 0xc6c6cb, 0x9d9da4, 0x75757c);
		break;
	case MEDIA_EXTERNAL:
		hard_disk(cr, 0xffd76a, 0xf3a52c, 0xa7a7ad, 0x7c7c83);
		break;
	case MEDIA_STICK:
		stick(cr);
		break;
	case MEDIA_CARD:
		card(cr);
		break;
	case MEDIA_OPTICAL:
		if (d->has_media)
			disc(cr);
		else
			slot_drive(cr);
		break;
	case MEDIA_IMAGE:
		image(cr);
		break;
	}
	cairo_restore(cr);
}

/* ---- Disks in outline, for the sidebar ---- */

void draw_disk_outline(cairo_t *cr, const Item *it, double x, double y, double s, guint32 c)
{
	const Item *d = item_disk(it);
	cairo_save(cr);
	cairo_translate(cr, x, y);
	cairo_scale(cr, s, s);
	set_rgb(cr, c, 1);
	cairo_set_line_width(cr, 1.15 / s);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	switch (d ? d->media : MEDIA_INTERNAL) {
	case MEDIA_INTERNAL:
	case MEDIA_EXTERNAL:
		rounded(cr, .1, .2, .8, .62, .1);
		cairo_stroke(cr);
		cairo_move_to(cr, .1, .64);
		cairo_line_to(cr, .9, .64);
		cairo_stroke(cr);
		cairo_arc(cr, .76, .73, .045, 0, 2 * G_PI);
		cairo_fill(cr);
		if (d && d->media == MEDIA_INTERNAL) {
			cairo_arc(cr, .5, .41, .13, 0, 2 * G_PI);
			cairo_stroke(cr);
		}
		break;
	case MEDIA_STICK:
		rounded(cr, .36, .06, .28, .2, .03);
		cairo_stroke(cr);
		rounded(cr, .28, .26, .44, .66, .1);
		cairo_stroke(cr);
		break;
	case MEDIA_CARD:
		cairo_move_to(cr, .24, .1);
		cairo_line_to(cr, .64, .1);
		cairo_line_to(cr, .78, .24);
		cairo_line_to(cr, .78, .9);
		cairo_line_to(cr, .24, .9);
		cairo_close_path(cr);
		cairo_stroke(cr);
		for (int i = 0; i < 4; i++) {
			cairo_move_to(cr, .33 + i * .11, .17);
			cairo_line_to(cr, .33 + i * .11, .3);
		}
		cairo_stroke(cr);
		break;
	case MEDIA_OPTICAL:
		if (d->has_media) {
			cairo_arc(cr, .5, .5, .4, 0, 2 * G_PI);
			cairo_stroke(cr);
			cairo_arc(cr, .5, .5, .1, 0, 2 * G_PI);
			cairo_stroke(cr);
		} else {
			rounded(cr, .08, .3, .84, .4, .08);
			cairo_stroke(cr);
			cairo_move_to(cr, .24, .5);
			cairo_line_to(cr, .76, .5);
			cairo_stroke(cr);
		}
		break;
	case MEDIA_IMAGE:
		rounded(cr, .18, .08, .64, .84, .08);
		cairo_stroke(cr);
		rounded(cr, .3, .5, .4, .22, .06);
		cairo_stroke(cr);
		break;
	}
	cairo_restore(cr);
}

GdkPixbuf *sidebar_icon(const Item *it, int size, gboolean selected)
{
	int scale = 2;   /* drawn twice as big, then shrunk: smoother edges */
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size * scale, size * scale);
	cairo_t *cr = cairo_create(s);
	cairo_scale(cr, scale, scale);
	draw_disk_outline(cr, it, 0, 0, size, selected ? 0xffffff : theme_rgb("g4_text_secondary", 0x6e6e73));
	cairo_destroy(cr);
	GdkPixbuf *big = gdk_pixbuf_get_from_surface(s, 0, 0, size * scale, size * scale);
	cairo_surface_destroy(s);
	GdkPixbuf *p = gdk_pixbuf_scale_simple(big, size, size, GDK_INTERP_BILINEAR);
	g_object_unref(big);
	return p;
}

/* ---- Colours for the partition map ---- */

guint32 fs_colour(const Item *v)
{
	const char *fs = v->fstype;
	if (v->bootstrap)
		return 0x8e8e93;
	if (!fs)
		return 0xc7c7cc;
	if (g_str_has_prefix(fs, "ext") || !strcmp(fs, "btrfs") || !strcmp(fs, "xfs"))
		return 0x0a78f0;
	if (g_str_has_prefix(fs, "hfs"))
		return 0xff9500;
	if (!strcmp(fs, "swap"))
		return 0xaf52de;
	if (!strcmp(fs, "iso9660") || !strcmp(fs, "udf"))
		return 0x34c759;
	if (!strcmp(fs, "vfat") || !strcmp(fs, "exfat") || !strcmp(fs, "ntfs"))
		return 0xffcc00;
	return 0x5e5ce6;
}

/* ---- The program's icon: a disk, with a pulse being taken ---- */

void draw_app_icon(cairo_t *cr, double s)
{
	cairo_save(cr);
	cairo_scale(cr, s, s);
	/* A soft shadow */
	rounded(cr, .1, .24, .8, .62, .08);
	set_rgb(cr, 0x000000, .12);
	cairo_fill(cr);
	cairo_save(cr);
	cairo_translate(cr, 0, -.02);
	hard_disk(cr, 0xf4f4f6, 0xc4c4ca, 0x9d9da4, 0x6f6f76);
	cairo_restore(cr);
	/* The platter, seen through */
	cairo_arc(cr, .42, .43, .17, 0, 2 * G_PI);
	cairo_pattern_t *p = cairo_pattern_create_radial(.42, .43, .02, .42, .43, .17);
	cairo_pattern_add_color_stop_rgb(p, 0, .97, .97, .98);
	cairo_pattern_add_color_stop_rgb(p, 1, .74, .75, .79);
	cairo_set_source(cr, p);
	cairo_fill(cr);
	cairo_pattern_destroy(p);
	cairo_arc(cr, .42, .43, .17, 0, 2 * G_PI);
	set_rgb(cr, 0x000000, .2);
	cairo_set_line_width(cr, .01);
	cairo_stroke(cr);
	cairo_arc(cr, .42, .43, .03, 0, 2 * G_PI);
	set_rgb(cr, 0x8e8e93, 1);
	cairo_fill(cr);
	/* The badge: G4 blue, with a pulse */
	cairo_arc(cr, .7, .66, .2, 0, 2 * G_PI);
	vgrad(cr, .46, .86, 0x3d97ff, 0x0a63d6);
	cairo_fill_preserve(cr);
	set_rgb(cr, 0xffffff, 1);
	cairo_set_line_width(cr, .025);
	cairo_stroke(cr);
	cairo_set_line_width(cr, .03);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_move_to(cr, .57, .67);
	cairo_line_to(cr, .63, .67);
	cairo_line_to(cr, .67, .58);
	cairo_line_to(cr, .72, .75);
	cairo_line_to(cr, .76, .64);
	cairo_line_to(cr, .78, .67);
	cairo_line_to(cr, .84, .67);
	set_rgb(cr, 0xffffff, 1);
	cairo_stroke(cr);
	cairo_restore(cr);
}
