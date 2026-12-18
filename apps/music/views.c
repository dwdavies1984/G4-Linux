/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The song tables: the Songs list (columns to sort by, rows striped in the theme's colours,
 * the song playing in bold with a speaker beside it), and an album's songs (on its page
 * and on the Artists page: number, name, the artist only when they differ, and time, the
 * numbers and times in grey, no headings).
 */
#include "music.h"

enum { C_NOW, C_NUM, C_NAME, C_TIME, C_ARTIST, C_ALBUM, C_GENRE, C_PLAYS };

/* The rows' two colours: the theme's content and every-other-row colours (g4_content,
 * g4_row_alt), Light or Dark, read again whenever the theme changes. (Until then, Light's.) */
static GdkRGBA stripe_a = {1, 1, 1, 1}, stripe_b = {0xf4 / 255.0, 0xf5 / 255.0, 0xf5 / 255.0, 1};

static void on_songs_style(GtkWidget *v, gpointer u)
{
	(void)u;
	GtkStyleContext *sc = gtk_widget_get_style_context(v);
	GdkRGBA a, b;
	if (gtk_style_context_lookup_color(sc, "g4_content", &a) || gtk_style_context_lookup_color(sc, "theme_base_color", &a))
		stripe_a = a;
	if (gtk_style_context_lookup_color(sc, "g4_row_alt", &b))
		stripe_b = b;
	else {
		/* (another theme: a touch of its text colour over its base) */
		GdkRGBA fg;
		gtk_style_context_get_color(sc, GTK_STATE_FLAG_NORMAL, &fg);
		stripe_b = (GdkRGBA){stripe_a.red * .96 + fg.red * .04, stripe_a.green * .96 + fg.green * .04,
				     stripe_a.blue * .96 + fg.blue * .04, 1};
	}
	gtk_widget_queue_draw(v);
}
static GdkPixbuf *speaker;
static PangoAttrList *grey;        /* numbers and times: the words' colour, fainter (white when chosen) */

static Track *row_track(GtkTreeModel *m, GtkTreeIter *it)
{
	Track *t = NULL;
	gtk_tree_model_get(m, it, 0, &t, -1);
	return t;
}

static gboolean is_playing(Track *t)
{
	return player_track && t && (player_track == t || !strcmp(player_track->path, t->path));
}

static void cell(GtkTreeViewColumn *col, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer data)
{
	int which = GPOINTER_TO_INT(data);
	Track *t = row_track(m, it);
	if (!t)
		return;
	GtkTreePath *p = gtk_tree_model_get_path(m, it);
	int row = gtk_tree_path_get_indices(p)[0];
	gtk_tree_path_free(p);
	g_object_set(r, "cell-background-rgba", row & 1 ? &stripe_b : &stripe_a, NULL);
	if (which == C_NOW) {
		g_object_set(r, "pixbuf", is_playing(t) ? speaker : NULL, NULL);
		return;
	}
	char buf[32];
	const char *s = NULL;
	switch (which) {
	case C_NUM:
		if (t->number)
			g_snprintf(buf, sizeof buf, "%d", t->number), s = buf;
		break;
	case C_NAME: s = t->title; break;
	case C_TIME:
		if (t->length > 0) {
			if (t->length >= 3600)
				g_snprintf(buf, sizeof buf, "%d:%02d:%02d", t->length / 3600, t->length / 60 % 60, t->length % 60);
			else
				g_snprintf(buf, sizeof buf, "%d:%02d", t->length / 60, t->length % 60);
			s = buf;
		}
		break;
	case C_ARTIST: s = t->artist; break;
	case C_ALBUM: s = t->album; break;
	case C_GENRE: s = t->genre; break;
	case C_PLAYS:
		if (t->plays)
			g_snprintf(buf, sizeof buf, "%d", t->plays), s = buf;
		break;
	}
	g_object_set(r, "text", s ? s : "", "weight", is_playing(t) ? 700 : 400, NULL);
	if (g_object_get_data(G_OBJECT(col), "grey"))
		g_object_set(r, "attributes", grey, NULL);
}

static int cmp_album_order(const Track *a, const Track *b)
{
	int c = strcmp(a->k_artist, b->k_artist);
	if (!c)
		c = strcmp(a->k_album, b->k_album);
	if (!c)
		c = a->disc - b->disc;
	if (!c)
		c = a->number - b->number;
	if (!c)
		c = strcmp(a->k_title, b->k_title);
	return c;
}

static int sort_fn(GtkTreeModel *m, GtkTreeIter *ia, GtkTreeIter *ib, gpointer data)
{
	Track *a = row_track(m, ia), *b = row_track(m, ib);
	if (!a || !b)
		return 0;
	int c = 0;
	switch (GPOINTER_TO_INT(data)) {
	case C_NUM: c = a->disc - b->disc; if (!c) c = a->number - b->number; break;
	case C_NAME: c = strcmp(a->k_title, b->k_title); break;
	case C_TIME: c = a->length - b->length; break;
	case C_ARTIST: return cmp_album_order(a, b);
	case C_ALBUM:
		c = strcmp(a->k_album, b->k_album);
		if (!c)
			c = a->disc - b->disc;
		if (!c)
			c = a->number - b->number;
		break;
	case C_GENRE: c = strcmp(a->k_genre, b->k_genre); break;
	case C_PLAYS: c = a->plays - b->plays; break;
	}
	return c ? c : cmp_album_order(a, b);
}

static void on_activated(GtkTreeView *v, GtkTreePath *path, GtkTreeViewColumn *col, gpointer u)
{
	(void)col; (void)u;
	g_autoptr(GPtrArray) all = songs_view_tracks(GTK_WIDGET(v));
	int i = gtk_tree_path_get_indices(path)[0];
	player_play_list(all, i);
}

static GtkTreeViewColumn *column(GtkWidget *view, const char *title, int which, int width, gboolean expand, float xalign)
{
	GtkCellRenderer *r;
	if (which == C_NOW) {
		r = gtk_cell_renderer_pixbuf_new();
	} else {
		r = gtk_cell_renderer_text_new();
		g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_END, "xalign", xalign, NULL);
		gtk_cell_renderer_set_padding(r, 4, 1);
	}
	GtkTreeViewColumn *c = gtk_tree_view_column_new();
	gtk_tree_view_column_set_title(c, title);
	gtk_tree_view_column_pack_start(c, r, TRUE);
	gtk_tree_view_column_set_cell_data_func(c, r, cell, GINT_TO_POINTER(which), NULL);
	gtk_tree_view_column_set_sizing(c, GTK_TREE_VIEW_COLUMN_FIXED);
	gtk_tree_view_column_set_fixed_width(c, width);
	gtk_tree_view_column_set_resizable(c, which != C_NOW);
	gtk_tree_view_column_set_expand(c, expand);
	gtk_tree_view_column_set_alignment(c, xalign);
	if (which != C_NOW) {
		gtk_tree_view_column_set_sort_column_id(c, which);
		gtk_tree_view_column_set_clickable(c, TRUE);
	}
	gtk_tree_view_append_column(GTK_TREE_VIEW(view), c);
	return c;
}

static GdkPixbuf *make_speaker(void)
{
	cairo_surface_t *s = ui_icon("speaker", 14, 0.04, 0.47, 0.94);
	GdkPixbuf *p = gdk_pixbuf_get_from_surface(s, 0, 0, cairo_image_surface_get_width(s), cairo_image_surface_get_height(s));
	cairo_surface_destroy(s);
	return p;
}

GtkWidget *songs_view_new(gboolean full)
{
	if (!speaker)
		speaker = make_speaker();
	if (!grey) {
		grey = pango_attr_list_new();
		pango_attr_list_insert(grey, pango_attr_foreground_alpha_new(0.55 * 65535));
	}
	GtkListStore *store = gtk_list_store_new(1, G_TYPE_POINTER);
	for (int i = C_NUM; i <= C_PLAYS; i++)
		gtk_tree_sortable_set_sort_func(GTK_TREE_SORTABLE(store), i, sort_fn, GINT_TO_POINTER(i), NULL);
	GtkWidget *v = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
	g_object_unref(store);
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "songs");
	g_signal_connect(v, "realize", G_CALLBACK(on_songs_style), NULL);
	g_signal_connect(v, "style-updated", G_CALLBACK(on_songs_style), NULL);
	column(v, "", C_NOW, 24, FALSE, 0);
	if (full) {
		column(v, "Name", C_NAME, 200, TRUE, 0);
		column(v, "Time", C_TIME, 52, FALSE, 1);
		column(v, "Artist", C_ARTIST, 150, FALSE, 0);
		column(v, "Album", C_ALBUM, 150, FALSE, 0);
		column(v, "Genre", C_GENRE, 88, FALSE, 0);
		column(v, "Plays", C_PLAYS, 62, FALSE, 1);
		gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(store), C_ARTIST, GTK_SORT_ASCENDING);
	} else {
		column(v, "#", C_NUM, 34, FALSE, 1);
		column(v, "Name", C_NAME, 240, TRUE, 0);
		column(v, "Time", C_TIME, 52, FALSE, 1);
		column(v, "Artist", C_ARTIST, 170, FALSE, 0);
		column(v, "Plays", C_PLAYS, 62, FALSE, 1);
		gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(store), C_NUM, GTK_SORT_ASCENDING);
	}
	gtk_tree_view_set_fixed_height_mode(GTK_TREE_VIEW(v), TRUE);
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(v), FALSE);
	gtk_tree_selection_set_mode(gtk_tree_view_get_selection(GTK_TREE_VIEW(v)), GTK_SELECTION_MULTIPLE);
	g_signal_connect(v, "row-activated", G_CALLBACK(on_activated), NULL);
	return v;
}

void songs_view_set(GtkWidget *v, GPtrArray *tracks)
{
	GtkTreeView *tv = GTK_TREE_VIEW(v);
	GtkListStore *store = GTK_LIST_STORE(gtk_tree_view_get_model(tv));
	int id;
	GtkSortType order;
	gtk_tree_sortable_get_sort_column_id(GTK_TREE_SORTABLE(store), &id, &order);
	g_object_ref(store);
	gtk_tree_view_set_model(tv, NULL);
	gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(store), GTK_TREE_SORTABLE_UNSORTED_SORT_COLUMN_ID, order);
	gtk_list_store_clear(store);
	for (guint i = 0; tracks && i < tracks->len; i++)
		gtk_list_store_insert_with_values(store, NULL, -1, 0, tracks->pdata[i], -1);
	if (id >= 0)
		gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(store), id, order);
	gtk_tree_view_set_model(tv, GTK_TREE_MODEL(store));
	g_object_unref(store);
}

GPtrArray *songs_view_tracks(GtkWidget *v)
{
	GtkTreeModel *m = gtk_tree_view_get_model(GTK_TREE_VIEW(v));
	GPtrArray *a = g_ptr_array_new();
	GtkTreeIter it;
	for (gboolean ok = m && gtk_tree_model_get_iter_first(m, &it); ok; ok = gtk_tree_model_iter_next(m, &it))
		g_ptr_array_add(a, row_track(m, &it));
	return a;
}

void songs_view_select_track(GtkWidget *v, Track *t)
{
	GtkTreeModel *m = gtk_tree_view_get_model(GTK_TREE_VIEW(v));
	GtkTreeIter it;
	for (gboolean ok = m && gtk_tree_model_get_iter_first(m, &it); ok; ok = gtk_tree_model_iter_next(m, &it)) {
		Track *r = row_track(m, &it);
		if (r == t || (r && t && !strcmp(r->path, t->path))) {
			GtkTreePath *p = gtk_tree_model_get_path(m, &it);
			gtk_tree_selection_unselect_all(gtk_tree_view_get_selection(GTK_TREE_VIEW(v)));
			gtk_tree_selection_select_path(gtk_tree_view_get_selection(GTK_TREE_VIEW(v)), p);
			gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(v), p, NULL, TRUE, 0.4, 0);
			gtk_tree_path_free(p);
			return;
		}
	}
}

/* An album's songs: the speaker, number, name, artist (hidden unless the album's songs have
 * several), time; no headings, in album order. */
GtkWidget *songs_view_new_album(void)
{
	GtkWidget *v = songs_view_new(FALSE);
	GList *cols = gtk_tree_view_get_columns(GTK_TREE_VIEW(v));
	for (GList *c = cols; c; c = c->next)
		gtk_tree_view_remove_column(GTK_TREE_VIEW(v), c->data);
	g_list_free(cols);
	column(v, "", C_NOW, 22, FALSE, 0);
	GtkTreeViewColumn *n = column(v, "", C_NUM, 30, FALSE, 1);
	g_object_set_data(G_OBJECT(n), "grey", GINT_TO_POINTER(1));
	column(v, "", C_NAME, 110, TRUE, 0);
	GtkTreeViewColumn *a = column(v, "", C_ARTIST, 150, FALSE, 0);
	gtk_tree_view_column_set_visible(a, FALSE);
	g_object_set_data(G_OBJECT(v), "artist-column", a);
	GtkTreeViewColumn *t = column(v, "", C_TIME, 64, FALSE, 1);
	g_object_set_data(G_OBJECT(t), "grey", GINT_TO_POINTER(1));
	cols = gtk_tree_view_get_columns(GTK_TREE_VIEW(v));
	for (GList *l = cols; l; l = l->next) {
		gtk_tree_view_column_set_clickable(l->data, FALSE);
		gtk_tree_view_column_set_resizable(l->data, FALSE);
	}
	g_list_free(cols);
	gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(v), FALSE);
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "album-songs");
	return v;
}

void songs_view_show_artist(GtkWidget *v, gboolean on)
{
	GtkTreeViewColumn *a = g_object_get_data(G_OBJECT(v), "artist-column");
	if (a)
		gtk_tree_view_column_set_visible(a, on);
}
