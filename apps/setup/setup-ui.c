/* SPDX-License-Identifier: GPL-2.0-or-later */
/* setup-ui.c: the look shared by Install G4 Linux and the Setup Assistant (setup-ui.h). */
#include "setup-ui.h"

#include <math.h>
#include <string.h>

/* In the theme's colours (g4_*), so Light and Dark both hold. "gs-" for G4 Setup. */
static const char *CSS =
	"* { font-family: Inter, sans-serif; }"
	".gs-title { font-size: 24px; font-weight: 600; color: @g4_text; }"
	".gs-title-small { font-size: 17px; font-weight: 600; color: @g4_text; }"
	".gs-subtitle { font-size: 13px; color: @g4_text_secondary; }"
	".gs-body { font-size: 13px; color: @g4_text; }"
	".gs-note { font-size: 12px; color: @g4_text_secondary; }"
	".gs-small { font-size: 11px; color: @g4_text_secondary; }"
	".gs-strong { font-weight: 600; }"
	".gs-big { font-size: 15px; font-weight: 600; color: @g4_text; }"
	".gs-error { font-size: 12px; color: @g4_destructive; }"
	".gs-box { background-color: @g4_content; border: 1px solid @g4_border; border-radius: 6px; }"
	".gs-box list, .gs-box viewport, .gs-box scrolledwindow, .gs-box textview, .gs-box text { background-color: @g4_content; }"
	".gs-box row { padding: 6px 12px; border-bottom: 1px solid alpha(@g4_separator, .6); }"
	".gs-box row:selected { background-color: @g4_accent; }"
	".gs-box row:selected label { color: #ffffff; }"
	".gs-box row:selected .gs-note { color: rgba(255,255,255,.85); }"
	".gs-warning { background-color: @g4_warning_bg; border: 1px solid alpha(#c98a00, .35); border-radius: 6px; padding: 10px 14px; }"
	".gs-danger { background-color: @g4_error_bg; border: 1px solid alpha(@g4_destructive, .35); border-radius: 6px; padding: 10px 14px; }"
	".gs-info { background-color: @g4_info_bg; border: 1px solid alpha(@g4_accent, .30); border-radius: 6px; padding: 10px 14px; }"
	".gs-buttons button { min-width: 88px; min-height: 24px; padding: 2px 14px; }"
	"button.gs-link { background: none; border: none; box-shadow: none; color: @g4_link; padding: 2px 4px; min-width: 0; }"
	"button.gs-link:hover label { text-decoration-line: underline; }"
	"button.gs-plain, button.gs-plain:hover, button.gs-plain:active, button.gs-plain:checked {"
	"  background: none; border: none; box-shadow: none; padding: 0; min-width: 0; min-height: 0; }"
	"button.destructive-action { background-image: none; background-color: @g4_destructive; border-color: shade(@g4_destructive, .8); color: #ffffff; }"
	"button.destructive-action label { color: #ffffff; }"
	"button.destructive-action:hover { background-color: shade(@g4_destructive, 1.08); }"
	"entry.gs-entry { min-height: 26px; font-size: 13px; }"
	"progressbar.gs-progress trough { min-height: 8px; border-radius: 4px; }"
	"progressbar.gs-progress progress { min-height: 8px; border-radius: 4px; background-image: none; background-color: @g4_accent; }";

void sui_class(GtkWidget *w, const char *cls)
{
	if (cls)
		gtk_style_context_add_class(gtk_widget_get_style_context(w), cls);
}

/* The theme's colour names when the theme isn't G4 (the tests' machine, say): its
 * colors-light.css at the lowest priority, as System Settings does. */
static void colour_fallback(void)
{
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		g_autofree char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		if (!g_file_test(f, G_FILE_TEST_EXISTS))
			continue;
		GtkCssProvider *p = gtk_css_provider_new();
		if (gtk_css_provider_load_from_path(p, f, NULL))
			gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
								  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
		g_object_unref(p);
		return;
	}
}

void sui_init(gboolean no_desktop)
{
	GtkSettings *s = gtk_settings_get_default();
	if (no_desktop && s) {
		g_object_set(s, "gtk-theme-name", "G4", "gtk-icon-theme-name", "G4", "gtk-font-name", "Inter 10",
			     "gtk-cursor-theme-name", g_getenv("XCURSOR_THEME") ? g_getenv("XCURSOR_THEME") : "macOS",
			     "gtk-xft-antialias", 1, "gtk-xft-hinting", 1, "gtk-xft-hintstyle", "hintslight",
			     "gtk-xft-rgba", "none", NULL);
	}
	colour_fallback();
	GtkCssProvider *p = gtk_css_provider_new();
	gtk_css_provider_load_from_data(p, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(p);
}

GtkWidget *sui_label(const char *text, const char *cls, float xalign, int chars)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), xalign);
	if (xalign == .5f)
		gtk_label_set_justify(GTK_LABEL(l), GTK_JUSTIFY_CENTER);
	if (chars > 0) {
		gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
		gtk_label_set_max_width_chars(GTK_LABEL(l), chars);
	}
	sui_class(l, cls);
	return l;
}

GtkWidget *sui_markup(const char *markup, const char *cls, float xalign, int chars)
{
	GtkWidget *l = sui_label("", cls, xalign, chars);
	gtk_label_set_markup(GTK_LABEL(l), markup);
	return l;
}

GtkWidget *sui_button(const char *label, const char *cls, GCallback clicked, gpointer data)
{
	GtkWidget *b = gtk_button_new_with_label(label);
	sui_class(b, cls);
	if (clicked)
		g_signal_connect(b, "clicked", clicked, data);
	return b;
}

void sui_hideable(GtkWidget *w)
{
	gtk_widget_show_all(w);
	gtk_widget_set_no_show_all(w, TRUE);
	gtk_widget_hide(w);
}

char *sui_data(const char *rel)
{
	const char *d = g_getenv("G4_SETUP_DATA");
	return g_build_filename(d && *d ? d : DATA, rel, NULL);
}

char *sui_sys(const char *path)
{
	const char *r = g_getenv("G4_SETUP_ROOT");
	return r && *r ? g_build_filename(r, path, NULL) : g_strdup(path);
}

/* ---- This Mac ---- */

const Machine *sui_machine(void)
{
	static Machine m;
	if (m.kind)
		return &m;
	g_autofree char *model_file = sui_sys("/proc/device-tree/model"), *id = NULL, *table = NULL;
	if (g_getenv("G4_SETUP_MODEL"))
		id = g_strdup(g_getenv("G4_SETUP_MODEL"));
	else if (g_file_get_contents(model_file, &id, NULL, NULL))
		g_strstrip(id);
	g_autofree char *models = sui_data("models.txt");
	if (id && g_file_get_contents(models, &table, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(table, "\n", -1);
		for (char **l = lines; *l && !m.name; l++) {
			g_auto(GStrv) f = g_strsplit(*l, "|", 4);
			if (g_strv_length(f) == 4 && !strcmp(f[0], id)) {
				m.icon = g_strdup(f[1]);
				m.name = g_strdup(f[2]);
				m.detail = g_strdup(f[3]);
			}
		}
	}
	m.model = g_strdup(id ? id : "");
	if (!m.name) {
		/* (a model models.txt doesn't know: only "Mac", rather than a wrong name) */
		m.name = g_strdup("Mac");
		m.detail = g_strdup("");
		m.icon = g_strdup("computer");
	}
	/* What to call it in a sentence ("Your iMac Is Ready"): models.txt's name, less the
	 * G4. The Cube before the Power Mac it's named after. */
	static const char *const kinds[][2] = {
		{"PowerBook", "PowerBook"}, {"iBook", "iBook"}, {"iMac", "iMac"}, {"eMac", "eMac"},
		{"Power Mac G4 Cube", "Cube"}, {"Power Mac", "Power Mac"}, {"Mac mini", "Mac mini"}, {"Xserve", "Xserve"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(kinds) && !m.kind; i++)
		if (g_str_has_prefix(m.name, kinds[i][0]))
			m.kind = g_strdup(kinds[i][1]);
	if (!m.kind)
		m.kind = g_strdup("Mac");
	return &m;
}

gboolean sui_machine_is_laptop(void)
{
	const char *k = sui_machine()->kind;
	return !strcmp(k, "PowerBook") || !strcmp(k, "iBook");
}

GdkPixbuf *sui_machine_picture(int size)
{
	const Machine *m = sui_machine();
	g_autofree char *rel = g_strdup_printf("icons/models/%s.png", m->icon), *f = sui_data(rel);
	GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(f, size, size, TRUE, NULL);
	return p ? p : sui_logo(size);
}

GdkPixbuf *sui_logo(int size)
{
	g_autofree char *f = sui_data("welcome-g4.png");
	GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(f, size, size, TRUE, NULL);
	if (p)
		return p;
	/* (no picture: a plain G4 in the accent's blue) */
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
	cairo_t *cr = cairo_create(s);
	sui_rounded(cr, size * .1, size * .1, size * .8, size * .8, size * .18);
	cairo_set_source_rgb(cr, 0, .48, 1);
	cairo_fill(cr);
	cairo_select_font_face(cr, "Inter", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
	cairo_set_font_size(cr, size * .42);
	cairo_text_extents_t e;
	cairo_text_extents(cr, "G4", &e);
	cairo_move_to(cr, (size - e.width) / 2 - e.x_bearing, (size - e.height) / 2 - e.y_bearing);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_show_text(cr, "G4");
	cairo_destroy(cr);
	p = gdk_pixbuf_get_from_surface(s, 0, 0, size, size);
	cairo_surface_destroy(s);
	return p;
}

GtkWidget *sui_icon(const char *name, int size)
{
	if (name[0] == '/') {
		g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file_at_scale(name, size, size, TRUE, NULL);
		if (p)
			return gtk_image_new_from_pixbuf(p);
		name = "image-missing";
	}
	GtkWidget *i = gtk_image_new_from_icon_name(name, GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(i), size);
	return i;
}

/* ---- A disk, G4 Linux's own picture of one ---- */

static void grad(cairo_pattern_t *g, double at, double r, double gg, double b)
{
	cairo_pattern_add_color_stop_rgb(g, at, r, gg, b);
}

static gboolean on_drive_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	gboolean usb = GPOINTER_TO_INT(u);
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w), s = MIN(W, H);
	cairo_translate(cr, (W - s) / 2, (H - s) / 2);
	cairo_scale(cr, s, s);
	cairo_set_line_width(cr, 1.0 / s);
	if (!usb) {
		/* an aluminium drive, seen a little from above: its top, then its front */
		cairo_pattern_t *sh = cairo_pattern_create_radial(.5, .80, 0, .5, .80, .48);
		cairo_pattern_add_color_stop_rgba(sh, 0, 0, 0, 0, .30);
		cairo_pattern_add_color_stop_rgba(sh, 1, 0, 0, 0, 0);
		cairo_save(cr);
		cairo_scale(cr, 1, .22);
		cairo_arc(cr, .5, .80 / .22, .46, 0, 2 * G_PI);
		cairo_restore(cr);
		cairo_set_source(cr, sh);
		cairo_fill(cr);
		cairo_pattern_destroy(sh);
		cairo_pattern_t *top = cairo_pattern_create_linear(0, .26, 0, .62);
		grad(top, 0, .96, .96, .97);
		grad(top, 1, .80, .81, .83);
		sui_rounded(cr, .08, .26, .84, .40, .07);
		cairo_set_source(cr, top);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .35);
		cairo_stroke(cr);
		cairo_pattern_destroy(top);
		/* brushed metal: fine lines */
		cairo_set_source_rgba(cr, 1, 1, 1, .35);
		for (double y = .30; y < .60; y += .025) {
			cairo_move_to(cr, .12, y);
			cairo_line_to(cr, .88, y);
		}
		cairo_stroke(cr);
		cairo_pattern_t *front = cairo_pattern_create_linear(0, .60, 0, .76);
		grad(front, 0, .66, .67, .70);
		grad(front, 1, .47, .48, .51);
		sui_rounded(cr, .08, .60, .84, .16, .05);
		cairo_set_source(cr, front);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .40);
		cairo_stroke(cr);
		cairo_pattern_destroy(front);
		/* the line between them, catching the light, and the activity light */
		cairo_move_to(cr, .10, .605);
		cairo_line_to(cr, .90, .605);
		cairo_set_source_rgba(cr, 1, 1, 1, .7);
		cairo_stroke(cr);
		cairo_arc(cr, .82, .68, .022, 0, 2 * G_PI);
		cairo_set_source_rgb(cr, .30, .85, .35);
		cairo_fill(cr);
		/* four screws on the top */
		double screws[4][2] = {{.14, .31}, {.86, .31}, {.14, .55}, {.86, .55}};
		for (int i = 0; i < 4; i++) {
			cairo_arc(cr, screws[i][0], screws[i][1], .018, 0, 2 * G_PI);
			cairo_set_source_rgba(cr, 0, 0, 0, .28);
			cairo_fill(cr);
		}
	} else {
		/* a USB stick: its body, and the plug */
		cairo_pattern_t *plug = cairo_pattern_create_linear(0, .40, 0, .60);
		grad(plug, 0, .92, .92, .94);
		grad(plug, 1, .70, .71, .74);
		cairo_rectangle(cr, .08, .40, .24, .20);
		cairo_set_source(cr, plug);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .35);
		cairo_stroke(cr);
		cairo_pattern_destroy(plug);
		cairo_rectangle(cr, .13, .45, .05, .04);
		cairo_rectangle(cr, .22, .45, .05, .04);
		cairo_set_source_rgba(cr, 0, 0, 0, .45);
		cairo_fill(cr);
		cairo_pattern_t *body = cairo_pattern_create_linear(0, .32, 0, .68);
		grad(body, 0, .40, .55, .78);
		grad(body, 1, .18, .30, .52);
		sui_rounded(cr, .30, .32, .62, .36, .08);
		cairo_set_source(cr, body);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .40);
		cairo_stroke(cr);
		cairo_pattern_destroy(body);
		sui_rounded(cr, .34, .35, .54, .08, .04);
		cairo_set_source_rgba(cr, 1, 1, 1, .25);
		cairo_fill(cr);
	}
	return TRUE;
}

GtkWidget *sui_drive(int size, gboolean usb)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, size, size);
	gtk_widget_set_halign(d, GTK_ALIGN_CENTER);
	g_signal_connect(d, "draw", G_CALLBACK(on_drive_draw), GINT_TO_POINTER(usb));
	return d;
}

/* ---- The wallpaper, frosted ---- */

char *sui_default_wallpaper(void)
{
	static const char *first[] = {"wallpapers/aoraki-dusk.jpg", "wallpapers/split-apple.jpg", "wallpapers/tasman.jpg",
				      "wallpapers/AltiVec.jpg"};
	for (guint i = 0; i < G_N_ELEMENTS(first); i++) {
		char *f = sui_data(first[i]);
		if (g_file_test(f, G_FILE_TEST_EXISTS))
			return f;
		g_free(f);
	}
	return sui_data(first[0]);
}

void sui_rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

/* The large copy (large/NAME, 1680x1260) for screens bigger than the 12-inch's. */
static char *for_screen(const char *file, int w, int h)
{
	if (w <= 1024 && h <= 768)
		return g_strdup(file);
	g_autofree char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
	char *large = g_build_filename(dir, "large", base, NULL);
	if (g_file_test(large, G_FILE_TEST_EXISTS))
		return large;
	g_free(large);
	return g_strdup(file);
}

/* The picture filling w x h, centred; a dusk-blue gradient if it can't be read. */
static void paint_picture(cairo_t *cr, const char *file, int w, int h, int max_w)
{
	g_autofree char *best = for_screen(file, w, h);
	/* (read at the size needed: a JPEG decodes at a half, quarter or eighth for little cost) */
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file_at_scale(best, max_w, -1, TRUE, NULL);
	if (!p) {
		cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, h);
		cairo_pattern_add_color_stop_rgb(g, 0, .20, .28, .46);
		cairo_pattern_add_color_stop_rgb(g, 1, .55, .38, .40);
		cairo_set_source(cr, g);
		cairo_paint(cr);
		cairo_pattern_destroy(g);
		return;
	}
	double pw = gdk_pixbuf_get_width(p), ph = gdk_pixbuf_get_height(p), k = MAX(w / pw, h / ph);
	cairo_save(cr);
	cairo_translate(cr, (w - pw * k) / 2, (h - ph * k) / 2);
	cairo_scale(cr, k, k);
	gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
	cairo_restore(cr);
}

cairo_surface_t *sui_wallpaper(const char *file, int w, int h)
{
	g_autofree char *dflt = file ? NULL : sui_default_wallpaper();
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cairo_t *cr = cairo_create(s);
	paint_picture(cr, file ? file : dflt, w, h, MAX(w, 1024));
	cairo_destroy(cr);
	return s;
}

/* A box blur along each line of an RGB24 image, r each side, done three times by the caller. */
static void blur_pass(guint32 *px, int w, int h, int stride, int r, gboolean vertical)
{
	int n = vertical ? h : w, lines = vertical ? w : h;
	guint32 *tmp = g_new(guint32, n);
	for (int l = 0; l < lines; l++) {
		guint32 *at = vertical ? px + l : (guint32 *)((guchar *)px + (gsize)l * stride);
		int step = vertical ? stride / 4 : 1;
		for (int i = 0; i < n; i++)
			tmp[i] = at[i * step];
		int sr = 0, sg = 0, sb = 0, cnt = 0;
		for (int i = -r; i <= r; i++) {
			guint32 c = tmp[CLAMP(i, 0, n - 1)];
			sr += (c >> 16) & 255, sg += (c >> 8) & 255, sb += c & 255, cnt++;
		}
		for (int i = 0; i < n; i++) {
			at[i * step] = 0xff000000u | (guint32)(sr / cnt) << 16 | (guint32)(sg / cnt) << 8 | (guint32)(sb / cnt);
			guint32 out = tmp[CLAMP(i - r, 0, n - 1)], in = tmp[CLAMP(i + r + 1, 0, n - 1)];
			sr += ((in >> 16) & 255) - ((out >> 16) & 255);
			sg += ((in >> 8) & 255) - ((out >> 8) & 255);
			sb += (in & 255) - (out & 255);
		}
	}
	g_free(tmp);
}

/* Frosted: the picture at a quarter of the size, blurred, then drawn back up (smooth, and
 * a G4 does it in a few hundredths of a second), dimmed towards the edges. */
cairo_surface_t *sui_frosted(const char *file, int w, int h, double dim)
{
	g_autofree char *dflt = file ? NULL : sui_default_wallpaper();
	int sw = MAX(w / 4, 8), sh = MAX(h / 4, 8);
	cairo_surface_t *small = cairo_image_surface_create(CAIRO_FORMAT_RGB24, sw, sh);
	cairo_t *cr = cairo_create(small);
	paint_picture(cr, file ? file : dflt, sw, sh, 512);
	cairo_destroy(cr);
	cairo_surface_flush(small);
	guint32 *px = (guint32 *)cairo_image_surface_get_data(small);
	int stride = cairo_image_surface_get_stride(small);
	for (int pass = 0; pass < 3; pass++) {
		blur_pass(px, sw, sh, stride, 5, FALSE);
		blur_pass(px, sw, sh, stride, 5, TRUE);
	}
	cairo_surface_mark_dirty(small);

	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cr = cairo_create(s);
	cairo_scale(cr, (double)w / sw, (double)h / sh);
	cairo_set_source_surface(cr, small, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
	cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	cairo_paint(cr);
	cairo_identity_matrix(cr);
	cairo_pattern_t *g = cairo_pattern_create_radial(w / 2.0, h * .45, 0, w / 2.0, h * .45, MAX(w, h) * .75);
	cairo_pattern_add_color_stop_rgba(g, 0, 0, 0, .05, dim * .5);
	cairo_pattern_add_color_stop_rgba(g, 1, 0, 0, .05, dim);
	cairo_set_source(cr, g);
	cairo_paint(cr);
	cairo_pattern_destroy(g);
	cairo_destroy(cr);
	cairo_surface_destroy(small);
	return s;
}

/* ---- Words ---- */

char *sui_size(guint64 bytes)
{
	if (bytes >= 1000000000000ull)
		return g_strdup_printf("%.1f TB", bytes / 1e12);
	if (bytes >= 100000000000ull)
		return g_strdup_printf("%.0f GB", bytes / 1e9);
	if (bytes >= 1000000000ull)
		return g_strdup_printf("%.1f GB", bytes / 1e9);
	return g_strdup_printf("%.0f MB", bytes / 1e6);
}

char *sui_remaining(double s)
{
	if (s < 0)
		return g_strdup("Estimating time remaining…");
	if (s < 60)
		return g_strdup("Less than a minute remaining");
	int m = (int)lround(s / 60);
	if (m <= 1)
		return g_strdup("About a minute remaining");
	if (m < 60)
		return g_strdup_printf("About %d minutes remaining", m);
	int hrs = m / 60, rest = m % 60;
	if (rest < 5)
		return g_strdup_printf("About %d hour%s remaining", hrs, hrs == 1 ? "" : "s");
	return g_strdup_printf("About %d hour%s and %d minutes remaining", hrs, hrs == 1 ? "" : "s", rest);
}
