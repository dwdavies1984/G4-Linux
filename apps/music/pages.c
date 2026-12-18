/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Two pages of the library:
 *
 * An album's page, opened from the Albums grid (or Recently Added, Artists, Show Current
 * Song): a way back at the top; the artwork, large, beside the title, the artist in the
 * accent, its genre and year in small capitals, Play and Shuffle; its songs (number, name,
 * the artist only on a compilation, time); and how many songs and how long, below them.
 *
 * Artists: the artists down the left, each with a round mark of their initials; the one
 * chosen on the right, with each of their albums: its artwork (a click opens its page),
 * title, genre and year, and its songs.
 */
#include "music.h"
#include <math.h>

/* "48 minutes", "1 hour 5 minutes", "3.6 hours", "2.1 days" */
char *nice_length(gint64 secs)
{
	if (secs >= 86400 * 2)
		return g_strdup_printf("%.1f days", secs / 86400.0);
	if (secs >= 3600 * 2)
		return g_strdup_printf("%.1f hours", secs / 3600.0);
	if (secs >= 3600) {
		gint64 m = (secs - 3600 + 30) / 60;
		return m ? g_strdup_printf("1 hour %" G_GINT64_FORMAT " minute%s", m, m == 1 ? "" : "s") : g_strdup("1 hour");
	}
	if (secs >= 60) {
		gint64 m = (secs + 30) / 60;
		return g_strdup_printf("%" G_GINT64_FORMAT " minute%s", m, m == 1 ? "" : "s");
	}
	return g_strdup_printf("%" G_GINT64_FORMAT " second%s", secs, secs == 1 ? "" : "s");
}

static char *songs_and_length(GPtrArray *tracks)
{
	gint64 secs = 0;
	for (guint i = 0; i < tracks->len; i++)
		secs += ((Track *)tracks->pdata[i])->length;
	g_autofree char *len = nice_length(secs);
	return g_strdup_printf("%u song%s, %s", tracks->len, tracks->len == 1 ? "" : "s", len);
}

static gboolean several_artists(Album *a)
{
	for (guint i = 1; i < a->tracks->len; i++)
		if (g_strcmp0(((Track *)a->tracks->pdata[i])->artist, ((Track *)a->tracks->pdata[0])->artist))
			return TRUE;
	return FALSE;
}

static char *genre_year(Album *a)
{
	g_autofree char *g = a->genre && *a->genre ? g_utf8_strup(a->genre, -1) : NULL;
	if (g && a->year > 0)
		return g_strdup_printf("%s · %d", g, a->year);
	if (a->year > 0)
		return g_strdup_printf("%d", a->year);
	return g_strdup(g ? g : "");
}

static GtkWidget *label(const char *text, const char *cls, float xalign)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), xalign);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	if (cls)
		gtk_style_context_add_class(gtk_widget_get_style_context(l), cls);
	return l;
}

static gboolean on_list_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type == GDK_BUTTON_PRESS && e->button == 3) {
		ui_song_menu(w, (GdkEvent *)e);
		return TRUE;
	}
	return FALSE;
}

/* ---- An album's page ---- */

typedef struct {
	GtkWidget *sw, *back, *art, *title, *artist, *info, *list, *foot;
	Album *album;
} AlbumPage;

static AlbumPage *ap_of(GtkWidget *w)
{
	return g_object_get_data(G_OBJECT(w), "album-page");
}

static void on_back(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	ui_back();
}

static void on_play(GtkButton *b, AlbumPage *p)
{
	(void)b;
	if (p->album)
		ui_play_album(p->album, 0);
}

static void on_shuffle(GtkButton *b, AlbumPage *p)
{
	(void)b;
	if (p->album)
		ui_shuffle_album(p->album);
}

static gboolean on_pill_glyph(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	GtkStyleContext *sc = gtk_widget_get_style_context(gtk_widget_get_parent(gtk_widget_get_parent(w)));
	GdkRGBA c;
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &c);
	gdk_cairo_set_source_rgba(cr, &c);
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	glyph_draw(cr, g_object_get_data(G_OBJECT(w), "glyph"), W / 2.0, H / 2.0, 11);
	return FALSE;
}

static GtkWidget *pill(const char *glyph, const char *text, GCallback cb, gpointer data)
{
	GtkWidget *b = gtk_button_new();
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, 12, 12);
	gtk_widget_set_valign(d, GTK_ALIGN_CENTER);
	g_object_set_data(G_OBJECT(d), "glyph", (gpointer)glyph);
	g_signal_connect(d, "draw", G_CALLBACK(on_pill_glyph), NULL);
	gtk_box_pack_start(GTK_BOX(h), d, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(h), gtk_label_new(text), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(b), h);
	gtk_style_context_add_class(gtk_widget_get_style_context(b), "pill");
	g_signal_connect(b, "clicked", cb, data);
	return b;
}

GtkWidget *album_page_new(void)
{
	AlbumPage *p = g_new0(AlbumPage, 1);
	p->sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(p->sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_style_context_add_class(gtk_widget_get_style_context(p->sw), "g4-content");
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "album-page");
	gtk_container_add(GTK_CONTAINER(p->sw), v);

	p->back = gtk_button_new_with_label("‹ Albums");
	gtk_style_context_add_class(gtk_widget_get_style_context(p->back), "back");
	gtk_widget_set_halign(p->back, GTK_ALIGN_START);
	gtk_widget_set_can_focus(p->back, FALSE);
	g_signal_connect(p->back, "clicked", G_CALLBACK(on_back), NULL);
	gtk_box_pack_start(GTK_BOX(v), p->back, FALSE, FALSE, 0);

	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
	gtk_style_context_add_class(gtk_widget_get_style_context(head), "album-head");
	p->art = art_view_new(200);
	gtk_box_pack_start(GTK_BOX(head), p->art, FALSE, FALSE, 0);
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_valign(words, GTK_ALIGN_END);
	p->title = label("", "g4-large-title", 0);
	gtk_label_set_ellipsize(GTK_LABEL(p->title), PANGO_ELLIPSIZE_NONE);
	gtk_label_set_line_wrap(GTK_LABEL(p->title), TRUE);
	gtk_label_set_lines(GTK_LABEL(p->title), 2);
	gtk_label_set_max_width_chars(GTK_LABEL(p->title), 30);
	p->artist = label("", "album-artist", 0);
	p->info = label("", "album-info", 0);
	gtk_box_pack_start(GTK_BOX(words), p->title, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), p->artist, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), p->info, FALSE, FALSE, 4);
	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_widget_set_margin_top(buttons, 14);
	gtk_box_pack_start(GTK_BOX(buttons), pill("play", "Play", G_CALLBACK(on_play), p), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(buttons), pill("shuffle", "Shuffle", G_CALLBACK(on_shuffle), p), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), buttons, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(head), words, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(v), head, FALSE, FALSE, 0);

	p->list = songs_view_new_album();
	g_signal_connect(p->list, "button-press-event", G_CALLBACK(on_list_press), NULL);
	gtk_box_pack_start(GTK_BOX(v), p->list, FALSE, FALSE, 0);
	p->foot = label("", "album-foot", 0);
	gtk_box_pack_start(GTK_BOX(v), p->foot, FALSE, FALSE, 0);
	g_object_set_data_full(G_OBJECT(p->sw), "album-page", p, g_free);
	gtk_widget_show_all(p->sw);
	return p->sw;
}

void album_page_set(GtkWidget *page, Album *a, const char *back)
{
	AlbumPage *p = ap_of(page);
	p->album = a;
	g_autofree char *b = g_strdup_printf("‹ %s", back ? back : "Albums");
	gtk_button_set_label(GTK_BUTTON(p->back), b);
	art_view_set(p->art, a);
	if (!a) {
		songs_view_set(p->list, NULL);
		return;
	}
	gtk_label_set_text(GTK_LABEL(p->title), a->title);
	gtk_label_set_text(GTK_LABEL(p->artist), a->artist);
	g_autofree char *gy = genre_year(a), *foot = songs_and_length(a->tracks);
	gtk_label_set_text(GTK_LABEL(p->info), gy);
	gtk_widget_set_visible(p->info, *gy != 0);
	gtk_label_set_text(GTK_LABEL(p->foot), foot);
	songs_view_show_artist(p->list, several_artists(a));
	songs_view_set(p->list, a->tracks);
	gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(page)), 0);
}

Album *album_page_album(GtkWidget *page)
{
	return ap_of(page)->album;
}

GtkWidget *album_page_list(GtkWidget *page)
{
	return ap_of(page)->list;
}

void album_page_select(GtkWidget *page, Track *t)
{
	songs_view_select_track(ap_of(page)->list, t);
}

/* ---- Artists ---- */

typedef struct {
	GtkWidget *box, *list, *sw, *detail;
	GHashTable *albums;          /* artist -> GPtrArray of Album* */
	char *chosen;
	GtkWidget *focus;            /* the song list last clicked */
	Album *focus_album;
	GPtrArray *views;            /* the art views and lists shown, to draw again */
	gboolean filling;
} Artists;

static Artists *ar;

static gboolean on_mark_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	const char *name = g_object_get_data(G_OBJECT(w), "name");
	int s = gtk_widget_get_allocated_height(w);
	GdkRGBA ink;
	ui_colour(w, "g4_text", &ink, 0x1d1d1f);
	cairo_arc(cr, s / 2.0, s / 2.0, s / 2.0, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, ink.red, ink.green, ink.blue, 0.32);
	cairo_fill(cr);
	/* the initials: the first letters of the first two words (after "The") */
	char ini[16] = "";
	int n = 0;
	g_auto(GStrv) words = g_strsplit(name ? name : "", " ", -1);
	for (int i = 0; words[i] && n < 2; i++) {
		if (!*words[i] || (!g_ascii_strcasecmp(words[i], "the") && words[i + 1]))
			continue;
		gunichar c = g_unichar_toupper(g_utf8_get_char(words[i]));
		if (!g_unichar_isalnum(c))
			continue;
		n++;
		g_unichar_to_utf8(c, ini + strlen(ini));
	}
	PangoLayout *l = gtk_widget_create_pango_layout(w, ini);
	PangoFontDescription *d = pango_font_description_from_string("Inter Semi-Bold");
	pango_font_description_set_absolute_size(d, s * 0.40 * PANGO_SCALE);
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	int tw, th;
	pango_layout_get_pixel_size(l, &tw, &th);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_move_to(cr, (s - tw) / 2.0, (s - th) / 2.0);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return FALSE;
}

static GtkWidget *artist_row(const char *name)
{
	GtkWidget *r = gtk_list_box_row_new();
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
	GtkWidget *mark = gtk_drawing_area_new();
	gtk_widget_set_size_request(mark, 28, 28);
	gtk_widget_set_valign(mark, GTK_ALIGN_CENTER);
	g_object_set_data_full(G_OBJECT(mark), "name", g_strdup(name), g_free);
	g_signal_connect(mark, "draw", G_CALLBACK(on_mark_draw), NULL);
	gtk_box_pack_start(GTK_BOX(h), mark, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(h), label(name, NULL, 0), TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(r), h);
	g_object_set_data_full(G_OBJECT(r), "name", g_strdup(name), g_free);
	gtk_widget_show_all(r);
	return r;
}

static gboolean on_art_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	Album *a = g_object_get_data(G_OBJECT(w), "album");
	if (!a || e->type != GDK_BUTTON_PRESS)
		return FALSE;
	if (e->button == 1)
		ui_open_album(a);
	else if (e->button == 3)
		ui_album_menu(a, (GdkEvent *)e);
	return TRUE;
}

static gboolean on_artist_list_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	ar->focus = w;
	ar->focus_album = u;
	return on_list_press(w, e, NULL);
}

static void show_artist(const char *name)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(ar->detail));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_ptr_array_set_size(ar->views, 0);
	ar->focus = NULL;
	ar->focus_album = NULL;
	GPtrArray *albums = name ? g_hash_table_lookup(ar->albums, name) : NULL;
	if (!albums)
		return;
	guint songs = 0;
	for (guint i = 0; i < albums->len; i++)
		songs += ((Album *)albums->pdata[i])->tracks->len;
	gtk_box_pack_start(GTK_BOX(ar->detail), label(name, "g4-large-title", 0), FALSE, FALSE, 0);
	g_autofree char *sub = g_strdup_printf("%u album%s, %u song%s", albums->len, albums->len == 1 ? "" : "s", songs,
					       songs == 1 ? "" : "s");
	gtk_box_pack_start(GTK_BOX(ar->detail), label(sub, "g4-subtitle", 0), FALSE, FALSE, 0);
	for (guint i = 0; i < albums->len; i++) {
		Album *a = albums->pdata[i];
		GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 20);
		gtk_style_context_add_class(gtk_widget_get_style_context(h), "artist-album");
		GtkWidget *ev = gtk_event_box_new();
		gtk_event_box_set_visible_window(GTK_EVENT_BOX(ev), FALSE);
		gtk_widget_set_valign(ev, GTK_ALIGN_START);
		GtkWidget *art = art_view_new(150);
		art_view_set(art, a);
		gtk_container_add(GTK_CONTAINER(ev), art);
		g_object_set_data(G_OBJECT(ev), "album", a);
		g_signal_connect(ev, "button-press-event", G_CALLBACK(on_art_press), NULL);
		g_ptr_array_add(ar->views, art);
		gtk_box_pack_start(GTK_BOX(h), ev, FALSE, FALSE, 0);
		GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
		gtk_box_pack_start(GTK_BOX(v), label(a->title, "artist-album-title", 0), FALSE, FALSE, 0);
		g_autofree char *gy = genre_year(a);
		if (*gy)
			gtk_box_pack_start(GTK_BOX(v), label(gy, "album-info", 0), FALSE, FALSE, 0);
		GtkWidget *list = songs_view_new_album();
		songs_view_show_artist(list, several_artists(a));
		songs_view_set(list, a->tracks);
		gtk_widget_set_margin_top(list, 8);
		g_signal_connect(list, "button-press-event", G_CALLBACK(on_artist_list_press), a);
		g_ptr_array_add(ar->views, list);
		gtk_box_pack_start(GTK_BOX(v), list, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(h), v, TRUE, TRUE, 0);
		gtk_box_pack_start(GTK_BOX(ar->detail), h, FALSE, FALSE, 0);
	}
	gtk_widget_show_all(ar->detail);
	gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(ar->sw)), 0);
}

static void on_artist_selected(GtkListBox *lb, GtkListBoxRow *r, gpointer u)
{
	(void)lb; (void)u;
	if (ar->filling || !r)
		return;
	const char *name = g_object_get_data(G_OBJECT(r), "name");
	g_free(ar->chosen);
	ar->chosen = g_strdup(name);
	show_artist(name);
}

GtkWidget *artists_page_new(void)
{
	ar = g_new0(Artists, 1);
	ar->views = g_ptr_array_new();
	ar->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(ar->box), "g4-content");
	ar->list = gtk_list_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(ar->list), "artists");
	g_signal_connect(ar->list, "row-selected", G_CALLBACK(on_artist_selected), NULL);
	GtkWidget *lsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(lsw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(lsw, 200, -1);
	gtk_container_add(GTK_CONTAINER(lsw), ar->list);
	gtk_box_pack_start(GTK_BOX(ar->box), lsw, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(ar->box), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 0);
	ar->sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(ar->sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	ar->detail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(ar->detail), "artist-page");
	gtk_container_add(GTK_CONTAINER(ar->sw), ar->detail);
	gtk_box_pack_start(GTK_BOX(ar->box), ar->sw, TRUE, TRUE, 0);
	ar->albums = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
	gtk_widget_show_all(ar->box);
	return ar->box;
}

static int by_sort_key(gconstpointer pa, gconstpointer pb)
{
	return strcmp(*(const char *const *)pa + strlen(*(const char *const *)pa) + 1,
		      *(const char *const *)pb + strlen(*(const char *const *)pb) + 1);
}

static int by_year(gconstpointer pa, gconstpointer pb)
{
	const Album *a = *(Album **)pa, *b = *(Album **)pb;
	if (a->year != b->year)
		return a->year - b->year;
	return strcmp(a->k_sort, b->k_sort);
}

void artists_page_set(GtkWidget *page, GPtrArray *tracks)
{
	(void)page;
	g_autoptr(GPtrArray) albums = lib_albums_of(tracks);
	g_hash_table_remove_all(ar->albums);
	for (guint i = 0; i < albums->len; i++) {
		Album *a = albums->pdata[i];
		const char *name = a->artist && *a->artist ? a->artist : "Unknown Artist";
		GPtrArray *l = g_hash_table_lookup(ar->albums, name);
		if (!l)
			g_hash_table_insert(ar->albums, g_strdup(name), l = g_ptr_array_new());
		g_ptr_array_add(l, a);
	}
	/* The names in order of their sort keys ("The" left out), each kept as name\0key */
	GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, ar->albums);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		g_ptr_array_sort(v, by_year);
		g_autofree char *sk = sort_key(k);
		gsize n = strlen(k), m = strlen(sk);
		char *both = g_malloc(n + m + 2);
		memcpy(both, k, n + 1);
		memcpy(both + n + 1, sk, m + 1);
		g_ptr_array_add(names, both);
	}
	g_ptr_array_sort(names, by_sort_key);
	ar->filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(ar->list));
	for (GList *c = kids; c; c = c->next)
		gtk_widget_destroy(c->data);
	g_list_free(kids);
	GtkWidget *pick = NULL, *first = NULL;
	for (guint i = 0; i < names->len; i++) {
		GtkWidget *r = artist_row(names->pdata[i]);
		gtk_container_add(GTK_CONTAINER(ar->list), r);
		if (!first)
			first = r;
		if (!g_strcmp0(names->pdata[i], ar->chosen))
			pick = r;
	}
	g_ptr_array_unref(names);
	ar->filling = FALSE;
	if (!pick)
		pick = first;
	if (pick) {
		gtk_list_box_select_row(GTK_LIST_BOX(ar->list), GTK_LIST_BOX_ROW(pick));
		const char *name = g_object_get_data(G_OBJECT(pick), "name");
		if (g_strcmp0(name, ar->chosen)) {
			g_free(ar->chosen);
			ar->chosen = g_strdup(name);
		}
		show_artist(name);
	} else {
		show_artist(NULL);
	}
}

GtkWidget *artists_page_focus_list(GtkWidget *page)
{
	(void)page;
	return ar ? ar->focus : NULL;
}

Album *artists_page_album(GtkWidget *page)
{
	(void)page;
	if (!ar)
		return NULL;
	if (ar->focus_album)
		return ar->focus_album;
	GPtrArray *l = ar->chosen ? g_hash_table_lookup(ar->albums, ar->chosen) : NULL;
	return l && l->len ? l->pdata[0] : NULL;
}

void pages_cover_changed(Album *a)
{
	(void)a;
	for (guint i = 0; ar && i < ar->views->len; i++)
		gtk_widget_queue_draw(ar->views->pdata[i]);
}

void pages_refresh_rows(void)
{
	for (guint i = 0; ar && i < ar->views->len; i++)
		gtk_widget_queue_draw(ar->views->pdata[i]);
}
