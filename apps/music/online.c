/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Album details and artwork from the internet, as iTunes got them from Gracenote,
 * but from open services: MusicBrainz (what an album or CD is) and the Cover Art
 * Archive (its front cover). At most one question a second goes to MusicBrainz, as
 * it asks; what was learnt is kept in ~/.cache/g4linux/music/online.json, so an
 * album is looked up once a month at most.
 *
 * On its own Music only fills in what it shows: a cover for an album that has none.
 * Songs' files are changed only when the person chooses Get Album Info (tags) or Get
 * Album Artwork (a cover.jpg beside the songs). Preferences can turn it all off.
 */
#include "music.h"
#include <stdlib.h>
#include <taglib/tag_c.h>

#define MB "https://musicbrainz.org/ws/2"
#define CAA "https://coverartarchive.org"
#define RECHECK (30 * 86400)

typedef void (*Done)(GBytes *body, guint status, gpointer data);

typedef struct {
	char *url;
	gboolean mb;
	int tries;
	Done done;
	gpointer data;
	SoupMessage *msg;
} Req;

static SoupSession *session;
static GQueue mbq = G_QUEUE_INIT;
static gint64 last_mb;
static guint mb_timer;
static GHashTable *known;          /* album key -> "checked\tmbid\tart" */
static GHashTable *pending;        /* album keys being looked up */
static guint save_id;

SoupSession *online_session(void)
{
	if (!session)
		session = soup_session_new_with_options("user-agent", USER_AGENT, "timeout", 30, NULL);
	return session;
}

gboolean online_enabled(void)
{
	if (!g_key_file_has_key(settings, "Internet", "lookup", NULL))
		return TRUE;
	return g_key_file_get_boolean(settings, "Internet", "lookup", NULL);
}

/* ---- Asking ---- */

static void req_free(Req *r)
{
	g_free(r->url);
	g_clear_object(&r->msg);
	g_free(r);
}

static gboolean mb_turn(gpointer u);

static void on_sent(GObject *o, GAsyncResult *res, gpointer data)
{
	Req *r = data;
	g_autoptr(GError) e = NULL;
	GBytes *b = soup_session_send_and_read_finish(SOUP_SESSION(o), res, &e);
	guint status = r->msg ? soup_message_get_status(r->msg) : 0;
	if (e)
		g_printerr("music: %s: %s\n", r->url, e->message);
	/* MusicBrainz busy (503): ask again a little later, twice at most. */
	if (r->mb && status == 503 && r->tries < 2) {
		r->tries++;
		g_clear_object(&r->msg);
		if (b)
			g_bytes_unref(b);
		g_queue_push_tail(&mbq, r);
		last_mb = g_get_monotonic_time() + 2000000;      /* a pause first */
		if (!mb_timer)
			mb_timer = g_timeout_add(250, mb_turn, NULL);
		return;
	}
	r->done(b, b ? status : 0, r->data);
	if (b)
		g_bytes_unref(b);
	req_free(r);
}

static void send_now(Req *r)
{
	r->msg = soup_message_new("GET", r->url);
	if (!r->msg) {
		r->done(NULL, 0, r->data);
		req_free(r);
		return;
	}
	if (r->mb)
		soup_message_headers_append(soup_message_get_request_headers(r->msg), "Accept", "application/json");
	soup_session_send_and_read_async(online_session(), r->msg, G_PRIORITY_LOW, NULL, on_sent, r);
}

static gboolean mb_turn(gpointer u)
{
	(void)u;
	gint64 now = g_get_monotonic_time();
	if (now - last_mb < 1100000)
		return G_SOURCE_CONTINUE;
	Req *r = g_queue_pop_head(&mbq);
	if (!r) {
		mb_timer = 0;
		return G_SOURCE_REMOVE;
	}
	last_mb = now;
	send_now(r);
	return G_SOURCE_CONTINUE;
}

static void fetch(const char *url, gboolean musicbrainz, Done done, gpointer data)
{
	Req *r = g_new0(Req, 1);
	r->url = g_strdup(url);
	r->mb = musicbrainz;
	r->done = done;
	r->data = data;
	if (!musicbrainz) {
		send_now(r);
		return;
	}
	g_queue_push_tail(&mbq, r);
	if (!mb_timer) {
		mb_turn(NULL);
		if (mbq.length || !mb_timer)
			mb_timer = g_timeout_add(250, mb_turn, NULL);
	}
}

static JsonObject *parse(GBytes *b, JsonParser *p)
{
	if (!b)
		return NULL;
	gsize n;
	const char *d = g_bytes_get_data(b, &n);
	if (!json_parser_load_from_data(p, d, n, NULL))
		return NULL;
	JsonNode *root = json_parser_get_root(p);
	return root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;
}

static const char *sget(JsonObject *o, const char *k)
{
	if (!o || !json_object_has_member(o, k))
		return NULL;
	JsonNode *n = json_object_get_member(o, k);
	return JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : NULL;
}

static JsonArray *aget(JsonObject *o, const char *k)
{
	if (!o || !json_object_has_member(o, k))
		return NULL;
	JsonNode *n = json_object_get_member(o, k);
	return JSON_NODE_HOLDS_ARRAY(n) ? json_node_get_array(n) : NULL;
}

static JsonObject *oget(JsonObject *o, const char *k)
{
	if (!o || !json_object_has_member(o, k))
		return NULL;
	JsonNode *n = json_object_get_member(o, k);
	return JSON_NODE_HOLDS_OBJECT(n) ? json_node_get_object(n) : NULL;
}

/* "Artist & Other" from an artist-credit list. */
static char *credit(JsonObject *o)
{
	JsonArray *ac = aget(o, "artist-credit");
	if (!ac)
		return NULL;
	GString *s = g_string_new(NULL);
	for (guint i = 0; i < json_array_get_length(ac); i++) {
		JsonObject *c = json_array_get_object_element(ac, i);
		const char *name = sget(c, "name");
		if (!name)
			name = sget(oget(c, "artist"), "name");
		g_string_append(s, name ? name : "");
		const char *join = sget(c, "joinphrase");
		if (join)
			g_string_append(s, join);
	}
	return g_string_free(s, FALSE);
}

static int year_of(const char *date)
{
	return date && strlen(date) >= 4 ? atoi(date) : 0;
}

/* ---- Remembering ---- */

static char *known_file(void)
{
	g_autofree char *d = lib_cache_dir();
	return g_build_filename(d, "online.json", NULL);
}

static gboolean save_known(gpointer u)
{
	(void)u;
	save_id = 0;
	g_autoptr(JsonBuilder) jb = json_builder_new();
	json_builder_begin_object(jb);
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, known);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		json_builder_set_member_name(jb, k);
		json_builder_add_string_value(jb, v);
	}
	json_builder_end_object(jb);
	g_autoptr(JsonGenerator) g = json_generator_new();
	g_autoptr(JsonNode) root = json_builder_get_root(jb);
	json_generator_set_root(g, root);
	g_autofree char *f = known_file();
	json_generator_to_file(g, f, NULL);
	return G_SOURCE_REMOVE;
}

static void remember(const char *key, const char *mbid, const char *art)
{
	g_hash_table_replace(known, g_strdup(key), g_strdup_printf("%" G_GINT64_FORMAT "\t%s\t%s", g_get_real_time() / G_USEC_PER_SEC,
								   mbid ? mbid : "", art));
	if (!save_id)
		save_id = g_timeout_add_seconds(2, save_known, NULL);
}

static void load_known(void)
{
	known = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autoptr(JsonParser) p = json_parser_new();
	g_autofree char *f = known_file();
	if (!json_parser_load_from_file(p, f, NULL))
		return;
	JsonNode *root = json_parser_get_root(p);
	if (!root || !JSON_NODE_HOLDS_OBJECT(root))
		return;
	JsonObject *o = json_node_get_object(root);
	g_autoptr(GList) keys = json_object_get_members(o);
	for (GList *l = keys; l; l = l->next) {
		const char *v = sget(o, l->data);
		if (v)
			g_hash_table_replace(known, g_strdup(l->data), g_strdup(v));
	}
}

void online_init(void)
{
	load_known();
}

static Album *album_by_key(const char *key)
{
	for (guint i = 0; lib_albums && i < lib_albums->len; i++)
		if (!strcmp(((Album *)lib_albums->pdata[i])->key, key))
			return lib_albums->pdata[i];
	return NULL;
}

/* ---- Finding an album's release ---- */

static char *lucene(const char *s)
{
	GString *o = g_string_new("\"");
	for (const char *p = s; *p; p++) {
		if (*p == '"' || *p == '\\')
			g_string_append_c(o, '\\');
		g_string_append_c(o, *p);
	}
	g_string_append_c(o, '"');
	return g_string_free(o, FALSE);
}

static char *search_url(Album *a)
{
	g_autofree char *rel = lucene(a->title);
	g_autofree char *q = NULL;
	if (!strcmp(a->artist, "Various Artists") || !strcmp(a->artist, "Unknown Artist")) {
		q = g_strdup_printf("release:%s", rel);
	} else {
		g_autofree char *art = lucene(a->artist);
		q = g_strdup_printf("release:%s AND artist:%s", rel, art);
	}
	if (a->tracks->len >= 3) {
		char *more = g_strdup_printf("%s AND tracks:%u", q, a->tracks->len);
		g_free(q);
		q = more;
	}
	g_autofree char *esc = g_uri_escape_string(q, NULL, FALSE);
	return g_strdup_printf(MB "/release/?query=%s&fmt=json&limit=5", esc);
}

/* The best match: the first scoring 90 or more. */
static JsonObject *best_release(JsonObject *r)
{
	JsonArray *rels = aget(r, "releases");
	for (guint i = 0; rels && i < json_array_get_length(rels); i++) {
		JsonObject *o = json_array_get_object_element(rels, i);
		JsonNode *sc = o && json_object_has_member(o, "score") ? json_object_get_member(o, "score") : NULL;
		int score = sc && JSON_NODE_HOLDS_VALUE(sc) ? (int)json_node_get_int(sc) : 0;
		if (score >= 90 && sget(o, "id"))
			return o;
	}
	return NULL;
}

/* ---- Covers ---- */

typedef struct {
	char *key, *mbid, *rg;
	gboolean asked;            /* the person chose Get Album Artwork */
	gboolean tried_group;
	gboolean unsure;           /* no answer (offline, busy): ask again another time */
} CoverAsk;

static void cover_ask_free(CoverAsk *c)
{
	g_free(c->key); g_free(c->mbid); g_free(c->rg);
	g_free(c);
}

static void finish_cover(CoverAsk *c, gboolean found)
{
	g_hash_table_remove(pending, c->key);
	if (found || !c->unsure)
		remember(c->key, c->mbid, found ? "yes" : "no");
	Album *a = album_by_key(c->key);
	if (found) {
		lib_cover_found(c->key, "online");
		if (c->asked && a && a->cover && a->tracks->len) {
			/* Chosen by the person: a cover.jpg beside the songs, if there is none. */
			g_autofree char *dir = g_path_get_dirname(((Track *)a->tracks->pdata[0])->path);
			g_autofree char *jpg = g_build_filename(dir, "cover.jpg", NULL);
			if (!g_file_test(jpg, G_FILE_TEST_EXISTS)) {
				g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file(a->cover, NULL);
				if (p)
					gdk_pixbuf_save(p, jpg, "jpeg", NULL, "quality", "92", NULL);
			}
			g_autofree char *m = g_strdup_printf("Found the artwork for “%s”.", a->title);
			ui_status(m);
		}
	} else if (c->asked && a) {
		g_autofree char *m = c->unsure ? g_strdup("MusicBrainz or the Cover Art Archive didn't answer. Try again later.")
					       : g_strdup_printf("No artwork was found for “%s” by %s.", a->title, a->artist);
		ui_show_error("No artwork found", m);
	}
	cover_ask_free(c);
}

static void on_cover_image(GBytes *b, guint status, gpointer data)
{
	CoverAsk *c = data;
	if (status != 200 && status != 404)
		c->unsure = TRUE;
	if (b && status == 200 && g_bytes_get_size(b) > 256) {
		g_autoptr(GdkPixbufLoader) l = gdk_pixbuf_loader_new();
		gboolean ok = gdk_pixbuf_loader_write_bytes(l, b, NULL);
		ok = gdk_pixbuf_loader_close(l, NULL) && ok;
		GdkPixbuf *p = ok ? gdk_pixbuf_loader_get_pixbuf(l) : NULL;
		g_autofree char *file = lib_cover_file(c->key);
		if (p && lib_save_cover_jpeg(p, file)) {
			finish_cover(c, TRUE);
			return;
		}
	}
	/* No front for this release: try its release group's. */
	if (!c->tried_group && c->rg) {
		c->tried_group = TRUE;
		g_autofree char *url = g_strdup_printf(CAA "/release-group/%s/front-500", c->rg);
		fetch(url, FALSE, on_cover_image, c);
		return;
	}
	finish_cover(c, FALSE);
}

static void on_cover_search(GBytes *b, guint status, gpointer data)
{
	CoverAsk *c = data;
	g_autoptr(JsonParser) p = json_parser_new();
	JsonObject *r = status == 200 ? parse(b, p) : NULL;
	JsonObject *rel = r ? best_release(r) : NULL;
	if (!rel) {
		c->unsure = !r;
		finish_cover(c, FALSE);
		return;
	}
	c->mbid = g_strdup(sget(rel, "id"));
	c->rg = g_strdup(sget(oget(rel, "release-group"), "id"));
	g_autofree char *url = g_strdup_printf(CAA "/release/%s/front-500", c->mbid);
	fetch(url, FALSE, on_cover_image, c);
}

static void look_for_cover(Album *a, gboolean asked)
{
	if (g_hash_table_contains(pending, a->key))
		return;
	CoverAsk *c = g_new0(CoverAsk, 1);
	c->key = g_strdup(a->key);
	c->asked = asked;
	g_hash_table_add(pending, g_strdup(a->key));
	/* Known already? Then straight to the Cover Art Archive. */
	const char *was = g_hash_table_lookup(known, a->key);
	g_auto(GStrv) f = was ? g_strsplit(was, "\t", 3) : NULL;
	if (f && f[0] && f[1] && *f[1]) {
		c->mbid = g_strdup(f[1]);
		g_autofree char *url = g_strdup_printf(CAA "/release/%s/front-500", c->mbid);
		c->tried_group = TRUE;
		fetch(url, FALSE, on_cover_image, c);
		return;
	}
	g_autofree char *url = search_url(a);
	fetch(url, TRUE, on_cover_search, c);
}

void online_want_cover(Album *a)
{
	if (!online_enabled() || !a || a->cover || !strcmp(a->title, "Unknown Album"))
		return;
	const char *was = g_hash_table_lookup(known, a->key);
	if (was && g_get_real_time() / G_USEC_PER_SEC - g_ascii_strtoll(was, NULL, 10) < RECHECK)
		return;
	look_for_cover(a, FALSE);
}

void online_get_artwork(Album *a)
{
	if (!a)
		return;
	g_autofree char *m = g_strdup_printf("Looking for the artwork for “%s”…", a->title);
	ui_status(m);
	look_for_cover(a, TRUE);
}

/* ---- Album info ---- */

typedef struct {
	char *key;
} InfoAsk;

static void info_free(InfoAsk *i)
{
	g_free(i->key);
	g_free(i);
}

typedef struct {
	Track *t;
	char *title, *artist;
	int number;
} Change;

static void write_tags(Album *a, const char *album, const char *album_artist, int year, GPtrArray *changes)
{
	int written = 0, failed = 0;
	for (guint i = 0; i < changes->len; i++) {
		Change *c = changes->pdata[i];
		TagLib_File *f = taglib_file_new(c->t->path);
		if (!f || !taglib_file_is_valid(f)) {
			failed++;
			if (f)
				taglib_file_free(f);
			continue;
		}
		TagLib_Tag *tag = taglib_file_tag(f);
		if (c->title)
			taglib_tag_set_title(tag, c->title);
		if (c->artist)
			taglib_tag_set_artist(tag, c->artist);
		if (album)
			taglib_tag_set_album(tag, album);
		if (year)
			taglib_tag_set_year(tag, year);
		if (c->number)
			taglib_tag_set_track(tag, c->number);
		if (album_artist)
			taglib_property_set(f, "ALBUMARTIST", album_artist);
		if (taglib_file_save(f))
			written++;
		else
			failed++;
		taglib_file_free(f);
	}
	g_autofree char *m = failed ? g_strdup_printf("Updated %d songs of “%s”; %d couldn't be changed.", written, a->title, failed)
				    : g_strdup_printf("Updated %d songs of “%s”.", written, album ? album : a->title);
	ui_status(m);
	lib_scan();
}

static void change_free(Change *c)
{
	g_free(c->title); g_free(c->artist);
	g_free(c);
}

static GtkWidget *grid_label(const char *s, gboolean dim)
{
	GtkWidget *l = gtk_label_new(s);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 40);
	if (dim)
		gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
	return l;
}

static void on_release(GBytes *b, guint status, gpointer data)
{
	InfoAsk *ia = data;
	g_hash_table_remove(pending, ia->key);
	Album *a = album_by_key(ia->key);
	g_autoptr(JsonParser) p = json_parser_new();
	JsonObject *r = status == 200 ? parse(b, p) : NULL;
	if (!a || !r) {
		if (a)
			ui_show_error("No album info found", "MusicBrainz didn't answer. Try again later.");
		info_free(ia);
		return;
	}
	const char *album = sget(r, "title");
	g_autofree char *album_artist = credit(r);
	/* The album's year: when it first came out, not this pressing's. */
	int year = year_of(sget(oget(r, "release-group"), "first-release-date"));
	if (!year)
		year = year_of(sget(r, "date"));
	remember(a->key, sget(r, "id"), "?");
	GPtrArray *changes = g_ptr_array_new_with_free_func((GDestroyNotify)change_free);
	JsonArray *media = aget(r, "media");
	guint total = 0;
	for (guint m = 0; media && m < json_array_get_length(media); m++) {
		JsonArray *tr = aget(json_array_get_object_element(media, m), "tracks");
		total += tr ? json_array_get_length(tr) : 0;
	}
	for (guint i = 0; i < a->tracks->len; i++) {
		Track *t = a->tracks->pdata[i];
		JsonObject *hit = NULL;
		for (guint m = 0; media && m < json_array_get_length(media) && !hit; m++) {
			JsonObject *med = json_array_get_object_element(media, m);
			int disc = json_object_has_member(med, "position") ? json_object_get_int_member(med, "position") : 1;
			JsonArray *tr = aget(med, "tracks");
			for (guint k = 0; tr && k < json_array_get_length(tr) && !hit; k++) {
				JsonObject *o = json_array_get_object_element(tr, k);
				int pos = json_object_has_member(o, "position") ? json_object_get_int_member(o, "position") : (int)k + 1;
				gboolean same_disc = disc == (t->disc ? t->disc : 1);
				if ((t->number && same_disc && pos == t->number) ||
				    (!t->number && total == a->tracks->len && media && json_array_get_length(media) == 1 && k == i))
					hit = o;
			}
		}
		if (!hit)
			continue;
		Change *c = g_new0(Change, 1);
		c->t = t;
		c->title = g_strdup(sget(hit, "title"));
		c->artist = credit(hit);
		if (!c->artist || !*c->artist) {
			g_free(c->artist);
			c->artist = g_strdup(album_artist);
		}
		c->number = json_object_has_member(hit, "position") ? json_object_get_int_member(hit, "position") : 0;
		g_ptr_array_add(changes, c);
	}
	if (!changes->len) {
		g_autofree char *m = g_strdup_printf("MusicBrainz knows “%s”, but its songs don't match these.", album ? album : a->title);
		ui_show_error("No album info to add", m);
		g_ptr_array_unref(changes);
		info_free(ia);
		return;
	}
	/* Show what would change, and change it only if asked. */
	GtkWidget *d = gtk_dialog_new_with_buttons("Get Album Info", GTK_WINDOW(app_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "Write to the Songs", GTK_RESPONSE_OK, NULL);
	GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(box), 14);
	gtk_box_set_spacing(GTK_BOX(box), 8);
	g_autofree char *yr = year ? g_strdup_printf(" · %d", year) : g_strdup("");
	g_autofree char *head = g_markup_printf_escaped("<b>%s</b>\n%s%s", album ? album : a->title, album_artist ? album_artist : "", yr);
	GtkWidget *hl = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(hl), head);
	gtk_label_set_xalign(GTK_LABEL(hl), 0);
	gtk_box_pack_start(GTK_BOX(box), hl, FALSE, FALSE, 0);
	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
	gtk_grid_set_row_spacing(GTK_GRID(grid), 3);
	gtk_grid_attach(GTK_GRID(grid), grid_label("Now", TRUE), 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), grid_label("From MusicBrainz", TRUE), 1, 0, 1, 1);
	for (guint i = 0; i < changes->len; i++) {
		Change *c = changes->pdata[i];
		gtk_grid_attach(GTK_GRID(grid), grid_label(c->t->title, FALSE), 0, i + 1, 1, 1);
		gtk_grid_attach(GTK_GRID(grid), grid_label(c->title ? c->title : "", FALSE), 1, i + 1, 1, 1);
	}
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(sw), MIN(320, 24 * (changes->len + 1)));
	gtk_container_add(GTK_CONTAINER(sw), grid);
	gtk_box_pack_start(GTK_BOX(box), sw, TRUE, TRUE, 0);
	GtkWidget *note = gtk_label_new("The songs' files will be changed: their names, artist, album, year and numbers.");
	gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
	gtk_label_set_xalign(GTK_LABEL(note), 0);
	gtk_box_pack_start(GTK_BOX(box), note, FALSE, FALSE, 0);
	gtk_widget_show_all(d);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK)
		write_tags(a, album, album_artist, year, changes);
	gtk_widget_destroy(d);
	g_ptr_array_unref(changes);
	info_free(ia);
}

static void on_info_search(GBytes *b, guint status, gpointer data)
{
	InfoAsk *ia = data;
	g_autoptr(JsonParser) p = json_parser_new();
	JsonObject *r = status == 200 ? parse(b, p) : NULL;
	JsonObject *rel = r ? best_release(r) : NULL;
	Album *a = album_by_key(ia->key);
	if (!rel) {
		g_hash_table_remove(pending, ia->key);
		if (a) {
			g_autofree char *m = r ? g_strdup_printf("MusicBrainz doesn't know “%s” by %s.", a->title, a->artist)
					       : g_strdup("MusicBrainz didn't answer. Try again later.");
			ui_show_error("No album info found", m);
		}
		info_free(ia);
		return;
	}
	g_autofree char *url = g_strdup_printf(MB "/release/%s?inc=recordings+artist-credits+release-groups&fmt=json", sget(rel, "id"));
	fetch(url, TRUE, on_release, ia);
}

void online_get_album_info(Album *a)
{
	if (!a || g_hash_table_contains(pending, a->key))
		return;
	g_autofree char *m = g_strdup_printf("Looking up “%s”…", a->title);
	ui_status(m);
	InfoAsk *ia = g_new0(InfoAsk, 1);
	ia->key = g_strdup(a->key);
	g_hash_table_add(pending, g_strdup(a->key));
	g_autofree char *url = search_url(a);
	fetch(url, TRUE, on_info_search, ia);
}

/* ---- CDs ---- */

typedef struct {
	char *discid, *mbid;
} CdAsk;

static void on_cd_cover(GBytes *b, guint status, gpointer data)
{
	CdAsk *c = data;
	if (b && status == 200 && cd_now && !g_strcmp0(cd_now->discid, c->discid)) {
		g_autoptr(GdkPixbufLoader) l = gdk_pixbuf_loader_new();
		gboolean ok = gdk_pixbuf_loader_write_bytes(l, b, NULL);
		ok = gdk_pixbuf_loader_close(l, NULL) && ok;
		GdkPixbuf *p = ok ? gdk_pixbuf_loader_get_pixbuf(l) : NULL;
		g_autofree char *key = g_strconcat("cd:", c->discid, NULL);
		g_autofree char *file = lib_cover_file(key);
		if (p && lib_save_cover_jpeg(p, file))
			cd_view_refresh();
	}
	g_free(c->discid); g_free(c->mbid);
	g_free(c);
}

static void on_discid(GBytes *b, guint status, gpointer data)
{
	char *discid = data;
	g_autoptr(JsonParser) p = json_parser_new();
	JsonObject *r = status == 200 ? parse(b, p) : NULL;
	JsonArray *rels = aget(r, "releases");
	JsonObject *rel = rels && json_array_get_length(rels) ? json_array_get_object_element(rels, 0) : NULL;
	if (!rel) {
		if (status == 404 || r)
			cd_info_found(NULL, NULL, 0, NULL, NULL);
		else
			ui_status("MusicBrainz didn't answer about this CD.");
		g_free(discid);
		return;
	}
	/* The medium this disc is. */
	JsonArray *media = aget(rel, "media");
	JsonObject *medium = NULL;
	for (guint m = 0; media && m < json_array_get_length(media) && !medium; m++) {
		JsonObject *med = json_array_get_object_element(media, m);
		JsonArray *discs = aget(med, "discs");
		for (guint k = 0; discs && k < json_array_get_length(discs); k++)
			if (!g_strcmp0(sget(json_array_get_object_element(discs, k), "id"), discid))
				medium = med;
	}
	if (!medium && media && json_array_get_length(media))
		medium = json_array_get_object_element(media, 0);
	JsonArray *tr = aget(medium, "tracks");
	GPtrArray *titles = g_ptr_array_new_with_free_func(g_free);
	for (guint k = 0; tr && k < json_array_get_length(tr); k++) {
		JsonObject *o = json_array_get_object_element(tr, k);
		const char *t = sget(o, "title");
		if (!t)
			t = sget(oget(o, "recording"), "title");
		g_ptr_array_add(titles, g_strdup(t ? t : ""));
	}
	g_ptr_array_add(titles, NULL);
	g_autofree char *artist = credit(rel);
	cd_info_found(sget(rel, "title"), artist, year_of(sget(rel, "date")), (GStrv)titles->pdata, sget(rel, "id"));
	g_ptr_array_unref(titles);
	CdAsk *c = g_new0(CdAsk, 1);
	c->discid = discid;
	c->mbid = g_strdup(sget(rel, "id"));
	g_autofree char *url = g_strdup_printf(CAA "/release/%s/front-500", c->mbid);
	fetch(url, FALSE, on_cd_cover, c);
}

void online_cd_lookup(const char *discid, int tracks)
{
	(void)tracks;
	if (!online_enabled() || !discid)
		return;
	g_autofree char *url = g_strdup_printf(MB "/discid/%s?inc=artists+recordings&fmt=json", discid);
	fetch(url, TRUE, on_discid, g_strdup(discid));
}
