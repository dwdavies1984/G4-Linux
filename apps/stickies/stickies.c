/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Stickies: G4 Linux's sticky notes, in the spirit of the Mac's. Each note is a small
 * window of its own with no frame: a thin bar along the top to drag it by (a close box
 * at its left, a fold box at its right; double-click it to fold the note to just the
 * bar), the paper in one of six colours, and a corner to pull it bigger. A note can
 * float over every other window, and, floating, be see-through (where the desktop is
 * composited: g4-compositor blends windows that have an alpha channel).
 *
 * The notes are kept as they're typed, moved and changed, in
 * ~/.local/share/g4linux/stickies/stickies.ini, and come back at the next login if
 * Stickies was open when the session ended (g4-session starts g4-stickies --login;
 * the file "open" beside the notes says so, and Quit takes it away).
 *
 *   g4-stickies            every note (a first one, saying what Stickies is, if none)
 *   g4-stickies --login    the same, but only if Stickies was open at logout */
#include "linger.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"
#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>

#define STICKIES_APP_ID "org.g4linux.Stickies"
#define STICKIES_VERSION "1.0"
#define BAR 13                  /* the bar along the top */
#define BAR_FOLDED 18           /* folded, it shows the first line */
#define GRIP 13
#define ALPHA 0.8               /* see-through, floating */

typedef struct {
	const char *name, *paper, *bar;
} Colour;

/* The papers: the Mac's six, in G4 Linux's own shades. */
static const Colour colours[] = {
	{"Yellow", "#fff4a3", "#f0df6c"},
	{"Blue", "#cbeafd", "#a5d6f3"},
	{"Green", "#d0f4c1", "#aee19b"},
	{"Pink", "#ffd3e7", "#f4b2d0"},
	{"Purple", "#e4d6ff", "#cbb8f4"},
	{"Grey", "#ebebeb", "#d2d2d4"},
};
#define N_COLOURS 6

typedef struct {
	char *id;
	int colour, x, y, w, h, size;   /* size: the text's points; 0 is the desktop's */
	gboolean folded, floating, see_through;
	GtkWidget *win, *bar, *title, *scroll, *view, *grip;
	GtkCssProvider *font;
	gboolean over_bar;
	int unzoomed;           /* the height before Zoom fitted the note to its words; 0 if not zoomed */
} Note;

static GtkApplication *app;
static GPtrArray *notes;        /* Note* */
static guint save_id;
static gboolean quitting, loaded;

static Note *note_new(const char *id, int colour, int x, int y, int w, int h, const char *text);
static void note_show(Note *n);
static void note_menus(Note *n);

/* ---- Keeping them ---- */

static char *data_path(const char *name)
{
	return g_build_filename(g_get_user_data_dir(), "g4linux", "stickies", name, NULL);
}

static void save_now(void)
{
	if (save_id)
		g_source_remove(save_id);
	save_id = 0;
	g_autoptr(GKeyFile) k = g_key_file_new();
	for (guint i = 0; i < notes->len; i++) {
		Note *n = notes->pdata[i];
		GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(n->view));
		GtkTextIter s, e;
		gtk_text_buffer_get_bounds(b, &s, &e);
		g_autofree char *text = gtk_text_buffer_get_text(b, &s, &e, FALSE);
		if (gtk_widget_get_realized(n->win)) {
			gtk_window_get_position(GTK_WINDOW(n->win), &n->x, &n->y);
			if (!n->folded)
				gtk_window_get_size(GTK_WINDOW(n->win), &n->w, &n->h);
		}
		g_key_file_set_string(k, n->id, "colour", colours[n->colour].name);
		g_key_file_set_integer(k, n->id, "x", n->x);
		g_key_file_set_integer(k, n->id, "y", n->y);
		g_key_file_set_integer(k, n->id, "width", n->w);
		g_key_file_set_integer(k, n->id, "height", n->h);
		g_key_file_set_integer(k, n->id, "size", n->size);
		g_key_file_set_boolean(k, n->id, "folded", n->folded);
		g_key_file_set_boolean(k, n->id, "floating", n->floating);
		g_key_file_set_boolean(k, n->id, "see-through", n->see_through);
		g_key_file_set_string(k, n->id, "text", text);
	}
	g_autofree char *path = data_path("stickies.ini");
	g_autofree char *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	GError *e = NULL;
	if (!g_key_file_save_to_file(k, path, &e)) {
		g_printerr("g4-stickies: %s\n", e->message);
		g_clear_error(&e);
	}
}

static gboolean save_later_cb(gpointer u)
{
	(void)u;
	save_id = 0;
	save_now();
	return G_SOURCE_REMOVE;
}

static void save_later(void)
{
	if (!loaded)
		return;
	if (save_id)
		g_source_remove(save_id);
	save_id = g_timeout_add(600, save_later_cb, NULL);
}

static int colour_named(const char *s)
{
	for (int i = 0; i < N_COLOURS; i++)
		if (s && !g_ascii_strcasecmp(s, colours[i].name))
			return i;
	return 0;
}

static const char welcome[] =
	"Stickies keep notes on your desktop.\n\n"
	"Type anything here: a phone number, a list, a word to remember.\n\n"
	"\xe2\x80\xa2 Drag the bar along the top to move a note.\n"
	"\xe2\x80\xa2 Double-click the bar to fold the note away, and again to open it.\n"
	"\xe2\x80\xa2 Right-click for a new note, its colour, and Float on Top.\n\n"
	"Your notes are kept as you type, and are here again when you log in.";

static void load(void)
{
	g_autofree char *path = data_path("stickies.ini");
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL)) {
		gsize n;
		g_auto(GStrv) groups = g_key_file_get_groups(k, &n);
		for (gsize i = 0; i < n; i++) {
			const char *g = groups[i];
			g_autofree char *c = g_key_file_get_string(k, g, "colour", NULL);
			g_autofree char *text = g_key_file_get_string(k, g, "text", NULL);
			Note *note = note_new(g, colour_named(c), g_key_file_get_integer(k, g, "x", NULL),
					      g_key_file_get_integer(k, g, "y", NULL),
					      MAX(g_key_file_get_integer(k, g, "width", NULL), 120),
					      MAX(g_key_file_get_integer(k, g, "height", NULL), 60), text ? text : "");
			note->size = CLAMP(g_key_file_get_integer(k, g, "size", NULL), 0, 36);
			note->folded = g_key_file_get_boolean(k, g, "folded", NULL);
			note->floating = g_key_file_get_boolean(k, g, "floating", NULL);
			note->see_through = !g_key_file_has_key(k, g, "see-through", NULL) ||
					    g_key_file_get_boolean(k, g, "see-through", NULL);
		}
	}
	if (!notes->len)
		note_new(NULL, 0, 80, 70, 310, 270, welcome);
	for (guint i = 0; i < notes->len; i++)
		note_show(notes->pdata[i]);
	loaded = TRUE;
}

/* ---- A note's look ---- */

static gboolean composited(GtkWidget *w)
{
	return gdk_screen_is_composited(gtk_widget_get_screen(w)) && gdk_screen_get_rgba_visual(gtk_widget_get_screen(w));
}

static double paper_alpha(Note *n)
{
	return n->floating && n->see_through && composited(n->win) && gtk_widget_get_visual(n->win) ==
	       gdk_screen_get_rgba_visual(gtk_widget_get_screen(n->win)) ? ALPHA : 1.0;
}

static void apply_font(Note *n)
{
	g_autofree char *css = n->size ? g_strdup_printf("textview { font-size: %dpt; }", n->size) : g_strdup("");
	gtk_css_provider_load_from_data(n->font, css, -1, NULL);
}

/* The paper, the bar's shade and its boxes, and the corner's lines. */
static gboolean on_draw(GtkWidget *wd, cairo_t *cr, Note *n)
{
	int w = gtk_widget_get_allocated_width(wd), h = gtk_widget_get_allocated_height(wd);
	GdkRGBA paper, bar;
	gdk_rgba_parse(&paper, colours[n->colour].paper);
	gdk_rgba_parse(&bar, colours[n->colour].bar);
	double a = paper_alpha(n);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, paper.red, paper.green, paper.blue, a);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	int bh = n->folded ? h : BAR;
	/* The bar's shade and its boxes on the note in front (or under the pointer), as the
	 * Mac's: behind, a note is paper to its top. */
	gboolean front = gtk_window_is_active(GTK_WINDOW(wd)) || n->over_bar;
	if (front || n->folded) {
		cairo_set_source_rgba(cr, bar.red, bar.green, bar.blue, a);
		cairo_rectangle(cr, 0, 0, w, bh);
		cairo_fill(cr);
	}
	/* A hairline round the paper, so a note shows against one of its own colour. */
	cairo_set_source_rgba(cr, 0, 0, 0, .16);
	cairo_set_line_width(cr, 1);
	cairo_rectangle(cr, .5, .5, w - 1, h - 1);
	cairo_stroke(cr);
	/* The close box (left); the zoom triangle and the fold box (right). */
	if (front) {
		double y = (MIN(bh, BAR) - 8) / 2.0;
		cairo_set_source_rgba(cr, 0, 0, 0, .45);
		cairo_rectangle(cr, 4.5, y + .5, 7, 7);
		cairo_stroke(cr);
		cairo_rectangle(cr, w - 11.5, y + .5, 7, 7);
		cairo_stroke(cr);
		cairo_move_to(cr, w - 11.5, y + 4);
		cairo_line_to(cr, w - 4.5, y + 4);
		cairo_stroke(cr);
		if (!n->folded) {
			cairo_move_to(cr, w - 15.5, y + .5);
			cairo_line_to(cr, w - 15.5, y + 7.5);
			cairo_line_to(cr, w - 22.5, y + 7.5);
			cairo_close_path(cr);
			cairo_stroke(cr);
		}
	}
	if (!n->folded && front) {
		cairo_set_source_rgba(cr, 0, 0, 0, .3);
		for (int i = 1; i <= 3; i++) {
			cairo_move_to(cr, w - 3 - i * 3.5, h - 3);
			cairo_line_to(cr, w - 3, h - 3 - i * 3.5);
		}
		cairo_stroke(cr);
	}
	return FALSE;
}

static void set_folded(Note *n, gboolean folded)
{
	if (n->folded == folded)
		return;
	if (folded)
		gtk_window_get_size(GTK_WINDOW(n->win), &n->w, &n->h);
	n->folded = folded;
	gtk_widget_set_visible(n->scroll, !folded);
	gtk_widget_set_visible(n->title, folded);
	gtk_widget_set_size_request(n->bar, -1, folded ? BAR_FOLDED : BAR);
	if (folded) {
		/* The first line, in the bar. */
		GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(n->view));
		GtkTextIter s, e;
		gtk_text_buffer_get_start_iter(b, &s);
		e = s;
		gtk_text_iter_forward_to_line_end(&e);
		g_autofree char *first = gtk_text_buffer_get_text(b, &s, &e, FALSE);
		gtk_label_set_text(GTK_LABEL(n->title), first);
		gtk_window_resize(GTK_WINDOW(n->win), n->w, BAR_FOLDED);
	} else {
		gtk_window_resize(GTK_WINDOW(n->win), n->w, n->h);
	}
	gtk_widget_queue_draw(n->win);
	note_menus(n);
	save_later();
}

static void set_floating(Note *n, gboolean on)
{
	n->floating = on;
	gtk_window_set_keep_above(GTK_WINDOW(n->win), on);
	gtk_widget_queue_draw(n->win);
	note_menus(n);
	save_later();
}

static void set_colour(Note *n, int c)
{
	n->colour = CLAMP(c, 0, N_COLOURS - 1);
	gtk_widget_queue_draw(n->win);
	note_menus(n);
	save_later();
}

static void set_see_through(Note *n, gboolean on)
{
	n->see_through = on;
	gtk_widget_queue_draw(n->win);
	note_menus(n);
	save_later();
}

/* ---- Commands ---- */

static void new_note_from(Note *from)
{
	int x = 80, y = 70;
	if (from && gtk_widget_get_realized(from->win)) {
		gtk_window_get_position(GTK_WINDOW(from->win), &x, &y);
		x += 24;
		y += 24;
		GdkRectangle wa;
		GdkDisplay *d = gtk_widget_get_display(from->win);
		gdk_monitor_get_workarea(gdk_display_get_monitor_at_window(d, gtk_widget_get_window(from->win)), &wa);
		if (x + 240 > wa.x + wa.width || y + 200 > wa.y + wa.height) {
			x = wa.x + 40;
			y = wa.y + 40;
		}
	}
	Note *n = note_new(NULL, from ? from->colour : 0, x, y, 240, 200, "");
	note_show(n);
	gtk_widget_grab_focus(n->view);
	save_later();
}

static void delete_note(Note *n)
{
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(n->view));
	if (gtk_text_buffer_get_char_count(b) > 0) {
		GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(n->win), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						      GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Delete this note?");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "What it says will be lost.");
		gtk_window_set_title(GTK_WINDOW(m), "Stickies");
		gtk_dialog_add_button(GTK_DIALOG(m), "_Cancel", GTK_RESPONSE_CANCEL);
		GtkWidget *del = gtk_dialog_add_button(GTK_DIALOG(m), "_Delete", GTK_RESPONSE_ACCEPT);
		gtk_style_context_add_class(gtk_widget_get_style_context(del), "destructive-action");
		gtk_dialog_set_default_response(GTK_DIALOG(m), GTK_RESPONSE_ACCEPT);
		int r = gtk_dialog_run(GTK_DIALOG(m));
		gtk_widget_destroy(m);
		if (r != GTK_RESPONSE_ACCEPT)
			return;
	}
	g_ptr_array_remove(notes, n);
	save_now();
	gtk_widget_destroy(n->win);
}

static void quit_all(void)
{
	/* Quit says: not open at the next login. */
	quitting = TRUE;
	save_now();
	g_autofree char *flag = data_path("open");
	g_unlink(flag);
	g_application_quit(G_APPLICATION(app));
}

static void bigger(Note *n, int by)
{
	int cur = n->size ? n->size : 10;
	n->size = by ? CLAMP(cur + by, 7, 36) : 0;
	apply_font(n);
	save_later();
}

/* ---- The menu (a right-click on the note) ---- */

static void on_new(GtkMenuItem *i, Note *n) { (void)i; new_note_from(n); }
static void on_delete(GtkMenuItem *i, Note *n) { (void)i; delete_note(n); }
static void on_fold(GtkMenuItem *i, Note *n) { (void)i; set_folded(n, !n->folded); }
static void on_quit(GtkMenuItem *i, Note *n) { (void)i; (void)n; quit_all(); }
static void on_bigger(GtkMenuItem *i, Note *n) { (void)i; bigger(n, 1); }
static void on_smaller(GtkMenuItem *i, Note *n) { (void)i; bigger(n, -1); }

static void on_colour_item(GtkCheckMenuItem *i, Note *n)
{
	if (gtk_check_menu_item_get_active(i))
		set_colour(n, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(i), "colour")));
}

static void on_float_item(GtkCheckMenuItem *i, Note *n) { set_floating(n, gtk_check_menu_item_get_active(i)); }

static void on_see_item(GtkCheckMenuItem *i, Note *n) { set_see_through(n, gtk_check_menu_item_get_active(i)); }

static GtkWidget *mi(GtkWidget *m, const char *label, const char *keys, GCallback cb, Note *n)
{
	GtkWidget *i = gtk_menu_item_new_with_label(label);
	if (keys) {
		guint key;
		GdkModifierType mods;
		gtk_accelerator_parse(keys, &key, &mods);
		gtk_accel_label_set_accel(GTK_ACCEL_LABEL(gtk_bin_get_child(GTK_BIN(i))), key, mods);
	}
	g_signal_connect(i, "activate", cb, n);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
	return i;
}

static void fill_menu(GtkWidget *m, Note *n)
{
	mi(m, "New Note", "<Control>n", G_CALLBACK(on_new), n);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	GtkWidget *ci = gtk_menu_item_new_with_label("Colour");
	GtkWidget *cm = gtk_menu_new();
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(ci), cm);
	for (int c = 0; c < N_COLOURS; c++) {
		GtkWidget *it = gtk_check_menu_item_new_with_label(colours[c].name);
		gtk_check_menu_item_set_draw_as_radio(GTK_CHECK_MENU_ITEM(it), TRUE);
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(it), n->colour == c);
		char keys[24];
		g_snprintf(keys, sizeof keys, "<Control>%d", c + 1);
		guint key;
		GdkModifierType mods;
		gtk_accelerator_parse(keys, &key, &mods);
		gtk_accel_label_set_accel(GTK_ACCEL_LABEL(gtk_bin_get_child(GTK_BIN(it))), key, mods);
		g_object_set_data(G_OBJECT(it), "colour", GINT_TO_POINTER(c));
		g_signal_connect(it, "toggled", G_CALLBACK(on_colour_item), n);
		gtk_menu_shell_append(GTK_MENU_SHELL(cm), it);
	}
	gtk_menu_shell_append(GTK_MENU_SHELL(m), ci);
	GtkWidget *fl = gtk_check_menu_item_new_with_label("Float on Top");
	gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(fl), n->floating);
	g_signal_connect(fl, "toggled", G_CALLBACK(on_float_item), n);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), fl);
	GtkWidget *st = gtk_check_menu_item_new_with_label("See-Through When Floating");
	gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(st), n->see_through);
	gtk_widget_set_sensitive(st, composited(n->win));
	if (!composited(n->win))
		gtk_widget_set_tooltip_text(st, "When the desktop's effects are on");
	g_signal_connect(st, "toggled", G_CALLBACK(on_see_item), n);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), st);
	mi(m, n->folded ? "Unfold" : "Fold", "<Control>m", G_CALLBACK(on_fold), n);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	mi(m, "Bigger Text", "<Control>plus", G_CALLBACK(on_bigger), n);
	mi(m, "Smaller Text", "<Control>minus", G_CALLBACK(on_smaller), n);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	mi(m, "Delete Note…", "<Control>w", G_CALLBACK(on_delete), n);
	mi(m, "Quit Stickies", "<Control>q", G_CALLBACK(on_quit), n);
}

static void popup_menu(Note *n, GdkEvent *e)
{
	GtkWidget *m = gtk_menu_new();
	fill_menu(m, n);
	gtk_widget_show_all(m);
	g_signal_connect(m, "deactivate", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(m), e);
}

/* The text's own menu (cut, copy, paste), with the note's after it. */
static void on_populate(GtkTextView *tv, GtkWidget *popup, Note *n)
{
	(void)tv;
	if (!GTK_IS_MENU(popup))
		return;
	gtk_menu_shell_append(GTK_MENU_SHELL(popup), gtk_separator_menu_item_new());
	fill_menu(popup, n);
	gtk_widget_show_all(popup);
}

/* ---- The menu bar's menus (g4menu.h): each item an action of the note's window (win.*) ---- */

static void act_new(GSimpleAction *a, GVariant *v, gpointer n) { (void)a; (void)v; new_note_from(n); }
static void act_delete(GSimpleAction *a, GVariant *v, gpointer n) { (void)a; (void)v; delete_note(n); }
static void act_bigger(GSimpleAction *a, GVariant *v, gpointer n) { (void)a; (void)v; bigger(n, 1); }
static void act_smaller(GSimpleAction *a, GVariant *v, gpointer n) { (void)a; (void)v; bigger(n, -1); }
static void act_quit(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; quit_all(); }
static void act_colour(GSimpleAction *a, GVariant *v, gpointer n) { (void)a; set_colour(n, g_variant_get_int32(v)); }
static void act_float(GSimpleAction *a, GVariant *v, gpointer n) { (void)a; set_floating(n, g_variant_get_boolean(v)); }
static void act_see(GSimpleAction *a, GVariant *v, gpointer n) { (void)a; set_see_through(n, g_variant_get_boolean(v)); }
static void act_fold(GSimpleAction *a, GVariant *v, gpointer n) { (void)a; set_folded(n, g_variant_get_boolean(v)); }

static const GActionEntry note_actions[] = {
	{"new-note", act_new, NULL, NULL, NULL, {0}}, {"delete-note", act_delete, NULL, NULL, NULL, {0}},
	{"bigger", act_bigger, NULL, NULL, NULL, {0}}, {"smaller", act_smaller, NULL, NULL, NULL, {0}},
	{"colour", NULL, "i", "0", act_colour, {0}}, {"float", NULL, NULL, "false", act_float, {0}},
	{"see-through", NULL, NULL, "true", act_see, {0}}, {"fold", NULL, NULL, "false", act_fold, {0}},
};

static const G4Menu menu[] = {
	{"Stickies", NULL, NULL},
	{"Hide Stickies", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Stickies", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Note", "win.new-note", "<Primary>n"}, {"-", NULL, NULL}, {"Delete Note…", "win.delete-note", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"},
	{"Font", NULL, NULL},
	{"Bigger Text", "win.bigger", "<Primary>plus"}, {"Smaller Text", "win.smaller", "<Primary>minus"},
	{"Window", NULL, NULL},
	{"Float on Top", "win.float", "<Primary><Alt>f"}, {"See-Through When Floating", "win.see-through", "<Primary><Alt>t"},
	{"-", NULL, NULL}, {"Fold", "win.fold", "<Primary>m"},
	{"Colour", NULL, NULL},
	{"Yellow", "win.colour(0)", "<Primary>1"}, {"Blue", "win.colour(1)", "<Primary>2"},
	{"Green", "win.colour(2)", "<Primary>3"}, {"Pink", "win.colour(3)", "<Primary>4"},
	{"Purple", "win.colour(4)", "<Primary>5"}, {"Grey", "win.colour(5)", "<Primary>6"},
};

/* The menus' ticks, as the note is (See-Through only where the desktop is composited) */
static void note_menus(Note *n)
{
	GActionMap *m = G_ACTION_MAP(n->win);
	GAction *a;
	if ((a = g_action_map_lookup_action(m, "colour")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(n->colour));
	if ((a = g_action_map_lookup_action(m, "float")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(n->floating));
	if ((a = g_action_map_lookup_action(m, "see-through"))) {
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(n->see_through));
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), composited(n->win));
	}
	if ((a = g_action_map_lookup_action(m, "fold")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(n->folded));
}

static void menus_install(void)
{
	static const GActionEntry app_actions[] = {{"quit", act_quit, NULL, NULL, NULL, {0}}};
	g_action_map_add_action_entries(G_ACTION_MAP(app), app_actions, G_N_ELEMENTS(app_actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
}

/* ---- The bar, the corner, the keys ---- */

/* Zoom, as the Mac's: the note as tall as its words (to most of the screen), and back. */
static void zoom(Note *n)
{
	int w, h;
	gtk_window_get_size(GTK_WINDOW(n->win), &w, &h);
	if (n->unzoomed) {
		gtk_window_resize(GTK_WINDOW(n->win), w, n->unzoomed);
		n->unzoomed = 0;
		save_later();
		return;
	}
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(n->view));
	GtkTextIter end;
	gtk_text_buffer_get_end_iter(b, &end);
	int y, lh;
	gtk_text_view_get_line_yrange(GTK_TEXT_VIEW(n->view), &end, &y, &lh);
	GdkRectangle wa;
	gdk_monitor_get_workarea(gdk_display_get_monitor_at_window(gtk_widget_get_display(n->win),
								   gtk_widget_get_window(n->win)), &wa);
	int want = CLAMP(y + lh + BAR + 24, 80, wa.height * 9 / 10);
	if (want == h)
		return;
	n->unzoomed = h;
	gtk_window_resize(GTK_WINDOW(n->win), w, want);
	save_later();
}


static gboolean on_bar_press(GtkWidget *bar, GdkEventButton *e, Note *n)
{
	int w = gtk_widget_get_allocated_width(bar);
	if (e->button == 3 && e->type == GDK_BUTTON_PRESS) {
		popup_menu(n, (GdkEvent *)e);
		return TRUE;
	}
	if (e->button != 1)
		return FALSE;
	if (e->type == GDK_2BUTTON_PRESS) {
		set_folded(n, !n->folded);
		return TRUE;
	}
	if (e->type != GDK_BUTTON_PRESS)
		return FALSE;
	if (e->x < 15) {
		delete_note(n);
		return TRUE;
	}
	if (e->x > w - 15) {
		set_folded(n, !n->folded);
		return TRUE;
	}
	if (e->x > w - 27 && !n->folded) {
		zoom(n);
		return TRUE;
	}
	gtk_window_present(GTK_WINDOW(n->win));
	gtk_window_begin_move_drag(GTK_WINDOW(n->win), (int)e->button, (int)e->x_root, (int)e->y_root, e->time);
	return TRUE;
}

static gboolean on_bar_cross(GtkWidget *bar, GdkEventCrossing *e, Note *n)
{
	(void)bar;
	n->over_bar = e->type == GDK_ENTER_NOTIFY;
	gtk_widget_queue_draw(n->win);
	return FALSE;
}

static gboolean on_grip_press(GtkWidget *g, GdkEventButton *e, Note *n)
{
	(void)g;
	if (e->button != 1 || e->type != GDK_BUTTON_PRESS)
		return FALSE;
	gtk_window_begin_resize_drag(GTK_WINDOW(n->win), GDK_WINDOW_EDGE_SOUTH_EAST, (int)e->button,
				     (int)e->x_root, (int)e->y_root, e->time);
	return TRUE;
}

static void on_grip_realize(GtkWidget *g, gpointer u)
{
	(void)u;
	g_autoptr(GdkCursor) c = gdk_cursor_new_from_name(gtk_widget_get_display(g), "se-resize");
	gdk_window_set_cursor(gtk_widget_get_window(g), c);
}

static gboolean on_key(GtkWidget *wd, GdkEventKey *e, Note *n)
{
	(void)wd;
	GdkModifierType m = e->state;
	gboolean cmd = (m & (GDK_SUPER_MASK | GDK_MOD4_MASK)) != 0, ctrl = (m & GDK_CONTROL_MASK) != 0;
	gboolean alt = (m & GDK_MOD1_MASK) != 0;
	if (!(cmd || ctrl))
		return FALSE;
	guint k = gdk_keyval_to_lower(e->keyval);
	if (alt) {
		if (k == GDK_KEY_f)
			set_floating(n, !n->floating);
		else if (k == GDK_KEY_t)
			set_see_through(n, !n->see_through);
		else
			return FALSE;
		return TRUE;
	}
	switch (k) {
	case GDK_KEY_n: new_note_from(n); break;
	case GDK_KEY_w: delete_note(n); break;
	case GDK_KEY_q: quit_all(); break;
	case GDK_KEY_m: set_folded(n, !n->folded); break;
	case GDK_KEY_plus: case GDK_KEY_equal: case GDK_KEY_KP_Add: bigger(n, 1); break;
	case GDK_KEY_minus: case GDK_KEY_KP_Subtract: bigger(n, -1); break;
	case GDK_KEY_0: bigger(n, 0); break;
	case GDK_KEY_1: case GDK_KEY_2: case GDK_KEY_3: case GDK_KEY_4: case GDK_KEY_5: case GDK_KEY_6:
		set_colour(n, (int)(k - GDK_KEY_1));
		break;
	default:
		/* Command's own cut, copy, paste, select all and undo are Control's. */
		if (cmd && !ctrl && (k == GDK_KEY_x || k == GDK_KEY_c || k == GDK_KEY_v || k == GDK_KEY_a)) {
			const char *sig = k == GDK_KEY_x ? "cut-clipboard" : k == GDK_KEY_c ? "copy-clipboard"
					: k == GDK_KEY_v ? "paste-clipboard" : NULL;
			if (sig)
				g_signal_emit_by_name(n->view, sig);
			else
				g_signal_emit_by_name(n->view, "select-all", TRUE);
			return TRUE;
		}
		return FALSE;
	}
	return TRUE;
}

static gboolean on_configure(GtkWidget *wd, GdkEvent *e, Note *n)
{
	(void)wd; (void)e; (void)n;
	save_later();
	return FALSE;
}

static void on_text_changed(GtkTextBuffer *b, Note *n)
{
	(void)b; (void)n;
	save_later();
}

static gboolean on_active(GtkWidget *wd, GParamSpec *p, Note *n)
{
	(void)wd; (void)p;
	gtk_widget_queue_draw(n->win);
	return FALSE;
}

static gboolean on_delete_event(GtkWidget *wd, GdkEvent *e, Note *n)
{
	(void)wd; (void)e;
	delete_note(n);
	return TRUE;
}

/* ---- A note ---- */

static void note_free(gpointer data, GObject *gone)
{
	(void)gone;
	Note *n = data;
	g_free(n->id);
	if (n->font)
		g_object_unref(n->font);
	g_free(n);
}

static Note *note_new(const char *id, int colour, int x, int y, int w, int h, const char *text)
{
	Note *n = g_new0(Note, 1);
	n->id = id ? g_strdup(id) : g_strdup_printf("note-%08x%08x", g_random_int(), g_random_int());
	n->colour = colour;
	n->x = x;
	n->y = y;
	n->w = w;
	n->h = h;
	n->see_through = TRUE;
	/* (a GtkApplicationWindow, for the menu bar's menus; never a menu bar in the note itself: its own menu,
	 * a right-click, has them all, under any desktop) */
	GtkWidget *win = gtk_application_window_new(app);
	gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(win), FALSE);
	g_action_map_add_action_entries(G_ACTION_MAP(win), note_actions, G_N_ELEMENTS(note_actions), n);
	n->win = win;
	g_object_set_data(G_OBJECT(win), "note", n);
	gtk_window_set_title(GTK_WINDOW(win), "Stickies");
	gtk_window_set_decorated(GTK_WINDOW(win), FALSE);
	gtk_window_set_skip_pager_hint(GTK_WINDOW(win), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(win), "sticky");
	/* With an alpha channel where the desktop is composited, so it can be see-through. */
	GdkScreen *scr = gtk_widget_get_screen(win);
	if (gdk_screen_is_composited(scr) && gdk_screen_get_rgba_visual(scr))
		gtk_widget_set_visual(win, gdk_screen_get_rgba_visual(scr));
	gtk_widget_set_app_paintable(win, TRUE);
	g_signal_connect(win, "draw", G_CALLBACK(on_draw), n);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	n->bar = gtk_event_box_new();
	gtk_event_box_set_visible_window(GTK_EVENT_BOX(n->bar), FALSE);
	gtk_widget_set_size_request(n->bar, -1, BAR);
	gtk_widget_add_events(n->bar, GDK_BUTTON_PRESS_MASK | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
	g_signal_connect(n->bar, "button-press-event", G_CALLBACK(on_bar_press), n);
	g_signal_connect(n->bar, "enter-notify-event", G_CALLBACK(on_bar_cross), n);
	g_signal_connect(n->bar, "leave-notify-event", G_CALLBACK(on_bar_cross), n);
	n->title = gtk_label_new("");
	gtk_label_set_ellipsize(GTK_LABEL(n->title), PANGO_ELLIPSIZE_END);
	gtk_widget_set_margin_start(n->title, 18);
	gtk_widget_set_margin_end(n->title, 18);
	gtk_style_context_add_class(gtk_widget_get_style_context(n->title), "sticky-title");
	gtk_widget_set_no_show_all(n->title, TRUE);
	gtk_container_add(GTK_CONTAINER(n->bar), n->title);
	gtk_box_pack_start(GTK_BOX(box), n->bar, FALSE, FALSE, 0);

	n->view = gtk_text_view_new();
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(n->view), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(n->view), 7);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(n->view), 7);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(n->view), 4);
	gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(n->view), 6);
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(n->view)), text, -1);
	g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(n->view)), "changed", G_CALLBACK(on_text_changed), n);
	g_signal_connect(n->view, "populate-popup", G_CALLBACK(on_populate), n);
	n->font = gtk_css_provider_new();
	gtk_style_context_add_provider(gtk_widget_get_style_context(n->view), GTK_STYLE_PROVIDER(n->font),
				       GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
	n->scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(n->scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(n->scroll), n->view);
	GtkWidget *over = gtk_overlay_new();
	gtk_container_add(GTK_CONTAINER(over), n->scroll);
	n->grip = gtk_event_box_new();
	gtk_event_box_set_visible_window(GTK_EVENT_BOX(n->grip), TRUE);
	gtk_widget_set_app_paintable(n->grip, TRUE);
	gtk_widget_set_size_request(n->grip, GRIP, GRIP);
	gtk_widget_set_halign(n->grip, GTK_ALIGN_END);
	gtk_widget_set_valign(n->grip, GTK_ALIGN_END);
	g_signal_connect(n->grip, "button-press-event", G_CALLBACK(on_grip_press), n);
	g_signal_connect(n->grip, "realize", G_CALLBACK(on_grip_realize), NULL);
	gtk_overlay_add_overlay(GTK_OVERLAY(over), n->grip);
	gtk_box_pack_start(GTK_BOX(box), over, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(win), box);

	gtk_widget_add_events(win, GDK_STRUCTURE_MASK);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), n);
	g_signal_connect(win, "configure-event", G_CALLBACK(on_configure), n);
	g_signal_connect(win, "notify::is-active", G_CALLBACK(on_active), n);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete_event), n);
	g_object_weak_ref(G_OBJECT(win), note_free, n);
	g_ptr_array_add(notes, n);
	note_menus(n);
	return n;
}

static void note_show(Note *n)
{
	gtk_window_set_default_size(GTK_WINDOW(n->win), n->w, n->h);
	gtk_window_move(GTK_WINDOW(n->win), n->x, n->y);
	gtk_widget_show_all(gtk_bin_get_child(GTK_BIN(n->win)));
	apply_font(n);
	gtk_window_set_keep_above(GTK_WINDOW(n->win), n->floating);
	gtk_widget_show(n->win);
	if (n->folded) {
		n->folded = FALSE;
		set_folded(n, TRUE);
	}
	note_menus(n);   /* (as it was kept) */
}

/* ---- The program ---- */

static const char css[] =
	/* The note's paper is drawn by the window: everything on it is clear. */
	".sticky, .sticky scrolledwindow, .sticky textview, .sticky textview text, .sticky overlay {"
	"  background-color: transparent; background-image: none; }\n"
	/* Paper is light whatever the desktop's look: its words are dark. */
	".sticky textview text { color: #1d1d1f; }\n"
	".sticky textview text selection { background-color: alpha(@theme_selected_bg_color, .35); color: #1d1d1f; }\n"
	".sticky scrollbar, .sticky scrollbar.vertical { background-color: transparent; border: none; }\n"
	".sticky scrollbar slider { background-color: rgba(0,0,0,.22); min-width: 5px; border-width: 2px; }\n"
	".sticky .sticky-title { color: #1d1d1f; font-size: 90%; font-weight: 500; }\n";

static char **test_steps;
static int test_at;

static gboolean test_step(gpointer u)
{
	(void)u;
	const char *s = test_steps[test_at];
	if (!s) {
		g_strfreev(test_steps);
		return G_SOURCE_REMOVE;
	}
	test_at++;
	g_printerr("test: %s\n", s);
	Note *n = notes->len ? notes->pdata[notes->len - 1] : NULL;
	if (!strcmp(s, "new"))
		new_note_from(n);
	else if (!n)
		;
	else if (g_str_has_prefix(s, "type=")) {
		g_autofree char *t = g_strcompress(s + 5);
		gtk_text_buffer_insert_at_cursor(gtk_text_view_get_buffer(GTK_TEXT_VIEW(n->view)), t, -1);
	} else if (g_str_has_prefix(s, "colour="))
		set_colour(n, atoi(s + 7));
	else if (g_str_has_prefix(s, "move=")) {
		int x = 0, y = 0;
		sscanf(s + 5, "%d:%d", &x, &y);
		gtk_window_move(GTK_WINDOW(n->win), x, y);
	} else if (g_str_has_prefix(s, "size=")) {
		int x = 0, y = 0;
		sscanf(s + 5, "%d:%d", &x, &y);
		gtk_window_resize(GTK_WINDOW(n->win), x, y);
	} else if (!strcmp(s, "float"))
		set_floating(n, !n->floating);
	else if (!strcmp(s, "fold"))
		set_folded(n, !n->folded);
	else if (!strcmp(s, "bigger"))
		bigger(n, 2);
	else if (!strcmp(s, "save"))
		save_now();
	else if (!strcmp(s, "menu")) {
		GdkEvent *e = gdk_event_new(GDK_BUTTON_PRESS);
		e->button.window = g_object_ref(gtk_widget_get_window(n->win));
		e->button.button = 3;
		gdk_event_set_device(e, gdk_seat_get_pointer(gdk_display_get_default_seat(gdk_display_get_default())));
		popup_menu(n, e);
		gdk_event_free(e);
	} else if (!strcmp(s, "quit"))
		quit_all();
	return G_SOURCE_CONTINUE;
}

static gboolean login_only;

static void on_activate(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	static gboolean started;
	if (started) {
		/* Opened again: every note to the front; or, every note deleted while Stickies
		 * stayed running (linger.h), a new one. */
		if (!notes->len)
			new_note_from(NULL);
		for (guint i = 0; i < notes->len; i++)
			gtk_window_present(GTK_WINDOW(((Note *)notes->pdata[i])->win));
		return;
	}
	started = TRUE;
	g_autofree char *flag = data_path("open");
	if (login_only && !g_file_test(flag, G_FILE_TEST_EXISTS)) {
		/* Stickies wasn't open when the session ended: it isn't now. */
		g_application_quit(G_APPLICATION(app));
		return;
	}
	g_autofree char *dir = g_path_get_dirname(flag);
	g_mkdir_with_parents(dir, 0700);
	g_file_set_contents(flag, "", 0, NULL);
	load();
	const char *test = g_getenv("G4_STICKIES_TEST");
	if (test && *test) {
		test_steps = g_strsplit(test, ",", -1);
		g_timeout_add(700, test_step, NULL);
	}
}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win,
 * and under any other theme no window of ours goes black for want of a name. */
static void g4_colour_fallback(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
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
	(void)a; (void)u;
	gdk_set_program_class("Stickies");
	gtk_window_set_default_icon_name("g4-stickies");
	notes = g_ptr_array_new();
	menus_install();
	g4_colour_fallback();
	GtkCssProvider *p = gtk_css_provider_new();
	gtk_css_provider_load_from_data(p, css, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(p);
}

static void on_shutdown(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	if (!loaded)
		return;
	save_now();
	/* Every note deleted: nothing to bring back at the next login. */
	if (!notes->len || quitting) {
		g_autofree char *flag = data_path("open");
		g_unlink(flag);
	}
}

static gint on_local_options(GApplication *a, GVariantDict *opts, gpointer u)
{
	(void)a; (void)u;
	if (g_variant_dict_contains(opts, "version")) {
		g_print("Stickies %s (g4-stickies), for G4 Linux\n", STICKIES_VERSION);
		return 0;
	}
	login_only = g_variant_dict_contains(opts, "login");
	return -1;
}

static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int main(int argc, char **argv)
{
	/* WM_CLASS ("g4-stickies", "Stickies"): the menu bar calls it Stickies. */
	g_set_prgname("g4-stickies");
	g_set_application_name("Stickies");
	gdk_set_program_class("Stickies");
	gboolean unique = have_session_bus() && !g_getenv("G4_STICKIES_NO_UNIQUE");
	app = gtk_application_new(STICKIES_APP_ID, unique ? G_APPLICATION_DEFAULT_FLAGS : G_APPLICATION_NON_UNIQUE);
	static const GOptionEntry options[] = {
		{"login", 0, 0, G_OPTION_ARG_NONE, NULL, "Only if Stickies was open when the session ended", NULL},
		{"version", 'v', 0, G_OPTION_ARG_NONE, NULL, "Show Stickies' version", NULL},
		{NULL, 0, 0, 0, NULL, NULL, NULL},
	};
	g_application_add_main_option_entries(G_APPLICATION(app), options);
	g_application_set_option_context_summary(G_APPLICATION(app),
		"Stickies: notes on the desktop, kept in ~/.local/share/g4linux/stickies.");
	g_signal_connect(app, "handle-local-options", G_CALLBACK(on_local_options), NULL);
	/* Open for five minutes after the last note goes (linger.h); its Quit forgets that
	 * Stickies was open, so a quit by waiting doesn't bring it back at the next login. */
	linger_install(app, quit_all);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(app, "shutdown", G_CALLBACK(on_shutdown), NULL);
	int status = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return status;
}
