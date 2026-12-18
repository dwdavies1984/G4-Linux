/* SPDX-License-Identifier: GPL-2.0-or-later */
/* General, as Mac OS X 10.15's: Appearance (Light, Dark, or Auto: dark from sunset to
 * sunrise), the accent colour and the highlight colour. The choice is written to
 * ~/.config/g4linux/appearance; g4-settingsd makes the theme of it and every GTK
 * program changes with it, this window too. */
#define _GNU_SOURCE
#include "settings.h"
#include "appearance.h"

#include <gdk/gdkx.h>
#include <string.h>

static GtkWidget *appear_btn[3], *accent_btn[N_ACCENTS], *accent_name, *hl_combo, *auto_note, *auto_row, *daemon_note;
static GtkListStore *hl_store;
static Appearance cur;
static gboolean filling;

static void rgb(cairo_t *cr, unsigned c, double a)
{
	cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
}

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

/* ---- The three pictures: a desktop with a window on it, light, dark, or both ---- */

static void mock(cairo_t *cr, double x, double w, double h, gboolean dark)
{
	unsigned acc = dark ? accents[cur.accent].dark : accents[cur.accent].light;
	/* the desktop: Tasman's sea at dusk */
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, h);
	cairo_pattern_add_color_stop_rgb(g, 0, dark ? .16 : .55, dark ? .22 : .66, dark ? .36 : .82);
	cairo_pattern_add_color_stop_rgb(g, 1, dark ? .10 : .32, dark ? .13 : .42, dark ? .22 : .58);
	cairo_rectangle(cr, x, 0, w, h);
	cairo_set_source(cr, g);
	cairo_fill(cr);
	cairo_pattern_destroy(g);
	/* the menu bar */
	rgb(cr, dark ? 0x1e1e20 : 0xf2f2f4, .9);
	cairo_rectangle(cr, x, 0, w, 6);
	cairo_fill(cr);
	/* a window: title bar, sidebar, content */
	double wx = 10, wy = 16, ww = 76, wh = 46;
	cairo_save(cr);
	cairo_rectangle(cr, x, 0, w, h);
	cairo_clip(cr);
	rounded(cr, wx, wy, ww, wh, 3);
	rgb(cr, dark ? 0x323234 : 0xececec, 1);
	cairo_fill(cr);
	rgb(cr, dark ? 0x3d3d40 : 0xdcdcdf, 1);
	cairo_rectangle(cr, wx, wy, ww, 9);
	cairo_fill(cr);
	unsigned lights[3] = {0xff5f57, 0xfebc2e, 0x28c840};
	for (int i = 0; i < 3; i++) {
		rgb(cr, lights[i], 1);
		cairo_arc(cr, wx + 5 + i * 5, wy + 4.5, 1.7, 0, 2 * G_PI);
		cairo_fill(cr);
	}
	rgb(cr, dark ? 0x1e1e1f : 0xffffff, 1);
	cairo_rectangle(cr, wx + 26, wy + 9, ww - 26, wh - 9);
	cairo_fill(cr);
	rgb(cr, acc, 1);
	cairo_rectangle(cr, wx + 2, wy + 13, 22, 4);
	cairo_fill(cr);
	rgb(cr, dark ? 0x5a5a5e : 0xc8c8cc, 1);
	for (int i = 0; i < 3; i++) {
		cairo_rectangle(cr, wx + 30, wy + 14 + i * 7, 34 - i * 8, 2.5);
		cairo_fill(cr);
	}
	cairo_restore(cr);
}

static gboolean on_thumb_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	int kind = GPOINTER_TO_INT(u);
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	double x0 = 3, y0 = 3, tw = W - 6, th = H - 6;
	gboolean chosen = (int)cur.mode == kind;
	cairo_save(cr);
	cairo_translate(cr, x0, y0);
	rounded(cr, 0, 0, tw, th, 5);
	cairo_clip(cr);
	if (kind == APPEAR_AUTO) {
		mock(cr, 0, tw / 2, th, FALSE);
		cairo_save(cr);
		cairo_rectangle(cr, tw / 2, 0, tw / 2, th);
		cairo_clip(cr);
		mock(cr, 0, tw, th, TRUE);
		cairo_restore(cr);
		cairo_set_source_rgba(cr, 1, 1, 1, .9);
		cairo_rectangle(cr, tw / 2 - .5, 0, 1, th);
		cairo_fill(cr);
	} else {
		mock(cr, 0, tw, th, kind == APPEAR_DARK);
	}
	cairo_restore(cr);
	/* the one chosen: a ring in the accent */
	rounded(cr, 1.5, 1.5, W - 3, H - 3, 6.5);
	if (chosen) {
		unsigned acc = accents[cur.accent].light;
		rgb(cr, acc, 1);
		cairo_set_line_width(cr, 3);
	} else {
		cairo_set_source_rgba(cr, 0, 0, 0, .18);
		cairo_set_line_width(cr, 1);
	}
	cairo_stroke(cr);
	return FALSE;
}

/* ---- The accent's circles ---- */

static gboolean on_accent_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	int i = GPOINTER_TO_INT(u);
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	double r = MIN(W, H) / 2 - 2;
	rgb(cr, accents[i].light, 1);
	cairo_arc(cr, W / 2, H / 2, r, 0, 2 * G_PI);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .15);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	if (cur.accent == i) {
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_arc(cr, W / 2, H / 2, r * .38, 0, 2 * G_PI);
		cairo_fill(cr);
	}
	return FALSE;
}

/* ---- Keeping it ---- */

static GdkPixbuf *swatch(unsigned c)
{
	GdkPixbuf *p = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 22, 12);
	guint32 px = ((guint32)(c & 0xffffff) << 8) | 0xff;
	gdk_pixbuf_fill(p, px);
	return p;
}


static void refresh(void)
{
	for (int i = 0; i < 3; i++)
		gtk_widget_queue_draw(appear_btn[i]);
	for (int i = 0; i < N_ACCENTS; i++)
		gtk_widget_queue_draw(accent_btn[i]);
	gtk_label_set_text(GTK_LABEL(accent_name), accents[cur.accent].name);
	int rise, set;
	gboolean up;
	g_autofree char *zone = NULL;
	double lat, lon;
	sun_place(&lat, &lon, &zone);
	g_autofree char *text = NULL;
	if (sun_times(time(NULL), &rise, &set, &up))
		text = g_strdup_printf("Auto is dark from sunset (%d:%02d %s today) to sunrise (%d:%02d %s), where your time zone "
				       "(%s) says this Mac is.",
				       (set / 60 + 11) % 12 + 1, set % 60, set >= 720 ? "pm" : "am", (rise / 60 + 11) % 12 + 1,
				       rise % 60, rise >= 720 ? "pm" : "am", zone);
	else
		text = g_strdup_printf("Auto follows the sun where your time zone (%s) says this Mac is: today it %s.", zone,
				       up ? "doesn't set" : "doesn't rise");
	gtk_label_set_text(GTK_LABEL(auto_note), text);
	gtk_widget_set_visible(auto_note, TRUE);
	row_set_visible(auto_row, cur.mode == APPEAR_AUTO);
	/* "Accent Colour" in the highlight pop-up: shown in the accent's own tint */
	GtkTreeIter first;
	if (gtk_tree_model_get_iter_first(GTK_TREE_MODEL(hl_store), &first)) {
		unsigned c = accents[cur.accent].light;
		unsigned r = ((c >> 16) & 255) * 3 / 10 + 178, gg = ((c >> 8) & 255) * 3 / 10 + 178, b = (c & 255) * 3 / 10 + 178;
		GdkPixbuf *p = swatch((MIN(r, 255) << 16) | (MIN(gg, 255) << 8) | MIN(b, 255));
		gtk_list_store_set(hl_store, &first, 0, p, -1);
		g_object_unref(p);
	}
	/* without g4-settingsd (the XSETTINGS manager), nothing changes until it runs */
	GdkDisplay *d = gdk_display_get_default();
	gboolean managed = TRUE;
	if (GDK_IS_X11_DISPLAY(d)) {
		Display *x = gdk_x11_display_get_xdisplay(d);
		g_autofree char *sel = g_strdup_printf("_XSETTINGS_S%d", DefaultScreen(x));
		managed = XGetSelectionOwner(x, XInternAtom(x, sel, False)) != None;
	}
	gtk_widget_set_visible(daemon_note, !managed);
	if (settings_window)
		settings_fit();
}

static void save(void)
{
	if (filling)
		return;
	if (!appearance_save(&cur))
		message("The appearance couldn't be saved.", NULL);
	refresh();
}

static void on_appear(GtkButton *b, gpointer u)
{
	(void)b;
	cur.mode = GPOINTER_TO_INT(u);
	save();
}

static void on_accent(GtkButton *b, gpointer u)
{
	(void)b;
	cur.accent = GPOINTER_TO_INT(u);
	save();
}

static void on_highlight(GtkComboBox *c, gpointer u)
{
	(void)u;
	int i = gtk_combo_box_get_active(c);
	cur.highlight = i <= 0 ? -1 : i - 1;
	save();
}

void general_shown(void);

GtkWidget *general_build(void)
{
	GtkWidget *page = page_new();
	GtkWidget *g = group_new(page, NULL);

	/* Appearance: three pictures, their names under */
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	const char *names[] = {"Light", "Dark", "Auto"};
	for (int i = 0; i < 3; i++) {
		GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
		GtkWidget *b = gtk_button_new();
		gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
		gtk_style_context_add_class(gtk_widget_get_style_context(b), "g4s-thumb");
		GtkWidget *d = gtk_drawing_area_new();
		gtk_widget_set_size_request(d, 100, 70);
		g_signal_connect(d, "draw", G_CALLBACK(on_thumb_draw), GINT_TO_POINTER(i));
		gtk_container_add(GTK_CONTAINER(b), d);
		g_signal_connect(b, "clicked", G_CALLBACK(on_appear), GINT_TO_POINTER(i));
		gtk_widget_set_tooltip_text(b, i == 0 ? "Light, always" : i == 1 ? "Dark, always" : "Dark from sunset to sunrise");
		appear_btn[i] = d;
		gtk_box_pack_start(GTK_BOX(col), b, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(col), gtk_label_new(names[i]), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(row), col, FALSE, FALSE, 0);
	}
	group_row(g, "Appearance", row);
	auto_note = note_new("");
	auto_row = group_row(g, NULL, auto_note);

	/* the accent: eight circles, and the one chosen's name */
	GtkWidget *acc = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *circles = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	for (int i = 0; i < N_ACCENTS; i++) {
		GtkWidget *b = gtk_button_new();
		gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
		gtk_style_context_add_class(gtk_widget_get_style_context(b), "g4s-swatch");
		gtk_widget_set_tooltip_text(b, accents[i].name);
		GtkWidget *d = gtk_drawing_area_new();
		gtk_widget_set_size_request(d, 22, 22);
		g_signal_connect(d, "draw", G_CALLBACK(on_accent_draw), GINT_TO_POINTER(i));
		gtk_container_add(GTK_CONTAINER(b), d);
		g_signal_connect(b, "clicked", G_CALLBACK(on_accent), GINT_TO_POINTER(i));
		accent_btn[i] = d;
		gtk_box_pack_start(GTK_BOX(circles), b, FALSE, FALSE, 0);
	}
	accent_name = note_new("");
	gtk_box_pack_start(GTK_BOX(acc), circles, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(acc), accent_name, FALSE, FALSE, 0);
	group_row(g, "Accent colour", acc);

	/* the highlight: a pop-up with each colour's sample */
	GtkListStore *s = hl_store = gtk_list_store_new(2, GDK_TYPE_PIXBUF, G_TYPE_STRING);
	GtkTreeIter it;
	GdkPixbuf *p = swatch(0xb3d7ff);
	gtk_list_store_insert_with_values(s, &it, -1, 0, p, 1, "Accent Colour", -1);
	g_object_unref(p);
	for (int i = 0; i < N_ACCENTS; i++) {
		unsigned c = accents[i].light;
		/* (as it shows behind words: 30% of the colour) */
		unsigned r = ((c >> 16) & 255) * 3 / 10 + 255 * 7 / 10, gg = ((c >> 8) & 255) * 3 / 10 + 255 * 7 / 10,
			 b = (c & 255) * 3 / 10 + 255 * 7 / 10;
		p = swatch((r << 16) | (gg << 8) | b);
		gtk_list_store_insert_with_values(s, &it, -1, 0, p, 1, accents[i].name, -1);
		g_object_unref(p);
	}
	hl_combo = gtk_combo_box_new_with_model(GTK_TREE_MODEL(s));
	GtkCellRenderer *pr = gtk_cell_renderer_pixbuf_new(), *tr = gtk_cell_renderer_text_new();
	gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(hl_combo), pr, FALSE);
	gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(hl_combo), pr, "pixbuf", 0);
	gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(hl_combo), tr, TRUE);
	gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(hl_combo), tr, "text", 1);
	g_signal_connect(hl_combo, "changed", G_CALLBACK(on_highlight), NULL);
	group_row(g, "Highlight colour", hl_combo);
	row_note(page, "The accent colours buttons, selections, switches and sliders; the highlight colours words you "
		       "select. Programs change as soon as you choose.");
	daemon_note = row_note(page, "Programs follow these settings while g4-settingsd runs (it starts with the desktop).");
	gtk_widget_set_no_show_all(daemon_note, TRUE);
	general_shown();
	/* (the look changed elsewhere, or Auto at sunset: what the pane shows follows) */
	g_signal_connect_swapped(gtk_settings_get_default(), "notify::gtk-color-scheme", G_CALLBACK(general_shown), NULL);
	return page;
}

void general_shown(void)
{
	filling = TRUE;
	appearance_load(&cur);
	gtk_combo_box_set_active(GTK_COMBO_BOX(hl_combo), cur.highlight < 0 ? 0 : cur.highlight + 1);
	filling = FALSE;
	refresh();
}
