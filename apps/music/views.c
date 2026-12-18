/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The Songs list (columns to sort by, rows striped in the theme's colours, the song playing
 * in bold with a speaker beside it) and the Albums grid (each album's cover, title
 * and artist; covers load a few at a time, so a big library opens at once).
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
	(void)col;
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

/* ---- Albums ---- */

#define THUMB 136

enum { A_PIX, A_TEXT, A_ALBUM, A_LOADED };

static GdkPixbuf *placeholder;

static GdkPixbuf *make_placeholder(void)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, THUMB, THUMB);
	cairo_t *cr = cairo_create(s);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, THUMB);
	cairo_pattern_add_color_stop_rgb(g, 0, 0.88, 0.89, 0.91);
	cairo_pattern_add_color_stop_rgb(g, 1, 0.75, 0.77, 0.80);
	cairo_set_source(cr, g);
	cairo_paint(cr);
	cairo_pattern_destroy(g);
	cairo_surface_t *note = ui_icon("note", 64, 1, 1, 1);
	cairo_set_source_surface(cr, note, (THUMB - 64) / 2.0, (THUMB - 64) / 2.0);
	cairo_paint_with_alpha(cr, 0.9);
	cairo_surface_destroy(note);
	cairo_destroy(cr);
	GdkPixbuf *p = gdk_pixbuf_get_from_surface(s, 0, 0, THUMB, THUMB);
	cairo_surface_destroy(s);
	return p;
}

static GdkPixbuf *thumb_for(Album *a)
{
	if (!a->cover)
		return NULL;
	GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(a->cover, THUMB - 2, THUMB - 2, FALSE, NULL);
	if (!p)
		return NULL;
	/* A hairline frame, as covers had. */
	GdkPixbuf *framed = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, THUMB, THUMB);
	gdk_pixbuf_fill(framed, 0xc8c9cdff);
	gdk_pixbuf_copy_area(p, 0, 0, THUMB - 2, THUMB - 2, framed, 1, 1);
	g_object_unref(p);
	return framed;
}

static gboolean load_some(gpointer data)
{
	GtkWidget *v = data;
	GtkTreeModel *m = gtk_icon_view_get_model(GTK_ICON_VIEW(v));
	GtkTreeIter it;
	int done = 0;
	/* Those on screen first. */
	GtkTreePath *start = NULL, *end = NULL;
	if (gtk_icon_view_get_visible_range(GTK_ICON_VIEW(v), &start, &end)) {
		for (gboolean ok = gtk_tree_model_get_iter(m, &it, start); ok && done < 3; ok = gtk_tree_model_iter_next(m, &it)) {
			gboolean loaded;
			Album *a;
			gtk_tree_model_get(m, &it, A_ALBUM, &a, A_LOADED, &loaded, -1);
			if (!loaded) {
				g_autoptr(GdkPixbuf) p = thumb_for(a);
				gtk_list_store_set(GTK_LIST_STORE(m), &it, A_PIX, p ? p : placeholder, A_LOADED, TRUE, -1);
				done++;
			}
			GtkTreePath *here = gtk_tree_model_get_path(m, &it);
			int past = gtk_tree_path_compare(here, end);
			gtk_tree_path_free(here);
			if (past >= 0)
				break;
		}
		gtk_tree_path_free(start);
		gtk_tree_path_free(end);
	}
	for (gboolean ok = gtk_tree_model_get_iter_first(m, &it); ok && done < 3; ok = gtk_tree_model_iter_next(m, &it)) {
		gboolean loaded;
		Album *a;
		gtk_tree_model_get(m, &it, A_ALBUM, &a, A_LOADED, &loaded, -1);
		if (!loaded) {
			g_autoptr(GdkPixbuf) p = thumb_for(a);
			gtk_list_store_set(GTK_LIST_STORE(m), &it, A_PIX, p ? p : placeholder, A_LOADED, TRUE, -1);
			done++;
		}
	}
	if (done)
		return G_SOURCE_CONTINUE;
	g_object_set_data(G_OBJECT(v), "loader", NULL);
	return G_SOURCE_REMOVE;
}

static void load_later(GtkWidget *v)
{
	if (g_object_get_data(G_OBJECT(v), "loader"))
		return;
	guint id = g_timeout_add(15, load_some, v);
	g_object_set_data(G_OBJECT(v), "loader", GUINT_TO_POINTER(id));
}

static void on_album_activated(GtkIconView *v, GtkTreePath *p, gpointer u)
{
	(void)u;
	GtkTreeModel *m = gtk_icon_view_get_model(v);
	GtkTreeIter it;
	Album *a = NULL;
	if (gtk_tree_model_get_iter(m, &it, p))
		gtk_tree_model_get(m, &it, A_ALBUM, &a, -1);
	if (a)
		ui_play_album(a, 0);
}

static void on_albums_destroy(GtkWidget *v, gpointer u)
{
	(void)u;
	guint id = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(v), "loader"));
	if (id)
		g_source_remove(id);
}

GtkWidget *albums_view_new(void)
{
	if (!placeholder)
		placeholder = make_placeholder();
	GtkListStore *store = gtk_list_store_new(4, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_POINTER, G_TYPE_BOOLEAN);
	GtkWidget *v = gtk_icon_view_new_with_model(GTK_TREE_MODEL(store));
	g_object_unref(store);
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "albums");
	gtk_icon_view_set_item_width(GTK_ICON_VIEW(v), THUMB + 12);
	gtk_icon_view_set_item_padding(GTK_ICON_VIEW(v), 6);
	gtk_icon_view_set_column_spacing(GTK_ICON_VIEW(v), 14);
	gtk_icon_view_set_row_spacing(GTK_ICON_VIEW(v), 12);
	gtk_icon_view_set_margin(GTK_ICON_VIEW(v), 18);
	gtk_icon_view_set_selection_mode(GTK_ICON_VIEW(v), GTK_SELECTION_SINGLE);
	gtk_icon_view_set_activate_on_single_click(GTK_ICON_VIEW(v), FALSE);
	GtkCellRenderer *pix = gtk_cell_renderer_pixbuf_new();
	gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(v), pix, FALSE);
	gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(v), pix, "pixbuf", A_PIX);
	GtkCellRenderer *txt = gtk_cell_renderer_text_new();
	g_object_set(txt, "ellipsize", PANGO_ELLIPSIZE_END, "xalign", 0.5, "alignment", PANGO_ALIGN_CENTER,
		     "width", THUMB + 4, NULL);
	gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(v), txt, FALSE);
	gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(v), txt, "markup", A_TEXT);
	g_signal_connect(v, "item-activated", G_CALLBACK(on_album_activated), NULL);
	g_signal_connect(v, "destroy", G_CALLBACK(on_albums_destroy), NULL);
	return v;
}

void albums_view_set(GtkWidget *v, GPtrArray *albums)
{
	GtkListStore *store = GTK_LIST_STORE(gtk_icon_view_get_model(GTK_ICON_VIEW(v)));
	g_object_ref(store);
	gtk_icon_view_set_model(GTK_ICON_VIEW(v), NULL);
	gtk_list_store_clear(store);
	for (guint i = 0; albums && i < albums->len; i++) {
		Album *a = albums->pdata[i];
		g_autofree char *m = g_markup_printf_escaped("<span weight='600'>%s</span>\n<span alpha='60%%'>%s</span>",
							     a->title, a->artist);
		gtk_list_store_insert_with_values(store, NULL, -1, A_PIX, placeholder, A_TEXT, m, A_ALBUM, a, A_LOADED,
						  a->cover == NULL, -1);
	}
	gtk_icon_view_set_model(GTK_ICON_VIEW(v), GTK_TREE_MODEL(store));
	g_object_unref(store);
	load_later(v);
}

void albums_view_cover_changed(GtkWidget *v, Album *a)
{
	GtkTreeModel *m = gtk_icon_view_get_model(GTK_ICON_VIEW(v));
	GtkTreeIter it;
	for (gboolean ok = m && gtk_tree_model_get_iter_first(m, &it); ok; ok = gtk_tree_model_iter_next(m, &it)) {
		Album *r;
		gtk_tree_model_get(m, &it, A_ALBUM, &r, -1);
		if (r == a) {
			gtk_list_store_set(GTK_LIST_STORE(m), &it, A_LOADED, FALSE, -1);
			load_later(v);
			return;
		}
	}
}

Album *albums_view_selected(GtkWidget *v)
{
	GList *sel = gtk_icon_view_get_selected_items(GTK_ICON_VIEW(v));
	Album *a = NULL;
	if (sel) {
		GtkTreeModel *m = gtk_icon_view_get_model(GTK_ICON_VIEW(v));
		GtkTreeIter it;
		if (gtk_tree_model_get_iter(m, &it, sel->data))
			gtk_tree_model_get(m, &it, A_ALBUM, &a, -1);
	}
	g_list_free_full(sel, (GDestroyNotify)gtk_tree_path_free);
	return a;
}
