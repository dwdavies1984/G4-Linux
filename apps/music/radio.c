/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Radio, as iTunes listed it: the genres, each opening to its stations, with their
 * bit rate and a word about them. The stations come from radio-browser.info, the
 * directory G4 Linux's Radio uses, kept in stations.json (in
 * /usr/share/g4linux/music, or beside the program, or G4_MUSIC_STATIONS).
 * Double-click one to listen.
 */
#include "music.h"

#ifndef MUSIC_DATADIR
#define MUSIC_DATADIR "/usr/share/g4linux/music"
#endif

enum { R_NAME, R_RATE, R_COMMENT, R_STATION, R_GENRE, R_N };

static GPtrArray *stations;        /* Station*, owned */
static GPtrArray *genres;          /* char*, in order */

static char *stations_file(void)
{
	const char *env = g_getenv("G4_MUSIC_STATIONS");
	if (env && g_file_test(env, G_FILE_TEST_EXISTS))
		return g_strdup(env);
	char *f = g_build_filename(MUSIC_DATADIR, "stations.json", NULL);
	if (g_file_test(f, G_FILE_TEST_EXISTS))
		return f;
	g_free(f);
	g_autofree char *self = g_file_read_link("/proc/self/exe", NULL);
	if (self) {
		g_autofree char *dir = g_path_get_dirname(self);
		f = g_build_filename(dir, "stations.json", NULL);
		if (g_file_test(f, G_FILE_TEST_EXISTS))
			return f;
		g_free(f);
	}
	return NULL;
}

static const char *str(JsonObject *o, const char *k)
{
	return json_object_has_member(o, k) ? json_object_get_string_member_with_default(o, k, NULL) : NULL;
}

static void load(void)
{
	stations = g_ptr_array_new();
	genres = g_ptr_array_new_with_free_func(g_free);
	g_autofree char *f = stations_file();
	g_autoptr(JsonParser) p = json_parser_new();
	if (!f || !json_parser_load_from_file(p, f, NULL)) {
		g_printerr("music: no list of radio stations (stations.json)\n");
		return;
	}
	JsonNode *root = json_parser_get_root(p);
	if (!JSON_NODE_HOLDS_OBJECT(root))
		return;
	JsonObject *r = json_node_get_object(root);
	JsonArray *gs = json_object_has_member(r, "genres") ? json_object_get_array_member(r, "genres") : NULL;
	for (guint i = 0; gs && i < json_array_get_length(gs); i++) {
		JsonObject *g = json_array_get_object_element(gs, i);
		const char *genre = g ? str(g, "genre") : NULL;
		JsonArray *list = genre && json_object_has_member(g, "stations") ? json_object_get_array_member(g, "stations") : NULL;
		if (!list)
			continue;
		g_ptr_array_add(genres, g_strdup(genre));
		for (guint k = 0; k < json_array_get_length(list); k++) {
			JsonObject *s = json_array_get_object_element(list, k);
			if (!s || !str(s, "name") || !str(s, "url"))
				continue;
			Station *st = g_new0(Station, 1);
			st->name = g_strdup(str(s, "name"));
			st->url = g_strdup(str(s, "url"));
			st->fallback = g_strdup(str(s, "fallback"));
			st->codec = g_strdup(str(s, "codec"));
			st->comment = g_strdup(str(s, "comment"));
			st->uuid = g_strdup(str(s, "uuid"));
			st->genre = g_strdup(genre);
			st->bitrate = json_object_has_member(s, "bitrate") ? json_object_get_int_member(s, "bitrate") : 0;
			g_ptr_array_add(stations, st);
		}
	}
}

static void cell(GtkTreeViewColumn *col, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer data)
{
	(void)col;
	int which = GPOINTER_TO_INT(data);
	Station *s = NULL;
	char *text = NULL;
	gboolean genre;
	gtk_tree_model_get(m, it, which, &text, R_STATION, &s, R_GENRE, &genre, -1);
	gboolean now = s && player_station && !g_strcmp0(player_station->url, s->url);
	g_object_set(r, "text", text ? text : "", "weight", genre || now ? 700 : 400, NULL);
	if (which == R_NAME) {
		GdkRGBA accent = {.04, .47, .94, 1};   /* (the accent, as the theme has it: Light, Dark, any colour) */
		if (now)
			gtk_style_context_lookup_color(gtk_widget_get_style_context(gtk_tree_view_column_get_tree_view(col)), "g4_accent",
						       &accent);
		g_object_set(r, "foreground-rgba", now ? &accent : NULL, NULL);
	}
	g_free(text);
}

static void on_row(GtkTreeView *v, GtkTreePath *p, GtkTreeViewColumn *c, gpointer u)
{
	(void)c; (void)u;
	GtkTreeModel *m = gtk_tree_view_get_model(v);
	GtkTreeIter it;
	if (!gtk_tree_model_get_iter(m, &it, p))
		return;
	Station *s = NULL;
	gtk_tree_model_get(m, &it, R_STATION, &s, -1);
	if (s)
		player_play_station(s);
	else if (gtk_tree_view_row_expanded(v, p))
		gtk_tree_view_collapse_row(v, p);
	else
		gtk_tree_view_expand_row(v, p, FALSE);
}

static void fill(GtkWidget *v, const char *filter)
{
	GtkTreeStore *store = GTK_TREE_STORE(gtk_tree_view_get_model(GTK_TREE_VIEW(v)));
	gtk_tree_store_clear(store);
	g_autofree char *want = filter && *filter ? fold(filter) : NULL;
	for (guint g = 0; g < genres->len; g++) {
		const char *genre = genres->pdata[g];
		GtkTreeIter parent;
		int n = 0;
		for (guint i = 0; i < stations->len; i++) {
			Station *s = stations->pdata[i];
			if (strcmp(s->genre, genre))
				continue;
			if (want) {
				g_autofree char *hay = g_strjoin(" ", s->name, s->comment ? s->comment : "", genre, NULL);
				g_autofree char *f = fold(hay);
				if (!strstr(f, want))
					continue;
			}
			if (!n)
				gtk_tree_store_insert_with_values(store, &parent, NULL, -1, R_NAME, genre, R_GENRE, TRUE, -1);
			n++;
			g_autofree char *rate = s->bitrate > 0 ? g_strdup_printf("%d kbit/s", s->bitrate) : g_strdup("");
			gtk_tree_store_insert_with_values(store, NULL, &parent, -1, R_NAME, s->name, R_RATE, rate, R_COMMENT,
							  s->comment, R_STATION, s, R_GENRE, FALSE, -1);
		}
		if (n) {
			g_autofree char *count = g_strdup_printf("%d station%s", n, n == 1 ? "" : "s");
			gtk_tree_store_set(store, &parent, R_COMMENT, count, -1);
		}
	}
	if (want)
		gtk_tree_view_expand_all(GTK_TREE_VIEW(v));
}

static GtkTreeViewColumn *column(GtkWidget *v, const char *title, int which, int width, gboolean expand)
{
	GtkCellRenderer *r = gtk_cell_renderer_text_new();
	g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
	gtk_cell_renderer_set_padding(r, 4, 2);
	GtkTreeViewColumn *c = gtk_tree_view_column_new();
	gtk_tree_view_column_set_title(c, title);
	gtk_tree_view_column_pack_start(c, r, TRUE);
	gtk_tree_view_column_set_cell_data_func(c, r, cell, GINT_TO_POINTER(which), NULL);
	gtk_tree_view_column_set_sizing(c, GTK_TREE_VIEW_COLUMN_FIXED);
	gtk_tree_view_column_set_fixed_width(c, width);
	gtk_tree_view_column_set_resizable(c, TRUE);
	gtk_tree_view_column_set_expand(c, expand);
	gtk_tree_view_append_column(GTK_TREE_VIEW(v), c);
	return c;
}

GtkWidget *radio_view_new(void)
{
	if (!stations)
		load();
	GtkTreeStore *store = gtk_tree_store_new(R_N, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_POINTER, G_TYPE_BOOLEAN);
	GtkWidget *v = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
	g_object_unref(store);
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "songs");
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "radio");
	GtkTreeViewColumn *name = column(v, "Stream", R_NAME, 300, TRUE);
	column(v, "Bit Rate", R_RATE, 90, FALSE);
	column(v, "Comment", R_COMMENT, 300, TRUE);
	gtk_tree_view_set_expander_column(GTK_TREE_VIEW(v), name);
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(v), FALSE);
	gtk_tree_view_set_fixed_height_mode(GTK_TREE_VIEW(v), TRUE);
	g_signal_connect(v, "row-activated", G_CALLBACK(on_row), NULL);
	return v;          /* (filled when first shown: radio_filter) */
}

void radio_filter(GtkWidget *v, const char *text)
{
	fill(v, text);
	radio_show_playing(v);
}

/* Open the playing station's genre, and point at it. */
void radio_show_playing(GtkWidget *v)
{
	if (!player_station)
		return;
	GtkTreeModel *m = gtk_tree_view_get_model(GTK_TREE_VIEW(v));
	GtkTreeIter g, it;
	for (gboolean ok = gtk_tree_model_get_iter_first(m, &g); ok; ok = gtk_tree_model_iter_next(m, &g))
		for (gboolean in = gtk_tree_model_iter_children(m, &it, &g); in; in = gtk_tree_model_iter_next(m, &it)) {
			Station *s = NULL;
			gtk_tree_model_get(m, &it, R_STATION, &s, -1);
			if (s && !g_strcmp0(s->url, player_station->url)) {
				GtkTreePath *gp = gtk_tree_model_get_path(m, &g), *p = gtk_tree_model_get_path(m, &it);
				gtk_tree_view_expand_row(GTK_TREE_VIEW(v), gp, FALSE);
				gtk_tree_selection_select_path(gtk_tree_view_get_selection(GTK_TREE_VIEW(v)), p);
				gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(v), p, NULL, FALSE, 0, 0);
				gtk_tree_path_free(gp);
				gtk_tree_path_free(p);
				return;
			}
		}
}

/* For --play-station (testing): the first station whose name has this in it. */
const Station *radio_find(const char *name)
{
	if (!stations)
		load();
	g_autofree char *want = fold(name);
	for (guint i = 0; i < stations->len; i++) {
		Station *s = stations->pdata[i];
		g_autofree char *f = fold(s->name);
		if (strstr(f, want))
			return s;
	}
	return NULL;
}

int radio_count(void)
{
	if (!stations)
		load();
	return stations->len;
}
