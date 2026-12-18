/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Terminal's Preferences (Command-,): the profile new windows open with, and the size
 * of the text. Changes apply at once, to open windows too, and are kept in
 * ~/.config/g4linux/terminal.ini. */
#include "terminal.h"

#include <string.h>

static GtkWidget *prefs, *preview, *list;
static GtkWidget *subtitle[16];

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

static void source(cairo_t *cr, const GdkRGBA *c)
{
	cairo_set_source_rgb(cr, c->red, c->green, c->blue);
}

/* Text in the profile's font; returns how wide it was. */
static int text(cairo_t *cr, PangoLayout *l, double x, double y, const char *s, const GdkRGBA *c, gboolean bold)
{
	PangoFontDescription *d = pango_font_description_copy(pango_layout_get_font_description(l));
	pango_font_description_set_weight(d, bold ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	pango_layout_set_text(l, s, -1);
	source(cr, c);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, l);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	return w;
}

/* A profile's thumbnail, as in the Mac's list: its colours and "Text". */
static gboolean draw_thumb(GtkWidget *wd, cairo_t *cr, gpointer data)
{
	const Profile *p = data;
	int w = gtk_widget_get_allocated_width(wd), h = gtk_widget_get_allocated_height(wd);
	rounded(cr, .5, .5, w - 1, h - 1, 3);
	source(cr, &p->bg);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .35);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	PangoLayout *l = gtk_widget_create_pango_layout(wd, NULL);
	g_autofree char *fd = g_strdup_printf("%s 7", settings.font);
	PangoFontDescription *d = pango_font_description_from_string(fd);
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	int tw = text(cr, l, 6, 5, "Text", &p->fg, FALSE);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	source(cr, &p->cursor);
	cairo_rectangle(cr, 6 + tw + 1, 5 + 1, 5, lh - 2);
	cairo_fill(cr);
	g_object_unref(l);
	return FALSE;
}

/* A window in the default profile, at the chosen size. */
static gboolean draw_preview(GtkWidget *wd, cairo_t *cr, gpointer data)
{
	(void)data;
	const Profile *p = profile_default();
	int w = gtk_widget_get_allocated_width(wd), h = gtk_widget_get_allocated_height(wd);
	rounded(cr, .5, .5, w - 1, h - 1, 4);
	source(cr, &p->bg);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .35);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	rounded(cr, 1, 1, w - 2, h - 2, 4);
	cairo_clip(cr);

	PangoLayout *l = gtk_widget_create_pango_layout(wd, NULL);
	PangoFontDescription *d = pango_font_description_from_string(settings.font);
	pango_font_description_set_size(d, settings.font_size * PANGO_SCALE);
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	pango_layout_set_text(l, "M", -1);
	int cw, lh;
	pango_layout_get_pixel_size(l, &cw, &lh);

	const char *user = g_get_user_name();
	g_autofree char *prompt = g_strdup_printf("%s@powerbook:~$ ", user);
	const GdkRGBA *fg = &p->fg, *dir = &p->palette[12], *exe = &p->palette[10];
	double x = 8, y = 6;
	text(cr, l, x, y, "Last login: Mon Dec 15 09:41 on pts/0", fg, FALSE);
	y += lh;
	x += text(cr, l, x, y, prompt, fg, FALSE);
	text(cr, l, x, y, "ls", fg, FALSE);
	y += lh;
	x = 8;
	x += text(cr, l, x, y, "Documents  Music", dir, TRUE);
	x += text(cr, l, x, y, "  ", fg, FALSE);
	x += text(cr, l, x, y, "hello.sh", exe, TRUE);
	text(cr, l, x, y, "  notes.txt", fg, FALSE);
	y += lh;
	x = 8;
	x += text(cr, l, x, y, prompt, fg, FALSE);
	source(cr, &p->cursor);
	cairo_rectangle(cr, x, y, cw, lh);
	cairo_fill(cr);
	g_object_unref(l);
	return FALSE;
}

static void mark_default(void)
{
	for (int i = 0; i < profile_count() && i < 16; i++)
		gtk_label_set_text(GTK_LABEL(subtitle[i]), profile_nth(i) == profile_default() ? "Default" : "");
}

static void on_row(GtkListBox *lb, GtkListBoxRow *row, gpointer data)
{
	(void)lb; (void)data;
	if (!row)
		return;
	const Profile *p = profile_nth(gtk_list_box_row_get_index(row));
	if (!p || p == profile_default())
		return;
	g_autofree char *old = settings.profile;
	settings.profile = g_strdup(p->name);
	settings_save();
	term_settings_changed(old, settings.font_size);
	mark_default();
	gtk_widget_queue_draw(preview);
}

static void on_size(GtkSpinButton *sb, gpointer data)
{
	(void)data;
	int old = settings.font_size;
	settings.font_size = gtk_spin_button_get_value_as_int(sb);
	if (old == settings.font_size)
		return;
	settings_save();
	term_settings_changed(settings.profile, old);
	gtk_widget_queue_draw(preview);
}

static gboolean on_prefs_key(GtkWidget *wd, GdkEventKey *e, gpointer data)
{
	(void)data;
	gboolean cmd = (e->state & (GDK_SUPER_MASK | GDK_MOD4_MASK)) != 0;
	gboolean cs = (e->state & GDK_CONTROL_MASK) && (e->state & GDK_SHIFT_MASK);
	guint k = gdk_keyval_to_lower(e->keyval);
	if (e->keyval == GDK_KEY_Escape || ((cmd || cs) && k == GDK_KEY_w)) {
		gtk_widget_destroy(wd);
		return TRUE;
	}
	return FALSE;
}

static GtkWidget *profile_row(const Profile *p, int i)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	g_object_set(box, "margin", 6, NULL);
	GtkWidget *thumb = gtk_drawing_area_new();
	gtk_widget_set_size_request(thumb, 58, 36);
	g_signal_connect(thumb, "draw", G_CALLBACK(draw_thumb), (gpointer)p);
	GtkWidget *names = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
	gtk_widget_set_valign(names, GTK_ALIGN_CENTER);
	GtkWidget *name = gtk_label_new(p->name);
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	subtitle[i] = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(subtitle[i]), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(subtitle[i]), "dim-label");
	PangoAttrList *small = pango_attr_list_new();
	pango_attr_list_insert(small, pango_attr_scale_new(PANGO_SCALE_SMALL));
	gtk_label_set_attributes(GTK_LABEL(subtitle[i]), small);
	pango_attr_list_unref(small);
	gtk_box_pack_start(GTK_BOX(names), name, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(names), subtitle[i], FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), thumb, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), names, TRUE, TRUE, 0);
	return box;
}

static void on_destroy(GtkWidget *wd, gpointer data)
{
	(void)wd; (void)data;
	prefs = preview = list = NULL;
}

void prefs_show(GtkWindow *parent)
{
	if (prefs) {
		gtk_window_present(GTK_WINDOW(prefs));
		return;
	}
	prefs = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_application(GTK_WINDOW(prefs), term_app);
	gtk_window_set_title(GTK_WINDOW(prefs), "Preferences");
	gtk_window_set_role(GTK_WINDOW(prefs), "terminal-preferences");
	gtk_window_set_resizable(GTK_WINDOW(prefs), FALSE);
	gtk_window_set_type_hint(GTK_WINDOW(prefs), GDK_WINDOW_TYPE_HINT_DIALOG);
	if (parent)
		gtk_window_set_transient_for(GTK_WINDOW(prefs), parent);
	gtk_window_set_position(GTK_WINDOW(prefs), parent ? GTK_WIN_POS_CENTER_ON_PARENT : GTK_WIN_POS_CENTER);
	g_signal_connect(prefs, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(prefs, "key-press-event", G_CALLBACK(on_prefs_key), NULL);

	GtkWidget *grid = gtk_grid_new();
	g_object_set(grid, "margin", 16, NULL);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 16);
	gtk_grid_set_row_spacing(GTK_GRID(grid), 8);

	GtkWidget *head = gtk_label_new("New windows open with:");
	gtk_label_set_xalign(GTK_LABEL(head), 0);
	gtk_grid_attach(GTK_GRID(grid), head, 0, 0, 1, 1);
	GtkWidget *phead = gtk_label_new("Preview:");
	gtk_label_set_xalign(GTK_LABEL(phead), 0);
	gtk_grid_attach(GTK_GRID(grid), phead, 1, 0, 1, 1);

	list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_BROWSE);
	GtkWidget *frame = gtk_frame_new(NULL);
	gtk_container_add(GTK_CONTAINER(frame), list);
	gtk_widget_set_size_request(frame, 190, -1);
	for (int i = 0; i < profile_count() && i < 16; i++)
		gtk_container_add(GTK_CONTAINER(list), profile_row(profile_nth(i), i));
	gtk_grid_attach(GTK_GRID(grid), frame, 0, 1, 1, 2);

	preview = gtk_drawing_area_new();
	gtk_widget_set_size_request(preview, 420, 160);
	gtk_widget_set_hexpand(preview, TRUE);
	g_signal_connect(preview, "draw", G_CALLBACK(draw_preview), NULL);
	gtk_grid_attach(GTK_GRID(grid), preview, 1, 1, 1, 1);

	GtkWidget *fontrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	g_autofree char *fl = g_strdup_printf("Font: %s", settings.font);
	GtkWidget *font = gtk_label_new(fl);
	GtkWidget *sizel = gtk_label_new("Size:");
	GtkWidget *spin = gtk_spin_button_new_with_range(8, 24, 1);
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), settings.font_size);
	GtkWidget *pt = gtk_label_new("pt");
	gtk_box_pack_start(GTK_BOX(fontrow), font, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(fontrow), pt, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(fontrow), spin, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(fontrow), sizel, FALSE, FALSE, 0);
	gtk_grid_attach(GTK_GRID(grid), fontrow, 1, 2, 1, 1);

	GtkWidget *note = gtk_label_new("Each window can have its own profile too: right-click in it, "
					"Profile. Command-plus and Command-minus change the size of its text.");
	gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(note), 70);
	gtk_label_set_xalign(GTK_LABEL(note), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
	gtk_grid_attach(GTK_GRID(grid), note, 0, 3, 2, 1);

	gtk_container_add(GTK_CONTAINER(prefs), grid);
	for (int i = 0; i < profile_count(); i++)
		if (profile_nth(i) == profile_default())
			gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), i));
	mark_default();
	g_signal_connect(list, "row-selected", G_CALLBACK(on_row), NULL);
	g_signal_connect(spin, "value-changed", G_CALLBACK(on_size), NULL);
	gtk_widget_show_all(grid);
	gtk_window_present(GTK_WINDOW(prefs));
}
