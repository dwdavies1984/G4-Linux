/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-music: Music, G4 Linux's music player. The window as the modern Mac's music app has
 * it: a toolbar with previous, play and next at its left, the now-playing panel in its
 * middle (the artwork, the song, its artist and album, the time and a thin bar), the
 * volume and Up Next at its right; a sidebar with Search, the Library (Recently Added,
 * Artists, Albums, Songs), the radio, an audio CD and the playlists; and the page chosen:
 * the albums as a grid of large artwork (a click opens an album's page), the artists, the
 * songs as a table, a playlist. Covers, the albums in a row in perspective, is under View.
 * Shuffle and repeat are in the Controls menu and the panel; New Playlist in File.
 *
 *   g4-music [FILE...] [--library DIR] [--view recent|artists|albums|songs|covers|radio]
 *            [--play] [--play-station NAME]
 *
 *   --library DIR        use DIR as the library instead of the Music folder (for
 *                        testing: settings and index then kept apart)
 *   --view NAME          open on that page
 *   --play               start playing what is shown
 *   --play-station NAME  start playing the first station whose name has NAME in it
 *
 * Settings in ~/.config/g4linux/music.conf.
 */
#include "music.h"
#include "g4menu.h"
#include "g4glass.h"
#include "g4frame.h"
#include <locale.h>
#include <math.h>
#include <stdlib.h>

GtkWidget *app_window;
GKeyFile *settings;
char *library_override;

/* What the window shows: a page of the library, the radio, the CD or a playlist; and over
 * it, perhaps, an album's page. */
typedef enum { P_RECENT, P_ARTISTS, P_ALBUMS, P_SONGS, P_COVERS, P_RADIO, P_CD, P_PLAYLIST, P_MOST } Page;
#define TOP_ROW 52                 /* the toolbar's height, and the lights' row at the sidebar's top */

static const char *const PAGES[] = {"recent", "artists", "albums", "songs", "covers", "radio", "cd", "playlist", "most"};
static const char *const PAGE_TITLES[] = {"Recently Added", "Artists", "Albums", "Songs", "Covers", "Radio", "Audio CD", "", "Most Played"};

static GtkApplication *app;
static GtkWidget *sidebar, *side_box, *stack, *grid, *recent_grid, *artists, *songs, *list_head, *list_title, *list_sub;
static GtkWidget *covers, *radio, *cdview, *empty, *album_page, *search;
static GtkWidget *play_btn, *volume, *upnext_btn;
static GtkWidget *empty_title, *empty_sub;
static Page page = P_ALBUMS;
static Playlist *page_pl;
static char *open_album;           /* the key of the album whose page shows, or NULL */
static GPtrArray *shown;           /* the songs of the page now (not owned) */
static char *start_view, *start_station;
static gboolean start_play;
static GPtrArray *open_files;
static gboolean refreshing;
static GtkWidget *menu_list;       /* the song list a context menu is for */

static gboolean library_page(Page p)
{
	return p == P_RECENT || p == P_ARTISTS || p == P_ALBUMS || p == P_SONGS || p == P_COVERS;
}

/* ---- Icons, drawn: the theme may have none of these ---- */

static void note_path(cairo_t *cr, double s)
{
	/* Two beamed quavers. */
	cairo_save(cr);
	cairo_translate(cr, s * 0.30, s * 0.76);
	cairo_scale(cr, 1, 0.72);
	cairo_arc(cr, 0, 0, s * 0.15, 0, 2 * G_PI);
	cairo_restore(cr);
	cairo_fill(cr);
	cairo_save(cr);
	cairo_translate(cr, s * 0.75, s * 0.68);
	cairo_scale(cr, 1, 0.72);
	cairo_arc(cr, 0, 0, s * 0.15, 0, 2 * G_PI);
	cairo_restore(cr);
	cairo_fill(cr);
	cairo_rectangle(cr, s * 0.38, s * 0.20, s * 0.075, s * 0.56);
	cairo_rectangle(cr, s * 0.83, s * 0.12, s * 0.075, s * 0.56);
	cairo_fill(cr);
	cairo_move_to(cr, s * 0.38, s * 0.20);
	cairo_line_to(cr, s * 0.905, s * 0.12);
	cairo_line_to(cr, s * 0.905, s * 0.27);
	cairo_line_to(cr, s * 0.38, s * 0.35);
	cairo_close_path(cr);
	cairo_fill(cr);
}

cairo_surface_t *ui_icon(const char *kind, int size, double r, double g, double b)
{
	cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
	cairo_t *cr = cairo_create(surf);
	double s = size;
	cairo_set_source_rgb(cr, r, g, b);
	cairo_set_line_width(cr, MAX(1.2, s * 0.09));
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (!strcmp(kind, "note")) {
		note_path(cr, s);
	} else if (!strcmp(kind, "radio")) {
		cairo_arc(cr, s / 2, s * 0.55, s * 0.09, 0, 2 * G_PI);
		cairo_fill(cr);
		for (int i = 1; i <= 2; i++) {
			cairo_arc(cr, s / 2, s * 0.55, s * (0.12 + 0.16 * i), -G_PI * 0.80, -G_PI * 0.20);
			cairo_stroke(cr);
			cairo_arc_negative(cr, s / 2, s * 0.55, s * (0.12 + 0.16 * i), G_PI * 0.80, G_PI * 0.20);
			cairo_stroke(cr);
		}
	} else if (!strcmp(kind, "clock")) {
		cairo_arc(cr, s / 2, s / 2, s * 0.40, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, s / 2, s * 0.24);
		cairo_line_to(cr, s / 2, s / 2);
		cairo_line_to(cr, s * 0.68, s * 0.60);
		cairo_stroke(cr);
	} else if (!strcmp(kind, "star")) {
		for (int i = 0; i < 10; i++) {
			double a = -G_PI / 2 + i * G_PI / 5, rad = i % 2 ? s * 0.20 : s * 0.46;
			double x = s / 2 + rad * cos(a), y = s * 0.54 + rad * sin(a);
			if (i)
				cairo_line_to(cr, x, y);
			else
				cairo_move_to(cr, x, y);
		}
		cairo_close_path(cr);
		cairo_fill(cr);
	} else if (!strcmp(kind, "playlist")) {
		for (int i = 0; i < 3; i++) {
			cairo_move_to(cr, s * 0.12, s * (0.25 + i * 0.22));
			cairo_line_to(cr, s * (i == 2 ? 0.45 : 0.58), s * (0.25 + i * 0.22));
		}
		cairo_stroke(cr);
		cairo_save(cr);
		cairo_translate(cr, s * 0.40, s * 0.32);
		cairo_scale(cr, 0.62, 0.62);
		note_path(cr, s);
		cairo_restore(cr);
	} else if (!strcmp(kind, "disc")) {
		cairo_arc(cr, s / 2, s / 2, s * 0.44, 0, 2 * G_PI);
		cairo_arc_negative(cr, s / 2, s / 2, s * 0.12, 2 * G_PI, 0);
		cairo_fill(cr);
	} else if (!strcmp(kind, "mic")) {
		/* a microphone, leaning */
		cairo_translate(cr, s / 2, s / 2);
		cairo_rotate(cr, G_PI / 5);
		cairo_arc(cr, 0, -s * 0.22, s * 0.18, 0, 2 * G_PI);
		cairo_fill(cr);
		cairo_move_to(cr, 0, -s * 0.05);
		cairo_line_to(cr, 0, s * 0.42);
		cairo_set_line_width(cr, s * 0.14);
		cairo_stroke(cr);
	} else if (!strcmp(kind, "albums")) {
		/* a stack of records' sleeves */
		cairo_set_line_width(cr, MAX(1, s * 0.08));
		cairo_rectangle(cr, s * 0.30, s * 0.14, s * 0.56, s * 0.56);
		cairo_stroke(cr);
		cairo_rectangle(cr, s * 0.14, s * 0.30, s * 0.56, s * 0.56);
		cairo_fill(cr);
	} else if (g_str_has_prefix(kind, "speaker")) {
		cairo_move_to(cr, s * 0.10, s * 0.38);
		cairo_line_to(cr, s * 0.28, s * 0.38);
		cairo_line_to(cr, s * 0.50, s * 0.18);
		cairo_line_to(cr, s * 0.50, s * 0.82);
		cairo_line_to(cr, s * 0.28, s * 0.62);
		cairo_line_to(cr, s * 0.10, s * 0.62);
		cairo_close_path(cr);
		cairo_fill(cr);
		int waves = !strcmp(kind, "speaker-low") ? 0 : !strcmp(kind, "speaker-high") ? 2 : 1;
		cairo_set_line_width(cr, MAX(1, s * 0.08));
		for (int i = 0; i < waves; i++) {
			cairo_arc(cr, s * 0.50, s / 2, s * (0.18 + 0.17 * i), -G_PI / 3.2, G_PI / 3.2);
			cairo_stroke(cr);
		}
	} else if (!strcmp(kind, "list")) {
		/* Up Next: three lines, each with a dot before it */
		cairo_set_line_width(cr, MAX(1.2, s * 0.09));
		for (int i = 0; i < 3; i++) {
			double y = s * (0.24 + i * 0.26);
			cairo_arc(cr, s * 0.14, y, s * 0.07, 0, 2 * G_PI);
			cairo_fill(cr);
			cairo_move_to(cr, s * 0.32, y);
			cairo_line_to(cr, s * 0.92, y);
			cairo_stroke(cr);
		}
	}
	cairo_destroy(cr);
	return surf;
}

/* A picture drawn when it's shown, in the theme's colours, so it suits Light and Dark and follows a
 * change: the accent (0x0a78f0), the faintest grey (0xb6bcc6), else the words' colour around it. */
typedef struct {
	char kind[24];
	int size;
	guint32 rgb;
} LiveIcon;

static gboolean on_live_icon(GtkWidget *w, cairo_t *cr, LiveIcon *li)
{
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	GdkRGBA c;
	const char *named = li->rgb == 0x0a78f0 ? "g4_accent" : li->rgb == 0xb6bcc6 ? "g4_text_tertiary" : NULL;
	if (!named || !gtk_style_context_lookup_color(sc, named, &c))
		gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &c);
	cairo_surface_t *s = ui_icon(li->kind, li->size, c.red, c.green, c.blue);
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	cairo_set_source_surface(cr, s, (W - li->size) / 2, (H - li->size) / 2);
	cairo_paint_with_alpha(cr, c.alpha);
	cairo_surface_destroy(s);
	return FALSE;
}

static GtkWidget *icon_image(const char *kind, int size, guint32 rgb)
{
	LiveIcon *li = g_new0(LiveIcon, 1);
	g_strlcpy(li->kind, kind, sizeof li->kind);
	li->size = size;
	li->rgb = rgb;
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, size, size);
	g_signal_connect_data(d, "draw", G_CALLBACK(on_live_icon), li, (GClosureNotify)(void (*)(void))g_free, 0);
	gtk_widget_show(d);
	return d;
}

/* A sidebar row's icon: a white glyph on a rounded square of its own colour (the same in Light and Dark). */
static GtkWidget *tile_image(const char *kind, guint32 rgb)
{
	const int S = 18;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, S, S);
	cairo_t *cr = cairo_create(s);
	double r = 4.5;
	cairo_new_sub_path(cr);
	cairo_arc(cr, S - r, r, r, -G_PI / 2, 0);
	cairo_arc(cr, S - r, S - r, r, 0, G_PI / 2);
	cairo_arc(cr, r, S - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, r, r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
	cairo_set_source_rgb(cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0);
	cairo_fill(cr);
	cairo_surface_t *g = ui_icon(kind, 12, 1, 1, 1);
	cairo_set_source_surface(cr, g, 3, 3);
	cairo_paint(cr);
	cairo_surface_destroy(g);
	cairo_destroy(cr);
	GtkWidget *im = gtk_image_new_from_surface(s);
	cairo_surface_destroy(s);
	return im;
}

double ui_monotonic(void)
{
	return g_get_monotonic_time() / 1e6;
}

/* ---- Settings ---- */

static char *settings_file(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", library_override ? "music-test.conf" : "music.conf", NULL);
}

void save_settings(void)
{
	g_autofree char *f = settings_file(), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_key_file_set_double(settings, "Music", "volume", player_get_volume());
	g_key_file_set_boolean(settings, "Music", "shuffle", player_shuffle);
	g_key_file_set_integer(settings, "Music", "repeat", player_repeat);
	if (library_page(page))
		g_key_file_set_string(settings, "Music", "page", PAGES[page]);
	if (app_window && gtk_widget_get_realized(app_window) && !gtk_window_is_maximized(GTK_WINDOW(app_window))) {
		int w, h;
		gtk_window_get_size(GTK_WINDOW(app_window), &w, &h);
		g_key_file_set_integer(settings, "Window", "width", w);
		g_key_file_set_integer(settings, "Window", "height", h);
	}
	g_key_file_save_to_file(settings, f, NULL);
}

/* ---- What's shown ---- */

static gboolean matches(Track *t, char **words)
{
	for (char **w = words; *w; w++)
		if (**w && !strstr(t->hay, *w))
			return FALSE;
	return TRUE;
}

static GPtrArray *page_tracks(void)
{
	switch (page) {
	case P_MOST: return lib_most_played();
	case P_PLAYLIST: return page_pl ? lib_playlist_tracks(page_pl) : g_ptr_array_new();
	default: {
		GPtrArray *a = g_ptr_array_sized_new(lib_tracks->len);
		for (guint i = 0; i < lib_tracks->len; i++)
			g_ptr_array_add(a, lib_tracks->pdata[i]);
		return a;
	}
	}
}

static Album *album_by_key(const char *key)
{
	for (guint i = 0; key && i < lib_albums->len; i++)
		if (!strcmp(((Album *)lib_albums->pdata[i])->key, key))
			return lib_albums->pdata[i];
	return NULL;
}

static const char *page_title(void)
{
	return page == P_PLAYLIST && page_pl ? page_pl->name : PAGE_TITLES[page];
}

static void tick_view(void)
{
	GAction *a = g_action_map_lookup_action(G_ACTION_MAP(app), "view");   /* (View's tick) */
	if (a)
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_string(PAGES[page]));
}

static void refresh(void)
{
	if (!stack)
		return;
	refreshing = TRUE;
	tick_view();
	const char *q = gtk_entry_get_text(GTK_ENTRY(search));
	if (page == P_RADIO) {
		radio_filter(radio, q);
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "radio");
		refreshing = FALSE;
		return;
	}
	if (page == P_CD) {
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "cd");
		cd_view_refresh();
		refreshing = FALSE;
		return;
	}
	g_autoptr(GPtrArray) base = page_tracks();
	if (shown)
		g_ptr_array_unref(shown);
	g_autofree char *fq = fold(q);
	g_auto(GStrv) words = g_strsplit(g_strstrip(fq), " ", -1);
	shown = g_ptr_array_sized_new(base->len);
	for (guint i = 0; i < base->len; i++)
		if (!*q || matches(base->pdata[i], words))
			g_ptr_array_add(shown, base->pdata[i]);
	if (library_page(page) && lib_loaded && !lib_tracks->len) {
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "empty");
		refreshing = FALSE;
		return;
	}
	Album *a = open_album ? album_by_key(open_album) : NULL;
	if (open_album && !a)
		g_clear_pointer(&open_album, g_free);
	switch (page) {
	case P_ALBUMS: case P_COVERS: {
		g_autoptr(GPtrArray) al = !*q ? g_ptr_array_ref(lib_albums) : lib_albums_of(shown);
		if (page == P_ALBUMS)
			grid_set(grid, al);
		else
			covers_set(covers, al);
		break;
	}
	case P_RECENT: {
		g_autoptr(GPtrArray) recent = lib_recent_albums(60);
		if (*q) {
			g_autoptr(GPtrArray) in = lib_albums_of(shown);
			for (guint i = recent->len; i-- > 0;)
				if (!g_ptr_array_find(in, recent->pdata[i], NULL))
					g_ptr_array_remove_index(recent, i);
		}
		grid_set(recent_grid, recent);
		break;
	}
	case P_ARTISTS:
		artists_page_set(artists, shown);
		break;
	default: {
		songs_view_set(songs, shown);
		gboolean head = page == P_PLAYLIST || page == P_MOST;
		gtk_widget_set_visible(list_head, head);
		if (head) {
			gtk_label_set_text(GTK_LABEL(list_title), page_title());
			gint64 secs = 0;
			for (guint i = 0; i < shown->len; i++)
				secs += ((Track *)shown->pdata[i])->length;
			g_autofree char *len = nice_length(secs);
			g_autofree char *sub = shown->len ? g_strdup_printf("%u song%s, %s", shown->len, shown->len == 1 ? "" : "s", len)
							  : g_strdup(page == P_MOST ? "The songs you play most come here."
										   : "Add songs with a right-click on them: Add to Playlist.");
			gtk_label_set_text(GTK_LABEL(list_sub), sub);
		}
		break;
	}
	}
	if (a) {
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "album");
	} else {
		static const char *const child[] = {"recent", "artists", "albums", "songs", "covers", "radio", "cd", "songs", "songs"};
		gtk_stack_set_visible_child_name(GTK_STACK(stack), child[page]);
	}
	refreshing = FALSE;
}

/* ---- An album's page ---- */

void ui_open_album(Album *a)
{
	if (!a)
		return;
	g_free(open_album);
	open_album = g_strdup(a->key);
	album_page_set(album_page, a, page_title());
	gtk_stack_set_visible_child_name(GTK_STACK(stack), "album");
	gtk_widget_grab_focus(album_page_list(album_page));
}

void ui_back(void)
{
	if (!open_album)
		return;
	g_autofree char *was = g_steal_pointer(&open_album);
	refresh();
	Album *a = album_by_key(was);
	GtkWidget *g = page == P_RECENT ? recent_grid : page == P_ALBUMS ? grid : NULL;
	if (g && a) {
		grid_show(g, a);
		gtk_widget_grab_focus(grid_area(g));
	}
}

/* ---- Status: in the now-playing panel for a while ---- */

void ui_status(const char *text)
{
	panel_message(text);
}

/* ---- Sidebar ---- */

static GtkWidget *side_row(const char *title, const char *icon, guint32 colour, Page p, Playlist *pl, const char *section)
{
	GtkWidget *r = gtk_list_box_row_new();
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_box_pack_start(GTK_BOX(h), tile_image(icon, colour), FALSE, FALSE, 0);
	GtkWidget *l = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(h), l, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(r), h);
	g_object_set_data(G_OBJECT(r), "page", GINT_TO_POINTER(p));
	g_object_set_data(G_OBJECT(r), "playlist", pl);
	g_object_set_data(G_OBJECT(r), "section", (gpointer)section);
	gtk_widget_show_all(r);
	return r;
}

static void side_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)u;
	const char *s = g_object_get_data(G_OBJECT(row), "section");
	const char *b = before ? g_object_get_data(G_OBJECT(before), "section") : NULL;
	if (!s || !g_strcmp0(s, b)) {
		gtk_list_box_row_set_header(row, NULL);
		return;
	}
	GtkWidget *cur = gtk_list_box_row_get_header(row);
	if (cur && !g_strcmp0(gtk_label_get_text(GTK_LABEL(cur)), s))
		return;
	GtkWidget *l = gtk_label_new(s);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), "g4-sidebar-heading");
	gtk_list_box_row_set_header(row, l);
}

/* The row for the page now, chosen (none for Covers). */
static void select_page_row(void)
{
	GList *rows = gtk_container_get_children(GTK_CONTAINER(sidebar));
	GtkWidget *pick = NULL;
	for (GList *k = rows; k; k = k->next) {
		Page p = GPOINTER_TO_INT(g_object_get_data(k->data, "page"));
		if (p == page && (p != P_PLAYLIST || g_object_get_data(k->data, "playlist") == page_pl))
			pick = k->data;
	}
	g_list_free(rows);
	gboolean was = refreshing;
	refreshing = TRUE;
	if (pick)
		gtk_list_box_select_row(GTK_LIST_BOX(sidebar), GTK_LIST_BOX_ROW(pick));
	else
		gtk_list_box_unselect_all(GTK_LIST_BOX(sidebar));
	refreshing = was;
}

static void fill_sidebar(void)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(sidebar));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	GtkContainer *c = GTK_CONTAINER(sidebar);
	gtk_container_add(c, side_row("Recently Added", "clock", 0xd2489c, P_RECENT, NULL, "Library"));
	gtk_container_add(c, side_row("Artists", "mic", 0xa252e0, P_ARTISTS, NULL, "Library"));
	gtk_container_add(c, side_row("Albums", "albums", 0x7b5cec, P_ALBUMS, NULL, "Library"));
	gtk_container_add(c, side_row("Songs", "note", 0x5a7ff0, P_SONGS, NULL, "Library"));
	gtk_container_add(c, side_row("Radio", "radio", 0xe9467a, P_RADIO, NULL, "Internet"));
	if (cd_now) {
		const char *t = cd_now->title ? cd_now->title : "Audio CD";
		gtk_container_add(c, side_row(t, "disc", 0x8e8e93, P_CD, NULL, "Devices"));
	}
	gtk_container_add(c, side_row("Most Played", "star", 0x8e8e93, P_MOST, NULL, "Playlists"));
	for (guint i = 0; i < lib_playlists->len; i++) {
		Playlist *p = lib_playlists->pdata[i];
		gtk_container_add(c, side_row(p->name, "playlist", 0x8e8e93, P_PLAYLIST, p, "Playlists"));
	}
	if (page == P_CD && !cd_now)
		page = P_ALBUMS;
	select_page_row();
}

static void go(Page p, Playlist *pl)
{
	gboolean same = p == page && pl == page_pl && !open_album;
	page = p;
	page_pl = pl;
	g_clear_pointer(&open_album, g_free);
	select_page_row();
	if (!same || !shown)
		refresh();
}

static void on_side(GtkListBox *lb, GtkListBoxRow *r, gpointer u)
{
	(void)lb; (void)u;
	if (!r || refreshing)
		return;
	go(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(r), "page")), g_object_get_data(G_OBJECT(r), "playlist"));
}

static void go_named(const char *name)
{
	for (int i = 0; i <= P_COVERS; i++)
		if (!strcmp(name, PAGES[i]))
			go(i, NULL);
	if (!strcmp(name, "radio"))
		go(P_RADIO, NULL);
}

/* ---- Playlists ---- */

static char *ask_name(const char *title, const char *initial)
{
	GtkWidget *d = gtk_dialog_new_with_buttons(title, GTK_WINDOW(app_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_OK, NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(d), "g4-sheet");
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e), initial);
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_widget_set_size_request(e, 280, -1);
	GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_box_pack_start(GTK_BOX(box), e, FALSE, FALSE, 0);
	gtk_widget_show_all(d);
	char *name = NULL;
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
		name = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(e))));
		if (!*name)
			g_clear_pointer(&name, g_free);
	}
	gtk_widget_destroy(d);
	return name;
}

static Playlist *new_playlist(GPtrArray *tracks)
{
	g_autofree char *name = ask_name("New Playlist", "untitled playlist");
	if (!name)
		return NULL;
	Playlist *p = playlist_new(name);
	for (guint i = 0; tracks && i < tracks->len; i++)
		playlist_add(p, tracks->pdata[i]);
	lib_save_playlists();
	page = P_PLAYLIST;
	page_pl = p;
	g_clear_pointer(&open_album, g_free);
	fill_sidebar();
	refresh();
	return p;
}

/* ---- Selections ---- */

static GPtrArray *selected_in(GtkWidget *v)
{
	GPtrArray *a = g_ptr_array_new();
	if (!v)
		return a;
	GtkTreeModel *m;
	GList *rows = gtk_tree_selection_get_selected_rows(gtk_tree_view_get_selection(GTK_TREE_VIEW(v)), &m);
	for (GList *l = rows; l; l = l->next) {
		GtkTreeIter it;
		Track *t = NULL;
		if (gtk_tree_model_get_iter(m, &it, l->data))
			gtk_tree_model_get(m, &it, 0, &t, -1);
		if (t)
			g_ptr_array_add(a, t);
	}
	g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
	return a;
}

/* The song list in front: the album page's, the table's, Covers', or the one last clicked on Artists. */
static GtkWidget *front_list(void)
{
	if (menu_list)
		return menu_list;
	if (open_album)
		return album_page_list(album_page);
	switch (page) {
	case P_SONGS: case P_PLAYLIST: case P_MOST: return songs;
	case P_COVERS: return covers_song_list(covers);
	case P_ARTISTS: return artists_page_focus_list(artists);
	default: return NULL;
	}
}

GPtrArray *ui_selected_tracks(void)
{
	return selected_in(front_list());
}

Track *ui_selected_track(void)
{
	g_autoptr(GPtrArray) a = ui_selected_tracks();
	return a->len ? a->pdata[0] : NULL;
}

Album *ui_selected_album(void)
{
	if (open_album)
		return album_by_key(open_album);
	switch (page) {
	case P_ALBUMS: return grid_selected(grid);
	case P_RECENT: return grid_selected(recent_grid);
	case P_COVERS: return covers_centre(covers);
	case P_ARTISTS: return artists_page_album(artists);
	case P_RADIO: case P_CD: return NULL;
	default: {
		Track *t = ui_selected_track();
		return t ? t->alb : NULL;
	}
	}
}

void ui_play_album(Album *a, int first)
{
	if (a && a->tracks->len)
		player_play_list(a->tracks, first);
}

/* ---- Transport ---- */

static void show_shuffle_repeat(void)
{
	GAction *a;   /* (Controls' ticks) */
	if ((a = g_action_map_lookup_action(G_ACTION_MAP(app), "shuffle")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(player_shuffle));
	if ((a = g_action_map_lookup_action(G_ACTION_MAP(app), "repeat")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(player_repeat));
	panel_update();
}

void ui_shuffle_toggle(void)
{
	player_set_shuffle(!player_shuffle);
	show_shuffle_repeat();
}

void ui_repeat_next(void)
{
	player_set_repeat((player_repeat + 1) % 3);
	show_shuffle_repeat();
}

void ui_shuffle_album(Album *a)
{
	if (!a || !a->tracks->len)
		return;
	if (!player_shuffle) {
		player_set_shuffle(TRUE);
		show_shuffle_repeat();
	}
	player_play_list(a->tracks, g_random_int_range(0, a->tracks->len));
}

static void play_list_from(GtkWidget *list)
{
	g_autoptr(GPtrArray) all = songs_view_tracks(list);
	Track *sel = NULL;
	g_autoptr(GPtrArray) s = selected_in(list);
	if (s->len)
		sel = s->pdata[0];
	int at = -1;
	for (guint i = 0; sel && i < all->len; i++)
		if (all->pdata[i] == sel)
			at = i;
	player_play_list(all, at < 0 ? 0 : at);
}

static void on_play(void)
{
	if (player_track || player_station) {
		player_toggle();
		return;
	}
	if (page == P_RADIO || page == P_CD)
		return;
	GtkWidget *list = front_list();
	if (list && !open_album && page != P_COVERS && page != P_ARTISTS) {
		play_list_from(list);
		return;
	}
	Album *a = ui_selected_album();
	if (!a && page == P_RECENT) {
		g_autoptr(GPtrArray) r = lib_recent_albums(1);
		a = r->len ? r->pdata[0] : NULL;
	}
	if (!a && lib_albums->len)
		a = lib_albums->pdata[0];
	ui_play_album(a, 0);
}

static void on_prev(void) { player_previous(); }
static void on_next(void) { player_next(); }

static void on_volume(GtkRange *r, gpointer u)
{
	(void)u;
	player_set_volume(gtk_range_get_value(r));
}

/* Up Next: what plays after this, in a popover below the button. */
static void on_upnext(GtkButton *b, gpointer u)
{
	(void)u;
	GtkWidget *pop = gtk_popover_new(GTK_WIDGET(b));
	gtk_style_context_add_class(gtk_widget_get_style_context(pop), "upnext");
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *h = gtk_label_new("Up Next");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(h), "upnext-title");
	gtk_box_pack_start(GTK_BOX(v), h, FALSE, FALSE, 0);
	g_autoptr(GPtrArray) next = player_up_next(20);
	if (!next->len) {
		GtkWidget *l = gtk_label_new(player_station ? "The radio plays on." : "Nothing is to play after this.");
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_style_context_add_class(gtk_widget_get_style_context(l), "g4-subtitle");
		gtk_box_pack_start(GTK_BOX(v), l, FALSE, FALSE, 4);
	}
	for (guint i = 0; i < next->len; i++) {
		Track *t = next->pdata[i];
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
		gtk_style_context_add_class(gtk_widget_get_style_context(row), "upnext-row");
		GtkWidget *name = gtk_label_new(t->title), *who = gtk_label_new(t->artist ? t->artist : "");
		gtk_label_set_xalign(GTK_LABEL(name), 0);
		gtk_label_set_xalign(GTK_LABEL(who), 0);
		gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
		gtk_label_set_ellipsize(GTK_LABEL(who), PANGO_ELLIPSIZE_END);
		gtk_label_set_max_width_chars(GTK_LABEL(name), 34);
		gtk_label_set_max_width_chars(GTK_LABEL(who), 34);
		gtk_style_context_add_class(gtk_widget_get_style_context(who), "g4-subtitle");
		gtk_box_pack_start(GTK_BOX(row), name, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(row), who, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(v), row, FALSE, FALSE, 0);
	}
	gtk_widget_set_size_request(v, 260, -1);
	gtk_container_add(GTK_CONTAINER(pop), v);
	gtk_widget_show_all(v);
	g_signal_connect(pop, "closed", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_popover_popup(GTK_POPOVER(pop));
}

/* ---- News from the player ---- */

void ui_now_playing_changed(void)
{
	panel_update();
	ui_state_changed();
	ui_refresh_rows();
	if (radio) {
		gtk_widget_queue_draw(radio);
		if (page == P_RADIO)
			radio_show_playing(radio);
	}
}

void ui_state_changed(void)
{
	if (!play_btn)
		return;
	const char *g = "play";
	if (player_station && player_playing)
		g = "stop";
	else if (player_playing && !player_paused)
		g = "pause";
	glyph_button_set_glyph(play_btn, g);
	gtk_widget_set_tooltip_text(play_btn, !strcmp(g, "play") ? "Play" : !strcmp(g, "stop") ? "Stop" : "Pause");
	panel_update();
}

void ui_refresh_rows(void)
{
	if (songs)
		gtk_widget_queue_draw(songs);
	if (album_page)
		gtk_widget_queue_draw(album_page_list(album_page));
	if (covers)
		gtk_widget_queue_draw(covers_song_list(covers));
	if (cdview)
		gtk_widget_queue_draw(cdview);
	pages_refresh_rows();
}

void ui_library_changed(void)
{
	if (!stack)
		return;
	g_auto(GStrv) folders = lib_folders();
	g_autofree char *m = g_strdup_printf("Music finds the songs in your Music folder (%s) by itself.\n"
					     "Other folders can be added in Preferences.", folders[0]);
	gtk_label_set_text(GTK_LABEL(empty_sub), m);
	/* (an album's page: the album again, as made now) */
	Album *a = open_album ? album_by_key(open_album) : NULL;
	if (a)
		album_page_set(album_page, a, page_title());
	refresh();
	if (open_files) {
		/* Files given to open: those in the library play from it. */
		GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)track_unref);
		for (guint i = 0; i < open_files->len; i++) {
			Track *t = lib_find(open_files->pdata[i]);
			t = t ? track_ref(t) : track_new_from_file(open_files->pdata[i]);
			if (t)
				g_ptr_array_add(list, t);
		}
		g_clear_pointer(&open_files, g_ptr_array_unref);
		player_play_list(list, 0);
		g_ptr_array_unref(list);
	} else if (g_getenv("G4_MUSIC_TEST_INFO") && lib_albums->len) {
		/* Testing: Get Album Info for the album of this title. */
		g_autofree char *want = g_strdelimit(g_strdup(g_getenv("G4_MUSIC_TEST_INFO")), "_", ' ');
		for (guint i = 0; i < lib_albums->len; i++)
			if (!strcmp(((Album *)lib_albums->pdata[i])->title, want)) {
				g_unsetenv("G4_MUSIC_TEST_INFO");
				online_get_album_info(lib_albums->pdata[i]);
				break;
			}
	} else if (start_play && lib_tracks->len) {
		start_play = FALSE;
		on_play();
	}
	if (g_getenv("G4_MUSIC_OPEN") && lib_albums->len) {
		/* Testing: open the page of the album of this title (or the first) */
		const char *want = g_getenv("G4_MUSIC_OPEN");
		Album *pick = lib_albums->pdata[0];
		for (guint i = 0; i < lib_albums->len; i++)
			if (!strcmp(((Album *)lib_albums->pdata[i])->title, want))
				pick = lib_albums->pdata[i];
		g_unsetenv("G4_MUSIC_OPEN");
		ui_open_album(pick);
	}
	if (g_getenv("G4_MUSIC_MEASURE") && lib_albums->len && page == P_ALBUMS) {
		g_unsetenv("G4_MUSIC_MEASURE");
		grid_measure(grid);
	}
}

void ui_set_cover_for_album(Album *a)
{
	art_forget(a);
	if (grid)
		grid_cover_changed(grid, a);
	if (recent_grid)
		grid_cover_changed(recent_grid, a);
	if (covers)
		covers_cover_changed(covers, a);
	if (album_page)
		gtk_widget_queue_draw(album_page);
	pages_cover_changed(a);
	if (player_track && player_track->alb == a)
		panel_update();
}

static void on_dialog_response(GtkDialog *d, int r, gpointer u)
{
	(void)r; (void)u;
	gtk_widget_destroy(GTK_WIDGET(d));
}

void ui_show_error(const char *primary, const char *secondary)
{
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(app_window), GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_INFO,
					      GTK_BUTTONS_OK, "%s", primary);
	if (secondary)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", secondary);
	g_signal_connect(d, "response", G_CALLBACK(on_dialog_response), NULL);
	gtk_widget_show(d);
}

void ui_cd_changed(void)
{
	fill_sidebar();
	GAction *a = g_action_map_lookup_action(G_ACTION_MAP(app), "eject");
	if (a)
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), cd_now != NULL);
	if (page == P_CD || (!cd_now && page == P_ALBUMS))
		refresh();
}

/* ---- Preferences ---- */

static GtkWidget *pref_list;

static void fill_pref_list(void)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(pref_list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_auto(GStrv) f = lib_folders();
	for (int i = 0; f[i]; i++) {
		GtkWidget *l = gtk_label_new(f[i]);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_MIDDLE);
		gtk_widget_set_margin_start(l, 8);
		gtk_widget_set_margin_top(l, 4);
		gtk_widget_set_margin_bottom(l, 4);
		GtkWidget *r = gtk_list_box_row_new();
		gtk_container_add(GTK_CONTAINER(r), l);
		g_object_set_data_full(G_OBJECT(r), "folder", g_strdup(f[i]), g_free);
		gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(r), i > 0);
		gtk_container_add(GTK_CONTAINER(pref_list), r);
	}
	gtk_widget_show_all(pref_list);
}

static void set_extra_folders(GPtrArray *extra)
{
	g_ptr_array_add(extra, NULL);
	g_key_file_set_string_list(settings, "Library", "folders", (const char *const *)extra->pdata, extra->len - 1);
	save_settings();
	lib_scan();
}

static void on_add_folder(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	GtkWidget *d = gtk_file_chooser_dialog_new("Add a Folder to the Library", GTK_WINDOW(app_window),
						   GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "Cancel", GTK_RESPONSE_CANCEL,
						   "Add", GTK_RESPONSE_ACCEPT, NULL);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *dir = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
		g_auto(GStrv) now = g_key_file_get_string_list(settings, "Library", "folders", NULL, NULL);
		GPtrArray *extra = g_ptr_array_new_with_free_func(g_free);
		for (char **f = now; f && *f; f++)
			if (g_strcmp0(*f, dir))
				g_ptr_array_add(extra, g_strdup(*f));
		if (dir)
			g_ptr_array_add(extra, g_strdup(dir));
		set_extra_folders(extra);
		g_ptr_array_unref(extra);
		if (pref_list)
			fill_pref_list();
	}
	gtk_widget_destroy(d);
}

static void on_remove_folder(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	GtkListBoxRow *r = gtk_list_box_get_selected_row(GTK_LIST_BOX(pref_list));
	const char *gone = r ? g_object_get_data(G_OBJECT(r), "folder") : NULL;
	if (!gone)
		return;
	g_auto(GStrv) now = g_key_file_get_string_list(settings, "Library", "folders", NULL, NULL);
	GPtrArray *extra = g_ptr_array_new_with_free_func(g_free);
	for (char **f = now; f && *f; f++)
		if (strcmp(*f, gone))
			g_ptr_array_add(extra, g_strdup(*f));
	set_extra_folders(extra);
	g_ptr_array_unref(extra);
	fill_pref_list();
}

static void on_online_toggled(GtkToggleButton *b, gpointer u)
{
	(void)u;
	g_key_file_set_boolean(settings, "Internet", "lookup", gtk_toggle_button_get_active(b));
	save_settings();
}

static void on_format(GtkComboBox *c, gpointer u)
{
	(void)u;
	g_key_file_set_string(settings, "Import", "format", gtk_combo_box_get_active_id(c));
	save_settings();
}

static void preferences(void)
{
	GtkWidget *d = gtk_dialog_new_with_buttons("Music Preferences", GTK_WINDOW(app_window),
						   GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "Close", GTK_RESPONSE_CLOSE, NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(d), "g4-music");
	gtk_style_context_add_class(gtk_widget_get_style_context(d), "g4-sheet");
	GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_box_set_spacing(GTK_BOX(box), 8);
	GtkWidget *h = gtk_label_new("Folders with music");
	gtk_style_context_add_class(gtk_widget_get_style_context(h), "pref-heading");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_box_pack_start(GTK_BOX(box), h, FALSE, FALSE, 0);
	pref_list = gtk_list_box_new();
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(sw), GTK_SHADOW_IN);
	gtk_widget_set_size_request(sw, 420, 110);
	gtk_container_add(GTK_CONTAINER(sw), pref_list);
	gtk_box_pack_start(GTK_BOX(box), sw, TRUE, TRUE, 0);
	fill_pref_list();
	GtkWidget *bb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *add = gtk_button_new_with_label("Add a Folder…"), *rm = gtk_button_new_with_label("Remove");
	g_signal_connect(add, "clicked", G_CALLBACK(on_add_folder), NULL);
	g_signal_connect(rm, "clicked", G_CALLBACK(on_remove_folder), NULL);
	gtk_box_pack_start(GTK_BOX(bb), add, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bb), rm, FALSE, FALSE, 0);
	gtk_widget_set_sensitive(bb, library_override == NULL);
	gtk_box_pack_start(GTK_BOX(box), bb, FALSE, FALSE, 0);

	GtkWidget *on = gtk_check_button_new_with_label("Look up album details and artwork on the internet");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(on), online_enabled());
	g_signal_connect(on, "toggled", G_CALLBACK(on_online_toggled), NULL);
	gtk_widget_set_margin_top(on, 10);
	gtk_box_pack_start(GTK_BOX(box), on, FALSE, FALSE, 0);
	GtkWidget *note = gtk_label_new("From MusicBrainz and the Cover Art Archive. Your songs' files are changed only "
					"when you choose Get Album Info or Get Album Artwork.");
	gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(note), 60);
	gtk_label_set_xalign(GTK_LABEL(note), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
	gtk_box_pack_start(GTK_BOX(box), note, FALSE, FALSE, 0);

	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_top(row, 10);
	GtkWidget *fl = gtk_label_new("Import CDs as:");
	GtkWidget *fmt = gtk_combo_box_text_new();
	gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(fmt), "opus", "Opus (128 kbit/s)");
	gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(fmt), "vorbis", "Ogg Vorbis (about 160 kbit/s)");
	gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(fmt), "mp3", "MP3 (192 kbit/s)");
	gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(fmt), "flac", "FLAC (lossless)");
	g_autofree char *cur = g_key_file_get_string(settings, "Import", "format", NULL);
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(fmt), cur ? cur : "opus");
	g_signal_connect(fmt, "changed", G_CALLBACK(on_format), NULL);
	gtk_box_pack_start(GTK_BOX(row), fl, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), fmt, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
	gtk_widget_show_all(d);
	gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	pref_list = NULL;
}

/* ---- Menus in the window: a song's, an album's, a playlist's ---- */

static void open_folder(const char *dir)
{
	g_autofree char *uri = g_filename_to_uri(dir, NULL, NULL);
	if (uri)
		g_app_info_launch_default_for_uri(uri, NULL, NULL);
}

static void act_show_in_folder(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	Track *t = ui_selected_track();
	Album *a = ui_selected_album();
	if (!t && a && a->tracks->len)
		t = a->tracks->pdata[0];
	if (!t && player_track)
		t = player_track;
	if (t && t->path[0] == '/') {
		g_autofree char *dir = g_path_get_dirname(t->path);
		open_folder(dir);
	}
}

static void act_add_to(GtkMenuItem *i, gpointer data)
{
	(void)i;
	Playlist *p = data;
	g_autoptr(GPtrArray) sel = ui_selected_tracks();
	if (!sel->len) {
		Album *a = ui_selected_album();
		for (guint k = 0; a && k < a->tracks->len; k++)
			g_ptr_array_add(sel, a->tracks->pdata[k]);
	}
	if (!p) {
		new_playlist(sel);
		return;
	}
	for (guint k = 0; k < sel->len; k++)
		playlist_add(p, sel->pdata[k]);
	lib_save_playlists();
	g_autofree char *m = g_strdup_printf("Added %u song%s to “%s”", sel->len, sel->len == 1 ? "" : "s", p->name);
	ui_status(m);
	if (page == P_PLAYLIST && page_pl == p)
		refresh();
}

static void act_remove_from(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	if (page != P_PLAYLIST || !page_pl || open_album)
		return;
	g_autoptr(GPtrArray) sel = ui_selected_tracks();
	for (guint k = 0; k < sel->len; k++) {
		Track *t = sel->pdata[k];
		for (guint j = 0; j < page_pl->paths->len; j++)
			if (!strcmp(page_pl->paths->pdata[j], t->path)) {
				g_ptr_array_remove_index(page_pl->paths, j);
				break;
			}
	}
	lib_save_playlists();
	refresh();
}

static void act_play(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	GtkWidget *list = front_list();
	g_autoptr(GPtrArray) sel = selected_in(list);
	if (list && sel->len)
		play_list_from(list);
	else
		ui_play_album(ui_selected_album(), 0);
}

static void act_info(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	Album *a = ui_selected_album();
	if (a)
		online_get_album_info(a);
}

static void act_artwork(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	Album *a = ui_selected_album();
	if (a)
		online_get_artwork(a);
}

static GtkWidget *item(GtkWidget *menu, const char *label, GCallback cb, gpointer data)
{
	GtkWidget *i = gtk_menu_item_new_with_label(label);
	if (cb)
		g_signal_connect(i, "activate", cb, data);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	return i;
}

static gboolean forget_menu_list(gpointer u)
{
	(void)u;
	menu_list = NULL;
	return G_SOURCE_REMOVE;
}

static void on_menu_done(GtkMenuShell *m, gpointer u)
{
	(void)m; (void)u;
	/* (after the item chosen has done its work) */
	g_idle_add(forget_menu_list, NULL);
}

static void add_to_playlist_items(GtkWidget *m)
{
	GtkWidget *to = item(m, "Add to Playlist", NULL, NULL);
	GtkWidget *sub = gtk_menu_new();
	for (guint i = 0; i < lib_playlists->len; i++)
		item(sub, ((Playlist *)lib_playlists->pdata[i])->name, G_CALLBACK(act_add_to), lib_playlists->pdata[i]);
	if (lib_playlists->len)
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), gtk_separator_menu_item_new());
	item(sub, "New Playlist…", G_CALLBACK(act_add_to), NULL);
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(to), sub);
}

static void album_items(GtkWidget *m)
{
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	GtkWidget *info = item(m, "Get Album Info", G_CALLBACK(act_info), NULL);
	GtkWidget *art = item(m, "Get Album Artwork", G_CALLBACK(act_artwork), NULL);
	gtk_widget_set_sensitive(info, online_enabled());
	gtk_widget_set_sensitive(art, online_enabled());
	item(m, "Show in Folder", G_CALLBACK(act_show_in_folder), NULL);
}

static GtkWidget *context_menu(void)
{
	GtkWidget *m = gtk_menu_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(m), "g4-music");
	g_signal_connect(m, "deactivate", G_CALLBACK(on_menu_done), NULL);
	return m;
}

void ui_song_menu(GtkWidget *list, GdkEvent *e)
{
	GtkTreePath *p = NULL;
	GdkEventButton *b = (GdkEventButton *)e;
	if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(list), b->x, b->y, &p, NULL, NULL, NULL)) {
		GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(list));
		if (!gtk_tree_selection_path_is_selected(s, p)) {
			gtk_tree_selection_unselect_all(s);
			gtk_tree_selection_select_path(s, p);
		}
		gtk_tree_path_free(p);
	}
	menu_list = list;
	GtkWidget *m = context_menu();
	item(m, "Play", G_CALLBACK(act_play), NULL);
	add_to_playlist_items(m);
	if (page == P_PLAYLIST && list == songs)
		item(m, "Remove from Playlist", G_CALLBACK(act_remove_from), NULL);
	album_items(m);
	gtk_widget_show_all(m);
	gtk_menu_popup_at_pointer(GTK_MENU(m), e);
}

static char *menu_album;           /* the album an album's menu is for */

static Album *menu_album_now(void)
{
	return album_by_key(menu_album);
}

static void act_album_play(GtkMenuItem *i, gpointer u) { (void)i; (void)u; ui_play_album(menu_album_now(), 0); }
static void act_album_shuffle(GtkMenuItem *i, gpointer u) { (void)i; (void)u; ui_shuffle_album(menu_album_now()); }
static void act_album_open(GtkMenuItem *i, gpointer u) { (void)i; (void)u; ui_open_album(menu_album_now()); }
static void act_album_add(GtkMenuItem *i, gpointer data)
{
	(void)i;
	Album *a = menu_album_now();
	if (!a)
		return;
	if (!data) {
		new_playlist(a->tracks);
		return;
	}
	Playlist *p = data;
	for (guint k = 0; k < a->tracks->len; k++)
		playlist_add(p, a->tracks->pdata[k]);
	lib_save_playlists();
	g_autofree char *m = g_strdup_printf("Added “%s” to “%s”", a->title, p->name);
	ui_status(m);
}
static void act_album_info(GtkMenuItem *i, gpointer u) { (void)i; (void)u; Album *a = menu_album_now(); if (a) online_get_album_info(a); }
static void act_album_artwork(GtkMenuItem *i, gpointer u) { (void)i; (void)u; Album *a = menu_album_now(); if (a) online_get_artwork(a); }
static void act_album_folder(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	Album *a = menu_album_now();
	if (a && a->tracks->len && ((Track *)a->tracks->pdata[0])->path[0] == '/') {
		g_autofree char *dir = g_path_get_dirname(((Track *)a->tracks->pdata[0])->path);
		open_folder(dir);
	}
}

void ui_album_menu(Album *a, GdkEvent *e)
{
	g_free(menu_album);
	menu_album = g_strdup(a->key);
	GtkWidget *m = context_menu();
	item(m, "Play", G_CALLBACK(act_album_play), NULL);
	item(m, "Shuffle", G_CALLBACK(act_album_shuffle), NULL);
	item(m, "Open", G_CALLBACK(act_album_open), NULL);
	GtkWidget *to = item(m, "Add to Playlist", NULL, NULL);
	GtkWidget *sub = gtk_menu_new();
	for (guint i = 0; i < lib_playlists->len; i++)
		item(sub, ((Playlist *)lib_playlists->pdata[i])->name, G_CALLBACK(act_album_add), lib_playlists->pdata[i]);
	if (lib_playlists->len)
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), gtk_separator_menu_item_new());
	item(sub, "New Playlist…", G_CALLBACK(act_album_add), NULL);
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(to), sub);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	GtkWidget *info = item(m, "Get Album Info", G_CALLBACK(act_album_info), NULL);
	GtkWidget *art = item(m, "Get Album Artwork", G_CALLBACK(act_album_artwork), NULL);
	gtk_widget_set_sensitive(info, online_enabled());
	gtk_widget_set_sensitive(art, online_enabled());
	item(m, "Show in Folder", G_CALLBACK(act_album_folder), NULL);
	gtk_widget_show_all(m);
	gtk_menu_popup_at_pointer(GTK_MENU(m), e);
}

static gboolean on_list_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 3)
		return FALSE;
	ui_song_menu(w, (GdkEvent *)e);
	return TRUE;
}

static void act_rename(GtkMenuItem *i, gpointer data)
{
	(void)i;
	Playlist *p = data;
	g_autofree char *name = ask_name("Rename Playlist", p->name);
	if (!name)
		return;
	g_free(p->name);
	p->name = g_steal_pointer(&name);
	lib_save_playlists();
	fill_sidebar();
	if (page == P_PLAYLIST && page_pl == p)
		refresh();
}

static void act_delete(GtkMenuItem *i, gpointer data)
{
	(void)i;
	Playlist *p = data;
	g_ptr_array_remove(lib_playlists, p);
	g_free(p->name);
	g_ptr_array_unref(p->paths);
	g_free(p);
	lib_save_playlists();
	if (page_pl == p) {
		page = P_ALBUMS;
		page_pl = NULL;
	}
	fill_sidebar();
	refresh();
}

static gboolean on_side_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 3)
		return FALSE;
	GtkListBoxRow *r = gtk_list_box_get_row_at_y(GTK_LIST_BOX(w), e->y);
	Playlist *p = r ? g_object_get_data(G_OBJECT(r), "playlist") : NULL;
	if (!p)
		return FALSE;
	GtkWidget *m = gtk_menu_new();
	item(m, "Rename…", G_CALLBACK(act_rename), p);
	item(m, "Delete Playlist", G_CALLBACK(act_delete), p);
	gtk_widget_show_all(m);
	gtk_menu_popup_at_pointer(GTK_MENU(m), (GdkEvent *)e);
	return TRUE;
}

static void act_reveal(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	if (!player_track)
		return;
	if (g_str_has_prefix(player_track->path, "cdda:")) {
		go(P_CD, NULL);
		return;
	}
	gtk_entry_set_text(GTK_ENTRY(search), "");
	if (page == P_SONGS) {
		songs_view_select_track(songs, player_track);
		return;
	}
	if (page == P_COVERS && player_track->alb) {
		covers_show_album(covers, player_track->alb);
		return;
	}
	if (!library_page(page))
		go(P_ALBUMS, NULL);
	if (player_track->alb) {
		ui_open_album(player_track->alb);
		album_page_select(album_page, player_track);
	}
}

/* ---- The menu bar's menus (g4menu.h): each item an action of Music's ---- */

#define ACTION(name, ...) \
	static void a_##name(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; __VA_ARGS__; }
ACTION(prefs, preferences())
ACTION(quit, save_settings(); gtk_widget_destroy(app_window))
ACTION(new_playlist, new_playlist(NULL))
ACTION(import_cd, if (!cd_importing()) cd_import())
ACTION(rescan, lib_scan())
ACTION(remove, act_remove_from(NULL, NULL))
ACTION(find, gtk_widget_grab_focus(search))
ACTION(play, on_play())
ACTION(next, player_next())
ACTION(previous, player_previous())
ACTION(reveal, act_reveal(NULL, NULL))
ACTION(louder, gtk_range_set_value(GTK_RANGE(volume), gtk_range_get_value(GTK_RANGE(volume)) + 0.08))
ACTION(quieter, gtk_range_set_value(GTK_RANGE(volume), gtk_range_get_value(GTK_RANGE(volume)) - 0.08))
ACTION(info, act_info(NULL, NULL))
ACTION(artwork, act_artwork(NULL, NULL))
ACTION(shuffle, ui_shuffle_toggle())
ACTION(back, ui_back())
ACTION(eject, cd_eject())
ACTION(up_next, if (upnext_btn) on_upnext(GTK_BUTTON(upnext_btn), NULL))

static void a_repeat(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	int r = g_variant_get_int32(v);
	if (r >= REPEAT_OFF && r <= REPEAT_ONE) {
		player_set_repeat((Repeat)r);
		show_shuffle_repeat();
	}
}

/* View > Recently Added, Artists, Albums, Songs, Covers, Radio */
static void a_view(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	go_named(g_variant_get_string(v, NULL));
}

static const GActionEntry actions[] = {
	{"preferences", a_prefs, NULL, NULL, NULL, {0}}, {"quit", a_quit, NULL, NULL, NULL, {0}},
	{"close", a_quit, NULL, NULL, NULL, {0}}, {"new-playlist", a_new_playlist, NULL, NULL, NULL, {0}},
	{"import-cd", a_import_cd, NULL, NULL, NULL, {0}}, {"look-for-music", a_rescan, NULL, NULL, NULL, {0}},
	{"remove", a_remove, NULL, NULL, NULL, {0}}, {"find", a_find, NULL, NULL, NULL, {0}},
	{"view", NULL, "s", "'albums'", a_view, {0}}, {"back", a_back, NULL, NULL, NULL, {0}},
	{"play", a_play, NULL, NULL, NULL, {0}}, {"next", a_next, NULL, NULL, NULL, {0}},
	{"previous", a_previous, NULL, NULL, NULL, {0}}, {"reveal", a_reveal, NULL, NULL, NULL, {0}},
	{"louder", a_louder, NULL, NULL, NULL, {0}}, {"quieter", a_quieter, NULL, NULL, NULL, {0}},
	{"shuffle", NULL, NULL, "false", a_shuffle, {0}}, {"repeat", NULL, "i", "0", a_repeat, {0}},
	{"album-info", a_info, NULL, NULL, NULL, {0}}, {"album-artwork", a_artwork, NULL, NULL, NULL, {0}},
	{"eject", a_eject, NULL, NULL, NULL, {0}}, {"up-next", a_up_next, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Music", NULL, NULL},
	{"Preferences…", "app.preferences", "<Primary>comma"}, {"-", NULL, NULL},
	{"Hide Music", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Music", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Playlist…", "app.new-playlist", "<Primary>n"}, {"-", NULL, NULL},
	{"Import CD", "app.import-cd", NULL}, {"Look for New Music", "app.look-for-music", NULL}, {"-", NULL, NULL},
	{"Close", "app.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Remove from Playlist", "app.remove", "BackSpace"}, {"Select All", "app.select-all", "<Primary>a"},
	{"-", NULL, NULL}, {"Find", "app.find", "<Primary>f"},
	{"Song", NULL, NULL},
	{"Get Album Info", "app.album-info", NULL}, {"Get Album Artwork", "app.album-artwork", NULL},
	{"View", NULL, NULL},
	{"Recently Added", "app.view::recent", "<Primary>1"}, {"Artists", "app.view::artists", "<Primary>2"},
	{"Albums", "app.view::albums", "<Primary>3"}, {"Songs", "app.view::songs", "<Primary>4"}, {"-", NULL, NULL},
	{"Covers", "app.view::covers", "<Primary>5"}, {"Radio", "app.view::radio", NULL}, {"-", NULL, NULL},
	{"Back", "app.back", "<Primary>bracketleft"},
	{"Controls", NULL, NULL},
	{"Play", "app.play", "space"}, {"Next", "app.next", "<Primary>Right"}, {"Previous", "app.previous", "<Primary>Left"},
	{"Show Current Song", "app.reveal", "<Primary>l"}, {"Up Next", "app.up-next", NULL}, {"-", NULL, NULL},
	{"Increase Volume", "app.louder", "<Primary>Up"}, {"Decrease Volume", "app.quieter", "<Primary>Down"},
	{"-", NULL, NULL}, {"Shuffle", "app.shuffle", "<Primary>s"},
	{"{Repeat", NULL, NULL},
	{"Off", "app.repeat(0)", NULL}, {"All", "app.repeat(1)", NULL}, {"One", "app.repeat(2)", NULL},
	{"}", NULL, NULL}, {"-", NULL, NULL},
	{"Eject Disc", "app.eject", "<Primary>e"},
};

static void menus_install(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "view")),
				  g_variant_new_string(PAGES[page]));
	g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "shuffle")),
				  g_variant_new_boolean(player_shuffle));
	g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "repeat")),
				  g_variant_new_int32(player_repeat));
	g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "eject")), FALSE);
}

/* ---- Keys ---- */

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)u;
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(w));
	gboolean typing = focus && GTK_IS_EDITABLE(focus);
	guint mods = e->state & gtk_accelerator_get_default_mod_mask();
	gboolean ctrl = mods == GDK_CONTROL_MASK || mods == GDK_SUPER_MASK || mods == GDK_META_MASK;
	if (ctrl) {
		switch (e->keyval) {
		case GDK_KEY_Right: player_next(); return TRUE;
		case GDK_KEY_Left: player_previous(); return TRUE;
		case GDK_KEY_Up: gtk_range_set_value(GTK_RANGE(volume), gtk_range_get_value(GTK_RANGE(volume)) + 0.08); return TRUE;
		case GDK_KEY_Down: gtk_range_set_value(GTK_RANGE(volume), gtk_range_get_value(GTK_RANGE(volume)) - 0.08); return TRUE;
		case GDK_KEY_f: gtk_widget_grab_focus(search); return TRUE;
		case GDK_KEY_1: case GDK_KEY_2: case GDK_KEY_3: case GDK_KEY_4: case GDK_KEY_5:
			go(P_RECENT + (e->keyval - GDK_KEY_1), NULL);
			return TRUE;
		case GDK_KEY_bracketleft: ui_back(); return TRUE;
		case GDK_KEY_comma: preferences(); return TRUE;
		case GDK_KEY_n: new_playlist(NULL); return TRUE;
		case GDK_KEY_l: act_reveal(NULL, NULL); return TRUE;
		case GDK_KEY_e: if (cd_now) cd_eject(); return TRUE;
		case GDK_KEY_q: case GDK_KEY_w: save_settings(); gtk_widget_destroy(app_window); return TRUE;
		case GDK_KEY_r: ui_repeat_next(); return TRUE;
		case GDK_KEY_s: ui_shuffle_toggle(); return TRUE;
		default: break;
		}
		return FALSE;
	}
	if (typing) {
		if (e->keyval == GDK_KEY_Escape) {
			gtk_entry_set_text(GTK_ENTRY(search), "");
			return TRUE;
		}
		return FALSE;
	}
	if (mods == GDK_MOD1_MASK && e->keyval == GDK_KEY_Left) {
		ui_back();
		return TRUE;
	}
	if (mods)
		return FALSE;
	if (e->keyval == GDK_KEY_space) {
		on_play();
		return TRUE;
	}
	if (open_album && (e->keyval == GDK_KEY_Escape || e->keyval == GDK_KEY_BackSpace)) {
		ui_back();
		return TRUE;
	}
	if (page == P_COVERS && !open_album && focus != covers_song_list(covers) && covers_key(covers, e))
		return TRUE;
	if ((e->keyval == GDK_KEY_Delete || e->keyval == GDK_KEY_BackSpace) && page == P_PLAYLIST) {
		act_remove_from(NULL, NULL);
		return TRUE;
	}
	return FALSE;
}

/* ---- The window ---- */

/* Music's own look, on the theme's shared one (base.css, "Modern"): the taller toolbar, the transport's glyphs,
 * the album and artist pages. In the theme's colours (g4_*), so Light and Dark both; the cover stage stays black. */
static const char *CSS =
	".g4-music, .g4-music label, .g4-music entry, .g4-music button, .g4-music treeview, .g4-music menuitem { font-family: Inter; }"
	".g4-music .music-toolbar { min-height: 52px; padding: 0 12px; }"
	".g4-music .music-toolbar button.transport, .g4-music .music-toolbar button.transport:hover,"
	" .g4-music .music-toolbar button.transport:backdrop { padding: 0 3px; min-height: 0; min-width: 0; color: alpha(@g4_text, 0.82);"
	"  background: none; border-color: transparent; box-shadow: none; }"
	".g4-music .music-toolbar button.transport:active { color: @g4_text; background: none; }"
	".g4-music .music-toolbar button.transport:backdrop { color: alpha(@g4_text, 0.55); }"
	".g4-music .music-toolbar scale { padding: 0; margin: 0 2px; }"
	".g4-music .music-toolbar scale trough { min-height: 3px; background-color: alpha(@g4_text, 0.18); border: none; }"
	".g4-music .music-toolbar scale highlight { background-color: alpha(@g4_text, 0.55); border: none; }"
	".g4-music .music-toolbar scale slider { min-width: 13px; min-height: 13px; margin: -6px; border-radius: 7px; }"
	".g4-music .music-sidebar { min-width: 196px; }"
	".g4-music .music-sidebar entry.search { margin: 0 10px 2px 10px; }"
	".g4-music .music-sidebar row { min-height: 26px; }"
	".g4-music .album-page { padding: 10px 30px 30px 30px; }"
	".g4-music .album-page button.back { padding: 2px 4px; margin: 0 0 10px -4px; min-height: 0; border-color: transparent;"
	"  background: none; box-shadow: none; color: @g4_accent; }"
	".g4-music .album-page button.back label { color: @g4_accent; font-size: 13px; }"
	".g4-music .album-head { margin-bottom: 20px; }"
	".g4-music .album-artist { color: @g4_accent; font-size: 20px; }"
	".g4-music .album-info { color: @g4_text_secondary; font-size: 11px; font-weight: 600; }"
	".g4-music button.pill, .g4-music button.pill:backdrop { padding: 3px 16px; min-height: 20px; border-radius: 6px; border: none; box-shadow: none;"
	"  background-color: alpha(@g4_text, 0.07); color: @g4_accent; }"
	".g4-music button.pill:hover { background-color: alpha(@g4_text, 0.11); }"
	".g4-music button.pill:active { background-color: alpha(@g4_text, 0.16); }"
	".g4-music button.pill label { color: @g4_accent; font-weight: 600; }"
	".g4-music .album-foot { color: @g4_text_secondary; font-size: 11px; margin-top: 12px; }"
	".g4-music treeview.album-songs { background-color: @g4_content; }"
	".g4-music .artist-page { padding: 20px 30px 30px 30px; }"
	".g4-music .artist-album { margin-top: 26px; }"
	".g4-music .artist-album-title { font-size: 17px; font-weight: 700; }"
	".g4-music list.artists row { padding: 6px 12px; }"
	".g4-music .list-head { padding: 18px 24px 12px 24px; }"
	".g4-music .upnext-title { font-weight: 700; font-size: 13px; margin-bottom: 4px; }"
	".g4-music .upnext-row { padding: 3px 0; }"
	".g4-music .covers-stage { background: #000000; }"
	".g4-music .covers-title { color: #ffffff; font-weight: 600; font-size: 14px; margin-top: 2px; }"
	".g4-music .covers-artist { color: #a6a6ad; font-size: 12px; }"
	".g4-music .covers-stage scale trough { min-height: 7px; background: #26262a; border: 1px solid #505056; border-radius: 4px; }"
	".g4-music .covers-stage scale highlight { background: none; }"
	".g4-music .covers-stage scale slider { min-width: 46px; min-height: 9px; margin: -2px 0; border-radius: 5px;"
	"  background-image: linear-gradient(to bottom, #a9a9b0, #6c6c73); border: 1px solid #2a2a2e; box-shadow: none; }"
	".g4-music paned > separator { background: @g4_separator; min-height: 1px; }"
	".g4-music .empty .big { font-size: 22px; font-weight: 600; }"
	".g4-music .empty .sub { color: @g4_text_secondary; }"
	".g4-music .pref-heading { font-weight: 700; }"
	".g4-music scrolledwindow, .g4-music viewport { border: none; }";

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)e; (void)u;
	if (open_album) {
		g_clear_pointer(&open_album, g_free);
	}
	refresh();
}

static void open_music_folder(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	g_auto(GStrv) f = lib_folders();
	g_mkdir_with_parents(f[0], 0755);
	open_folder(f[0]);
}

static void listen_radio(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	go(P_RADIO, NULL);
}

static GtkWidget *make_empty(void)
{
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "empty");
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "g4-content");
	GtkWidget *in = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_set_valign(in, GTK_ALIGN_CENTER);
	gtk_widget_set_halign(in, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(v), in, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(in), icon_image("note", 96, 0xb6bcc6), FALSE, FALSE, 0);
	empty_title = gtk_label_new("Put your music in the Music folder");
	gtk_style_context_add_class(gtk_widget_get_style_context(empty_title), "big");
	gtk_box_pack_start(GTK_BOX(in), empty_title, FALSE, FALSE, 0);
	empty_sub = gtk_label_new("");
	gtk_label_set_justify(GTK_LABEL(empty_sub), GTK_JUSTIFY_CENTER);
	gtk_style_context_add_class(gtk_widget_get_style_context(empty_sub), "sub");
	gtk_box_pack_start(GTK_BOX(in), empty_sub, FALSE, FALSE, 0);
	GtkWidget *bb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_halign(bb, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(bb, 8);
	GtkWidget *open = gtk_button_new_with_label("Open the Music Folder");
	GtkWidget *add = gtk_button_new_with_label("Add a Folder…");
	GtkWidget *rad = gtk_button_new_with_label("Listen to the Radio");
	g_signal_connect(open, "clicked", G_CALLBACK(open_music_folder), NULL);
	g_signal_connect(add, "clicked", G_CALLBACK(on_add_folder), NULL);
	g_signal_connect(rad, "clicked", G_CALLBACK(listen_radio), NULL);
	gtk_widget_set_sensitive(add, library_override == NULL);
	gtk_box_pack_start(GTK_BOX(bb), open, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bb), add, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bb), rad, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(in), bb, FALSE, FALSE, 0);
	return v;
}

static GtkWidget *scrolled(GtkWidget *child)
{
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(sw), child);
	return sw;
}

static gboolean tick(gpointer u)
{
	(void)u;
	panel_tick();
	return G_SOURCE_CONTINUE;
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	save_settings();
	return FALSE;
}

static gboolean start_station_later(gpointer u)
{
	(void)u;
	const Station *s = radio_find(start_station);
	if (s) {
		go(P_RADIO, NULL);
		player_play_station(s);
	} else {
		g_printerr("music: no station called %s\n", start_station);
	}
	return G_SOURCE_REMOVE;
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

static void build_window(void)
{
	/* The menu bar names the app from its window's class: Music. */
	gdk_set_program_class(APP_NAME);
	menus_install();
	app_window = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(app_window), APP_NAME);
	gtk_window_set_role(GTK_WINDOW(app_window), "g4-music");
	gtk_window_set_icon_name(GTK_WINDOW(app_window), "audio-x-generic");
	int w = g_key_file_get_integer(settings, "Window", "width", NULL), h = g_key_file_get_integer(settings, "Window", "height", NULL);
	gtk_window_set_default_size(GTK_WINDOW(app_window), w >= 640 ? w : 940, h >= 420 ? h : 620);
	gtk_window_set_position(GTK_WINDOW(app_window), GTK_WIN_POS_CENTER);
	gtk_style_context_add_class(gtk_widget_get_style_context(app_window), "g4-music");
	g_signal_connect(app_window, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(app_window, "delete-event", G_CALLBACK(on_delete), NULL);

	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);

	/* No title bar (g4frame.h): the sidebar runs the full height, the lights over its top; the toolbar shares that
	 * top row, over the pages. */
	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_container_add(GTK_CONTAINER(app_window), outer);
	GtkWidget *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

	/* The toolbar: previous, play, next; the now-playing panel in the middle; the volume and Up Next. */
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(top), "g4-toolbar");
	gtk_style_context_add_class(gtk_widget_get_style_context(top), "music-toolbar");
	GtkWidget *transport = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *prev = glyph_button_new("prev", 16, on_prev), *next = glyph_button_new("next", 16, on_next);
	play_btn = glyph_button_new("play", 20, on_play);
	gtk_widget_set_tooltip_text(prev, "Previous");
	gtk_widget_set_tooltip_text(next, "Next");
	gtk_widget_set_tooltip_text(play_btn, "Play");
	gtk_box_pack_start(GTK_BOX(transport), prev, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(transport), play_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(transport), next, FALSE, FALSE, 0);
	gtk_widget_set_margin_start(transport, 6);
	gtk_box_pack_start(GTK_BOX(top), transport, FALSE, FALSE, 0);
	gtk_box_set_center_widget(GTK_BOX(top), panel_new());
	upnext_btn = gtk_button_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(upnext_btn), "flat");
	gtk_container_add(GTK_CONTAINER(upnext_btn), icon_image("list", 16, 0x4a4a4f));
	gtk_widget_set_tooltip_text(upnext_btn, "Up Next");
	gtk_widget_set_valign(upnext_btn, GTK_ALIGN_CENTER);
	gtk_widget_set_can_focus(upnext_btn, FALSE);
	g_signal_connect(upnext_btn, "clicked", G_CALLBACK(on_upnext), NULL);
	gtk_box_pack_end(GTK_BOX(top), upnext_btn, FALSE, FALSE, 0);
	GtkWidget *vol = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	gtk_widget_set_valign(vol, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_end(vol, 10);
	gtk_box_pack_start(GTK_BOX(vol), icon_image("speaker", 14, 0x4a4a4f), FALSE, FALSE, 0);
	volume = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 0.02);
	gtk_scale_set_draw_value(GTK_SCALE(volume), FALSE);
	gtk_widget_set_size_request(volume, 84, -1);
	gtk_widget_set_can_focus(volume, FALSE);
	gtk_widget_set_tooltip_text(volume, "Volume");
	gtk_range_set_value(GTK_RANGE(volume), player_get_volume());
	g_signal_connect(volume, "value-changed", G_CALLBACK(on_volume), NULL);
	gtk_box_pack_start(GTK_BOX(vol), volume, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(top), vol, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(column), top, FALSE, FALSE, 0);

	/* The sidebar: room for the lights, Search, then the library, the radio, a CD, the playlists. */
	side_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(side_box), "g4-sidebar");
	gtk_style_context_add_class(gtk_widget_get_style_context(side_box), "music-sidebar");
	gtk_box_pack_start(GTK_BOX(side_box), g4_frame_lights_space(TOP_ROW), FALSE, FALSE, 0);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(search), 12);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_start(GTK_BOX(side_box), search, FALSE, FALSE, 0);
	sidebar = gtk_list_box_new();
	gtk_list_box_set_header_func(GTK_LIST_BOX(sidebar), side_header, NULL, NULL);
	g_signal_connect(sidebar, "row-selected", G_CALLBACK(on_side), NULL);
	g_signal_connect(sidebar, "button-press-event", G_CALLBACK(on_side_press), NULL);
	GtkWidget *side_sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side_sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(side_sw), sidebar);
	gtk_box_pack_start(GTK_BOX(side_box), side_sw, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(outer), side_box, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), column, TRUE, TRUE, 0);

	/* The pages */
	stack = gtk_stack_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(stack), "g4-content");
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
	grid = grid_new();
	gtk_stack_add_named(GTK_STACK(stack), grid, "albums");
	recent_grid = grid_new();
	gtk_stack_add_named(GTK_STACK(stack), recent_grid, "recent");
	artists = artists_page_new();
	gtk_stack_add_named(GTK_STACK(stack), artists, "artists");
	GtkWidget *list_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	list_head = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_style_context_add_class(gtk_widget_get_style_context(list_head), "list-head");
	list_title = gtk_label_new("");
	list_sub = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(list_title), 0);
	gtk_label_set_xalign(GTK_LABEL(list_sub), 0);
	gtk_label_set_ellipsize(GTK_LABEL(list_title), PANGO_ELLIPSIZE_END);
	gtk_style_context_add_class(gtk_widget_get_style_context(list_title), "g4-large-title");
	gtk_style_context_add_class(gtk_widget_get_style_context(list_sub), "g4-subtitle");
	gtk_box_pack_start(GTK_BOX(list_head), list_title, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(list_head), list_sub, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(list_head, TRUE);
	gtk_widget_show(list_title);
	gtk_widget_show(list_sub);
	gtk_box_pack_start(GTK_BOX(list_page), list_head, FALSE, FALSE, 0);
	songs = songs_view_new(TRUE);
	g_signal_connect(songs, "button-press-event", G_CALLBACK(on_list_press), NULL);
	gtk_box_pack_start(GTK_BOX(list_page), scrolled(songs), TRUE, TRUE, 0);
	gtk_stack_add_named(GTK_STACK(stack), list_page, "songs");
	covers = covers_new();
	g_signal_connect(covers_song_list(covers), "button-press-event", G_CALLBACK(on_list_press), NULL);
	gtk_stack_add_named(GTK_STACK(stack), covers, "covers");
	radio = radio_view_new();
	gtk_stack_add_named(GTK_STACK(stack), scrolled(radio), "radio");
	cdview = cd_view_new();
	gtk_stack_add_named(GTK_STACK(stack), cdview, "cd");
	album_page = album_page_new();
	gtk_stack_add_named(GTK_STACK(stack), album_page, "album");
	empty = make_empty();
	gtk_stack_add_named(GTK_STACK(stack), empty, "empty");
	gtk_box_pack_start(GTK_BOX(column), stack, TRUE, TRUE, 0);

	/* Frosted glass behind the sidebar, when the compositor draws it (g4glass.h); no title bar (g4frame.h) */
	g4_glass_attach(GTK_WINDOW(app_window), side_box);
	g4_frame_integrate(GTK_WINDOW(app_window), side_box, TOP_ROW);

	gtk_widget_show_all(app_window);
	fill_sidebar();
	refresh();
	gtk_widget_grab_focus(grid_area(grid));
	g_timeout_add(250, tick, NULL);
}

static void activate(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	if (app_window) {
		gtk_window_present(GTK_WINDOW(app_window));
		return;
	}
	gint64 t0 = g_get_monotonic_time();
	build_window();
	if (g_getenv("G4_MUSIC_DEBUG"))
		g_printerr("music: window built in %.2f s\n", (g_get_monotonic_time() - t0) / 1e6);
	ui_library_changed();
	if (start_view)
		go_named(start_view);
	if (start_station)
		g_timeout_add(600, start_station_later, NULL);
	mpris_init();
	cd_init();
}

static void open_cb(GApplication *a, GFile **files, int n, const char *hint, gpointer u)
{
	(void)hint; (void)u;
	if (!open_files)
		open_files = g_ptr_array_new_with_free_func(g_free);
	for (int i = 0; i < n; i++) {
		char *p = g_file_get_path(files[i]);
		if (p)
			g_ptr_array_add(open_files, p);
	}
	activate(a, NULL);
	if (lib_loaded)
		ui_library_changed();
}

static void shutdown_cb(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	player_shutdown();
	lib_save_stats();
}

int main(int argc, char **argv)
{
	/* The locale before anything else: the library's sort keys (made in a thread that
	 * starts before GTK would set it) must all be made the same way. */
	setlocale(LC_ALL, "");
	/* Our own options out first; the rest (files) to GApplication. */
	GPtrArray *rest = g_ptr_array_new();
	g_ptr_array_add(rest, argv[0]);
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--library") && i + 1 < argc) {
			library_override = g_canonicalize_filename(argv[++i], NULL);
		} else if (!strcmp(argv[i], "--view") && i + 1 < argc) {
			start_view = argv[++i];
		} else if (!strcmp(argv[i], "--play-station") && i + 1 < argc) {
			start_station = argv[++i];
		} else if (!strcmp(argv[i], "--play")) {
			start_play = TRUE;
		} else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			g_print("Usage: g4-music [FILE...] [--library DIR] [--view recent|artists|albums|songs|covers|radio] [--play]"
				" [--play-station NAME]\n");
			return 0;
		} else {
			g_ptr_array_add(rest, argv[i]);
		}
	}
	g_ptr_array_add(rest, NULL);

	g_set_prgname("g4-music");
	g_set_application_name(APP_NAME);
	gdk_set_program_class(APP_NAME);
	gdk_set_allowed_backends("x11");
	gst_init(NULL, NULL);

	settings = g_key_file_new();
	g_autofree char *sf = settings_file();
	g_key_file_load_from_file(settings, sf, G_KEY_FILE_KEEP_COMMENTS, NULL);
	/* The page it was on (Albums at first; an older "view" setting of Covers is kept) */
	g_autofree char *pg = g_key_file_get_string(settings, "Music", "page", NULL);
	g_autofree char *old = pg ? NULL : g_key_file_get_string(settings, "Music", "view", NULL);
	if (old && !strcmp(old, "covers"))
		page = P_COVERS;
	for (int i = 0; pg && i <= P_COVERS; i++)
		if (!strcmp(pg, PAGES[i]))
			page = i;
	if (start_view && strcmp(start_view, "radio"))
		for (int i = 0; i <= P_COVERS; i++)
			if (!strcmp(start_view, PAGES[i]))
				page = i;

	online_init();
	player_init();
	lib_init();

	app = gtk_application_new(APP_ID, G_APPLICATION_HANDLES_OPEN | (library_override ? G_APPLICATION_NON_UNIQUE : 0));
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	g_signal_connect(app, "open", G_CALLBACK(open_cb), NULL);
	g_signal_connect(app, "shutdown", G_CALLBACK(shutdown_cb), NULL);
	int r = g_application_run(G_APPLICATION(app), rest->len - 1, (char **)rest->pdata);
	g_object_unref(app);
	g_ptr_array_unref(rest);
	return r;
}
