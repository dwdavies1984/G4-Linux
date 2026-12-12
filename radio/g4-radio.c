/*
 * g4-radio: Radio. Internet radio from around the world, light enough for any G4:
 * the stations come from radio-browser.info, a free directory its listeners keep,
 * and play through GStreamer (MP3, AAC and Opus, decoded with the G4's AltiVec).
 * Stations near you first (from the Mac's language setting), the most listened to,
 * genres, search, and your favourites, kept in ~/.config/g4linux/radio.conf. The
 * song playing shows as the station sends it.
 *
 *   g4-radio
 */
#include <gtk/gtk.h>
#include <gst/gst.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <string.h>

#define API "https://all.api.radio-browser.info/json"
#define AGENT "G4Linux-Radio/1.0"

typedef struct { char *uuid, *name, *url, *tags, *country, *codec; int bitrate; } Station;

static GtkWidget *win, *sidebar, *list, *message, *search, *play_button, *now_name, *now_song, *star_now;
static SoupSession *web;
static GCancellable *asking;
static GstElement *player;
static Station *playing;
static GPtrArray *shown;          /* the stations in the list */
static char *country, *country_name, *page;
static GKeyFile *mine;            /* favourites, and the last station played */

static const char *GENRES[] = {"pop", "rock", "jazz", "classical", "news", "talk", "electronic", "ambient",
			       "80s", "country", "folk", "blues", "reggae", "hip hop", "chillout", "soul"};

static void station_free(Station *s)
{
	if (!s)
		return;
	g_free(s->uuid); g_free(s->name); g_free(s->url); g_free(s->tags); g_free(s->country); g_free(s->codec);
	g_free(s);
}

static Station *station_copy(const Station *s)
{
	Station *c = g_new0(Station, 1);
	c->uuid = g_strdup(s->uuid); c->name = g_strdup(s->name); c->url = g_strdup(s->url);
	c->tags = g_strdup(s->tags); c->country = g_strdup(s->country); c->codec = g_strdup(s->codec);
	c->bitrate = s->bitrate;
	return c;
}

/* ---- Favourites ---- */

static char *mine_file(void) { return g_build_filename(g_get_user_config_dir(), "g4linux", "radio.conf", NULL); }

static void save_mine(void)
{
	g_autofree char *f = mine_file(), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_key_file_save_to_file(mine, f, NULL);
}

static gboolean favourite(const Station *s) { return g_key_file_has_group(mine, s->uuid); }

static void keep(GKeyFile *k, const char *group, const Station *s)
{
	g_key_file_set_string(k, group, "name", s->name);
	g_key_file_set_string(k, group, "url", s->url);
	g_key_file_set_string(k, group, "tags", s->tags ? s->tags : "");
	g_key_file_set_string(k, group, "country", s->country ? s->country : "");
	g_key_file_set_string(k, group, "codec", s->codec ? s->codec : "");
	g_key_file_set_integer(k, group, "bitrate", s->bitrate);
	if (strcmp(group, "Last"))
		g_key_file_set_string(k, group, "uuid", s->uuid);
}

static Station *kept(GKeyFile *k, const char *group)
{
	Station *s = g_new0(Station, 1);
	s->uuid = g_key_file_get_string(k, group, "uuid", NULL);
	if (!s->uuid)
		s->uuid = g_strdup(group);
	s->name = g_key_file_get_string(k, group, "name", NULL);
	s->url = g_key_file_get_string(k, group, "url", NULL);
	s->tags = g_key_file_get_string(k, group, "tags", NULL);
	s->country = g_key_file_get_string(k, group, "country", NULL);
	s->codec = g_key_file_get_string(k, group, "codec", NULL);
	s->bitrate = g_key_file_get_integer(k, group, "bitrate", NULL);
	if (!s->name || !s->url) {
		station_free(s);
		return NULL;
	}
	return s;
}

/* ---- Playing ---- */

static void show_now(void)
{
	gboolean on = playing != NULL;
	gtk_button_set_image(GTK_BUTTON(play_button), gtk_image_new_from_icon_name(
		on ? "media-playback-stop" : "media-playback-start", GTK_ICON_SIZE_DND));
	if (!playing) {
		gtk_label_set_text(GTK_LABEL(now_name), g_key_file_has_group(mine, "Last") ? "Press play for your last station"
									 : "Choose a station");
		gtk_label_set_text(GTK_LABEL(now_song), "");
	}
	gtk_widget_set_visible(star_now, on);
	if (on)
		gtk_button_set_label(GTK_BUTTON(star_now), favourite(playing) ? "★" : "☆");
}

static void stop(void)
{
	if (player)
		gst_element_set_state(player, GST_STATE_NULL);
	station_free(playing);
	playing = NULL;
	show_now();
}

/* radio-browser counts a listen, so popular stations rise for everyone. */
static void counted(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)u;
	GBytes *b = soup_session_send_and_read_finish(SOUP_SESSION(o), r, NULL);
	if (b)
		g_bytes_unref(b);
}

static void play(const Station *s)
{
	stop();
	playing = station_copy(s);
	keep(mine, "Last", s);
	save_mine();
	gtk_label_set_text(GTK_LABEL(now_name), s->name);
	gtk_label_set_text(GTK_LABEL(now_song), "Tuning in…");
	g_object_set(player, "uri", s->url, NULL);
	gst_element_set_state(player, GST_STATE_PLAYING);
	show_now();
	if (s->uuid && *s->uuid && strcmp(s->uuid, "Last")) {
		g_autofree char *u = g_strdup_printf(API "/url/%s", s->uuid);
		SoupMessage *m = soup_message_new("GET", u);
		if (m) {
			soup_session_send_and_read_async(web, m, G_PRIORITY_LOW, NULL, counted, NULL);
			g_object_unref(m);
		}
	}
}

static gboolean on_bus(GstBus *bus, GstMessage *m, gpointer u)
{
	(void)bus; (void)u;
	switch (GST_MESSAGE_TYPE(m)) {
	case GST_MESSAGE_TAG: {
		GstTagList *tags = NULL;
		gst_message_parse_tag(m, &tags);
		g_autofree char *title = NULL;
		if (tags && gst_tag_list_get_string(tags, GST_TAG_TITLE, &title) && title && *title && playing)
			gtk_label_set_text(GTK_LABEL(now_song), title);
		if (tags)
			gst_tag_list_unref(tags);
		break;
	}
	case GST_MESSAGE_STATE_CHANGED:
		if (GST_MESSAGE_SRC(m) == GST_OBJECT(player) && playing &&
		    !strcmp(gtk_label_get_text(GTK_LABEL(now_song)), "Tuning in…")) {
			GstState now;
			gst_message_parse_state_changed(m, NULL, &now, NULL);
			if (now == GST_STATE_PLAYING)
				gtk_label_set_text(GTK_LABEL(now_song), "Playing");
		}
		break;
	case GST_MESSAGE_ERROR: {
		g_autoptr(GError) e = NULL;
		gst_message_parse_error(m, &e, NULL);
		g_autofree char *name = playing ? g_strdup(playing->name) : NULL;
		stop();
		if (name) {
			gtk_label_set_text(GTK_LABEL(now_name), name);
			gtk_label_set_text(GTK_LABEL(now_song), "This station isn't playing just now. Try another.");
		}
		break;
	}
	case GST_MESSAGE_EOS:
		stop();
		break;
	default:
		break;
	}
	return G_SOURCE_CONTINUE;
}

static void on_play(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (playing) {
		stop();
		return;
	}
	Station *last = kept(mine, "Last");
	if (last) {
		play(last);
		station_free(last);
	}
}

static void on_volume(GtkScaleButton *b, double v, gpointer u)
{
	(void)b; (void)u;
	g_object_set(player, "volume", v * v, NULL);       /* a gentler curve than straight */
}

/* ---- The list ---- */

static void fill(void);

static void on_star(GtkButton *b, Station *s)
{
	if (favourite(s))
		g_key_file_remove_group(mine, s->uuid, NULL);
	else
		keep(mine, s->uuid, s);
	save_mine();
	gtk_button_set_label(b, favourite(s) ? "★" : "☆");
	if (playing && !strcmp(playing->uuid, s->uuid))
		show_now();
	if (!strcmp(page, "favourites"))
		fill();
}

static void on_star_now(GtkButton *b, gpointer u)
{
	(void)u;
	if (playing)
		on_star(b, playing);
}

static char *detail(const Station *s)
{
	GString *d = g_string_new(NULL);
	if (s->tags && *s->tags) {
		g_auto(GStrv) t = g_strsplit(s->tags, ",", 4);
		for (int i = 0; t[i] && i < 3; i++)
			g_string_append_printf(d, "%s%s", i ? ", " : "", t[i]);
	}
	if (s->country && *s->country)
		g_string_append_printf(d, "%s%s", d->len ? "  ·  " : "", s->country);
	if (s->codec && *s->codec)
		g_string_append_printf(d, "%s%s%s", d->len ? "  ·  " : "", s->codec, "");
	if (s->bitrate > 0)
		g_string_append_printf(d, " %d", s->bitrate);
	return g_string_free(d, FALSE);
}

static GtkWidget *row(Station *s)
{
	GtkWidget *r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10), *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
	gtk_container_set_border_width(GTK_CONTAINER(r), 6);
	GtkWidget *name = gtk_label_new(NULL);
	g_autofree char *m = g_markup_printf_escaped("<b>%s</b>", s->name);
	gtk_label_set_markup(GTK_LABEL(name), m);
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
	g_autofree char *d = detail(s);
	GtkWidget *more = gtk_label_new(d);
	gtk_label_set_xalign(GTK_LABEL(more), 0);
	gtk_label_set_ellipsize(GTK_LABEL(more), PANGO_ELLIPSIZE_END);
	gtk_style_context_add_class(gtk_widget_get_style_context(more), "dim-label");
	gtk_box_pack_start(GTK_BOX(words), name, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), more, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(r), words, TRUE, TRUE, 0);
	GtkWidget *star = gtk_button_new_with_label(favourite(s) ? "★" : "☆");
	gtk_button_set_relief(GTK_BUTTON(star), GTK_RELIEF_NONE);
	gtk_widget_set_tooltip_text(star, "Favourite");
	g_signal_connect(star, "clicked", G_CALLBACK(on_star), s);
	gtk_box_pack_end(GTK_BOX(r), star, FALSE, FALSE, 0);
	return r;
}

static void say(const char *text)
{
	gtk_label_set_text(GTK_LABEL(message), text ? text : "");
	gtk_widget_set_visible(message, text != NULL);
}

static void show_list(GPtrArray *stations)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	if (shown)
		g_ptr_array_unref(shown);
	shown = stations;
	for (guint i = 0; i < shown->len; i++)
		gtk_list_box_insert(GTK_LIST_BOX(list), row(shown->pdata[i]), -1);
	gtk_widget_show_all(list);
	say(shown->len ? NULL : !strcmp(page, "favourites") ? "Your favourite stations will be here: press ☆ beside one."
							    : "No stations found.");
}

static void on_row(GtkListBox *lb, GtkListBoxRow *r, gpointer u)
{
	(void)lb; (void)u;
	int i = gtk_list_box_row_get_index(r);
	if (shown && i >= 0 && (guint)i < shown->len)
		play(shown->pdata[i]);
}

/* The G4 plays MP3, AAC and Opus streams; playlists of segments (HLS) it can't. */
static gboolean playable(const char *codec, const char *url)
{
	if (!url || !*url || g_str_has_suffix(url, ".m3u8"))
		return FALSE;
	return !codec || !*codec || !g_ascii_strcasecmp(codec, "MP3") || !g_ascii_strncasecmp(codec, "AAC", 3) ||
	       !g_ascii_strcasecmp(codec, "OPUS");
}

static void on_stations(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)u;
	g_autoptr(GError) e = NULL;
	g_autoptr(GBytes) b = soup_session_send_and_read_finish(SOUP_SESSION(o), r, &e);
	if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	if (!b) {
		show_list(g_ptr_array_new_with_free_func((GDestroyNotify)station_free));
		say("Couldn't reach the radio directory. Is this Mac online?");
		return;
	}
	g_autoptr(JsonParser) p = json_parser_new();
	GPtrArray *stations = g_ptr_array_new_with_free_func((GDestroyNotify)station_free);
	gsize n;
	const char *data = g_bytes_get_data(b, &n);
	if (json_parser_load_from_data(p, data, n, NULL) && JSON_NODE_HOLDS_ARRAY(json_parser_get_root(p))) {
		JsonArray *a = json_node_get_array(json_parser_get_root(p));
		for (guint i = 0; i < json_array_get_length(a); i++) {
			JsonObject *s = json_array_get_object_element(a, i);
			if (!s)
				continue;
			const char *url = json_object_get_string_member_with_default(s, "url_resolved", "");
			const char *codec = json_object_get_string_member_with_default(s, "codec", "");
			if (!playable(codec, url))
				continue;
			Station *st = g_new0(Station, 1);
			st->uuid = g_strdup(json_object_get_string_member_with_default(s, "stationuuid", ""));
			st->name = g_strstrip(g_strdup(json_object_get_string_member_with_default(s, "name", "")));
			st->url = g_strdup(url);
			st->tags = g_strdup(json_object_get_string_member_with_default(s, "tags", ""));
			st->country = g_strdup(json_object_get_string_member_with_default(s, "country", ""));
			st->codec = g_strdup(codec);
			st->bitrate = json_object_get_int_member_with_default(s, "bitrate", 0);
			if (!country_name && st->country && *st->country && !strcmp(page, "local") &&
			    !g_ascii_strcasecmp(json_object_get_string_member_with_default(s, "countrycode", ""), country)) {
				country_name = g_strdup(st->country);
				GtkListBoxRow *lr = gtk_list_box_get_row_at_index(GTK_LIST_BOX(sidebar), 1);
				if (lr)
					gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(lr))), country_name);
			}
			if (*st->name)
				g_ptr_array_add(stations, st);
			else
				station_free(st);
		}
	}
	show_list(stations);
}

static void ask(const char *path)
{
	if (asking)
		g_cancellable_cancel(asking);
	g_clear_object(&asking);
	asking = g_cancellable_new();
	g_autofree char *u = g_strconcat(API, path, NULL);
	SoupMessage *m = soup_message_new("GET", u);
	if (!m)
		return;
	say("Finding stations…");
	soup_session_send_and_read_async(web, m, G_PRIORITY_DEFAULT, asking, on_stations, NULL);
	g_object_unref(m);
}

#define SORTED "order=clickcount&reverse=true&hidebroken=true&limit=120"

static void fill(void)
{
	if (!strcmp(page, "favourites")) {
		if (asking)
			g_cancellable_cancel(asking);
		GPtrArray *stations = g_ptr_array_new_with_free_func((GDestroyNotify)station_free);
		g_auto(GStrv) groups = g_key_file_get_groups(mine, NULL);
		for (char **g = groups; *g; g++) {
			Station *s = strcmp(*g, "Last") ? kept(mine, *g) : NULL;
			if (s)
				g_ptr_array_add(stations, s);
		}
		show_list(stations);
	} else if (!strcmp(page, "local")) {
		g_autofree char *path = g_strdup_printf("/stations/bycountrycodeexact/%s?" SORTED, country);
		ask(path);
	} else if (!strcmp(page, "top")) {
		ask("/stations/topclick/120?hidebroken=true");
	} else if (g_str_has_prefix(page, "genre:")) {
		g_autofree char *tag = g_uri_escape_string(page + 6, NULL, FALSE);
		g_autofree char *path = g_strdup_printf("/stations/bytagexact/%s?" SORTED, tag);
		ask(path);
	} else if (!strcmp(page, "search")) {
		g_autofree char *q = g_uri_escape_string(gtk_entry_get_text(GTK_ENTRY(search)), NULL, FALSE);
		g_autofree char *path = g_strdup_printf("/stations/search?name=%s&" SORTED, q);
		ask(path);
	}
}

static void go(const char *where)
{
	g_free(page);
	page = g_strdup(where);
	fill();
}

static void on_search(GtkSearchEntry *e, gpointer u);

static void on_side(GtkListBox *lb, GtkListBoxRow *r, gpointer u)
{
	(void)lb; (void)u;
	if (r && g_object_get_data(G_OBJECT(r), "page")) {
		g_signal_handlers_block_by_func(search, on_search, NULL);
		gtk_entry_set_text(GTK_ENTRY(search), "");
		g_signal_handlers_unblock_by_func(search, on_search, NULL);
		go(g_object_get_data(G_OBJECT(r), "page"));
	}
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)u;
	if (strlen(gtk_entry_get_text(GTK_ENTRY(e))) < 2)
		return;
	gtk_list_box_unselect_all(GTK_LIST_BOX(sidebar));
	go("search");
}

static void side(const char *title, const char *where, gboolean heading)
{
	GtkWidget *l = gtk_label_new(NULL);
	if (heading) {
		g_autofree char *m = g_markup_printf_escaped("<small><b>%s</b></small>", title);
		gtk_label_set_markup(GTK_LABEL(l), m);
		gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
	} else {
		gtk_label_set_text(GTK_LABEL(l), title);
	}
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_widget_set_margin_start(l, heading ? 10 : 16);
	gtk_widget_set_margin_top(l, heading ? 10 : 3);
	gtk_widget_set_margin_bottom(l, 3);
	GtkWidget *r = gtk_list_box_row_new();
	gtk_container_add(GTK_CONTAINER(r), l);
	if (where)
		g_object_set_data_full(G_OBJECT(r), "page", g_strdup(where), g_free);
	else
		gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(r), FALSE), gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(r), FALSE);
	gtk_list_box_insert(GTK_LIST_BOX(sidebar), r, -1);
}

/* The Mac's country, from its language setting (en_NZ.UTF-8: NZ). */
static char *local_country(void)
{
	for (const char *const *l = g_get_language_names(); *l; l++) {
		const char *u = strchr(*l, '_');
		if (u && strlen(u) >= 3 && g_ascii_isalpha(u[1]) && g_ascii_isalpha(u[2]))
			return g_ascii_strup(u + 1, 2);
	}
	return g_strdup("NZ");
}

static void activate(GtkApplication *app, gpointer u)
{
	(void)u;
	if (win) {
		gtk_window_present(GTK_WINDOW(win));
		return;
	}
	mine = g_key_file_new();
	g_autofree char *f = mine_file();
	g_key_file_load_from_file(mine, f, G_KEY_FILE_NONE, NULL);
	country = local_country();
	web = soup_session_new_with_options("user-agent", AGENT, "timeout", 20, NULL);
	player = gst_element_factory_make("playbin", "radio");
	if (!player) {
		g_printerr("g4-radio: GStreamer's playbin is missing\n");
		return;
	}
	g_object_set(player, "flags", 0x02 | 0x10, NULL);   /* audio only, its own volume */
	GstBus *bus = gst_element_get_bus(player);
	gst_bus_add_watch(bus, on_bus, NULL);
	gst_object_unref(bus);

	win = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(win), "Radio");
	gtk_window_set_role(GTK_WINDOW(win), "g4-radio");
	gtk_window_set_icon_name(GTK_WINDOW(win), "audio-x-generic");
	gtk_window_set_default_size(GTK_WINDOW(win), 760, 520);
	gtk_window_set_position(GTK_WINDOW(win), GTK_WIN_POS_CENTER);
	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), outer);

	/* What's playing, as the iTunes of the G4's day showed it. */
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_container_set_border_width(GTK_CONTAINER(top), 12);
	play_button = gtk_button_new();
	gtk_widget_set_size_request(play_button, 46, 46);
	gtk_widget_set_valign(play_button, GTK_ALIGN_CENTER);
	g_signal_connect(play_button, "clicked", G_CALLBACK(on_play), NULL);
	gtk_box_pack_start(GTK_BOX(top), play_button, FALSE, FALSE, 0);
	GtkWidget *lcd = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_style_context_add_class(gtk_widget_get_style_context(lcd), "radio-lcd");
	now_name = gtk_label_new(NULL);
	now_song = gtk_label_new(NULL);
	gtk_label_set_ellipsize(GTK_LABEL(now_name), PANGO_ELLIPSIZE_END);
	gtk_label_set_ellipsize(GTK_LABEL(now_song), PANGO_ELLIPSIZE_END);
	gtk_style_context_add_class(gtk_widget_get_style_context(now_name), "radio-name");
	gtk_box_pack_start(GTK_BOX(lcd), now_name, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(lcd), now_song, FALSE, FALSE, 0);
	gtk_widget_set_valign(lcd, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(top), lcd, TRUE, TRUE, 0);
	star_now = gtk_button_new_with_label("☆");
	gtk_button_set_relief(GTK_BUTTON(star_now), GTK_RELIEF_NONE);
	gtk_widget_set_tooltip_text(star_now, "Favourite");
	gtk_widget_set_valign(star_now, GTK_ALIGN_CENTER);
	gtk_widget_set_no_show_all(star_now, TRUE);
	g_signal_connect(star_now, "clicked", G_CALLBACK(on_star_now), NULL);
	gtk_box_pack_start(GTK_BOX(top), star_now, FALSE, FALSE, 0);
	GtkWidget *vol = gtk_volume_button_new();
	gtk_scale_button_set_value(GTK_SCALE_BUTTON(vol), .85);
	gtk_widget_set_valign(vol, GTK_ALIGN_CENTER);
	g_signal_connect(vol, "value-changed", G_CALLBACK(on_volume), NULL);
	gtk_box_pack_end(GTK_BOX(top), vol, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), top, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);

	GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(outer), body, TRUE, TRUE, 0);
	GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(left), "radio-side");
	gtk_widget_set_size_request(left, 180, -1);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search stations");
	gtk_widget_set_margin_start(search, 8);
	gtk_widget_set_margin_end(search, 8);
	gtk_widget_set_margin_top(search, 10);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_start(GTK_BOX(left), search, FALSE, FALSE, 0);
	sidebar = gtk_list_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(sidebar), "radio-list");
	side("Favourites", "favourites", FALSE);
	side("Near You", "local", FALSE);
	side("Most Listened To", "top", FALSE);
	side("Genres", NULL, TRUE);
	for (guint i = 0; i < G_N_ELEMENTS(GENRES); i++) {
		g_autofree char *title = g_strdup(GENRES[i]), *where = g_strconcat("genre:", GENRES[i], NULL);
		title[0] = g_ascii_toupper(title[0]);
		side(title, where, FALSE);
	}
	g_signal_connect(sidebar, "row-selected", G_CALLBACK(on_side), NULL);
	GtkWidget *side_scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(side_scroll), sidebar);
	gtk_box_pack_start(GTK_BOX(left), side_scroll, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(body), left, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(body), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 0);

	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	message = gtk_label_new(NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(message), "dim-label");
	gtk_widget_set_margin_top(message, 14);
	gtk_widget_set_no_show_all(message, TRUE);
	gtk_box_pack_start(GTK_BOX(right), message, FALSE, FALSE, 0);
	list = gtk_list_box_new();
	gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(list), TRUE);
	g_signal_connect(list, "row-activated", G_CALLBACK(on_row), NULL);
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(scroll), list);
	gtk_box_pack_start(GTK_BOX(right), scroll, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(body), right, TRUE, TRUE, 0);

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css,
		".radio-lcd { background-image: linear-gradient(to bottom, #f4f6ec, #dfe4cf); border-radius: 7px;"
		"  border: 1px solid alpha(black, 0.18); padding: 6px 12px; box-shadow: inset 0 1px 2px alpha(black, 0.12); }"
		".radio-lcd label { color: #2b2f22; }"
		".radio-name { font-weight: 700; }"
		".radio-side, .radio-list { background-color: alpha(@theme_fg_color, 0.035); }", -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	gtk_widget_show_all(win);
	show_now();
	/* Your favourites if you have some, else the stations near you. */
	gboolean any = FALSE;
	g_auto(GStrv) groups = g_key_file_get_groups(mine, NULL);
	for (char **g = groups; *g && !any; g++)
		any = strcmp(*g, "Last") != 0;
	gtk_list_box_select_row(GTK_LIST_BOX(sidebar), gtk_list_box_get_row_at_index(GTK_LIST_BOX(sidebar), any ? 0 : 1));
}

int main(int argc, char **argv)
{
	gst_init(&argc, &argv);
	GtkApplication *app = gtk_application_new("org.g4linux.Radio", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	if (player)
		gst_element_set_state(player, GST_STATE_NULL);
	g_object_unref(app);
	return r;
}
