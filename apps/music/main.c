/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-music: Music, G4 Linux's music player, in the spirit of the iTunes of the G4's
 * day (7 and 8, on Leopard): the songs in your Music folder as a list, a grid of
 * albums, or Covers, the albums in a row in perspective; internet radio by genre;
 * playlists; audio CDs, played and imported.
 *
 *   g4-music [FILE...] [--library DIR] [--view songs|albums|covers|radio]
 *            [--play] [--play-station NAME]
 *
 *   --library DIR        use DIR as the library instead of the Music folder (for
 *                        testing: settings and index then kept apart)
 *   --view NAME          open on that view
 *   --play               start playing the list shown
 *   --play-station NAME  start playing the first station whose name has NAME in it
 *
 * Settings in ~/.config/g4linux/music.conf.
 */
#include "music.h"
#include "g4menu.h"
#include <locale.h>
#include <math.h>
#include <stdlib.h>

GtkWidget *app_window;
GKeyFile *settings;
char *library_override;

typedef enum { SRC_MUSIC, SRC_RADIO, SRC_RECENT, SRC_MOST, SRC_PLAYLIST, SRC_CD } Source;

static GtkApplication *app;
static GtkWidget *sidebar, *stack, *songs, *albums, *covers, *radio, *cdview, *empty, *search, *status;
static GtkWidget *play_btn, *volume, *view_btn[3], *shuffle_btn, *repeat_btn, *eject_btn, *artwork, *artwork_box;
static GtkWidget *empty_title, *empty_sub;
static Source source = SRC_MUSIC;
static Playlist *source_pl;
static char *view;                 /* songs, albums or covers */
static GPtrArray *shown;           /* the songs listed now (not owned) */
static char *status_text;
static char *start_view, *start_station;
static gboolean start_play;
static GPtrArray *open_files;
static gboolean refreshing;

static const char *const VIEWS[3] = {"songs", "albums", "covers"};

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

static void arrow_head(cairo_t *cr, double x, double y, double dx, double s)
{
	cairo_move_to(cr, x + dx * s * 0.16, y);
	cairo_line_to(cr, x, y - s * 0.12);
	cairo_line_to(cr, x, y + s * 0.12);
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
		cairo_set_source_rgba(cr, 1, 1, 1, 0.45);
		cairo_set_line_width(cr, s * 0.05);
		cairo_arc(cr, s / 2, s / 2, s * 0.30, -G_PI * 0.9, -G_PI * 0.55);
		cairo_stroke(cr);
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
	} else if (!strcmp(kind, "shuffle")) {
		cairo_move_to(cr, s * 0.08, s * 0.30);
		cairo_curve_to(cr, s * 0.45, s * 0.30, s * 0.45, s * 0.70, s * 0.78, s * 0.70);
		cairo_move_to(cr, s * 0.08, s * 0.70);
		cairo_curve_to(cr, s * 0.45, s * 0.70, s * 0.45, s * 0.30, s * 0.78, s * 0.30);
		cairo_stroke(cr);
		arrow_head(cr, s * 0.76, s * 0.30, 1, s);
		arrow_head(cr, s * 0.76, s * 0.70, 1, s);
	} else if (g_str_has_prefix(kind, "repeat")) {
		/* Two arrows chasing each other round a loop. */
		double x0 = s * 0.12, x1 = s * 0.88, y0 = s * 0.28, y1 = s * 0.72, rr = s * 0.16;
		cairo_move_to(cr, s * 0.30, y0);
		cairo_line_to(cr, x1 - rr, y0);
		cairo_arc(cr, x1 - rr, y0 + rr, rr, -G_PI / 2, 0);
		cairo_line_to(cr, x1, y1 - rr * 0.6);
		cairo_move_to(cr, s * 0.70, y1);
		cairo_line_to(cr, x0 + rr, y1);
		cairo_arc(cr, x0 + rr, y1 - rr, rr, G_PI / 2, G_PI);
		cairo_line_to(cr, x0, y0 + rr * 0.6);
		cairo_stroke(cr);
		/* heads: one pointing right at the top-left start, one left at the bottom-right start */
		cairo_move_to(cr, s * 0.30, y0 - s * 0.16);
		cairo_line_to(cr, s * 0.48, y0);
		cairo_line_to(cr, s * 0.30, y0 + s * 0.16);
		cairo_close_path(cr);
		cairo_move_to(cr, s * 0.70, y1 - s * 0.16);
		cairo_line_to(cr, s * 0.52, y1);
		cairo_line_to(cr, s * 0.70, y1 + s * 0.16);
		cairo_close_path(cr);
		cairo_fill(cr);
		if (!strcmp(kind, "repeat-one")) {
			cairo_set_line_width(cr, MAX(1, s * 0.09));
			cairo_move_to(cr, s * 0.45, s * 0.44);
			cairo_line_to(cr, s * 0.52, s * 0.40);
			cairo_line_to(cr, s * 0.52, s * 0.60);
			cairo_stroke(cr);
		}
	} else if (!strcmp(kind, "plus")) {
		cairo_move_to(cr, s / 2, s * 0.18);
		cairo_line_to(cr, s / 2, s * 0.82);
		cairo_move_to(cr, s * 0.18, s / 2);
		cairo_line_to(cr, s * 0.82, s / 2);
		cairo_stroke(cr);
	} else if (!strcmp(kind, "gear")) {
		for (int i = 0; i < 8; i++) {
			double a = i * G_PI / 4;
			cairo_save(cr);
			cairo_translate(cr, s / 2, s / 2);
			cairo_rotate(cr, a);
			cairo_rectangle(cr, -s * 0.08, -s * 0.46, s * 0.16, s * 0.18);
			cairo_restore(cr);
		}
		cairo_fill(cr);
		cairo_arc(cr, s / 2, s / 2, s * 0.32, 0, 2 * G_PI);
		cairo_arc_negative(cr, s / 2, s / 2, s * 0.13, 2 * G_PI, 0);
		cairo_fill(cr);
	} else if (!strcmp(kind, "eject")) {
		cairo_move_to(cr, s / 2, s * 0.18);
		cairo_line_to(cr, s * 0.86, s * 0.56);
		cairo_line_to(cr, s * 0.14, s * 0.56);
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_rectangle(cr, s * 0.14, s * 0.68, s * 0.72, s * 0.13);
		cairo_fill(cr);
	}
	cairo_destroy(cr);
	return surf;
}

/* A picture drawn when it's shown, in the theme's colours, so it suits Light and Dark
 * and follows a change: the accent for what's on (0x0a78f0), the faintest grey for the
 * big empty-library note (0xb6bcc6), else the words' colour around it. */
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

/* A picture in a colour of its own (the sidebar's, tinted white when its row is chosen). */
static GtkWidget *fixed_image(const char *kind, int size, guint32 rgb)
{
	cairo_surface_t *s = ui_icon(kind, size, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0);
	GtkWidget *im = gtk_image_new_from_surface(s);
	cairo_surface_destroy(s);
	return im;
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
	g_key_file_set_string(settings, "Music", "view", view);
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

static GPtrArray *source_tracks(void)
{
	switch (source) {
	case SRC_RECENT: return lib_recent();
	case SRC_MOST: return lib_most_played();
	case SRC_PLAYLIST: return source_pl ? lib_playlist_tracks(source_pl) : g_ptr_array_new();
	default: {
		GPtrArray *a = g_ptr_array_sized_new(lib_tracks->len);
		for (guint i = 0; i < lib_tracks->len; i++)
			g_ptr_array_add(a, lib_tracks->pdata[i]);
		return a;
	}
	}
}

static void set_switcher_sensitive(gboolean on)
{
	for (int i = 0; i < 3; i++)
		gtk_widget_set_sensitive(view_btn[i], on);
}

static void refresh(void)
{
	if (!stack)
		return;
	refreshing = TRUE;
	const char *q = gtk_entry_get_text(GTK_ENTRY(search));
	if (source == SRC_RADIO) {
		set_switcher_sensitive(FALSE);
		radio_filter(radio, q);
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "radio");
		ui_status(NULL);
		refreshing = FALSE;
		return;
	}
	if (source == SRC_CD) {
		set_switcher_sensitive(FALSE);
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "cd");
		cd_view_refresh();
		ui_status(NULL);
		refreshing = FALSE;
		return;
	}
	set_switcher_sensitive(TRUE);
	g_autoptr(GPtrArray) base = source_tracks();
	if (shown)
		g_ptr_array_unref(shown);
	g_autofree char *fq = fold(q);
	g_auto(GStrv) words = g_strsplit(g_strstrip(fq), " ", -1);
	shown = g_ptr_array_sized_new(base->len);
	for (guint i = 0; i < base->len; i++)
		if (!*q || matches(base->pdata[i], words))
			g_ptr_array_add(shown, base->pdata[i]);
	if (source == SRC_MUSIC && lib_loaded && !lib_tracks->len) {
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "empty");
		ui_status(NULL);
		refreshing = FALSE;
		return;
	}
	if (!strcmp(view, "songs")) {
		songs_view_set(songs, shown);
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "songs");
	} else {
		g_autoptr(GPtrArray) al = source == SRC_MUSIC && !*q ? g_ptr_array_ref(lib_albums) : lib_albums_of(shown);
		if (!strcmp(view, "albums")) {
			albums_view_set(albums, al);
			gtk_stack_set_visible_child_name(GTK_STACK(stack), "albums");
		} else {
			covers_set(covers, al);
			gtk_stack_set_visible_child_name(GTK_STACK(stack), "covers");
		}
	}
	ui_status(NULL);
	refreshing = FALSE;
}

void ui_select_view(const char *v)
{
	for (int i = 0; i < 3; i++)
		if (!strcmp(v, VIEWS[i]) && !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(view_btn[i])))
			gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(view_btn[i]), TRUE);
}

static void on_view(GtkToggleButton *b, gpointer data)
{
	if (!gtk_toggle_button_get_active(b))
		return;
	g_free(view);
	view = g_strdup(data);
	GAction *a = g_action_map_lookup_action(G_ACTION_MAP(app), "view");   /* (View's tick) */
	if (a)
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_string(view));
	if (source == SRC_RADIO || source == SRC_CD) {
		/* Back to the library, to see it this way. */
		GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(sidebar), 0);
		gtk_list_box_select_row(GTK_LIST_BOX(sidebar), r);
		return;
	}
	refresh();
}

static char *nice_time(gint64 secs)
{
	if (secs >= 86400 * 2)
		return g_strdup_printf("%.1f days", secs / 86400.0);
	if (secs >= 3600 * 2)
		return g_strdup_printf("%.1f hours", secs / 3600.0);
	if (secs >= 120)
		return g_strdup_printf("%" G_GINT64_FORMAT " minutes", (secs + 30) / 60);
	return g_strdup_printf("%" G_GINT64_FORMAT " seconds", secs);
}

void ui_status(const char *text)
{
	if (!status)
		return;
	if (text) {
		g_free(status_text);
		status_text = g_strdup(text);
		gtk_label_set_text(GTK_LABEL(status), text);
		return;
	}
	g_clear_pointer(&status_text, g_free);
	if (source == SRC_RADIO) {
		g_autofree char *s = g_strdup_printf("%d stations", radio_count());
		gtk_label_set_text(GTK_LABEL(status), s);
		return;
	}
	if (source == SRC_CD) {
		if (!cd_importing()) {
			g_autofree char *s = cd_now ? g_strdup_printf("%d songs on the CD", cd_now->ntracks) : g_strdup("");
			gtk_label_set_text(GTK_LABEL(status), s);
		}
		return;
	}
	if (lib_scanning && !lib_loaded) {
		gtk_label_set_text(GTK_LABEL(status), "Looking for music…");
		return;
	}
	gint64 secs = 0, bytes = 0;
	guint n = shown ? shown->len : 0;
	for (guint i = 0; i < n; i++) {
		Track *t = shown->pdata[i];
		secs += t->length;
		bytes += t->size;
	}
	g_autofree char *tm = nice_time(secs), *sz = g_format_size(bytes);
	g_autofree char *s = n == 1 ? g_strdup_printf("1 song, %s, %s", tm, sz)
				    : g_strdup_printf("%u songs, %s, %s", n, tm, sz);
	gtk_label_set_text(GTK_LABEL(status), n ? s : "");
}

/* ---- Sidebar ---- */

static GtkWidget *side_row(const char *title, const char *icon, guint32 colour, Source src, Playlist *pl, const char *section)
{
	GtkWidget *r = gtk_list_box_row_new();
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
	GtkWidget *im = fixed_image(icon, 16, colour);
	gtk_box_pack_start(GTK_BOX(h), im, FALSE, FALSE, 0);
	g_object_set_data(G_OBJECT(r), "image", im);
	g_object_set_data(G_OBJECT(r), "icon", (gpointer)icon);
	g_object_set_data(G_OBJECT(r), "colour", GUINT_TO_POINTER(colour));
	GtkWidget *l = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(h), l, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(r), h);
	g_object_set_data(G_OBJECT(r), "source", GINT_TO_POINTER(src));
	g_object_set_data(G_OBJECT(r), "playlist", pl);
	g_object_set_data(G_OBJECT(r), "section", (gpointer)section);
	g_object_set_data(G_OBJECT(r), "label", l);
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
	gtk_style_context_add_class(gtk_widget_get_style_context(l), "heading");
	gtk_list_box_row_set_header(row, l);
}

static void fill_sidebar(void)
{
	Source keep = source;
	Playlist *keep_pl = source_pl;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(sidebar));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	gtk_container_add(GTK_CONTAINER(sidebar), side_row("Music", "note", 0x3f6fb0, SRC_MUSIC, NULL, "LIBRARY"));
	gtk_container_add(GTK_CONTAINER(sidebar), side_row("Radio", "radio", 0x3f6fb0, SRC_RADIO, NULL, "LIBRARY"));
	if (cd_now) {
		const char *t = cd_now->title ? cd_now->title : "Audio CD";
		gtk_container_add(GTK_CONTAINER(sidebar), side_row(t, "disc", 0x80858c, SRC_CD, NULL, "DEVICES"));
	}
	gtk_container_add(GTK_CONTAINER(sidebar), side_row("Recently Added", "clock", 0x7a5bb5, SRC_RECENT, NULL, "PLAYLISTS"));
	gtk_container_add(GTK_CONTAINER(sidebar), side_row("Most Played", "star", 0x7a5bb5, SRC_MOST, NULL, "PLAYLISTS"));
	for (guint i = 0; i < lib_playlists->len; i++) {
		Playlist *p = lib_playlists->pdata[i];
		gtk_container_add(GTK_CONTAINER(sidebar), side_row(p->name, "playlist", 0x3f6fb0, SRC_PLAYLIST, p, "PLAYLISTS"));
	}
	/* Select what was selected. */
	if (keep == SRC_CD && !cd_now)
		keep = SRC_MUSIC;
	GList *rows = gtk_container_get_children(GTK_CONTAINER(sidebar));
	for (GList *k = rows; k; k = k->next) {
		Source s = GPOINTER_TO_INT(g_object_get_data(k->data, "source"));
		if (s == keep && (s != SRC_PLAYLIST || g_object_get_data(k->data, "playlist") == keep_pl)) {
			gtk_list_box_select_row(GTK_LIST_BOX(sidebar), k->data);
			break;
		}
	}
	g_list_free(rows);
}

/* The selected row's icon in white, the others in their colours. */
static void tint_icons(void)
{
	GList *rows = gtk_container_get_children(GTK_CONTAINER(sidebar));
	for (GList *k = rows; k; k = k->next) {
		GtkWidget *im = g_object_get_data(k->data, "image");
		const char *icon = g_object_get_data(k->data, "icon");
		if (!im || !icon)
			continue;
		guint32 c = gtk_list_box_row_is_selected(k->data) ? 0xffffff : GPOINTER_TO_UINT(g_object_get_data(k->data, "colour"));
		cairo_surface_t *s = ui_icon(icon, 16, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0);
		gtk_image_set_from_surface(GTK_IMAGE(im), s);
		cairo_surface_destroy(s);
	}
	g_list_free(rows);
}

static void on_side(GtkListBox *lb, GtkListBoxRow *r, gpointer u)
{
	(void)lb; (void)u;
	tint_icons();
	if (!r)
		return;
	Source s = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(r), "source"));
	Playlist *p = g_object_get_data(G_OBJECT(r), "playlist");
	if (s == source && p == source_pl && shown)
		return;
	source = s;
	source_pl = p;
	if (!refreshing)
		refresh();
}

static void select_source(Source s)
{
	GList *rows = gtk_container_get_children(GTK_CONTAINER(sidebar));
	for (GList *k = rows; k; k = k->next)
		if ((Source)GPOINTER_TO_INT(g_object_get_data(k->data, "source")) == s) {
			gtk_list_box_select_row(GTK_LIST_BOX(sidebar), k->data);
			break;
		}
	g_list_free(rows);
}

/* ---- Playlists ---- */

static char *ask_name(const char *title, const char *initial)
{
	GtkWidget *d = gtk_dialog_new_with_buttons(title, GTK_WINDOW(app_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_OK, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e), initial);
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_widget_set_size_request(e, 280, -1);
	GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(box), 14);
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
	source = SRC_PLAYLIST;
	source_pl = p;
	fill_sidebar();
	refresh();
	return p;
}

static void on_new_playlist(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	new_playlist(NULL);
}

/* ---- Selections ---- */

static gboolean songs_showing(void)
{
	return source != SRC_RADIO && source != SRC_CD && !strcmp(view, "songs");
}

GPtrArray *ui_selected_tracks(void)
{
	GtkWidget *v = NULL;
	if (songs_showing())
		v = songs;
	else if (source != SRC_RADIO && source != SRC_CD && !strcmp(view, "covers"))
		v = covers_song_list(covers);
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

Track *ui_selected_track(void)
{
	g_autoptr(GPtrArray) a = ui_selected_tracks();
	return a->len ? a->pdata[0] : NULL;
}

Album *ui_selected_album(void)
{
	if (source == SRC_RADIO || source == SRC_CD)
		return NULL;
	if (!strcmp(view, "albums"))
		return albums_view_selected(albums);
	if (!strcmp(view, "covers"))
		return covers_centre(covers);
	Track *t = ui_selected_track();
	return t ? t->alb : NULL;
}

void ui_play_album(Album *a, int first)
{
	if (a && a->tracks->len)
		player_play_list(a->tracks, first);
}

/* ---- Transport ---- */

static void on_play(void)
{
	if (player_track || player_station) {
		player_toggle();
		return;
	}
	if (source == SRC_RADIO || source == SRC_CD)
		return;
	if (!strcmp(view, "songs")) {
		g_autoptr(GPtrArray) all = songs_view_tracks(songs);
		Track *sel = ui_selected_track();
		int at = -1;
		for (guint i = 0; sel && i < all->len; i++)
			if (all->pdata[i] == sel)
				at = i;
		player_play_list(all, at);
	} else {
		Album *a = ui_selected_album();
		if (!a && lib_albums->len)
			a = lib_albums->pdata[0];
		ui_play_album(a, 0);
	}
}

static void on_prev(void) { player_previous(); }
static void on_next(void) { player_next(); }

static void on_volume(GtkRange *r, gpointer u)
{
	(void)u;
	player_set_volume(gtk_range_get_value(r));
}

static void show_shuffle_repeat(void)
{
	GAction *a;   /* (Controls' ticks) */
	if ((a = g_action_map_lookup_action(G_ACTION_MAP(app), "shuffle")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(player_shuffle));
	if ((a = g_action_map_lookup_action(G_ACTION_MAP(app), "repeat")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(player_repeat));
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(shuffle_btn), player_shuffle);
	gtk_button_set_image(GTK_BUTTON(repeat_btn), icon_image(player_repeat == REPEAT_ONE ? "repeat-one" : "repeat", 16,
								 player_repeat ? 0x0a78f0 : 0x4a4a4f));
	gtk_widget_set_tooltip_text(repeat_btn, player_repeat == REPEAT_OFF ? "Repeat: off" : player_repeat == REPEAT_ALL ? "Repeat: all" : "Repeat: this song");
	gtk_button_set_image(GTK_BUTTON(shuffle_btn), icon_image("shuffle", 16, player_shuffle ? 0x0a78f0 : 0x4a4a4f));
}

static void on_shuffle(GtkToggleButton *b, gpointer u)
{
	(void)u;
	if (gtk_toggle_button_get_active(b) != player_shuffle) {
		player_set_shuffle(gtk_toggle_button_get_active(b));
		show_shuffle_repeat();
	}
}

static void on_repeat(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	player_set_repeat((player_repeat + 1) % 3);
	show_shuffle_repeat();
}

/* ---- News from the player ---- */

static void show_artwork(void)
{
	Track *t = player_track;
	g_autofree char *file = NULL;
	if (t && t->alb && t->alb->cover)
		file = g_strdup(t->alb->cover);
	else if (t && t->akey) {
		file = lib_cover_file(t->akey);
		if (!g_file_test(file, G_FILE_TEST_EXISTS))
			g_clear_pointer(&file, g_free);
	}
	if (!file) {
		gtk_widget_hide(artwork_box);
		return;
	}
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file_at_scale(file, 168, 168, FALSE, NULL);
	if (!p) {
		gtk_widget_hide(artwork_box);
		return;
	}
	gtk_image_set_from_pixbuf(GTK_IMAGE(artwork), p);
	gtk_widget_show(artwork_box);
}

void ui_now_playing_changed(void)
{
	lcd_update();
	ui_state_changed();
	ui_refresh_rows();
	if (radio) {
		gtk_widget_queue_draw(radio);
		if (source == SRC_RADIO)
			radio_show_playing(radio);
	}
	if (artwork)
		show_artwork();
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
	round_button_set_glyph(play_btn, g);
	lcd_update();
}

void ui_refresh_rows(void)
{
	if (songs)
		gtk_widget_queue_draw(songs);
	if (covers)
		gtk_widget_queue_draw(covers_song_list(covers));
	if (cdview)
		gtk_widget_queue_draw(cdview);
}

void ui_library_changed(void)
{
	if (!stack)
		return;
	g_auto(GStrv) folders = lib_folders();
	g_autofree char *m = g_strdup_printf("Music finds the songs in your Music folder (%s) by itself.\n"
					     "Other folders can be added in Preferences.", folders[0]);
	gtk_label_set_text(GTK_LABEL(empty_sub), m);
	/* Playlists might name songs only now found. */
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
		g_autoptr(GPtrArray) all = songs_view_tracks(songs);
		if (!strcmp(view, "songs") && all->len)
			player_play_list(all, 0);
		else if (lib_albums->len)
			ui_play_album(strcmp(view, "covers") ? lib_albums->pdata[0] : covers_centre(covers), 0);
	}
}

void ui_set_cover_for_album(Album *a)
{
	if (albums)
		albums_view_cover_changed(albums, a);
	if (covers)
		covers_cover_changed(covers, a);
	if (player_track && player_track->alb == a)
		show_artwork();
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
	if (eject_btn)
		gtk_widget_set_visible(eject_btn, cd_now != NULL);
	if (source == SRC_CD)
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
	GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(box), 16);
	gtk_box_set_spacing(GTK_BOX(box), 8);
	GtkWidget *h = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(h), "<b>Folders with music</b>");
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

/* ---- Menus ---- */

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
}

static void act_remove_from(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	if (source != SRC_PLAYLIST || !source_pl)
		return;
	g_autoptr(GPtrArray) sel = ui_selected_tracks();
	for (guint k = 0; k < sel->len; k++) {
		Track *t = sel->pdata[k];
		for (guint j = 0; j < source_pl->paths->len; j++)
			if (!strcmp(source_pl->paths->pdata[j], t->path)) {
				g_ptr_array_remove_index(source_pl->paths, j);
				break;
			}
	}
	lib_save_playlists();
	refresh();
}

static void act_play(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	if (songs_showing()) {
		g_autoptr(GPtrArray) all = songs_view_tracks(songs);
		Track *sel = ui_selected_track();
		for (guint k = 0; sel && k < all->len; k++)
			if (all->pdata[k] == sel)
				player_play_list(all, k);
	} else {
		ui_play_album(ui_selected_album(), 0);
	}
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

static void song_menu(GdkEvent *e)
{
	GtkWidget *m = gtk_menu_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(m), "g4-music");
	item(m, "Play", G_CALLBACK(act_play), NULL);
	GtkWidget *to = item(m, "Add to Playlist", NULL, NULL);
	GtkWidget *sub = gtk_menu_new();
	for (guint i = 0; i < lib_playlists->len; i++)
		item(sub, ((Playlist *)lib_playlists->pdata[i])->name, G_CALLBACK(act_add_to), lib_playlists->pdata[i]);
	if (lib_playlists->len)
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), gtk_separator_menu_item_new());
	item(sub, "New Playlist…", G_CALLBACK(act_add_to), NULL);
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(to), sub);
	if (source == SRC_PLAYLIST)
		item(m, "Remove from Playlist", G_CALLBACK(act_remove_from), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	GtkWidget *info = item(m, "Get Album Info", G_CALLBACK(act_info), NULL);
	GtkWidget *art = item(m, "Get Album Artwork", G_CALLBACK(act_artwork), NULL);
	gtk_widget_set_sensitive(info, online_enabled());
	gtk_widget_set_sensitive(art, online_enabled());
	item(m, "Show in Folder", G_CALLBACK(act_show_in_folder), NULL);
	gtk_widget_show_all(m);
	gtk_menu_popup_at_pointer(GTK_MENU(m), e);
}

static gboolean on_list_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 3)
		return FALSE;
	if (GTK_IS_TREE_VIEW(w)) {
		GtkTreePath *p = NULL;
		if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), e->x, e->y, &p, NULL, NULL, NULL)) {
			GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(w));
			if (!gtk_tree_selection_path_is_selected(s, p)) {
				gtk_tree_selection_unselect_all(s);
				gtk_tree_selection_select_path(s, p);
			}
			gtk_tree_path_free(p);
		}
	} else if (GTK_IS_ICON_VIEW(w)) {
		GtkTreePath *p = gtk_icon_view_get_path_at_pos(GTK_ICON_VIEW(w), e->x, e->y);
		if (p) {
			gtk_icon_view_unselect_all(GTK_ICON_VIEW(w));
			gtk_icon_view_select_path(GTK_ICON_VIEW(w), p);
			gtk_tree_path_free(p);
		}
	}
	song_menu((GdkEvent *)e);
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
	if (source_pl == p) {
		source = SRC_MUSIC;
		source_pl = NULL;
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

static void act_prefs(GtkMenuItem *i, gpointer u) { (void)i; (void)u; preferences(); }
static void act_rescan(GtkMenuItem *i, gpointer u) { (void)i; (void)u; lib_scan(); }
static void act_new_playlist(GtkMenuItem *i, gpointer u) { (void)i; (void)u; new_playlist(NULL); }
static void act_import(GtkMenuItem *i, gpointer u) { (void)i; (void)u; cd_import(); }

static void act_reveal(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	if (!player_track)
		return;
	gtk_entry_set_text(GTK_ENTRY(search), "");
	if (source == SRC_RADIO || source == SRC_CD)
		select_source(g_str_has_prefix(player_track->path, "cdda:") ? SRC_CD : SRC_MUSIC);
	if (!strcmp(view, "covers") && player_track->alb)
		covers_show_album(covers, player_track->alb);
	else if (!strcmp(view, "songs"))
		songs_view_select_track(songs, player_track);
}

static void on_action_menu(GtkButton *b, gpointer u)
{
	(void)u;
	GtkWidget *m = gtk_menu_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(m), "g4-music");
	item(m, "New Playlist…", G_CALLBACK(act_new_playlist), NULL);
	GtkWidget *rev = item(m, "Show Current Song", G_CALLBACK(act_reveal), NULL);
	gtk_widget_set_sensitive(rev, player_track != NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	GtkWidget *info = item(m, "Get Album Info", G_CALLBACK(act_info), NULL);
	GtkWidget *art = item(m, "Get Album Artwork", G_CALLBACK(act_artwork), NULL);
	gtk_widget_set_sensitive(info, online_enabled() && ui_selected_album());
	gtk_widget_set_sensitive(art, online_enabled() && ui_selected_album());
	if (cd_now) {
		GtkWidget *imp = item(m, "Import CD", G_CALLBACK(act_import), NULL);
		gtk_widget_set_sensitive(imp, !cd_importing());
	}
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	item(m, "Look for New Music", G_CALLBACK(act_rescan), NULL);
	item(m, "Preferences…", G_CALLBACK(act_prefs), NULL);
	gtk_widget_show_all(m);
	gtk_menu_popup_at_widget(GTK_MENU(m), GTK_WIDGET(b), GDK_GRAVITY_NORTH_WEST, GDK_GRAVITY_SOUTH_WEST, NULL);
}

static void on_eject(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	cd_eject();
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
ACTION(shuffle, player_set_shuffle(!player_shuffle); show_shuffle_repeat())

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

/* View > Songs, Albums, Covers: the library's, as Control-1 to 3 */
static void a_view(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	if (source == SRC_RADIO || source == SRC_CD)
		select_source(SRC_MUSIC);
	ui_select_view(g_variant_get_string(v, NULL));
}

static const GActionEntry actions[] = {
	{"preferences", a_prefs, NULL, NULL, NULL, {0}}, {"quit", a_quit, NULL, NULL, NULL, {0}},
	{"close", a_quit, NULL, NULL, NULL, {0}}, {"new-playlist", a_new_playlist, NULL, NULL, NULL, {0}},
	{"import-cd", a_import_cd, NULL, NULL, NULL, {0}}, {"look-for-music", a_rescan, NULL, NULL, NULL, {0}},
	{"remove", a_remove, NULL, NULL, NULL, {0}}, {"find", a_find, NULL, NULL, NULL, {0}},
	{"view", NULL, "s", "'songs'", a_view, {0}},
	{"play", a_play, NULL, NULL, NULL, {0}}, {"next", a_next, NULL, NULL, NULL, {0}},
	{"previous", a_previous, NULL, NULL, NULL, {0}}, {"reveal", a_reveal, NULL, NULL, NULL, {0}},
	{"louder", a_louder, NULL, NULL, NULL, {0}}, {"quieter", a_quieter, NULL, NULL, NULL, {0}},
	{"shuffle", NULL, NULL, "false", a_shuffle, {0}}, {"repeat", NULL, "i", "0", a_repeat, {0}},
	{"album-info", a_info, NULL, NULL, NULL, {0}}, {"album-artwork", a_artwork, NULL, NULL, NULL, {0}},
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
	{"Songs", "app.view::songs", "<Primary>1"}, {"Albums", "app.view::albums", "<Primary>2"},
	{"Covers", "app.view::covers", "<Primary>3"},
	{"Controls", NULL, NULL},
	{"Play", "app.play", "space"}, {"Next", "app.next", "<Primary>Right"}, {"Previous", "app.previous", "<Primary>Left"},
	{"Show Current Song", "app.reveal", "<Primary>l"}, {"-", NULL, NULL},
	{"Increase Volume", "app.louder", "<Primary>Up"}, {"Decrease Volume", "app.quieter", "<Primary>Down"},
	{"-", NULL, NULL}, {"Shuffle", "app.shuffle", "<Primary>s"},
	{"{Repeat", NULL, NULL},
	{"Off", "app.repeat(0)", NULL}, {"All", "app.repeat(1)", NULL}, {"One", "app.repeat(2)", NULL},
	{"}", NULL, NULL},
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
				  g_variant_new_string(view ? view : "songs"));
	g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "shuffle")),
				  g_variant_new_boolean(player_shuffle));
	g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "repeat")),
				  g_variant_new_int32(player_repeat));
}

/* ---- Keys ---- */

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)u;
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(w));
	gboolean typing = focus && GTK_IS_EDITABLE(focus);
	guint mods = e->state & gtk_accelerator_get_default_mod_mask();
	gboolean ctrl = mods == GDK_CONTROL_MASK;
	if (ctrl) {
		switch (e->keyval) {
		case GDK_KEY_Right: player_next(); return TRUE;
		case GDK_KEY_Left: player_previous(); return TRUE;
		case GDK_KEY_Up: gtk_range_set_value(GTK_RANGE(volume), gtk_range_get_value(GTK_RANGE(volume)) + 0.08); return TRUE;
		case GDK_KEY_Down: gtk_range_set_value(GTK_RANGE(volume), gtk_range_get_value(GTK_RANGE(volume)) - 0.08); return TRUE;
		case GDK_KEY_f: gtk_widget_grab_focus(search); return TRUE;
		case GDK_KEY_1: case GDK_KEY_2: case GDK_KEY_3:
			if (source == SRC_RADIO || source == SRC_CD)
				select_source(SRC_MUSIC);
			ui_select_view(VIEWS[e->keyval - GDK_KEY_1]);
			return TRUE;
		case GDK_KEY_comma: preferences(); return TRUE;
		case GDK_KEY_n: new_playlist(NULL); return TRUE;
		case GDK_KEY_l: act_reveal(NULL, NULL); return TRUE;
		case GDK_KEY_q: case GDK_KEY_w: save_settings(); gtk_widget_destroy(app_window); return TRUE;
		case GDK_KEY_r: player_set_repeat((player_repeat + 1) % 3); show_shuffle_repeat(); return TRUE;
		case GDK_KEY_s: player_set_shuffle(!player_shuffle); show_shuffle_repeat(); return TRUE;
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
	if (mods)
		return FALSE;
	if (e->keyval == GDK_KEY_space) {
		on_play();
		return TRUE;
	}
	if (source != SRC_RADIO && source != SRC_CD && !strcmp(view, "covers") && focus != covers_song_list(covers) &&
	    covers_key(covers, e))
		return TRUE;
	if ((e->keyval == GDK_KEY_Delete || e->keyval == GDK_KEY_BackSpace) && source == SRC_PLAYLIST) {
		act_remove_from(NULL, NULL);
		return TRUE;
	}
	return FALSE;
}

/* ---- The window ---- */

/* (in the theme's colours, g4_*: Light and Dark both; the cover stage stays black) */
static const char *CSS =
	"window.g4-music, .g4-music dialog { background: @g4_window; }"
	".g4-music label, .g4-music entry, .g4-music button, .g4-music treeview, .g4-music iconview, .g4-music menuitem {"
	"  font-family: Inter; font-size: 13px; }"
	".g4-music label { color: @g4_text; }"
	".g4-music .topbar { background-image: linear-gradient(to bottom, @g4_toolbar_top, @g4_toolbar_bottom); border-bottom: 1px solid @g4_toolbar_line; }"
	".g4-music .topbar scale { padding: 0; }"
	".g4-music .topbar scale trough { min-height: 4px; background: mix(@g4_text, @g4_window, 0.55); border: none; border-radius: 2px; }"
	".g4-music .topbar scale highlight { background: @g4_text_secondary; border-radius: 2px; }"
	".g4-music .topbar scale slider { min-width: 13px; min-height: 13px; margin: -5px; border-radius: 7px;"
	"  background-image: linear-gradient(to bottom, #ffffff, #d4d4d9); border: 1px solid @g4_border; box-shadow: none; }"
	".g4-music .topbar entry { border-radius: 12px; min-height: 22px; padding: 0 8px; background: @g4_content;"
	"  border: 1px solid @g4_border; box-shadow: inset 0 1px 1px rgba(0,0,0,.12); color: @g4_text; }"
	".g4-music .views button { padding: 1px 10px; min-height: 20px; font-size: 12px; color: @g4_text; border-radius: 0;"
	"  background-image: linear-gradient(to bottom, @g4_control, shade(@g4_control, 0.9)); border: 1px solid @g4_border; box-shadow: none; text-shadow: none; }"
	".g4-music .views button:first-child { border-radius: 5px 0 0 5px; }"
	".g4-music .views button:last-child { border-radius: 0 5px 5px 0; }"
	".g4-music .views button:checked { background-image: linear-gradient(to bottom, shade(@g4_control_active, 0.82), @g4_control_active); color: @g4_text; }"
	".g4-music .views button:disabled label { color: @g4_text_disabled; }"
	".g4-music .bottombar { background-image: linear-gradient(to bottom, @g4_toolbar_top, @g4_toolbar_bottom); border-top: 1px solid @g4_toolbar_line; }"
	".g4-music .bottombar button { padding: 2px 6px; min-height: 18px; min-width: 22px; border-radius: 4px; box-shadow: none;"
	"  background-image: linear-gradient(to bottom, @g4_control, shade(@g4_control, 0.9)); border: 1px solid @g4_border; color: @g4_text_secondary; }"
	".g4-music .bottombar button:checked { background-image: linear-gradient(to bottom, shade(@g4_control_active, 0.9), @g4_control_active); }"
	".g4-music .topbar button { color: @g4_text_secondary; }"
	".g4-music .bottombar .status { font-size: 11px; color: @g4_text_secondary; }"
	".g4-music .side, .g4-music .side list, .g4-music .side viewport { background: @g4_sidebar; border: none; }"
	".g4-music .side { border-right: 1px solid @g4_separator; }"
	".g4-music .side row { padding: 3px 10px 3px 16px; background: none; outline: none; box-shadow: none; border: none; }"
	".g4-music .side row:selected { background: @g4_accent; }"
	".g4-music .side row:selected label { color: #ffffff; }"
	".g4-music .side .heading { font-size: 11px; font-weight: 700; color: @g4_text_secondary; padding: 11px 12px 3px; }"
	".g4-music .artwork { background: @g4_sidebar; border-top: 1px solid @g4_separator; padding: 6px; }"
	".g4-music treeview.songs { background: @g4_content; color: @g4_text; }"
	".g4-music treeview.songs:selected { background: @g4_accent; color: #ffffff; }"
	".g4-music treeview.songs header button { background-image: linear-gradient(to bottom, @g4_header, shade(@g4_header, 0.95));"
	"  border: none; border-right: 1px solid @g4_separator; border-bottom: 1px solid @g4_separator; padding: 1px 6px; box-shadow: none; }"
	".g4-music treeview.songs header button label { font-size: 11px; font-weight: 600; color: @g4_text_secondary; }"
	".g4-music iconview.albums { background: @g4_content; color: @g4_text; }"
	".g4-music iconview.albums:selected { background: @g4_accent; color: #ffffff; border-radius: 6px; }"
	".g4-music .covers-stage { background: #000000; }"
	".g4-music .covers-title { color: #ffffff; font-weight: 600; font-size: 14px; margin-top: 2px; }"
	".g4-music .covers-artist { color: #a6a6ad; font-size: 12px; }"
	".g4-music .covers-stage scale trough { min-height: 7px; background: #26262a; border: 1px solid #505056; border-radius: 4px; }"
	".g4-music .covers-stage scale highlight { background: none; }"
	".g4-music .covers-stage scale slider { min-width: 46px; min-height: 9px; margin: -2px 0; border-radius: 5px;"
	"  background-image: linear-gradient(to bottom, #a9a9b0, #6c6c73); border: 1px solid #2a2a2e; box-shadow: none; }"
	".g4-music paned > separator { background: @g4_separator; min-height: 1px; }"
	".g4-music .empty { background: @g4_content; }"
	".g4-music .empty .big { font-size: 22px; font-weight: 600; }"
	".g4-music .empty .sub { color: @g4_text_secondary; }"
	".g4-music scrolledwindow, .g4-music viewport { border: none; }";

static GtkWidget *bar_button(const char *icon, const char *tip, gboolean toggle)
{
	GtkWidget *b = toggle ? gtk_toggle_button_new() : gtk_button_new();
	gtk_button_set_image(GTK_BUTTON(b), icon_image(icon, 16, 0x4a4a4f));
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	gtk_widget_set_can_focus(b, FALSE);
	return b;
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)e; (void)u;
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
	select_source(SRC_RADIO);
}

static GtkWidget *make_empty(void)
{
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "empty");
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
	lcd_tick();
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
		select_source(SRC_RADIO);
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
	gtk_window_set_default_size(GTK_WINDOW(app_window), w >= 600 ? w : 900, h >= 400 ? h : 600);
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

	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(app_window), outer);

	/* The top bar: transport and volume, the display, the views and search. */
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(top), "topbar");
	gtk_container_set_border_width(GTK_CONTAINER(top), 0);
	gtk_widget_set_size_request(top, -1, 64);
	GtkWidget *transport = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
	gtk_widget_set_margin_start(transport, 10);
	gtk_box_pack_start(GTK_BOX(transport), round_button_new("prev", 28, on_prev), FALSE, FALSE, 0);
	play_btn = round_button_new("play", 36, on_play);
	gtk_box_pack_start(GTK_BOX(transport), play_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(transport), round_button_new("next", 28, on_next), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(top), transport, FALSE, FALSE, 0);
	GtkWidget *vol = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
	gtk_widget_set_valign(vol, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_start(vol, 8);
	gtk_box_pack_start(GTK_BOX(vol), icon_image("speaker-low", 13, 0x4a4a4f), FALSE, FALSE, 0);
	volume = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 0.02);
	gtk_scale_set_draw_value(GTK_SCALE(volume), FALSE);
	gtk_widget_set_size_request(volume, 86, -1);
	gtk_widget_set_can_focus(volume, FALSE);
	gtk_range_set_value(GTK_RANGE(volume), player_get_volume());
	g_signal_connect(volume, "value-changed", G_CALLBACK(on_volume), NULL);
	gtk_box_pack_start(GTK_BOX(vol), volume, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(vol), icon_image("speaker-high", 15, 0x4a4a4f), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(top), vol, FALSE, FALSE, 0);
	GtkWidget *lcd = lcd_new();
	gtk_widget_set_margin_top(lcd, 7);
	gtk_widget_set_margin_bottom(lcd, 7);
	gtk_widget_set_margin_start(lcd, 14);
	gtk_widget_set_margin_end(lcd, 14);
	gtk_box_pack_start(GTK_BOX(top), lcd, TRUE, TRUE, 0);
	GtkWidget *views = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(views), "views");
	gtk_style_context_add_class(gtk_widget_get_style_context(views), "linked");
	gtk_widget_set_valign(views, GTK_ALIGN_CENTER);
	static const char *const labels[3] = {"Songs", "Albums", "Covers"};
	GSList *group = NULL;
	for (int i = 0; i < 3; i++) {
		view_btn[i] = gtk_radio_button_new_with_label(group, labels[i]);
		group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(view_btn[i]));
		gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(view_btn[i]), FALSE);
		gtk_widget_set_can_focus(view_btn[i], FALSE);
		gtk_box_pack_start(GTK_BOX(views), view_btn[i], FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(top), views, FALSE, FALSE, 0);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(search), 16);
	gtk_widget_set_valign(search, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_end(search, 10);
	gtk_widget_set_margin_start(search, 8);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_start(GTK_BOX(top), search, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), top, FALSE, FALSE, 0);

	/* The sidebar and what it shows. */
	GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(outer), body, TRUE, TRUE, 0);
	GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(side), "side");
	gtk_widget_set_size_request(side, 184, -1);
	sidebar = gtk_list_box_new();
	gtk_list_box_set_header_func(GTK_LIST_BOX(sidebar), side_header, NULL, NULL);
	g_signal_connect(sidebar, "row-selected", G_CALLBACK(on_side), NULL);
	g_signal_connect(sidebar, "button-press-event", G_CALLBACK(on_side_press), NULL);
	GtkWidget *side_sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side_sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(side_sw), sidebar);
	gtk_box_pack_start(GTK_BOX(side), side_sw, TRUE, TRUE, 0);
	artwork_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(artwork_box), "artwork");
	artwork = gtk_image_new();
	gtk_box_pack_start(GTK_BOX(artwork_box), artwork, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(artwork_box, TRUE);
	gtk_widget_show(artwork);
	gtk_box_pack_end(GTK_BOX(side), artwork_box, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(body), side, FALSE, FALSE, 0);

	stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
	songs = songs_view_new(TRUE);
	g_signal_connect(songs, "button-press-event", G_CALLBACK(on_list_press), NULL);
	gtk_stack_add_named(GTK_STACK(stack), scrolled(songs), "songs");
	albums = albums_view_new();
	g_signal_connect(albums, "button-press-event", G_CALLBACK(on_list_press), NULL);
	gtk_stack_add_named(GTK_STACK(stack), scrolled(albums), "albums");
	covers = covers_new();
	g_signal_connect(covers_song_list(covers), "button-press-event", G_CALLBACK(on_list_press), NULL);
	gtk_stack_add_named(GTK_STACK(stack), covers, "covers");
	radio = radio_view_new();
	gtk_stack_add_named(GTK_STACK(stack), scrolled(radio), "radio");
	cdview = cd_view_new();
	gtk_stack_add_named(GTK_STACK(stack), cdview, "cd");
	empty = make_empty();
	gtk_stack_add_named(GTK_STACK(stack), empty, "empty");
	gtk_box_pack_start(GTK_BOX(body), stack, TRUE, TRUE, 0);

	/* The bottom bar. */
	GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	gtk_style_context_add_class(gtk_widget_get_style_context(bottom), "bottombar");
	gtk_widget_set_size_request(bottom, -1, 30);
	GtkWidget *plus = bar_button("plus", "New Playlist", FALSE);
	g_signal_connect(plus, "clicked", G_CALLBACK(on_new_playlist), NULL);
	gtk_widget_set_margin_start(plus, 8);
	gtk_box_pack_start(GTK_BOX(bottom), plus, FALSE, FALSE, 0);
	shuffle_btn = bar_button("shuffle", "Shuffle", TRUE);
	g_signal_connect(shuffle_btn, "toggled", G_CALLBACK(on_shuffle), NULL);
	gtk_box_pack_start(GTK_BOX(bottom), shuffle_btn, FALSE, FALSE, 0);
	repeat_btn = bar_button("repeat", "Repeat", FALSE);
	g_signal_connect(repeat_btn, "clicked", G_CALLBACK(on_repeat), NULL);
	gtk_box_pack_start(GTK_BOX(bottom), repeat_btn, FALSE, FALSE, 0);
	GtkWidget *gear = bar_button("gear", "More", FALSE);
	g_signal_connect(gear, "clicked", G_CALLBACK(on_action_menu), NULL);
	gtk_box_pack_start(GTK_BOX(bottom), gear, FALSE, FALSE, 0);
	status = gtk_label_new("");
	gtk_style_context_add_class(gtk_widget_get_style_context(status), "status");
	gtk_label_set_ellipsize(GTK_LABEL(status), PANGO_ELLIPSIZE_END);
	gtk_box_set_center_widget(GTK_BOX(bottom), status);
	eject_btn = bar_button("eject", "Eject the CD", FALSE);
	g_signal_connect(eject_btn, "clicked", G_CALLBACK(on_eject), NULL);
	gtk_widget_set_margin_end(eject_btn, 8);
	gtk_widget_set_no_show_all(eject_btn, TRUE);
	gtk_box_pack_end(GTK_BOX(bottom), eject_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), bottom, FALSE, FALSE, 0);

	show_shuffle_repeat();
	gtk_widget_show_all(app_window);
	fill_sidebar();
	int vi = 0;
	for (int i = 0; i < 3; i++)
		if (!strcmp(view, VIEWS[i]))
			vi = i;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(view_btn[vi]), TRUE);
	for (int i = 0; i < 3; i++)
		g_signal_connect(view_btn[i], "toggled", G_CALLBACK(on_view), (gpointer)VIEWS[i]);
	select_source(SRC_MUSIC);
	refresh();
	ui_status(NULL);
	gtk_widget_grab_focus(songs);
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
	if (start_view && !strcmp(start_view, "radio"))
		select_source(SRC_RADIO);
	else if (start_view)
		ui_select_view(start_view);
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
			g_print("Usage: g4-music [FILE...] [--library DIR] [--view songs|albums|covers|radio] [--play]"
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
	g_autofree char *v = g_key_file_get_string(settings, "Music", "view", NULL);
	view = g_strdup(v && (!strcmp(v, "albums") || !strcmp(v, "covers")) ? v : "songs");
	if (start_view && strcmp(start_view, "radio")) {
		g_free(view);
		view = g_strdup(!strcmp(start_view, "albums") || !strcmp(start_view, "covers") ? start_view : "songs");
	}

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
