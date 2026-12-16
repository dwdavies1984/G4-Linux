/* Files: G4 Linux's file browser, in the spirit of the Leopard-era Mac's.
 *
 *   g4-files [--view icons|list|columns|covers] [PATH|URI...]
 *
 * Opens a window at each folder given (a file given opens its folder with it chosen),
 * or at the home folder. One copy runs per session: a second start opens its windows
 * in the first, at once.
 *
 *   g4-files --daemon   stay running for the session with no window (g4-session starts
 *                       it), so windows open fast, and mount and open removable disks
 *                       when they are put in (volumes.c)
 *   g4-files --quit     stop that background copy (open windows stay)
 *
 * For testing and screenshots:
 *
 *   --quickview FILE   open FILE's folder with FILE chosen and Quick View showing
 *   --info FILE        open FILE's Get Info window
 *   --demo SECONDS     in the Covers view, glide back and forth for SECONDS
 *   --fps              print the Covers view's frame rate and drawing time
 *   --size WxH         the first window's size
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
gboolean have_mutool;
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

static const char *CSS =
	"window.g4-files, window.g4-files-aux { background: #f6f6f8; }"
	".g4-files label, .g4-files entry, .g4-files button, .g4-files-aux label, .g4-files-aux entry, .g4-files-aux button,"
	" .g4-files treeview, .g4-files-aux treeview { font-family: Inter; font-size: 13px; color: #1d1d1f; }"
	".g4-files .bar-holder, .g4-files .bar-holder viewport { background: none; border: none; box-shadow: none; }"
	".g4-files .toolbar { background-image: linear-gradient(#f5f5f7, #e3e3e7); border-bottom: 1px solid #c3c3c8; padding: 6px 10px 7px; }"
	".g4-files .toolbar button { min-height: 22px; min-width: 26px; padding: 0 7px; border-radius: 5px; border: 1px solid #b4b4ba;"
	"  background-image: linear-gradient(#ffffff, #eeeef1); box-shadow: 0 1px rgba(0,0,0,.06); color: #4a4a4f; outline: none; }"
	".g4-files .toolbar button:hover { background-image: linear-gradient(#ffffff, #e6e6ea); }"
	".g4-files .toolbar button:active, .g4-files .toolbar button:checked { background-image: linear-gradient(#cfcfd4, #dcdce0); color: #1d1d1f; }"
	".g4-files .toolbar button:disabled { color: #b0b0b5; background-image: linear-gradient(#f9f9fa, #f1f1f3); }"
	".g4-files .toolbar .linked button { border-radius: 0; border-right-width: 0; }"
	".g4-files .toolbar .linked button:first-child { border-radius: 5px 0 0 5px; }"
	".g4-files .toolbar .linked button:last-child { border-radius: 0 5px 5px 0; border-right-width: 1px; }"
	".g4-files .toolbar entry { min-height: 22px; border-radius: 11px; border: 1px solid #b4b4ba; background: #ffffff; padding: 0 8px; box-shadow: inset 0 1px rgba(0,0,0,.06); }"
	".g4-files .toolbar entry:focus { border-color: #0a78f0; box-shadow: 0 0 0 2px rgba(10,120,240,.3); }"
	".g4-files .sidebar, .g4-files .sidebar list, .g4-files .sidebar viewport { background: #e8ebef; border: none; }"
	".g4-files .sidebar { border-right: 1px solid #c8ccd2; }"
	".g4-files .sidebar list { padding: 4px 0 10px; }"
	".g4-files .sidebar .section { font-size: 11px; font-weight: 700; color: #7b8089; padding: 10px 12px 3px; }"
	".g4-files .sidebar row { padding: 2px 6px 2px 16px; min-height: 22px; background: none; border: none; outline: none; box-shadow: none; }"
	".g4-files .sidebar row:hover { background: rgba(0,0,0,.04); }"
	".g4-files .sidebar row:selected { background: #0a78f0; }"
	".g4-files .sidebar row:selected label { color: #ffffff; font-weight: 600; }"
	".g4-files .sidebar row.drop-row, .g4-files .sidebar row:drop(active) { background: rgba(10,120,240,.18); box-shadow: inset 0 0 0 2px #0a78f0; }"
	".g4-files .sidebar button { padding: 0 3px; min-height: 16px; min-width: 16px; border: none; background: none; box-shadow: none; color: #6b6f77; }"
	".g4-files .sidebar row:selected button { color: #ffffff; }"
	".g4-files .sidebar .side-glyph { color: #76777c; }"
	".g4-files .sidebar row:selected .side-glyph { color: #ffffff; }"
	".g4-files .content, .g4-files .content viewport { background: #ffffff; }"
	".g4-files .pathbar { background: #f6f6f8; border-top: 1px solid #d6d6db; padding: 0 6px; min-height: 22px; }"
	".g4-files .pathbar button { border: none; background: none; box-shadow: none; padding: 1px 3px; min-height: 18px; border-radius: 4px; }"
	".g4-files .pathbar button:hover { background: rgba(0,0,0,.06); }"
	".g4-files .pathbar button label { font-size: 12px; }"
	".g4-files .pathbar .sep { color: #8e8e93; font-size: 10px; }"
	".g4-files .status { background-image: linear-gradient(#ececef, #dcdce0); border-top: 1px solid #c3c3c8; min-height: 22px; padding: 0 10px; }"
	".g4-files .status label { font-size: 12px; color: #4a4a4f; }"
	".g4-files .status scale { min-width: 90px; padding: 0; margin: 0; }"
	".g4-files .status scale trough { min-height: 3px; background: #b9b9be; border: none; border-radius: 2px; }"
	".g4-files .status scale slider { min-width: 11px; min-height: 11px; margin: -5px; border-radius: 6px; background: #ffffff; border: 1px solid #9a9aa0; }"
	".g4-files treeview.view, .g4-files-aux treeview.view { background-color: transparent; }"
	".g4-files treeview.view:selected, .g4-files-aux treeview.view:selected { background-color: #0a78f0; color: #ffffff; }"
	".g4-files treeview.view:selected:backdrop { background-color: #c9c9ce; color: #1d1d1f; }"
	".g4-files treeview.view header button { background: #ffffff; border: none; border-bottom: 1px solid #d6d6db; border-right: 1px solid #e6e6ea;"
	"  box-shadow: none; padding: 1px 6px; min-height: 18px; }"
	".g4-files treeview.view header button label { color: #4a4a4f; font-size: 12px; font-weight: 500; }"
	".g4-files treeview.view header button:hover { background: #f3f3f5; }"
	".g4-files treeview.view.dnd-row { border: 2px solid #0a78f0; }"
	".g4-files .column { background: #ffffff; border-right: 1px solid #e1e1e6; }"
	".g4-files .preview { background: #ffffff; padding: 18px 14px; }"
	".g4-files .preview .name { font-weight: 600; }"
	".g4-files .preview .key, .g4-files-aux .key { color: #77777d; }"
	".g4-files .rename entry, .g4-files entry.rename { border: 1px solid #0a78f0; border-radius: 3px; padding: 0 3px; min-height: 18px; background: #ffffff;"
	"  box-shadow: 0 1px 4px rgba(0,0,0,.25); }"
	".g4-files paned > separator { background: #c8ccd2; min-width: 1px; min-height: 1px; }"
	".g4-files .covers-pane > separator { min-height: 6px; background-image: linear-gradient(#e9e9ec, #d2d2d6); border-top: 1px solid #b8b8bd; }"
	".g4-files-aux.quickview { background: #2b2b2e; }"
	".g4-files-aux.quickview label { color: #f2f2f4; }"
	".g4-files-aux.quickview .sub { color: #a9a9ae; }"
	".g4-files-aux.quickview .title { font-weight: 600; }"
	".g4-files-aux.quickview textview, .g4-files-aux.quickview textview text { background: #ffffff; color: #1d1d1f; font-family: Inter; font-size: 12px; }"
	".g4-files-aux.quickview scrolledwindow { border: none; }"
	".g4-files-aux.info { background: #ececef; }"
	".g4-files-aux.info .name { font-weight: 600; font-size: 14px; }"
	".g4-files-aux.info expander title label { font-weight: 600; }"
	".g4-files-aux.info .small, .g4-files-aux .small { font-size: 11px; }"
	".g4-files-aux.progress { background: #f6f6f8; }"
	".g4-files-aux.progress .job { padding: 10px 14px; border-bottom: 1px solid #dcdce0; }";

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
	if (!g_ascii_strcasecmp(s, "covers"))
		return VIEW_COVERS;
	return VIEW_ICONS;
}

static int first_size_w, first_size_h;
static gboolean daemon_mode;
void volumes_watch(void);
void volumes_unwatch(void);

static int on_command_line(GApplication *a, GApplicationCommandLine *cl, gpointer u)
{
	(void)a;
	(void)u;
	int argc;
	char **argv = g_application_command_line_get_arguments(cl, &argc);
	Opts o = {VIEW_ICONS, NULL, NULL, 0, 0, 0};
	GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
	gboolean only_files = FALSE, daemon = FALSE, quit = FALSE;
	for (int i = 1; i < argc; i++) {
		const char *s = argv[i];
		if (!only_files && !strcmp(s, "--")) {
			only_files = TRUE;
		} else if (!only_files && !strcmp(s, "--view") && i + 1 < argc) {
			o.mode = parse_view(argv[++i]);
		} else if (!only_files && g_str_has_prefix(s, "--view=")) {
			o.mode = parse_view(s + 7);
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
			g_application_command_line_print(cl, "Usage: g4-files [--view icons|list|columns|covers] [PATH|URI...]\n"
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
	if (!files->len && !o.quickview && !o.info) {
		/* Asked for again with no folder (its icon in the Dock or in Applications): if
		   Files is already in front, another window, as people expect; if not, bring its
		   window forward (or back from the Dock). */
		gboolean front = FALSE;
		for (GList *l = windows; l; l = l->next)
			front |= gtk_window_is_active(GTK_WINDOW(((Win *)l->data)->window));
		if (windows && !front)
			gtk_window_present(GTK_WINDOW(((Win *)g_list_last(windows)->data)->window));
		else {
			GFile *home = g_file_new_for_path(g_get_home_dir());
			win_new(home, o.mode);
			g_object_unref(home);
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

static void on_startup(GApplication *a, gpointer u)
{
	(void)a;
	(void)u;
	g_set_application_name("Files");
	/* Again now GTK is set up, in case it chose a class of its own from the name. */
	gdk_set_program_class("Files");
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
	char *m = g_find_program_in_path("mutool");
	have_mutool = m != NULL;
	g_free(m);
	thumbs_init();
}

int main(int argc, char **argv)
{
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
