/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-settings: System Settings, G4 Linux's settings app (settings.h says what's where).
 *
 * One window, as Mac OS X's settings have it: a toolbar with back and forward, a
 * button to show all the panes and a search field (the pane's name is the window's
 * title, in the title bar the toolbar continues); under it either
 * every pane, as a grid of pictures in bands (your account at the top, then the
 * personal settings, then the computer's), or the pane chosen, opened in place. The
 * window takes each pane's height. Panes are made the first time they're opened, so
 * starting System Settings on a G4 costs only the grid. A second g4-settings brings
 * the first one's window forward (at the pane it names) and exits. */
#define _GNU_SOURCE
#include "settings.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"

#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

GtkWidget *settings_window;

/* Bands: 0, the personal settings; 1, the computer's. */
static Pane panes[] = {
	{"general", "General", "preferences-desktop-appearance-symbolic", .50, .51, .56,
	 "appearance light dark auto night accent colour color highlight theme", FALSE, general_build, general_shown, NULL,
	 NULL, NULL},
	{"desktop", "Desktop & Dock", "preferences-desktop-wallpaper-symbolic", .22, .62, .96,
	 "wallpaper background picture dock icons magnification style glass shade effects shadows genie cube wobbly compositor",
	 FALSE, desktop_build, desktop_shown, NULL, NULL, NULL},
	{"lock", "Lock Screen", "system-lock-screen-symbolic", .26, .27, .32, "screen saver password lock lid", FALSE,
	 lock_build, lock_shown, lock_hidden, NULL, NULL},
	{"users", "Users & Login", "avatar-default-symbolic", .36, .52, .96, "account picture name password automatic login",
	 FALSE, users_build, users_shown, NULL, NULL, NULL},
	{"update", "Software Update", "software-update-available-symbolic", .50, .51, .56,
	 "version release update upgrade about", TRUE, update_build, update_shown, NULL, NULL, NULL},
	{"wifi", "Wi-Fi", "network-wireless-symbolic", .08, .48, .96, "network internet wireless airport join", TRUE,
	 wifi_build, wifi_shown, NULL, wifi_activated, NULL},
	{"sound", "Sound", "audio-volume-high-symbolic", .96, .26, .36, "volume mute speakers headphones output alert beep",
	 TRUE, sound_build, sound_shown, sound_hidden, NULL, NULL},
	{"keyboard", "Keyboard & Trackpad", "input-keyboard-symbolic", .52, .53, .58,
	 "layout key repeat delay trackpad touchpad tap click tracking speed scrolling natural mouse", TRUE, input_build,
	 input_shown, NULL, NULL, NULL},
	{"displays", "Displays", "video-display-symbolic", .16, .56, .96,
	 "screen resolution monitor external projector mirror arrange brightness night tint refresh", TRUE, displays_build,
	 displays_shown, displays_hidden, NULL, NULL},
	{"energy", "Energy Saver", "battery-level-80-symbolic", .20, .74, .30,
	 "battery power adapter processor speed display sleep performance", TRUE, energy_build, energy_shown, energy_hidden,
	 NULL, NULL},
	{"datetime", "Date & Time", "preferences-system-time-symbolic", .62, .42, .92,
	 "clock time zone 24-hour network time chrony date", TRUE, datetime_build, datetime_shown, datetime_hidden, NULL, NULL},
};
#define N_PANES G_N_ELEMENTS(panes)

static GtkWidget *stack, *home, *back_button, *forward_button, *search, *account_name_label, *face_area;
static GtkWidget *tiles[N_PANES];
static Pane *current;               /* NULL: Show All */
static GPtrArray *history;          /* Pane * (NULL for Show All), for back and forward */
static guint here;                  /* where in it */

#define WINDOW_W 668
#define COLUMNS 8                   /* Show All's pictures to a row */
#define TILE 40                     /* ...their size, and their symbols' */
#define TILE_GLYPH 24
#define MAX_H 640                   /* a pane's height, at most (fit_window keeps it on the screen) */

/* ---- Pictures: the pane's symbol, white, on a rounded square of its colour ---- */

/* Each kept, once made, in ~/.cache/g4linux/settings-tiles, by what it is made of (the
 * symbol's file and its time, the size and colour): the symbols are SVGs, and drawing
 * the window's eleven took a G4 some 150 ms at each start. */
static char *tile_cache(Pane *p, int size, int glyph, GtkIconInfo *info)
{
	const char *file = info ? gtk_icon_info_get_filename(info) : NULL;
	GStatBuf st;
	if (!file || g_stat(file, &st) != 0)
		return NULL;
	g_autofree char *key = g_strdup_printf("%s|%ld|%d|%d|%.3f,%.3f,%.3f", file, (long)st.st_mtime, size, glyph, p->r, p->g, p->b);
	g_autofree char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, key, -1);
	g_autofree char *name = g_strconcat(sum, ".png", NULL);
	return g_build_filename(g_get_user_cache_dir(), "g4linux", "settings-tiles", name, NULL);
}

static cairo_surface_t *tile(Pane *p, int size, int glyph)
{
	GtkIconInfo *info = gtk_icon_theme_lookup_icon(gtk_icon_theme_get_default(), p->icon, glyph, GTK_ICON_LOOKUP_FORCE_SIZE);
	g_autofree char *kept = tile_cache(p, size, glyph, info);
	if (kept) {
		cairo_surface_t *c = cairo_image_surface_create_from_png(kept);
		if (cairo_surface_status(c) == CAIRO_STATUS_SUCCESS && cairo_image_surface_get_width(c) == size) {
			g_clear_object(&info);
			return c;
		}
		cairo_surface_destroy(c);
	}
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size + 2);
	cairo_t *cr = cairo_create(s);
	double r = size * .23;
	for (int pass = 0; pass < 2; pass++) {
		/* A soft shadow under it, then the square. */
		double y0 = pass ? 0 : 1.5;
		cairo_new_sub_path(cr);
		cairo_arc(cr, size - r, y0 + r, r, -G_PI / 2, 0);
		cairo_arc(cr, size - r, y0 + size - r, r, 0, G_PI / 2);
		cairo_arc(cr, r, y0 + size - r, r, G_PI / 2, G_PI);
		cairo_arc(cr, r, y0 + r, r, G_PI, 3 * G_PI / 2);
		cairo_close_path(cr);
		if (!pass) {
			cairo_set_source_rgba(cr, 0, 0, 0, .18);
			cairo_fill(cr);
			continue;
		}
		cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, size);
		cairo_pattern_add_color_stop_rgb(g, 0, MIN(1, p->r + .14), MIN(1, p->g + .14), MIN(1, p->b + .14));
		cairo_pattern_add_color_stop_rgb(g, 1, p->r * .86, p->g * .86, p->b * .86);
		cairo_set_source(cr, g);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
	}
	if (info) {
		GdkRGBA white = {1, 1, 1, 1};
		GdkPixbuf *pb = gtk_icon_info_load_symbolic(info, &white, NULL, NULL, NULL, NULL, NULL);
		if (pb) {
			gdk_cairo_set_source_pixbuf(cr, pb, (size - gdk_pixbuf_get_width(pb)) / 2.0, (size - gdk_pixbuf_get_height(pb)) / 2.0);
			cairo_paint(cr);
			g_object_unref(pb);
		}
		g_object_unref(info);
	}
	cairo_destroy(cr);
	if (kept) {
		g_autofree char *dir = g_path_get_dirname(kept);
		g_mkdir_with_parents(dir, 0700);
		g_autofree char *tmp = g_strconcat(kept, ".new", NULL);
		if (cairo_surface_write_to_png(s, tmp) == CAIRO_STATUS_SUCCESS)
			g_rename(tmp, kept);
	}
	return s;
}

static GtkWidget *tile_image(Pane *p, int size, int glyph)
{
	cairo_surface_t *s = tile(p, size, glyph);
	GtkWidget *img = gtk_image_new_from_surface(s);
	cairo_surface_destroy(s);
	return img;
}

/* ---- Going from pane to pane ---- */

static Pane *pane_named(const char *id)
{
	for (guint i = 0; id && i < N_PANES; i++)
		if (!strcmp(panes[i].id, id))
			return &panes[i];
	/* The Mac's names for them, and a few more people may type. */
	static const char *also[][2] = {{"dock", "desktop"}, {"wallpaper", "desktop"},
					{"display", "displays"}, {"keyboard-trackpad", "keyboard"}, {"trackpad", "keyboard"},
					{"mouse", "keyboard"}, {"power", "energy"}, {"battery", "energy"},
					{"screensaver", "lock"}, {"accounts", "users"}, {"login", "users"},
					{"network", "wifi"}, {"time", "datetime"}, {"date", "datetime"},
					{"about", "update"}, {"software-update", "update"}};
	for (guint i = 0; id && i < G_N_ELEMENTS(also); i++)
		if (!strcmp(also[i][0], id))
			return pane_named(also[i][1]);
	return NULL;
}

/* The pane's page, scrolled if it's taller than the screen has room for. */
static GtkWidget *make_page(Pane *p)
{
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), MAX_H);
	gtk_style_context_add_class(gtk_widget_get_style_context(scroll), "g4s-content");
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set(col, "margin-start", 24, "margin-end", 24, "margin-top", 6, "margin-bottom", 20, NULL);
	gtk_box_pack_start(GTK_BOX(col), page_finish(p->build()), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(scroll), col);
	gtk_widget_show_all(scroll);
	return scroll;
}

/* The window the height of what it shows, as the Mac's settings window does: within
 * the screen's room between the menu bar and the Dock, and moved up if its bottom would
 * go past it. */
static void fit_window(void)
{
	GtkWidget *child = gtk_stack_get_visible_child(GTK_STACK(stack));
	if (!child)
		return;
	/* (Before it is shown, on the screen it will open on: so that it opens at its size
	 * at once, rather than opening at another, then laid out and drawn again.) */
	GdkWindow *gw = gtk_widget_get_window(settings_window);
	GdkDisplay *dpy = gdk_display_get_default();
	GdkMonitor *mon = gw ? gdk_display_get_monitor_at_window(gdk_window_get_display(gw), gw) : gdk_display_get_primary_monitor(dpy);
	if (!mon)
		mon = gdk_display_get_monitor(dpy, 0);
	GdkRectangle area = {0, 0, 1024, 768};
	if (mon)
		gdk_monitor_get_workarea(mon, &area);
	int min, nat, tmin, tnat;
	gtk_widget_get_preferred_height_for_width(child, WINDOW_W, &min, &nat);
	/* (A pane's own column, margins and all: the scrolled window asks a little less of it than
	 * it takes, so a pane that fits would scroll.) */
	if (GTK_IS_SCROLLED_WINDOW(child)) {
		GtkWidget *view = gtk_bin_get_child(GTK_BIN(child));
		GtkWidget *col = GTK_IS_BIN(view) ? gtk_bin_get_child(GTK_BIN(view)) : NULL;
		int cmin, cnat;
		if (col) {
			gtk_widget_get_preferred_height_for_width(col, WINDOW_W, &cmin, &cnat);
			nat = MAX(nat, cnat);
		}
	}
	GtkWidget *bar = g_object_get_data(G_OBJECT(settings_window), "toolbar");
	gtk_widget_get_preferred_height_for_width(bar, WINDOW_W, &tmin, &tnat);
	int room = area.height - 34 - tnat;        /* (34: the window's title bar, and a little air) */
	int h = tnat + MIN(MAX(nat, 200) + 6, room);     /* (+6: no scroll bar for a pane that fits) */
	gtk_window_resize(GTK_WINDOW(settings_window), WINDOW_W, h);
	if (!gtk_widget_get_mapped(settings_window))
		return;                 /* (where it goes: GTK_WIN_POS_CENTER, as it is shown) */
	int x, y;
	gtk_window_get_position(GTK_WINDOW(settings_window), &x, &y);
	if (y + h + 30 > area.y + area.height)
		gtk_window_move(GTK_WINDOW(settings_window), x, MAX(area.y, area.y + area.height - h - 30));
}

/* A pane grew or shrank (a row shown or hidden): the window again, once it's laid out. */
static guint fit_idle;
static gboolean fit_later(gpointer u)
{
	(void)u;
	fit_idle = 0;
	if (settings_window)
		fit_window();
	return G_SOURCE_REMOVE;
}

void settings_fit(void)
{
	if (!fit_idle)
		fit_idle = g_idle_add(fit_later, NULL);
}

static void update_toolbar(void)
{
	const char *title = current ? current->title : "System Settings";
	gtk_window_set_title(GTK_WINDOW(settings_window), title);
	gtk_widget_set_sensitive(back_button, here > 0);
	gtk_widget_set_sensitive(forward_button, here + 1 < history->len);
	GApplication *app = g_application_get_default();   /* (View's Back and Forward, as the buttons) */
	GAction *a;
	if (app && (a = g_action_map_lookup_action(G_ACTION_MAP(app), "back")))
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), here > 0);
	if (app && (a = g_action_map_lookup_action(G_ACTION_MAP(app), "forward")))
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), here + 1 < history->len);
}

/* Show p (NULL: every pane); record: a step of its own, for Back to return from. */
static void go(Pane *p, gboolean record)
{
	if (record && (history->len == 0 || g_ptr_array_index(history, here) != p)) {
		if (history->len)
			g_ptr_array_set_size(history, here + 1);
		g_ptr_array_add(history, p);
		here = history->len - 1;
	}
	if (p != current) {
		if (current && current->hidden)
			current->hidden();
		current = p;
		if (p && !p->page) {
			/* The first time: made now (a G4 takes a moment, so the pointer says so). */
			GdkWindow *w = gtk_widget_get_window(settings_window);
			GdkCursor *busy = w ? gdk_cursor_new_from_name(gdk_window_get_display(w), "wait") : NULL;
			if (busy) {
				gdk_window_set_cursor(w, busy);
				gdk_display_flush(gdk_window_get_display(w));
			}
			p->page = make_page(p);
			gtk_stack_add_named(GTK_STACK(stack), p->page, p->id);
			if (busy) {
				gdk_window_set_cursor(w, NULL);
				g_object_unref(busy);
			}
		} else if (p && p->shown) {
			p->shown();
		} else if (!p) {
			account_refresh();
			gtk_label_set_text(GTK_LABEL(account_name_label), account_name());
			gtk_widget_queue_draw(face_area);
		}
		gtk_stack_set_visible_child(GTK_STACK(stack), p ? p->page : home);
		if (p) {
			GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(p->page));
			gtk_adjustment_set_value(adj, 0);
		}
	}
	update_toolbar();
	fit_window();
}

static void on_back(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (here > 0) {
		here--;
		go(g_ptr_array_index(history, here), FALSE);
	}
}

static void on_forward(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (here + 1 < history->len) {
		here++;
		go(g_ptr_array_index(history, here), FALSE);
	}
}

static void on_show_all(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	go(NULL, TRUE);
}

/* A pane chosen from the grid: opened, and told it was chosen (Wi-Fi opens the menu
 * bar's Wi-Fi window). */
static void open_pane(Pane *p)
{
	go(p, TRUE);
	if (p->activated)
		p->activated();
}

static void on_tile(GtkButton *b, gpointer u)
{
	(void)b;
	gtk_entry_set_text(GTK_ENTRY(search), "");
	open_pane(u);
}

static gboolean on_account(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (e->button == 1)
		open_pane(pane_named("users"));
	return TRUE;
}

void settings_show_pane(const char *id)
{
	Pane *p = pane_named(id);
	if (p)
		open_pane(p);
}

/* ---- Search: the panes whose names or keywords match stay bright; the rest dim ---- */

static gboolean matches(Pane *p, const char *text)
{
	g_autofree char *hay = g_utf8_strdown(p->title, -1), *more = g_utf8_strdown(p->keywords, -1);
	g_autofree char *needle = g_utf8_strdown(text, -1);
	g_auto(GStrv) words = g_strsplit_set(needle, " ", -1);
	for (char **w = words; *w; w++)
		if (**w && !strstr(hay, *w) && !strstr(more, *w))
			return FALSE;
	return TRUE;
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)u;
	const char *text = gtk_entry_get_text(GTK_ENTRY(e));
	if (*text && current)
		go(NULL, TRUE);
	for (guint i = 0; i < N_PANES; i++) {
		GtkStyleContext *s = gtk_widget_get_style_context(tiles[i]);
		if (!*text || matches(&panes[i], text))
			gtk_style_context_remove_class(s, "g4s-dim");
		else
			gtk_style_context_add_class(s, "g4s-dim");
	}
}

/* Return in the search field: the first pane it found. */
static void on_search_activate(GtkEntry *e, gpointer u)
{
	(void)u;
	const char *text = gtk_entry_get_text(e);
	for (guint i = 0; *text && i < N_PANES; i++)
		if (matches(&panes[i], text)) {
			gtk_entry_set_text(e, "");
			open_pane(&panes[i]);
			return;
		}
}

/* ---- Show All: the account, then the panes in their bands ---- */

static gboolean on_face_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	account_face_draw(w, cr, 30);
	return FALSE;
}

static GtkWidget *make_home(void)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(box), "g4s-home");

	/* The account: its picture and name, which open Users & Login. */
	GtkWidget *who = gtk_event_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(who), "g4s-band");
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	g_object_set(row, "margin-start", 26, "margin-end", 26, "margin-top", 14, "margin-bottom", 14, NULL);
	face_area = gtk_drawing_area_new();
	gtk_widget_set_size_request(face_area, 66, 66);
	g_signal_connect(face_area, "draw", G_CALLBACK(on_face_draw), NULL);
	gtk_box_pack_start(GTK_BOX(row), face_area, FALSE, FALSE, 0);
	GtkWidget *names = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_valign(names, GTK_ALIGN_CENTER);
	account_name_label = gtk_label_new(account_name());
	gtk_label_set_xalign(GTK_LABEL(account_name_label), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(account_name_label), "g4s-account");
	GtkWidget *sub = gtk_label_new("Your picture, name, password and login");
	gtk_label_set_xalign(GTK_LABEL(sub), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(sub), "g4s-account-sub");
	gtk_box_pack_start(GTK_BOX(names), account_name_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(names), sub, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), names, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(who), row);
	gtk_widget_add_events(who, GDK_BUTTON_PRESS_MASK);
	g_signal_connect(who, "button-press-event", G_CALLBACK(on_account), NULL);
	gtk_box_pack_start(GTK_BOX(box), who, FALSE, FALSE, 0);

	for (int band = 0; band < 2; band++) {
		gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
		GtkWidget *grid = gtk_grid_new();
		gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
		gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
		g_object_set(grid, "margin-start", 6, "margin-end", 6, "margin-top", 14, "margin-bottom", 14, NULL);
		GtkWidget *bg = gtk_event_box_new();
		gtk_style_context_add_class(gtk_widget_get_style_context(bg), band ? "g4s-band" : "g4s-band-alt");
		gtk_container_add(GTK_CONTAINER(bg), grid);
		int n = 0;
		for (guint i = 0; i < N_PANES; i++) {
			Pane *p = &panes[i];
			if (p->section != (band == 1))
				continue;
			GtkWidget *b = gtk_button_new(), *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
			gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
			gtk_style_context_add_class(gtk_widget_get_style_context(b), "g4s-tile");
			gtk_box_pack_start(GTK_BOX(col), tile_image(p, TILE, TILE_GLYPH), FALSE, FALSE, 0);
			GtkWidget *l = gtk_label_new(p->title);
			gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
			gtk_label_set_justify(GTK_LABEL(l), GTK_JUSTIFY_CENTER);
			gtk_label_set_max_width_chars(GTK_LABEL(l), 10);
			gtk_label_set_lines(GTK_LABEL(l), 2);
			gtk_box_pack_start(GTK_BOX(col), l, FALSE, FALSE, 0);
			gtk_container_add(GTK_CONTAINER(b), col);
			gtk_widget_set_tooltip_text(b, p->title);
			g_signal_connect(b, "clicked", G_CALLBACK(on_tile), p);
			gtk_widget_set_valign(b, GTK_ALIGN_START);
			gtk_grid_attach(GTK_GRID(grid), b, n % COLUMNS, n / COLUMNS, 1, 1);
			tiles[i] = b;
			n++;
		}
		/* (Empty places keep the columns the same width in both bands.) */
		for (; n < COLUMNS; n++)
			gtk_grid_attach(GTK_GRID(grid), gtk_label_new(""), n, 0, 1, 1);
		gtk_box_pack_start(GTK_BOX(box), bg, FALSE, FALSE, 0);
	}
	return box;
}

/* ---- The window ---- */

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)u;
	if (!(e->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_MOD1_MASK))) {
		/* Typing with nothing else taking it searches, as on the Mac (the field isn't given
		 * the focus at the start, so that it shows "Search"). */
		gunichar c = gdk_keyval_to_unicode(e->keyval);
		if (!gtk_window_get_focus(GTK_WINDOW(w)) && c && g_unichar_isprint(c))
			gtk_widget_grab_focus(search);
		return FALSE;
	}
	switch (e->keyval) {
	case GDK_KEY_w:
	case GDK_KEY_q:
		/* Command-W and Command-Q close it (the Mac's keys; Ctrl on a PC keyboard). */
		gtk_widget_destroy(w);
		return TRUE;
	case GDK_KEY_f:
		gtk_widget_grab_focus(search);
		return TRUE;
	case GDK_KEY_bracketleft:
		on_back(NULL, NULL);
		return TRUE;
	case GDK_KEY_bracketright:
		on_forward(NULL, NULL);
		return TRUE;
	case GDK_KEY_l:
		on_show_all(NULL, NULL);
		return TRUE;
	}
	return FALSE;
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	if (current && current->hidden)
		current->hidden();
	current = NULL;
	settings_window = NULL;
}

/* g4-wm draws the title bar in the toolbar's colour, with no line between: one band. */
static void on_realize(GtkWidget *w, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(w), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"unified", 7);
}

static GtkWidget *tool_button(const char *icon, const char *tip, GCallback cb)
{
	GtkWidget *b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	gtk_widget_set_can_focus(b, FALSE);
	g_signal_connect(b, "clicked", cb, NULL);
	return b;
}

/* ---- The menu bar's menus (g4menu.h): each item an action of System Settings' ---- */

static void a_close(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; if (settings_window) gtk_widget_destroy(settings_window); }
static void a_find(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_grab_focus(search); }
static void a_back(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_back(NULL, NULL); }
static void a_forward(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_forward(NULL, NULL); }
static void a_show_all(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_show_all(NULL, NULL); }

/* View > a pane, as its tile */
static void a_pane(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	gtk_entry_set_text(GTK_ENTRY(search), "");
	settings_show_pane(g_variant_get_string(v, NULL));
}

static const GActionEntry actions[] = {
	{"close", a_close, NULL, NULL, NULL, {0}}, {"quit", a_close, NULL, NULL, NULL, {0}},
	{"find", a_find, NULL, NULL, NULL, {0}}, {"back", a_back, NULL, NULL, NULL, {0}},
	{"forward", a_forward, NULL, NULL, NULL, {0}}, {"show-all", a_show_all, NULL, NULL, NULL, {0}},
	{"pane", a_pane, "s", NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"System Settings", NULL, NULL},
	{"Hide System Settings", "app.hide", "<Primary>h"}, {"-", NULL, NULL},
	{"Quit System Settings", "app.quit", "<Primary>q"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL}, {"Find", "app.find", "<Primary>f"},
	{"View", NULL, NULL},
	{"Back", "app.back", "<Primary>bracketleft"}, {"Forward", "app.forward", "<Primary>bracketright"},
	{"Show All", "app.show-all", "<Primary>l"}, {"-", NULL, NULL}, {"=", "panes", NULL},
};

static void menus_install(GtkApplication *app)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	GMenu *list = g4_menu_part(app, "panes");   /* (every pane, as the grid has them) */
	for (guint i = 0; i < N_PANES; i++) {
		GMenuItem *it = g_menu_item_new(panes[i].title, NULL);
		g_menu_item_set_action_and_target_value(it, "app.pane", g_variant_new_string(panes[i].id));
		g_menu_append_item(list, it);
		g_object_unref(it);
	}
}

static void make_window(GtkApplication *app)
{
	menus_install(app);
	history = g_ptr_array_new();
	settings_window = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(settings_window), "System Settings");
	gtk_window_set_icon_name(GTK_WINDOW(settings_window), "g4-settings");
	gtk_window_set_default_size(GTK_WINDOW(settings_window), WINDOW_W, 440);
	gtk_window_set_position(GTK_WINDOW(settings_window), GTK_WIN_POS_CENTER);
	gtk_style_context_add_class(gtk_widget_get_style_context(settings_window), "g4s-window");
	g_signal_connect(settings_window, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(settings_window, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(settings_window, "realize", G_CALLBACK(on_realize), NULL);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(settings_window), box);

	/* The toolbar: back and forward together, Show All, the search field (the pane's name is
	 * the window's title, in the title bar above, which g4-wm draws as part of it). */
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "g4-toolbar");
	g_object_set_data(G_OBJECT(settings_window), "toolbar", bar);
	GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(nav), "linked");
	gtk_widget_set_valign(nav, GTK_ALIGN_CENTER);
	back_button = tool_button("go-previous-symbolic", "Back", G_CALLBACK(on_back));
	forward_button = tool_button("go-next-symbolic", "Forward", G_CALLBACK(on_forward));
	gtk_box_pack_start(GTK_BOX(nav), back_button, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(nav), forward_button, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), nav, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), tool_button("view-app-grid-symbolic", "Show All", G_CALLBACK(on_show_all)), FALSE, FALSE, 0);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(search), 18);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	g_signal_connect(search, "activate", G_CALLBACK(on_search_activate), NULL);
	gtk_widget_set_valign(search, GTK_ALIGN_CENTER);
	gtk_box_pack_end(GTK_BOX(bar), search, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);

	stack = gtk_stack_new();
	gtk_stack_set_vhomogeneous(GTK_STACK(stack), FALSE);
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
	home = make_home();
	gtk_stack_add_named(GTK_STACK(stack), home, "all");
	gtk_box_pack_start(GTK_BOX(box), stack, TRUE, TRUE, 0);
	/* Its parts shown, not yet the window: it is shown once at its size (fit_window),
	 * by gtk_window_present. */
	gtk_widget_show_all(box);
}

static int on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer u)
{
	(void)u;
	int argc;
	g_auto(GStrv) argv = g_application_command_line_get_arguments(cl, &argc);
	const char *want = argc > 1 ? argv[1] : g_getenv("G4_SETTINGS_PANE");
	if (want && !pane_named(want)) {
		g_application_command_line_printerr(cl, "g4-settings: no pane called %s\n", want);
		return 2;
	}
	gboolean fresh = !settings_window;
	if (fresh)
		make_window(GTK_APPLICATION(app));
	if (want)
		settings_show_pane(want);
	else if (fresh)
		go(NULL, TRUE);
	gtk_window_present(GTK_WINDOW(settings_window));
	if (fresh)
		gtk_window_set_focus(GTK_WINDOW(settings_window), NULL);   /* ("Search" showing; typing finds it: on_key) */
	return 0;
}

static void on_startup(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	ui_init_css();
}

/* Is there a session bus to find a running System Settings on? Without one GLib would
 * start one (dbus-launch), which is slow and leaves it behind. */
static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--apply")) {
		execl(SETTINGSD, "g4-settingsd", "--once", (char *)NULL);
		perror("g4-settings: " SETTINGSD);
		return 1;
	}
	if (argc > 1 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
		printf("usage: g4-settings [PANE]     open System Settings, at PANE\n"
		       "       g4-settings --apply    apply the keyboard, trackpad, screens and sound settings now\n"
		       "panes:");
		for (guint i = 0; i < N_PANES; i++)
			printf(" %s", panes[i].id);
		printf("\n");
		return 0;
	}
	if (argc > 1 && !strcmp(argv[1], "--version")) {
		printf("System Settings %s (g4-settings), for G4 Linux\n", SETTINGS_VERSION);
		return 0;
	}
	/* WM_CLASS ("g4-settings", "System Settings"): the menu bar calls it System Settings. */
	g_set_prgname("g4-settings");
	g_set_application_name("System Settings");
	gdk_set_program_class("System Settings");
	gdk_set_allowed_backends("x11");
	GApplicationFlags flags = G_APPLICATION_HANDLES_COMMAND_LINE;
	if (!have_session_bus() || g_getenv("G4_SETTINGS_NO_UNIQUE"))
		flags |= G_APPLICATION_NON_UNIQUE;
	GtkApplication *app = gtk_application_new(SETTINGS_APP_ID, flags);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);
	int status = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return status;
}
