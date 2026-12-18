/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Files: G4 Linux's file browser, as Catalina's Finder (on a G4: see window.c,
 * gallery.c and the rest for how each part keeps quick on one).
 *
 *   g4-files [--view icons|list|columns|gallery|covers] [PATH|URI...]
 *
 * Opens a window at each folder given (a file given opens its folder with it chosen),
 * or at the home folder. One copy runs per session: a second start opens its windows
 * in the first, at once.
 *
 *   g4-files --daemon   stay running for the session (g4-session starts it): draw the
 *                       desktop's icons (desktop.c), keep windows quick to open, and mount
 *                       and open removable disks when they are put in (volumes.c)
 *   g4-files --quit     stop that background copy (open windows stay)
 *   g4-files --preferences   Finder Preferences (prefs.c)
 *
 * For testing and screenshots:
 *
 *   --quickview FILE   open FILE's folder with FILE chosen and Quick View showing
 *   --info FILE        open FILE's Get Info window
 *   --demo SECONDS     in the Covers view, glide back and forth for SECONDS
 *   --fps              print the Covers view's frame rate and drawing time, Gallery's
 *                      timings, how long folders and searches take, and when a
 *                      window first shows
 *   --size WxH         the first window's size
 *   --op KIND ARGS     run one operation as a window would (ops.c), print what it
 *                      made, and quit when it is done: copy|move DEST SRC...,
 *                      duplicate|trash SRC..., put-back ORIGINAL-PATH..., rename SRC
 *                      NEW-NAME, empty-trash. G4_FILES_TEST_ANSWER=keep|replace|stop
 *                      answers when a name is taken. Only with G4_FILES_NO_UNIQUE=1:
 *                      never in the copy already running.
 *
 * G4_FILES_NO_UNIQUE=1 runs a separate copy even when one is running.
 */
#include "files.h"
#include <glib/gstdio.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

GtkApplication *app;
GList *windows;
gint64 g4_t_start;
gboolean have_mutool, have_jpegtran;
gboolean debug_fps;

/* ---- Small drawing helpers ---- */

void set_rgb(cairo_t *cr, guint32 c, double a)
{
	cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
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

void add_class(GtkWidget *w, const char *cls)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(w), cls);
}

GtkWidget *label_new(const char *text, const char *cls, float xalign)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), xalign);
	if (cls)
		add_class(l, cls);
	return l;
}

/* ---- Glyphs: the toolbar's little pictures, drawn so they look the same in any theme ---- */

static gboolean draw_glyph(GtkWidget *w, cairo_t *cr, gpointer data)
{
	const char *name = data;
	double s = MIN(gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
	double ox = (gtk_widget_get_allocated_width(w) - s) / 2, oy = (gtk_widget_get_allocated_height(w) - s) / 2;
	if (g_str_has_prefix(name, "tag:")) {             /* a tag's colour, in the sidebar */
		int t = CLAMP(atoi(name + 4), 0, N_TAGS - 1);
		tags_draw_dots(cr, (guint8)(1 << t), ox + s / 2 - 6, oy + s / 2, 4.5, tag_colours[t]);
		return TRUE;
	}
	GdkRGBA fg;
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
	gdk_cairo_set_source_rgba(cr, &fg);
	cairo_translate(cr, ox, oy);
	cairo_scale(cr, s, s);
	cairo_set_line_width(cr, 1.7 / s);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (!strcmp(name, "back") || !strcmp(name, "forward")) {
		if (name[0] == 'f') {
			cairo_translate(cr, 1, 0);
			cairo_scale(cr, -1, 1);
		}
		cairo_set_line_width(cr, 2.2 / s);
		cairo_move_to(cr, .60, .2);
		cairo_line_to(cr, .32, .5);
		cairo_line_to(cr, .60, .8);
		cairo_stroke(cr);
	} else if (!strcmp(name, "icons")) {
		for (int i = 0; i < 4; i++) {
			rounded(cr, .14 + (i % 2) * .4, .14 + (i / 2) * .4, .3, .3, .05);
			cairo_fill(cr);
		}
	} else if (!strcmp(name, "list")) {
		for (int i = 0; i < 4; i++) {
			cairo_rectangle(cr, .12, .17 + i * .19, .1, .1);
			cairo_fill(cr);
			cairo_rectangle(cr, .3, .18 + i * .19, .58, .08);
			cairo_fill(cr);
		}
	} else if (!strcmp(name, "columns")) {
		cairo_set_line_width(cr, 1.4 / s);
		rounded(cr, .1, .18, .8, .64, .06);
		cairo_stroke(cr);
		for (int i = 1; i < 3; i++) {
			cairo_move_to(cr, .1 + i * .8 / 3, .18);
			cairo_line_to(cr, .1 + i * .8 / 3, .82);
		}
		cairo_stroke(cr);
	} else if (!strcmp(name, "covers")) {
		cairo_rectangle(cr, .33, .2, .34, .44);
		cairo_fill(cr);
		for (int sd = -1; sd <= 1; sd += 2) {
			double x0 = sd < 0 ? .08 : .92, x1 = sd < 0 ? .27 : .73;
			cairo_move_to(cr, x0, .26);
			cairo_line_to(cr, x1, .2);
			cairo_line_to(cr, x1, .64);
			cairo_line_to(cr, x0, .58);
			cairo_close_path(cr);
			cairo_fill(cr);
		}
		cairo_rectangle(cr, .08, .76, .84, .07);
		cairo_fill(cr);
	} else if (!strcmp(name, "gallery")) {          /* one big picture over a row of small ones */
		cairo_set_line_width(cr, 1.4 / s);
		rounded(cr, .12, .16, .76, .44, .05);
		cairo_fill(cr);
		for (int i = 0; i < 4; i++) {
			cairo_rectangle(cr, .12 + i * .2, .7, .16, .13);
			cairo_fill(cr);
		}
	} else if (!strcmp(name, "group")) {            /* Group By: two rows of little squares */
		for (int i = 0; i < 6; i++) {
			rounded(cr, .12 + (i % 3) * .27, .22 + (i / 3) * .32, .21, .22, .03);
			cairo_fill(cr);
		}
	} else if (!strcmp(name, "tag")) {              /* a luggage label on its side */
		cairo_set_line_width(cr, 1.5 / s);
		cairo_move_to(cr, .9, .3);
		cairo_line_to(cr, .36, .3);
		cairo_line_to(cr, .1, .5);
		cairo_line_to(cr, .36, .7);
		cairo_line_to(cr, .9, .7);
		cairo_close_path(cr);
		cairo_stroke(cr);
		cairo_arc(cr, .32, .5, .05, 0, 2 * G_PI);
		cairo_fill(cr);
	} else if (!strcmp(name, "recents")) {          /* a clock */
		cairo_set_line_width(cr, 1.5 / s);
		cairo_arc(cr, .5, .5, .4, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, .5, .24);
		cairo_line_to(cr, .5, .5);
		cairo_line_to(cr, .68, .62);
		cairo_stroke(cr);
	} else if (!strcmp(name, "rotate-left")) {      /* a page with an arrow turning back over it */
		cairo_set_line_width(cr, 1.4 / s);
		rounded(cr, .3, .44, .5, .44, .05);
		cairo_stroke(cr);
		cairo_arc_negative(cr, .5, .44, .26, -.1, -G_PI * .95);
		cairo_stroke(cr);
		cairo_move_to(cr, .12, .32);
		cairo_line_to(cr, .25, .5);
		cairo_line_to(cr, .37, .32);
		cairo_close_path(cr);
		cairo_fill(cr);
	} else if (!strcmp(name, "more-actions")) {     /* three dots in a ring */
		cairo_set_line_width(cr, 1.4 / s);
		cairo_arc(cr, .5, .5, .4, 0, 2 * G_PI);
		cairo_stroke(cr);
		for (int i = -1; i <= 1; i++) {
			cairo_arc(cr, .5 + i * .17, .5, .055, 0, 2 * G_PI);
			cairo_fill(cr);
		}
	} else if (!strcmp(name, "markup")) {           /* a pen's nib in a ring: Markup, as Pictures' */
		cairo_set_line_width(cr, 1.4 / s);
		cairo_arc(cr, .5, .5, .4, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, .33, .72);
		cairo_line_to(cr, .5, .27);
		cairo_line_to(cr, .67, .72);
		cairo_move_to(cr, .4, .55);
		cairo_line_to(cr, .6, .55);
		cairo_stroke(cr);
	} else if (!strcmp(name, "share")) {            /* a box with an arrow rising out of it */
		cairo_set_line_width(cr, 1.5 / s);
		cairo_move_to(cr, .38, .4);
		cairo_line_to(cr, .22, .4);
		cairo_line_to(cr, .22, .9);
		cairo_line_to(cr, .78, .9);
		cairo_line_to(cr, .78, .4);
		cairo_line_to(cr, .62, .4);
		cairo_move_to(cr, .5, .64);
		cairo_line_to(cr, .5, .08);
		cairo_move_to(cr, .35, .22);
		cairo_line_to(cr, .5, .08);
		cairo_line_to(cr, .65, .22);
		cairo_stroke(cr);
	} else if (!strcmp(name, "eye")) {
		cairo_move_to(cr, .06, .5);
		cairo_curve_to(cr, .3, .16, .7, .16, .94, .5);
		cairo_curve_to(cr, .7, .84, .3, .84, .06, .5);
		cairo_close_path(cr);
		cairo_stroke(cr);
		cairo_arc(cr, .5, .5, .15, 0, 2 * G_PI);
		cairo_fill(cr);
	} else if (!strcmp(name, "gear")) {
		int teeth = 8;
		for (int i = 0; i < teeth * 4; i++) {
			double a = i * 2 * G_PI / (teeth * 4) - G_PI / (teeth * 4) / 2, r = (i % 4 < 2) ? .44 : .32;
			if (i == 0)
				cairo_move_to(cr, .5 + r * cos(a), .5 + r * sin(a));
			else
				cairo_line_to(cr, .5 + r * cos(a), .5 + r * sin(a));
		}
		cairo_close_path(cr);
		cairo_new_sub_path(cr);
		cairo_arc_negative(cr, .5, .5, .13, 2 * G_PI, 0);
		cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
		cairo_fill(cr);
	} else if (!strcmp(name, "arrow-down")) {
		cairo_move_to(cr, .2, .35);
		cairo_line_to(cr, .8, .35);
		cairo_line_to(cr, .5, .7);
		cairo_close_path(cr);
		cairo_fill(cr);
	} else if (!strcmp(name, "home")) {            /* the sidebar's own: line drawings, as Catalina's */
		cairo_set_line_width(cr, 1.5 / s);
		cairo_move_to(cr, .1, .5);
		cairo_line_to(cr, .5, .14);
		cairo_line_to(cr, .9, .5);
		cairo_stroke(cr);
		cairo_move_to(cr, .22, .4);
		cairo_line_to(cr, .22, .86);
		cairo_line_to(cr, .78, .86);
		cairo_line_to(cr, .78, .4);
		cairo_stroke(cr);
		cairo_rectangle(cr, .41, .58, .18, .28);
		cairo_fill(cr);
	} else if (!strcmp(name, "applications")) {
		for (int i = 0; i < 9; i++) {
			rounded(cr, .1 + (i % 3) * .29, .1 + (i / 3) * .29, .22, .22, .05);
			cairo_fill(cr);
		}
	} else if (!strcmp(name, "desktop")) {
		cairo_set_line_width(cr, 1.5 / s);
		rounded(cr, .08, .14, .84, .58, .07);
		cairo_stroke(cr);
		cairo_rectangle(cr, .3, .56, .4, .08);
		cairo_fill(cr);
		cairo_move_to(cr, .5, .74);
		cairo_line_to(cr, .5, .86);
		cairo_move_to(cr, .3, .87);
		cairo_line_to(cr, .7, .87);
		cairo_stroke(cr);
	} else if (!strcmp(name, "documents")) {
		cairo_set_line_width(cr, 1.5 / s);
		cairo_move_to(cr, .2, .08);
		cairo_line_to(cr, .58, .08);
		cairo_line_to(cr, .8, .3);
		cairo_line_to(cr, .8, .92);
		cairo_line_to(cr, .2, .92);
		cairo_close_path(cr);
		cairo_stroke(cr);
		cairo_move_to(cr, .58, .08);
		cairo_line_to(cr, .58, .3);
		cairo_line_to(cr, .8, .3);
		cairo_stroke(cr);
		cairo_move_to(cr, .33, .55);
		cairo_line_to(cr, .67, .55);
		cairo_move_to(cr, .33, .74);
		cairo_line_to(cr, .67, .74);
		cairo_stroke(cr);
	} else if (!strcmp(name, "downloads")) {         /* a disc with the arrow cut out of it */
		cairo_arc(cr, .5, .5, .44, 0, 2 * G_PI);
		cairo_new_sub_path(cr);
		cairo_move_to(cr, .42, .2);
		cairo_line_to(cr, .58, .2);
		cairo_line_to(cr, .58, .5);
		cairo_line_to(cr, .73, .5);
		cairo_line_to(cr, .5, .77);
		cairo_line_to(cr, .27, .5);
		cairo_line_to(cr, .42, .5);
		cairo_close_path(cr);
		cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
		cairo_fill(cr);
	} else if (!strcmp(name, "music")) {
		cairo_move_to(cr, .34, .26);
		cairo_line_to(cr, .82, .12);
		cairo_line_to(cr, .82, .26);
		cairo_line_to(cr, .34, .4);
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_set_line_width(cr, 1.4 / s);
		cairo_move_to(cr, .37, .3);
		cairo_line_to(cr, .37, .74);
		cairo_move_to(cr, .79, .18);
		cairo_line_to(cr, .79, .64);
		cairo_stroke(cr);
		for (int i = 0; i < 2; i++) {
			cairo_save(cr);
			cairo_translate(cr, i ? .69 : .27, i ? .66 : .76);
			cairo_scale(cr, 1.3, 1);
			cairo_arc(cr, 0, 0, .1, 0, 2 * G_PI);
			cairo_restore(cr);
			cairo_fill(cr);
		}
	} else if (!strcmp(name, "pictures")) {
		cairo_set_line_width(cr, 1.5 / s);
		rounded(cr, .06, .16, .88, .68, .08);
		cairo_stroke(cr);
		cairo_move_to(cr, .14, .76);
		cairo_line_to(cr, .4, .46);
		cairo_line_to(cr, .58, .64);
		cairo_line_to(cr, .68, .54);
		cairo_line_to(cr, .86, .76);
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_arc(cr, .7, .35, .08, 0, 2 * G_PI);
		cairo_fill(cr);
	} else if (!strcmp(name, "videos")) {
		cairo_set_line_width(cr, 1.5 / s);
		rounded(cr, .14, .08, .72, .84, .06);
		cairo_stroke(cr);
		cairo_move_to(cr, .32, .08);
		cairo_line_to(cr, .32, .92);
		cairo_move_to(cr, .68, .08);
		cairo_line_to(cr, .68, .92);
		for (int i = 0; i < 3; i++) {
			cairo_move_to(cr, .14, .3 + i * .2);
			cairo_line_to(cr, .32, .3 + i * .2);
			cairo_move_to(cr, .68, .3 + i * .2);
			cairo_line_to(cr, .86, .3 + i * .2);
		}
		cairo_stroke(cr);
	} else if (!strcmp(name, "drive")) {
		cairo_set_line_width(cr, 1.5 / s);
		rounded(cr, .06, .28, .88, .44, .1);
		cairo_stroke(cr);
		cairo_move_to(cr, .2, .5);
		cairo_line_to(cr, .52, .5);
		cairo_stroke(cr);
		cairo_arc(cr, .76, .5, .06, 0, 2 * G_PI);
		cairo_fill(cr);
	} else if (!strcmp(name, "disc")) {
		cairo_set_line_width(cr, 1.5 / s);
		cairo_arc(cr, .5, .5, .42, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_arc(cr, .5, .5, .11, 0, 2 * G_PI);
		cairo_stroke(cr);
	} else if (!strcmp(name, "network")) {
		cairo_set_line_width(cr, 1.3 / s);
		cairo_arc(cr, .5, .5, .42, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_save(cr);
		cairo_translate(cr, .5, .5);
		cairo_scale(cr, .45, 1);
		cairo_arc(cr, 0, 0, .42, 0, 2 * G_PI);
		cairo_restore(cr);
		cairo_stroke(cr);
		cairo_move_to(cr, .08, .5);
		cairo_line_to(cr, .92, .5);
		cairo_move_to(cr, .17, .3);
		cairo_line_to(cr, .83, .3);
		cairo_move_to(cr, .17, .7);
		cairo_line_to(cr, .83, .7);
		cairo_stroke(cr);
	} else if (!strcmp(name, "trash")) {
		cairo_set_line_width(cr, 1.5 / s);
		cairo_move_to(cr, .14, .24);
		cairo_line_to(cr, .86, .24);
		cairo_move_to(cr, .38, .24);
		cairo_line_to(cr, .41, .12);
		cairo_line_to(cr, .59, .12);
		cairo_line_to(cr, .62, .24);
		cairo_move_to(cr, .23, .32);
		cairo_line_to(cr, .29, .9);
		cairo_line_to(cr, .71, .9);
		cairo_line_to(cr, .77, .32);
		cairo_move_to(cr, .42, .42);
		cairo_line_to(cr, .43, .78);
		cairo_move_to(cr, .58, .42);
		cairo_line_to(cr, .57, .78);
		cairo_stroke(cr);
	} else if (!strcmp(name, "prefs-general")) {    /* Preferences' General: a switch, as the Mac's */
		cairo_set_line_width(cr, 1.3 / s);
		rounded(cr, .3, .1, .4, .8, .06);
		cairo_stroke(cr);
		rounded(cr, .38, .18, .24, .3, .04);
		cairo_fill(cr);
	} else if (!strcmp(name, "sidebar")) {          /* a window with its sidebar */
		cairo_set_line_width(cr, 1.3 / s);
		rounded(cr, .08, .18, .84, .64, .06);
		cairo_stroke(cr);
		cairo_rectangle(cr, .08, .18, .28, .64);
		cairo_fill(cr);
	} else if (!strcmp(name, "grid-tight") || !strcmp(name, "grid-wide")) {   /* View Options' spacing */
		double g = name[5] == 't' ? .12 : .3, w = (1 - g) / 2 - .04;
		for (int i = 0; i < 4; i++)
			cairo_rectangle(cr, .04 + (i % 2) * (w + g), .04 + (i / 2) * (w + g), w, w);
		cairo_fill(cr);
	} else if (!strcmp(name, "more")) {             /* », for what a narrow toolbar folds away */
		cairo_set_line_width(cr, 1.8 / s);
		for (int i = 0; i < 2; i++) {
			cairo_move_to(cr, .26 + i * .26, .3);
			cairo_line_to(cr, .46 + i * .26, .5);
			cairo_line_to(cr, .26 + i * .26, .7);
		}
		cairo_stroke(cr);
	} else if (!strcmp(name, "search")) {           /* a magnifying glass */
		cairo_set_line_width(cr, 1.6 / s);
		cairo_arc(cr, .43, .43, .25, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_set_line_width(cr, 2.2 / s);
		cairo_move_to(cr, .62, .62);
		cairo_line_to(cr, .86, .86);
		cairo_stroke(cr);
	} else if (!strcmp(name, "eject")) {
		cairo_move_to(cr, .5, .16);
		cairo_line_to(cr, .86, .56);
		cairo_line_to(cr, .14, .56);
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_rectangle(cr, .14, .68, .72, .14);
		cairo_fill(cr);
	}
	return TRUE;
}

GtkWidget *glyph_new(const char *name, int size)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, size, size);
	gtk_widget_set_valign(d, GTK_ALIGN_CENTER);
	gtk_widget_set_halign(d, GTK_ALIGN_CENTER);
	g_signal_connect(d, "draw", G_CALLBACK(draw_glyph), (gpointer)g_intern_string(name));
	return d;
}

/* ---- Icons: each picture made once per size (the theme's are SVG, slow to draw) ---- */

static GHashTable *icon_cache[2];   /* GIcon -> cairo_surface_t / GdkPixbuf, per size */
static GHashTable *icon_sizes;      /* size -> the pair above, keyed by size */

typedef struct { GHashTable *surf, *pix; } SizeCache;

static SizeCache *size_cache(int size)
{
	if (!icon_sizes)
		icon_sizes = g_hash_table_new(NULL, NULL);
	SizeCache *c = g_hash_table_lookup(icon_sizes, GINT_TO_POINTER(size));
	if (!c) {
		c = g_new0(SizeCache, 1);
		c->surf = g_hash_table_new_full(g_icon_hash, (GEqualFunc)g_icon_equal, g_object_unref, (GDestroyNotify)cairo_surface_destroy);
		c->pix = g_hash_table_new_full(g_icon_hash, (GEqualFunc)g_icon_equal, g_object_unref, g_object_unref);
		g_hash_table_insert(icon_sizes, GINT_TO_POINTER(size), c);
	}
	(void)icon_cache;
	return c;
}

static GdkPixbuf *load_icon_at(GIcon *icon, int size);

/* Small icons are the full-colour ones drawn larger and scaled down, as the Leopard-era
 * Mac's were; themes often draw plain outlines at 16 pixels. */
static GdkPixbuf *load_icon(GIcon *icon, int size)
{
	if (size > 24)
		return load_icon_at(icon, size);
	GdkPixbuf *big = load_icon_at(icon, 32);
	int w = gdk_pixbuf_get_width(big), h = gdk_pixbuf_get_height(big);
	double k = (double)size / MAX(w, h);
	GdkPixbuf *s = gdk_pixbuf_scale_simple(big, MAX(1, (int)(w * k + .5)), MAX(1, (int)(h * k + .5)), GDK_INTERP_HYPER);
	g_object_unref(big);
	return s;
}

static GdkPixbuf *load_icon_at(GIcon *icon, int size)
{
	GtkIconTheme *t = gtk_icon_theme_get_default();
	GdkPixbuf *pb = NULL;
	if (icon) {
		GtkIconInfo *ii = gtk_icon_theme_lookup_by_gicon(t, icon, size, GTK_ICON_LOOKUP_FORCE_SIZE);
		if (ii) {
			pb = gtk_icon_info_load_icon(ii, NULL);
			g_object_unref(ii);
		}
	}
	if (!pb) {
		const char *names[] = {"text-x-generic", "unknown", "image-missing", NULL};
		for (int i = 0; names[i] && !pb; i++)
			pb = gtk_icon_theme_load_icon(t, names[i], size, GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
	}
	if (!pb) {
		pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, size, size);
		gdk_pixbuf_fill(pb, 0xd0d0d4ff);
	}
	if (gdk_pixbuf_get_width(pb) != size && gdk_pixbuf_get_height(pb) != size) {
		int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
		double k = (double)size / MAX(w, h);
		GdkPixbuf *s = gdk_pixbuf_scale_simple(pb, MAX(1, (int)(w * k)), MAX(1, (int)(h * k)), GDK_INTERP_BILINEAR);
		g_object_unref(pb);
		pb = s;
	}
	return pb;
}

GdkPixbuf *icon_pixbuf(GIcon *icon, int size)
{
	SizeCache *c = size_cache(size);
	GdkPixbuf *pb = icon ? g_hash_table_lookup(c->pix, icon) : NULL;
	if (pb)
		return pb;
	pb = load_icon(icon, size);
	if (icon)
		g_hash_table_insert(c->pix, g_object_ref(icon), pb);
	else {
		static GdkPixbuf *none[512];
		int k = CLAMP(size, 0, 511);
		if (none[k])
			g_object_unref(pb);
		else
			none[k] = pb;
		pb = none[k];
	}
	return pb;
}

cairo_surface_t *icon_surface(GIcon *icon, int size)
{
	SizeCache *c = size_cache(size);
	cairo_surface_t *s = icon ? g_hash_table_lookup(c->surf, icon) : NULL;
	if (s)
		return s;
	GdkPixbuf *pb = icon_pixbuf(icon, size);
	/* Centred in a size x size square, so every icon sits the same way. */
	s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
	cairo_t *cr = cairo_create(s);
	gdk_cairo_set_source_pixbuf(cr, pb, (size - gdk_pixbuf_get_width(pb)) / 2, size - gdk_pixbuf_get_height(pb));
	cairo_paint(cr);
	cairo_destroy(cr);
	if (icon)
		g_hash_table_insert(c->surf, g_object_ref(icon), s);
	return s;
}

/* A picture as a cairo surface, premultiplied once, so painting it is a plain copy. */
cairo_surface_t *surface_from_pixbuf(GdkPixbuf *pb)
{
	int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	cairo_t *cr = cairo_create(s);
	gdk_cairo_set_source_pixbuf(cr, pb, 0, 0);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_paint(cr);
	cairo_destroy(cr);
	return s;
}

GIcon *icon_for_names(const char *first, ...)
{
	GPtrArray *a = g_ptr_array_new();
	va_list ap;
	va_start(ap, first);
	for (const char *n = first; n; n = va_arg(ap, const char *))
		g_ptr_array_add(a, (char *)n);
	va_end(ap);
	g_ptr_array_add(a, NULL);
	GIcon *i = g_themed_icon_new_from_names((char **)a->pdata, -1);
	g_ptr_array_free(a, TRUE);
	return i;
}

/* Home, Desktop, Documents... get their own pictures. */
GIcon *file_place_icon(GFile *f, gboolean is_dir)
{
	if (!is_dir)
		return NULL;
	if (file_is_trash(f))
		return icon_for_names("user-trash", NULL);
	if (file_is_virtual(f))
		return virtual_tag(f) >= 0 ? icon_for_names("tag", "folder-saved-search", "folder", NULL)
					   : icon_for_names("document-open-recent", "folder-recent", "folder", NULL);
	const char *path = g_file_peek_path(f);
	if (!path)
		return icon_for_names("folder-remote", "folder", NULL);
	if (!strcmp(path, g_get_home_dir()))
		return icon_for_names("user-home", "folder-home", "folder", NULL);
	if (!strcmp(path, "/"))
		return icon_for_names("drive-harddisk", "folder", NULL);
	if (!strcmp(path, "/Applications"))
		return icon_for_names("folder-applications", "folder-development", "folder", NULL);
	static const struct { GUserDirectory d; const char *icon; } dirs[] = {
		{G_USER_DIRECTORY_DESKTOP, "user-desktop"},
		{G_USER_DIRECTORY_DOCUMENTS, "folder-documents"},
		{G_USER_DIRECTORY_DOWNLOAD, "folder-download"},
		{G_USER_DIRECTORY_MUSIC, "folder-music"},
		{G_USER_DIRECTORY_PICTURES, "folder-pictures"},
		{G_USER_DIRECTORY_VIDEOS, "folder-videos"},
		{G_USER_DIRECTORY_PUBLIC_SHARE, "folder-publicshare"},
		{G_USER_DIRECTORY_TEMPLATES, "folder-templates"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(dirs); i++) {
		const char *d = g_get_user_special_dir(dirs[i].d);
		if (d && !strcmp(d, path) && strcmp(d, g_get_home_dir()))
			return icon_for_names(dirs[i].icon, "folder", NULL);
	}
	return icon_for_names("folder", NULL);
}

/* ---- Words ---- */

const char *kind_for_type(const char *type)
{
	static GHashTable *kinds;
	if (!kinds)
		kinds = g_hash_table_new(g_str_hash, g_str_equal);
	const char *k = g_hash_table_lookup(kinds, type);
	if (k)
		return k;
	char *d = g_content_type_is_unknown(type) ? NULL : g_content_type_get_description(type);
	if (!d || !*d) {
		g_free(d);
		d = g_strdup("Document");
	}
	/* "plain text document" -> "Plain text document" */
	gunichar c = g_utf8_get_char(d);
	char buf[8];
	int n = g_unichar_to_utf8(g_unichar_totitle(c), buf);
	char *cap = g_strdup_printf("%.*s%s", n, buf, g_utf8_next_char(d));
	k = g_intern_string(cap);
	g_free(cap);
	g_free(d);
	g_hash_table_insert(kinds, (char *)g_intern_string(type), (char *)k);
	return k;
}

/* What sort of thing a type is, for Group By Kind. */
int kind_category(const char *type, gboolean is_dir, gboolean is_app)
{
	if (is_dir)
		return CAT_FOLDER;
	if (is_app)
		return CAT_APP;
	if (!type)
		return CAT_OTHER;
	if (!strcmp(type, "application/pdf"))
		return CAT_PDF;
	if (g_str_has_prefix(type, "image/"))
		return CAT_PICTURE;
	if (g_str_has_prefix(type, "audio/"))
		return CAT_MUSIC;
	if (g_str_has_prefix(type, "video/"))
		return CAT_MOVIE;
	static const char *sheets[] = {"spreadsheet", "ms-excel", "sheet", "text/csv", "gnumeric", NULL};
	static const char *shows[] = {"presentation", "powerpoint", "slideshow", NULL};
	static const char *docs[] = {"opendocument.text", "msword", "wordprocessing", "rtf", "abiword", "epub", "x-tex", "postscript", NULL};
	static const char *archives[] = {"zip", "x-tar", "gzip", "bzip", "x-xz", "7z", "rar", "compressed", "x-archive", "x-cpio",
					 "x-lzma", "zstd", "x-iso9660", "x-apple-diskimage", "stuffit", NULL};
	for (int i = 0; sheets[i]; i++)
		if (strstr(type, sheets[i]))
			return CAT_SPREADSHEET;
	for (int i = 0; shows[i]; i++)
		if (strstr(type, shows[i]))
			return CAT_PRESENTATION;
	for (int i = 0; docs[i]; i++)
		if (strstr(type, docs[i]))
			return CAT_DOCUMENT;
	for (int i = 0; archives[i]; i++)
		if (strstr(type, archives[i]))
			return CAT_ARCHIVE;
	if (g_str_has_prefix(type, "text/") || g_content_type_is_a(type, "text/plain"))
		return CAT_TEXT;
	return CAT_OTHER;
}

/* "Today, 3:04 pm", "Yesterday, 9:30 am", "12 Dec 2026, 4:05 pm" */
char *format_date(gint64 t)
{
	if (t <= 0)
		return g_strdup("--");
	GDateTime *d = g_date_time_new_from_unix_local(t), *now = g_date_time_new_now_local();
	if (!d) {
		g_date_time_unref(now);
		return g_strdup("--");
	}
	int dy = g_date_time_get_day_of_year(d), ny = g_date_time_get_day_of_year(now);
	int y = g_date_time_get_year(d), yn = g_date_time_get_year(now);
	char *time = g_date_time_format(d, "%-l:%M %p"), *r;
	if (y == yn && dy == ny)
		r = g_strdup_printf("Today, %s", time);
	else if ((y == yn && dy == ny - 1) || (y == yn - 1 && ny == 1 && g_date_time_get_month(d) == 12 && g_date_time_get_day_of_month(d) == 31))
		r = g_strdup_printf("Yesterday, %s", time);
	else {
		char *day = g_date_time_format(d, "%-d %b %Y");
		r = g_strdup_printf("%s, %s", day, time);
		g_free(day);
	}
	g_free(time);
	g_date_time_unref(d);
	g_date_time_unref(now);
	return r;
}

/* "12 KB (12,345 bytes)" */
char *format_size_long(guint64 n)
{
	char digits[32], grouped[48];
	snprintf(digits, sizeof digits, "%" G_GUINT64_FORMAT, n);
	int len = strlen(digits), j = 0;
	for (int i = 0; i < len; i++) {
		if (i && (len - i) % 3 == 0)
			grouped[j++] = ',';
		grouped[j++] = digits[i];
	}
	grouped[j] = 0;
	char *s = g_format_size(n);
	char *r = n < 1000 ? g_strdup_printf("%s", n == 1 ? "1 byte" : s) : g_strdup_printf("%s (%s bytes)", s, grouped);
	if (n < 1000 && n != 1) {
		g_free(r);
		r = g_strdup_printf("%s bytes", grouped);
	}
	g_free(s);
	return r;
}

gboolean file_is_trash(GFile *f)
{
	return f && g_file_has_uri_scheme(f, "trash");
}

/* What a person calls a place: "Trash", "dylan", "Documents". */
char *file_display_name(GFile *f)
{
	if (file_is_virtual(f)) {
		int t = virtual_tag(f);
		return g_strdup(t >= 0 ? tag_names[t] : "Recents");
	}
	if (file_is_trash(f)) {
		char *p = g_file_get_path(f);
		gboolean root = !p || !strcmp(p, "/");
		g_free(p);
		g_autofree char *uri = g_file_get_uri(f);
		if (root || !strcmp(uri, "trash:///"))
			return g_strdup("Trash");
	}
	GFileInfo *i = g_file_query_info(f, G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME, 0, NULL, NULL);
	char *n = NULL;
	if (i) {
		n = g_strdup(g_file_info_get_display_name(i));
		g_object_unref(i);
	}
	if (!n)
		n = g_file_get_parse_name(f);
	return n;
}

char *file_display_path(GFile *f)
{
	if (file_is_trash(f))
		return g_strdup("Trash");
	if (file_is_virtual(f))
		return file_display_name(f);
	return g_file_get_parse_name(f);
}

/* A private folder for this run's scratch files (PDF pages for Quick View). */
static char *dir;

const char *temp_dir(void)
{
	if (!dir) {
		const char *base = g_get_user_runtime_dir();
		char *tmpl = g_build_filename(base && g_file_test(base, G_FILE_TEST_IS_DIR) ? base : g_get_tmp_dir(), "g4-files-XXXXXX", NULL);
		dir = g_mkdtemp(tmpl);
		if (!dir) {
			g_free(tmpl);
			dir = g_strdup(g_get_tmp_dir());
		}
	}
	return dir;
}

static void cleanup_temp(void)
{
	/* Only ever this run's own empty scratch folder: its files are removed as used. */
	if (dir && strstr(dir, "g4-files-"))
		g_rmdir(dir);
}

void show_error(GtkWindow *parent, const char *primary, const char *secondary)
{
	GtkWidget *d = gtk_message_dialog_new(parent, GTK_DIALOG_DESTROY_WITH_PARENT | (parent ? GTK_DIALOG_MODAL : 0),
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", primary);
	if (secondary)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", secondary);
	gtk_window_set_title(GTK_WINDOW(d), "Files");
	g_signal_connect(d, "response", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_widget_show(d);
}

/* ---- Look ---- */

/* (in the theme's colours, g4_*: Light and Dark both; Quick Look stays dark) */
static const char *CSS =
	"window.g4-files, window.g4-files-aux { background: @g4_window; }"
	".g4-files label, .g4-files entry, .g4-files button, .g4-files-aux label, .g4-files-aux entry, .g4-files-aux button,"
	" .g4-files treeview, .g4-files-aux treeview { font-family: Inter; font-size: 13px; color: @g4_text; }"
	".g4-files .bar-holder, .g4-files .bar-holder viewport { background: none; border: none; box-shadow: none; }"
	".g4-files .toolbar { background: mix(@g4_toolbar_top, @g4_toolbar_bottom, 0.5); border-bottom: 1px solid @g4_toolbar_line; padding: 6px 10px 7px; }"
	".g4-files .toolbar button { min-height: 22px; min-width: 26px; padding: 0 7px; border-radius: 5px; border: 1px solid @g4_border;"
	"  background: @g4_control; box-shadow: 0 1px @g4_shadow; color: mix(@g4_text_secondary, @g4_text, 0.3); outline: none; }"
	".g4-files .toolbar button:hover { background: @g4_control_hover; }"
	".g4-files .toolbar button:active { background: @g4_control_active; color: @g4_text; }"
	".g4-files .toolbar button:checked { background: mix(@g4_text_secondary, @g4_window, 0.2); border-color: @g4_border; color: #ffffff; }"
	".g4-files .toolbar button:disabled { color: @g4_text_disabled; background: @g4_control_disabled; }"
	".g4-files .toolbar .linked button { border-radius: 0; border-right-width: 0; }"
	".g4-files .toolbar .linked button:first-child { border-radius: 5px 0 0 5px; }"
	".g4-files .toolbar .linked button:last-child { border-radius: 0 5px 5px 0; border-right-width: 1px; }"
	".g4-files .toolbar entry { min-height: 22px; border-radius: 6px; border: 1px solid @g4_border; background: @g4_content; padding: 0 6px; box-shadow: none; }"
	".g4-files .toolbar entry:focus { border-color: @g4_accent; box-shadow: 0 0 0 3px alpha(@g4_accent, .28); }"
	".g4-files .tabbar { background: @g4_toolbar_bottom; border-bottom: 1px solid @g4_toolbar_line; min-height: 24px; }"
	".g4-files .tabbar .tab { border: none; border-right: 1px solid @g4_toolbar_line; border-radius: 0; background: @g4_toolbar_bottom; box-shadow: none;"
	"  padding: 0 4px; min-height: 24px; }"
	".g4-files .tabbar .tab:hover { background: shade(@g4_toolbar_bottom, 0.96); }"
	".g4-files .tabbar .tab.current { background: @g4_window; }"
	".g4-files .tabbar .tab label { font-size: 12px; color: @g4_text_secondary; }"
	".g4-files .tabbar .tab.current label { color: @g4_text; }"
	".g4-files .tabbar .tab.drop-row { background: alpha(@g4_accent, .3); }"
	".g4-files .tabbar button.close, .g4-files .tabbar button.new-tab { border: none; background: none; box-shadow: none; padding: 0 3px;"
	"  min-height: 16px; min-width: 16px; color: @g4_text_secondary; }"
	".g4-files .tabbar button.close:hover, .g4-files .tabbar button.new-tab:hover { background: @g4_hover; border-radius: 3px; }"
	".g4-files .pane { background: @g4_content; border-left: 1px solid @g4_separator; }"
	".g4-files .pane .pane-name { font-weight: 600; font-size: 14px; }"
	".g4-files .pane .pane-kind, .g4-files .pane .key { color: @g4_text_secondary; font-size: 12px; }"
	".g4-files .pane .pane-value { font-size: 12px; color: @g4_text; }"
	".g4-files .pane .pane-head { font-weight: 700; font-size: 13px; }"
	".g4-files .pane .pane-rule { background: @g4_separator; min-height: 1px; }"
	".g4-files .pane button.link { border: none; background: none; box-shadow: none; padding: 0 2px; min-height: 16px; color: @g4_link; }"
	".g4-files .pane button.link label { color: @g4_link; font-size: 12px; }"
	".g4-files .pane button.action { border: none; background: none; box-shadow: none; padding: 2px 6px; color: @g4_text_secondary; }"
	".g4-files .pane button.action:hover { background: @g4_hover; border-radius: 6px; }"
	".g4-files .pane button.action label { font-size: 11px; color: @g4_text_secondary; }"
	".g4-files .pane .tag-name { font-size: 12px; }"
	".g4-files .gallery-strip { background: @g4_content; }"
	".g4-files .group-head { font-weight: 700; }"
	".tags-pop .pop-title { font-weight: 700; padding: 0 2px 4px; }"
	".g4-files .sidebar, .g4-files .sidebar list, .g4-files .sidebar viewport { background: @g4_sidebar; border: none; }"
	".g4-files .sidebar { border-right: 1px solid @g4_separator; }"
	".g4-files .sidebar list { padding: 4px 0 10px; }"
	".g4-files .sidebar .section { font-size: 11px; font-weight: 700; color: @g4_text_secondary; padding: 10px 12px 3px; }"
	".g4-files .sidebar row { padding: 2px 6px 2px 16px; min-height: 22px; background: none; border: none; outline: none; box-shadow: none; }"
	".g4-files .sidebar row:hover { background: @g4_hover; }"
	".g4-files .sidebar row:selected { background: @g4_accent; }"
	".g4-files .sidebar row:selected label { color: #ffffff; font-weight: 600; }"
	".g4-files .sidebar row.drop-row, .g4-files .sidebar row:drop(active) { background: alpha(@g4_accent, .18); box-shadow: inset 0 0 0 2px @g4_accent; }"
	".g4-files .sidebar button { padding: 0 3px; min-height: 16px; min-width: 16px; border: none; background: none; box-shadow: none; color: @g4_text_secondary; }"
	".g4-files .sidebar row:selected button { color: #ffffff; }"
	".g4-files .sidebar .side-glyph { color: @g4_text_secondary; }"
	".g4-files .sidebar row:selected .side-glyph { color: #ffffff; }"
	".g4-files .content, .g4-files .content viewport { background: @g4_content; }"
	".g4-files .pathbar { background: @g4_window; border-top: 1px solid @g4_separator; padding: 0 6px; min-height: 22px; }"
	".g4-files .pathbar button { border: none; background: none; box-shadow: none; padding: 1px 3px; min-height: 18px; border-radius: 4px; }"
	".g4-files .pathbar button:hover { background: @g4_hover; }"
	".g4-files .pathbar button label { font-size: 12px; }"
	".g4-files .pathbar .sep { color: @g4_text_secondary; font-size: 10px; }"
	".g4-files .status { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-top: 1px solid @g4_toolbar_line; min-height: 22px; padding: 0 10px; }"
	".g4-files .status label { font-size: 12px; color: @g4_text_secondary; }"
	".g4-files .status scale { min-width: 90px; padding: 0; margin: 0; }"
	".g4-files .status scale trough { min-height: 3px; background: @g4_trough; border: none; border-radius: 2px; }"
	".g4-files .status scale slider { min-width: 11px; min-height: 11px; margin: -5px; border-radius: 6px; background: #ffffff; border: 1px solid @g4_border; }"
	".g4-files treeview.view, .g4-files-aux treeview.view { background-color: transparent; }"
	".g4-files treeview.view:selected, .g4-files-aux treeview.view:selected { background-color: @g4_accent; color: #ffffff; }"
	".g4-files treeview.view:selected:backdrop { background-color: @g4_unfocused_selection; color: @g4_text; }"
	".g4-files treeview.view header button { background: @g4_header; border: none; border-bottom: 1px solid @g4_separator; border-right: 1px solid @g4_separator;"
	"  box-shadow: none; padding: 1px 6px; min-height: 18px; }"
	".g4-files treeview.view header button label { color: @g4_text_secondary; font-size: 12px; font-weight: 500; }"
	".g4-files treeview.view header button:hover { background: @g4_control_hover; }"
	".g4-files treeview.view.dnd-row { border: 2px solid @g4_accent; }"
	".g4-files .column { background: @g4_content; border-right: 1px solid @g4_separator; }"
	".g4-files .preview { background: @g4_content; padding: 18px 14px; }"
	".g4-files .preview .name { font-weight: 600; }"
	".g4-files .preview .key, .g4-files-aux .key { color: @g4_text_secondary; }"
	".g4-files .rename entry, .g4-files entry.rename { border: 1px solid @g4_accent; border-radius: 3px; padding: 0 3px; min-height: 18px; background: @g4_content;"
	"  box-shadow: 0 1px 4px rgba(0,0,0,.25); }"
	".g4-files paned > separator { background: @g4_separator; min-width: 1px; min-height: 1px; }"
	".g4-files .covers-pane > separator { min-height: 6px; background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-top: 1px solid @g4_toolbar_line; }"
	".g4-files-aux.quickview { background: #2b2b2e; }"
	".g4-files-aux.quickview label { color: #f2f2f4; }"
	".g4-files-aux.quickview .sub { color: #a9a9ae; }"
	".g4-files-aux.quickview .title { font-weight: 600; }"
	".g4-files-aux.quickview textview, .g4-files-aux.quickview textview text { background: @g4_content; color: @g4_text; font-family: Inter; font-size: 12px; }"
	".g4-files-aux.quickview scrolledwindow { border: none; }"
	".g4-files-aux.quickview .qv-bar { padding: 6px 10px; background-image: linear-gradient(#45454a, #38383c); border-bottom: 1px solid #1c1c1e; }"
	".g4-files-aux.quickview .qv-bar button { min-height: 22px; padding: 1px 9px; border-radius: 5px; border: 1px solid #1f1f22;"
	"  background-image: linear-gradient(#5c5c61, #4e4e53); box-shadow: inset 0 1px rgba(255,255,255,.10); color: #f2f2f4; }"
	".g4-files-aux.quickview .qv-bar button:hover { background-image: linear-gradient(#67676c, #58585d); }"
	".g4-files-aux.quickview .qv-bar button:active { background-image: linear-gradient(#45454a, #505055); }"
	".g4-files-aux.info { background: @g4_window; }"
	".g4-files-aux.prefs, .g4-files-aux.view-options { background: @g4_window; }"
	".g4-files-aux .prefbar-bg { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-bottom: 1px solid @g4_toolbar_line; }"
	".g4-files-aux .prefbar { padding: 4px 8px 2px; }"
	".g4-files-aux .prefbar button { border: none; background: none; box-shadow: none; padding: 4px 6px 3px; border-radius: 6px; min-width: 70px; color: @g4_text_secondary; }"
	".g4-files-aux .prefbar button:checked { background-color: alpha(@g4_text, .09); color: @g4_text; }"
	".g4-files-aux .prefbar button label { font-size: 12px; }"
	".g4-files-aux .pref-heading { font-weight: 600; font-size: 13px; }"
	".g4-files-aux .pref-note, .g4-files-aux .vo-value { color: @g4_text_secondary; font-size: 11px; }"
	".g4-files-aux.prefs checkbutton label, .g4-files-aux.view-options label { font-size: 13px; }"
	".g4-files-aux .vo-caption { font-size: 12px; }"
	".g4-files-aux.info .name { font-weight: 600; font-size: 14px; }"
	".g4-files-aux.info expander title label { font-weight: 600; }"
	".g4-files-aux.info .small, .g4-files-aux .small { font-size: 11px; }"
	".g4-files-aux.progress { background: @g4_window; }"
	".g4-files-aux.progress .job { padding: 10px 14px; border-bottom: 1px solid @g4_separator; }";

/* ---- The theme's colours, for what Files draws itself (files.h) ---- */

unsigned c_text = 0x1d1d1f, c_grey = 0x77777d, c_window = 0xf6f6f8, c_accent = 0x0a78f0, c_content = 0xffffff, c_row_alt = 0xf4f5f5, c_separator = 0xe1e1e5,
	 c_unfocused = 0xcfcfd4;

static unsigned theme_colour(GtkStyleContext *sc, const char *name, unsigned fallback)
{
	GdkRGBA c;
	if (!gtk_style_context_lookup_color(sc, name, &c))
		return fallback;
	return ((unsigned)(c.red * 255 + .5) << 16) | ((unsigned)(c.green * 255 + .5) << 8) | (unsigned)(c.blue * 255 + .5);
}

void theme_colours_update(void)
{
	GtkWidgetPath *path = gtk_widget_path_new();
	gtk_widget_path_append_type(path, GTK_TYPE_WINDOW);
	GtkStyleContext *sc = gtk_style_context_new();
	gtk_style_context_set_path(sc, path);
	gtk_style_context_set_screen(sc, gdk_screen_get_default());
	c_text = theme_colour(sc, "g4_text", 0x1d1d1f);
	c_grey = theme_colour(sc, "g4_text_secondary", 0x77777d);
	c_window = theme_colour(sc, "g4_window", 0xf6f6f8);
	c_accent = theme_colour(sc, "g4_accent", 0x0a78f0);
	c_content = theme_colour(sc, "g4_content", 0xffffff);
	c_row_alt = theme_colour(sc, "g4_row_alt", 0xf4f5f5);
	c_separator = theme_colour(sc, "g4_separator", 0xe1e1e5);
	c_unfocused = theme_colour(sc, "g4_unfocused_selection", 0xcfcfd4);
	g_object_unref(sc);
	gtk_widget_path_unref(path);
}

static gboolean theme_later(gpointer u)
{
	(void)u;
	theme_colours_update();
	for (GList *w = gtk_window_list_toplevels(); w; w = g_list_delete_link(w, w))
		gtk_widget_queue_draw(w->data);
	return G_SOURCE_REMOVE;
}

static void on_theme_changed(GObject *o, GParamSpec *p, gpointer u)
{
	(void)o;
	(void)p;
	(void)u;
	g_idle_add(theme_later, NULL);   /* (once GTK has read the new theme) */
}

/* ---- Starting ---- */

typedef struct {
	ViewMode mode;
	char *quickview, *info;
	int demo, width, height;
} Opts;

static ViewMode parse_view(const char *s)
{
	if (!g_ascii_strcasecmp(s, "list"))
		return VIEW_LIST;
	if (!g_ascii_strcasecmp(s, "columns"))
		return VIEW_COLUMNS;
	if (!g_ascii_strcasecmp(s, "gallery"))
		return VIEW_GALLERY;
	if (!g_ascii_strcasecmp(s, "covers") || !g_ascii_strcasecmp(s, "coverflow"))
		return VIEW_COVERS;
	return VIEW_ICONS;
}

static int first_size_w, first_size_h;
static gboolean daemon_mode;
void volumes_watch(void);
void volumes_unwatch(void);

/* g4-files --op (see the top): one operation, for tests. */
static int run_test_op(GApplicationCommandLine *cl, const char *op, char **args, int n)
{
	/* Never in the copy already running for the session: no dialogs there, ever. */
	if (g_application_command_line_get_is_remote(cl)) {
		g_application_command_line_printerr(cl, "g4-files: --op runs only in a copy of its own (G4_FILES_NO_UNIQUE=1)\n");
		return 1;
	}
	ops_test_mode = TRUE;
	ops_test_answer(g_getenv("G4_FILES_TEST_ANSWER"));
	if (!strcmp(op, "rename") && n == 2) {
		GFile *f = g_application_command_line_create_file_for_arg(cl, args[0]);
		ops_rename(NULL, f, args[1]);
		g_object_unref(f);
		return 0;
	}
	OpKind kind;
	int first = 0;
	if ((!strcmp(op, "copy") || !strcmp(op, "move")) && n >= 2) {
		kind = op[0] == 'c' ? OP_COPY : OP_MOVE;
		first = 1;
	} else if (!strcmp(op, "duplicate") && n >= 1) {
		kind = OP_DUPLICATE;
	} else if (!strcmp(op, "trash") && n >= 1) {
		kind = OP_TRASH;
	} else if (!strcmp(op, "put-back") && n >= 1) {
		kind = OP_PUT_BACK;
	} else if (!strcmp(op, "empty-trash")) {
		kind = OP_EMPTY_TRASH;
	} else {
		g_application_command_line_printerr(cl, "g4-files: --op %s: see the top of main.c\n", op);
		return 1;
	}
	GFile *dest = first ? g_application_command_line_create_file_for_arg(cl, args[0]) : NULL;
	GList *sources = NULL;
	for (int i = first; i < n; i++) {
		GFile *f = g_application_command_line_create_file_for_arg(cl, args[i]);
		if (kind == OP_PUT_BACK) {
			GFile *t = ops_trash_item_from(g_file_peek_path(f), NULL);
			if (!t)
				g_application_command_line_printerr(cl, "g4-files: %s isn't in the Trash\n", args[i]);
			g_object_unref(f);
			f = t;
		}
		if (f)
			sources = g_list_append(sources, f);
	}
	ops_run(NULL, kind, sources, dest);
	g_list_free_full(sources, g_object_unref);
	g_clear_object(&dest);
	return 0;
}

static int on_command_line(GApplication *a, GApplicationCommandLine *cl, gpointer u)
{
	(void)a;
	(void)u;
	int argc;
	char **argv = g_application_command_line_get_arguments(cl, &argc);
	Opts o = {VIEW_ICONS, NULL, NULL, 0, 0, 0};
	GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
	gboolean only_files = FALSE, daemon = FALSE, quit = FALSE, preferences = FALSE;
	for (int i = 1; i < argc; i++) {
		const char *s = argv[i];
		if (!only_files && !strcmp(s, "--op") && i + 1 < argc) {
			int r = run_test_op(cl, argv[i + 1], argv + i + 2, argc - i - 2);
			g_ptr_array_unref(files);
			g_strfreev(argv);
			return r;
		} else if (!only_files && !strcmp(s, "--")) {
			only_files = TRUE;
		} else if (!only_files && !strcmp(s, "--view") && i + 1 < argc) {
			o.mode = parse_view(argv[++i]);
		} else if (!only_files && g_str_has_prefix(s, "--view=")) {
			o.mode = parse_view(s + 7);
		} else if (!only_files && !strcmp(s, "--preferences")) {
			preferences = TRUE;
		} else if (!only_files && !strcmp(s, "--quickview") && i + 1 < argc) {
			o.quickview = argv[++i];
		} else if (!only_files && !strcmp(s, "--info") && i + 1 < argc) {
			o.info = argv[++i];
		} else if (!only_files && !strcmp(s, "--demo") && i + 1 < argc) {
			o.demo = atoi(argv[++i]);
		} else if (!only_files && !strcmp(s, "--daemon")) {
			daemon = TRUE;
		} else if (!only_files && (!strcmp(s, "--quit") || !strcmp(s, "-q"))) {
			quit = TRUE;
		} else if (!only_files && (!strcmp(s, "--version") || !strcmp(s, "-V"))) {
			g_application_command_line_print(cl, "Files (G4 Linux) 1.0\n");
			g_ptr_array_unref(files);
			g_strfreev(argv);
			return 0;
		} else if (!only_files && (!strcmp(s, "--help") || !strcmp(s, "-h"))) {
			g_application_command_line_print(cl, "Usage: g4-files [--view icons|list|columns|gallery|covers] [PATH|URI...]\n"
							      "       g4-files --daemon | --quit\n");
			g_ptr_array_unref(files);
			g_strfreev(argv);
			return 0;
		} else if (!only_files && !strcmp(s, "--fps")) {
			debug_fps = TRUE;
		} else if (!only_files && !strcmp(s, "--size") && i + 1 < argc) {
			sscanf(argv[++i], "%dx%d", &o.width, &o.height);
		} else if (!only_files && s[0] == '-' && s[1] == '-') {
			g_application_command_line_printerr(cl, "g4-files: unknown option %s\n", s);
		} else {
			g_ptr_array_add(files, g_application_command_line_create_file_for_arg(cl, s));
		}
	}
	if (quit) {
		if (daemon_mode) {
			daemon_mode = FALSE;
			desktop_stop();
			volumes_unwatch();
			g_application_release(G_APPLICATION(app));
		}
		g_ptr_array_unref(files);
		g_strfreev(argv);
		return 0;
	}
	if (daemon) {
		/* In the background for the session: no window unless one is asked for. */
		if (!daemon_mode) {
			daemon_mode = TRUE;
			g_application_hold(G_APPLICATION(app));
			volumes_watch();
			desktop_start();
			prefs_purge_trash();        /* (Remove items from the Trash after 30 days) */
		}
		if (!files->len && !o.quickview && !o.info) {
			g_ptr_array_unref(files);
			g_strfreev(argv);
			return 0;
		}
	}
	if (o.width >= 400 && o.height >= 300) {
		first_size_w = o.width;
		first_size_h = o.height;
	}
	if (o.info) {
		GFile *f = g_application_command_line_create_file_for_arg(cl, o.info);
		info_show(NULL, f);
		g_object_unref(f);
	}
	if (o.quickview) {
		GFile *f = g_application_command_line_create_file_for_arg(cl, o.quickview);
		GFile *dir = g_file_get_parent(f);
		Win *w = win_new(dir ? dir : f, o.mode);
		w->select_after = g_list_prepend(NULL, g_object_ref(f));
		w->quickview_after = TRUE;
		g_clear_object(&dir);
		g_object_unref(f);
	}
	for (guint i = 0; i < files->len; i++) {
		GFile *f = files->pdata[i];
		GFileType t = g_file_query_file_type(f, 0, NULL);
		if (t == G_FILE_TYPE_REGULAR || t == G_FILE_TYPE_SPECIAL) {
			/* A file: show it in its folder. */
			GFile *dir = g_file_get_parent(f);
			Win *w = win_new(dir ? dir : f, o.mode);
			w->select_after = g_list_prepend(NULL, g_object_ref(f));
			g_clear_object(&dir);
		} else {
			win_new(f, o.mode);
		}
	}
	if (preferences)
		prefs_show(windows ? GTK_WINDOW(((Win *)g_list_last(windows)->data)->window) : NULL, 0);
	if (!files->len && !o.quickview && !o.info && !preferences) {
		/* Asked for again with no folder (its icon in the Dock or in Applications): if
		   Files is already in front, another window, as people expect; if not, bring its
		   window forward (or back from the Dock). */
		gboolean front = FALSE;
		for (GList *l = windows; l; l = l->next)
			front |= gtk_window_is_active(GTK_WINDOW(((Win *)l->data)->window));
		if (windows && !front)
			gtk_window_present(GTK_WINDOW(((Win *)g_list_last(windows)->data)->window));
		else {
			GFile *where = prefs_new_window_location();   /* (Preferences > General) */
			win_new(where, o.mode);
			g_object_unref(where);
		}
	}
	if (o.demo > 0 && windows) {
		Win *w = g_list_last(windows)->data;
		win_set_mode(w, VIEW_COVERS);
		covers_demo(w->covers, o.demo);
	}
	g_ptr_array_unref(files);
	g_strfreev(argv);
	return 0;
}

int first_window_size(int *w, int *h);
int first_window_size(int *w, int *h)
{
	if (!first_size_w)
		return FALSE;
	*w = first_size_w;
	*h = first_size_h;
	first_size_w = 0;
	return TRUE;
}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win. */
static void g4_colour_fallback(void)
{
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		gboolean have = g_file_test(f, G_FILE_TEST_EXISTS);
		if (have) {
			GtkCssProvider *p = gtk_css_provider_new();
			if (gtk_css_provider_load_from_path(p, f, NULL))
				gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
									  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
			g_object_unref(p);
		}
		g_free(f);
		if (have)
			return;
	}
}

static void on_startup(GApplication *a, gpointer u)
{
	(void)a;
	(void)u;
	g_set_application_name("Files");
	/* Again now GTK is set up, in case it chose a class of its own from the name. */
	gdk_set_program_class("Files");
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
	theme_colours_update();
	g_signal_connect(gtk_settings_get_default(), "notify::gtk-theme-name", G_CALLBACK(on_theme_changed), NULL);
	g_signal_connect(gtk_settings_get_default(), "notify::gtk-color-scheme", G_CALLBACK(on_theme_changed), NULL);   /* (a switch, by libg4-appearance) */
	char *m = g_find_program_in_path("mutool");
	have_mutool = m != NULL;
	g_free(m);
	m = g_find_program_in_path("jpegtran");
	have_jpegtran = m != NULL;
	g_free(m);
	prefs_load();
	apps_init();
	thumbs_init();
	files_menus_install();
}

int main(int argc, char **argv)
{
	g4_t_start = g_get_monotonic_time();
	gdk_set_allowed_backends("x11");
	/* WM_CLASS ("g4-files", "Files"): the menu bar names the app from it. */
	g_set_prgname("g4-files");
	gdk_set_program_class("Files");
	GApplicationFlags flags = G_APPLICATION_HANDLES_COMMAND_LINE;
	if (!g_strcmp0(g_getenv("G4_FILES_NO_UNIQUE"), "1"))
		flags |= G_APPLICATION_NON_UNIQUE;
	app = gtk_application_new("org.g4linux.Files", flags);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	cleanup_temp();
	g_object_unref(app);
	return r;
}
