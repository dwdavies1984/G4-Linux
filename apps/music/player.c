/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Playing: one GStreamer playbin, audio only. Songs follow one another without a gap:
 * when a song is nearly done, playbin asks for the next (about-to-finish) and gets
 * it at once. Shuffle plays the queue in a new order, the song playing first; repeat
 * plays it all again, or the one song. A radio station is a stream (souphttpsrc,
 * which asks for the station's song titles, ICY, as it goes); a station given as a
 * playlist (.pls, .m3u) is read first for its stream.
 */
#include "music.h"
#include <stdlib.h>

#define FLAG_AUDIO 0x02
#define FLAG_SOFT_VOLUME 0x10

Track *player_track;
Station *player_station;
char *player_stream_title;
gboolean player_playing, player_paused, player_shuffle;
Repeat player_repeat;

static GstElement *bin;
static GPtrArray *queue;           /* Track*, a ref each */
static GArray *order;              /* int: indexes into queue, in playing order */
static int pos = -1;               /* where in order */
static GMutex lock;
static char *next_uri;             /* for about-to-finish */
static int next_pos = -1;
static gboolean switching;
static double volume = 0.6;
static int errors;                 /* one after another */
static GCancellable *resolving;
static gboolean tried_fallback;
static gboolean buffering;
static guint retry_id;

static void station_free(Station *s)
{
	if (!s)
		return;
	g_free(s->name); g_free(s->url); g_free(s->fallback); g_free(s->codec); g_free(s->comment); g_free(s->genre);
	g_free(s->uuid);
	g_free(s);
}

static Station *station_copy(const Station *s)
{
	Station *c = g_new0(Station, 1);
	c->name = g_strdup(s->name); c->url = g_strdup(s->url); c->fallback = g_strdup(s->fallback);
	c->codec = g_strdup(s->codec); c->comment = g_strdup(s->comment); c->genre = g_strdup(s->genre);
	c->uuid = g_strdup(s->uuid);
	c->bitrate = s->bitrate;
	return c;
}

gboolean player_have(const char *element)
{
	g_autoptr(GstElementFactory) f = gst_element_factory_find(element);
	return f != NULL;
}

static char *track_uri(Track *t)
{
	if (!t)
		return NULL;
	if (t->path[0] != '/')
		return g_strdup(t->path);
	return g_filename_to_uri(t->path, NULL, NULL);
}

static Track *at(int p)
{
	if (!queue || p < 0 || (guint)p >= order->len)
		return NULL;
	int i = g_array_index(order, int, p);
	return i >= 0 && (guint)i < queue->len ? queue->pdata[i] : NULL;
}

/* What plays after this, in order (Up Next): not owned. */
GPtrArray *player_up_next(guint max)
{
	GPtrArray *a = g_ptr_array_new();
	for (int p = pos + 1; queue && p >= 1 && (guint)p < order->len && a->len < max; p++) {
		Track *t = at(p);
		if (t)
			g_ptr_array_add(a, t);
	}
	return a;
}

/* The next place in the order: -1 when the queue is done. */
static int following(int p, gboolean by_hand)
{
	if (!order || !order->len)
		return -1;
	if (player_repeat == REPEAT_ONE && !by_hand)
		return p;
	if (p + 1 < (int)order->len)
		return p + 1;
	return player_repeat != REPEAT_OFF ? 0 : -1;
}

static void plan_next(void)
{
	g_mutex_lock(&lock);
	g_free(next_uri);
	next_uri = NULL;
	next_pos = -1;
	if (player_track && !player_station) {
		next_pos = following(pos, FALSE);
		next_uri = track_uri(at(next_pos));
		/* A CD and files don't mix in one gapless step. */
		if (next_uri && player_track->path[0] != (at(next_pos)->path[0])) {
			g_free(next_uri);
			next_uri = NULL;
		}
	}
	g_mutex_unlock(&lock);
}

static void announce(void)
{
	ui_now_playing_changed();
	ui_state_changed();
	mpris_changed();
}

static void set_track(Track *t)
{
	Track *old = player_track;
	player_track = track_ref(t);
	track_unref(old);
}

static void clear_station(void)
{
	station_free(player_station);
	player_station = NULL;
	g_clear_pointer(&player_stream_title, g_free);
	if (resolving) {
		g_cancellable_cancel(resolving);
		g_clear_object(&resolving);
	}
	if (retry_id) {
		g_source_remove(retry_id);
		retry_id = 0;
	}
	buffering = FALSE;
}

static void start_uri(const char *uri)
{
	gst_element_set_state(bin, GST_STATE_READY);
	g_object_set(bin, "uri", uri, NULL);
	gst_element_set_state(bin, GST_STATE_PLAYING);
	player_playing = TRUE;
	player_paused = FALSE;
}

static void play_pos(int p)
{
	Track *t = at(p);
	if (!t) {
		player_stop();
		return;
	}
	g_mutex_lock(&lock);
	switching = FALSE;
	g_mutex_unlock(&lock);
	clear_station();
	pos = p;
	set_track(t);
	g_autofree char *uri = track_uri(t);
	start_uri(uri);
	plan_next();
	announce();
}

static void shuffle_order(int first)
{
	g_array_set_size(order, 0);
	for (guint i = 0; i < queue->len; i++)
		if ((int)i != first)
			g_array_append_val(order, i);
	for (guint i = order->len; i > 1; i--) {
		guint j = g_random_int_range(0, i);
		int tmp = g_array_index(order, int, i - 1);
		g_array_index(order, int, i - 1) = g_array_index(order, int, j);
		g_array_index(order, int, j) = tmp;
	}
	if (first >= 0)
		g_array_prepend_val(order, first);
}

static void straight_order(void)
{
	g_array_set_size(order, 0);
	for (guint i = 0; i < queue->len; i++)
		g_array_append_val(order, i);
}

void player_play_list(GPtrArray *tracks, int index)
{
	if (!tracks || !tracks->len)
		return;
	if (queue)
		g_ptr_array_unref(queue);
	queue = g_ptr_array_new_with_free_func((GDestroyNotify)track_unref);
	for (guint i = 0; i < tracks->len; i++)
		g_ptr_array_add(queue, track_ref(tracks->pdata[i]));
	if (index < 0 || (guint)index >= queue->len)
		index = player_shuffle ? (int)g_random_int_range(0, queue->len) : 0;
	errors = 0;
	if (player_shuffle) {
		shuffle_order(index);
		play_pos(0);
	} else {
		straight_order();
		play_pos(index);
	}
}

void player_set_shuffle(gboolean on)
{
	player_shuffle = on;
	if (!queue || !order)
		return;
	int now = pos >= 0 && (guint)pos < order->len ? g_array_index(order, int, pos) : -1;
	if (on) {
		shuffle_order(now);
		pos = now >= 0 ? 0 : -1;
	} else {
		straight_order();
		pos = now;
	}
	plan_next();
	mpris_changed();
}

void player_set_repeat(Repeat r)
{
	player_repeat = r;
	plan_next();
	mpris_changed();
}

/* ---- Radio ---- */

static gboolean is_playlist_url(const char *url)
{
	g_autofree char *low = g_ascii_strdown(url, -1);
	char *q = strchr(low, '?');
	if (q)
		*q = 0;
	return g_str_has_suffix(low, ".pls") || g_str_has_suffix(low, ".m3u") || g_str_has_suffix(low, ".asx") ||
	       g_str_has_suffix(low, ".xspf");
}

/* The first stream a .pls or .m3u names. */
static char *stream_in(const char *text)
{
	g_auto(GStrv) lines = g_strsplit_set(text, "\r\n", -1);
	for (char **l = lines; *l; l++) {
		char *s = g_strstrip(*l);
		char *eq = g_ascii_strncasecmp(s, "File", 4) ? NULL : strchr(s, '=');
		if (eq)
			s = eq + 1;
		char *http = strstr(s, "http");
		if (http && (g_str_has_prefix(http, "http://") || g_str_has_prefix(http, "https://"))) {
			char *end = http + strcspn(http, "\"'< \t");
			return g_strndup(http, end - http);
		}
	}
	return NULL;
}

static void play_stream(const char *url);

static void on_playlist(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)u;
	g_autoptr(GError) e = NULL;
	g_autoptr(GBytes) b = soup_session_send_and_read_finish(SOUP_SESSION(o), r, &e);
	if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED) || !player_station)
		return;
	g_clear_object(&resolving);
	g_autofree char *text = b ? g_strndup(g_bytes_get_data(b, NULL), MIN(g_bytes_get_size(b), 65536)) : NULL;
	g_autofree char *url = text ? stream_in(text) : NULL;
	if (url && !is_playlist_url(url)) {
		play_stream(url);
		return;
	}
	/* Not a playlist after all? Try it as a stream. */
	if (!url && player_station->url) {
		start_uri(player_station->url);
		announce();
		return;
	}
	g_free(player_stream_title);
	player_stream_title = g_strdup("This station isn't playing just now. Try another.");
	player_playing = FALSE;
	announce();
}

static void play_stream(const char *url)
{
	if (is_playlist_url(url)) {
		SoupMessage *m = soup_message_new("GET", url);
		if (!m) {
			start_uri(url);
			return;
		}
		resolving = g_cancellable_new();
		soup_session_send_and_read_async(online_session(), m, G_PRIORITY_DEFAULT, resolving, on_playlist, NULL);
		g_object_unref(m);
		return;
	}
	start_uri(url);
	announce();
}

void player_play_station(const Station *s)
{
	gst_element_set_state(bin, GST_STATE_NULL);
	clear_station();
	set_track(NULL);
	pos = -1;
	player_station = station_copy(s);
	player_stream_title = g_strdup("Connecting…");
	tried_fallback = FALSE;
	player_playing = TRUE;
	player_paused = FALSE;
	announce();
	play_stream(s->url);
}

/* ---- Control ---- */

void player_stop(void)
{
	gst_element_set_state(bin, GST_STATE_NULL);
	clear_station();
	set_track(NULL);
	pos = -1;
	player_playing = player_paused = FALSE;
	plan_next();
	announce();
}

void player_toggle(void)
{
	if (player_station) {
		if (player_playing) {
			gst_element_set_state(bin, GST_STATE_NULL);
			player_playing = FALSE;
			g_free(player_stream_title);
			player_stream_title = g_strdup("Stopped");
			announce();
		} else {
			Station *s = station_copy(player_station);
			player_play_station(s);
			station_free(s);
		}
		return;
	}
	if (!player_track)
		return;
	if (player_playing && !player_paused) {
		gst_element_set_state(bin, GST_STATE_PAUSED);
		player_paused = TRUE;
	} else if (player_paused) {
		gst_element_set_state(bin, GST_STATE_PLAYING);
		player_paused = FALSE;
	} else {
		play_pos(pos);
		return;
	}
	ui_state_changed();
	mpris_changed();
}

void player_next(void)
{
	if (player_station || !player_track)
		return;
	int p = following(pos, TRUE);
	if (p < 0)
		player_stop();
	else
		play_pos(p);
}

void player_previous(void)
{
	if (player_station || !player_track)
		return;
	double now, len;
	if (player_position(&now, &len) && now > 3) {
		player_seek(0);
		return;
	}
	if (pos > 0)
		play_pos(pos - 1);
	else if (player_repeat == REPEAT_ALL && order->len)
		play_pos(order->len - 1);
	else
		player_seek(0);
}

void player_seek(double seconds)
{
	if (!player_track)
		return;
	gst_element_seek_simple(bin, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT,
				(gint64)(MAX(0, seconds) * GST_SECOND));
	mpris_seeked(seconds);
}

gboolean player_position(double *p, double *len)
{
	gint64 a = 0, b = 0;
	*p = *len = 0;
	if (!player_track && !player_station)
		return FALSE;
	if (!gst_element_query_position(bin, GST_FORMAT_TIME, &a))
		return FALSE;
	if (!gst_element_query_duration(bin, GST_FORMAT_TIME, &b) || b <= 0)
		b = player_track ? (gint64)player_track->length * GST_SECOND : 0;
	*p = a / (double)GST_SECOND;
	*len = b / (double)GST_SECOND;
	return TRUE;
}

void player_set_volume(double v)
{
	volume = CLAMP(v, 0, 1);
	g_object_set(bin, "volume", volume * volume, NULL);    /* a gentler curve than straight */
	mpris_changed();
}

double player_get_volume(void)
{
	return volume;
}

/* After the library was read again its songs are new objects: use those. */
void player_library_changed(void)
{
	if (queue)
		for (guint i = 0; i < queue->len; i++) {
			Track *t = queue->pdata[i], *n = lib_find(t->path);
			if (n && n != t) {
				queue->pdata[i] = track_ref(n);
				track_unref(t);
			} else if (!n && t->path[0] == '/') {
				t->alb = NULL;
			}
		}
	if (player_track) {
		Track *n = lib_find(player_track->path);
		if (n && n != player_track)
			set_track(n);
		else if (!n && player_track->path[0] == '/')
			player_track->alb = NULL;
	}
}

/* ---- GStreamer's news ---- */

static void on_about_to_finish(GstElement *b, gpointer u)
{
	(void)u;
	g_mutex_lock(&lock);
	if (next_uri) {
		g_object_set(b, "uri", next_uri, NULL);
		switching = TRUE;
	}
	g_mutex_unlock(&lock);
}

static void on_source_setup(GstElement *b, GstElement *src, gpointer u)
{
	(void)b; (void)u;
	GObjectClass *k = G_OBJECT_GET_CLASS(src);
	if (g_object_class_find_property(k, "user-agent"))
		g_object_set(src, "user-agent", "G4LinuxMusic/1", NULL);
	if (g_object_class_find_property(k, "timeout"))
		g_object_set(src, "timeout", 20, NULL);
	if (g_object_class_find_property(k, "device") && player_track && g_str_has_prefix(player_track->path, "cdda:"))
		g_object_set(src, "device", g_getenv("G4_MUSIC_CD") ? g_getenv("G4_MUSIC_CD") : "/dev/sr0", NULL);
	/* Read ahead on a CD a little, so it doesn't stutter. */
	if (g_object_class_find_property(k, "read-speed"))
		g_object_set(src, "read-speed", 8, NULL);
}

static gboolean retry_station(gpointer u)
{
	(void)u;
	retry_id = 0;
	if (!player_station || !player_station->fallback)
		return G_SOURCE_REMOVE;
	play_stream(player_station->fallback);
	return G_SOURCE_REMOVE;
}

static gboolean skip_on(gpointer u)
{
	(void)u;
	player_next();
	return G_SOURCE_REMOVE;
}

static gboolean on_bus(GstBus *bus, GstMessage *m, gpointer u)
{
	(void)bus; (void)u;
	switch (GST_MESSAGE_TYPE(m)) {
	case GST_MESSAGE_STREAM_START: {
		g_mutex_lock(&lock);
		gboolean sw = switching;
		int np = next_pos;
		switching = FALSE;
		g_mutex_unlock(&lock);
		if (sw && player_track) {
			lib_played(player_track);
			pos = np;
			set_track(at(pos));
			plan_next();
			announce();
		}
		errors = 0;
		break;
	}
	case GST_MESSAGE_EOS:
		if (player_track)
			lib_played(player_track);
		if (player_station) {
			gst_element_set_state(bin, GST_STATE_NULL);
			player_playing = FALSE;
			g_free(player_stream_title);
			player_stream_title = g_strdup("The station stopped sending.");
			announce();
		} else {
			player_stop();
		}
		break;
	case GST_MESSAGE_TAG:
		if (player_station) {
			GstTagList *tags = NULL;
			gst_message_parse_tag(m, &tags);
			char *title = NULL;
			if (tags && gst_tag_list_get_string(tags, GST_TAG_TITLE, &title) && title && *g_strstrip(title)) {
				g_free(player_stream_title);
				player_stream_title = title;
				ui_now_playing_changed();
				mpris_changed();
			} else {
				g_free(title);
			}
			if (tags)
				gst_tag_list_unref(tags);
		}
		break;
	case GST_MESSAGE_BUFFERING:
		if (player_station && player_playing) {
			int pct;
			gst_message_parse_buffering(m, &pct);
			if (pct < 100 && !buffering) {
				buffering = TRUE;
				gst_element_set_state(bin, GST_STATE_PAUSED);
			} else if (pct >= 100 && buffering) {
				buffering = FALSE;
				gst_element_set_state(bin, GST_STATE_PLAYING);
			}
		}
		break;
	case GST_MESSAGE_STATE_CHANGED:
		if (GST_MESSAGE_SRC(m) == GST_OBJECT(bin) && player_station && player_stream_title &&
		    !strcmp(player_stream_title, "Connecting…")) {
			GstState now;
			gst_message_parse_state_changed(m, NULL, &now, NULL);
			if (now == GST_STATE_PLAYING) {
				g_free(player_stream_title);
				player_stream_title = NULL;
				ui_now_playing_changed();
			}
		}
		break;
	case GST_MESSAGE_ERROR: {
		g_autoptr(GError) e = NULL;
		g_autofree char *dbg = NULL;
		gst_message_parse_error(m, &e, &dbg);
		g_printerr("music: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
		gst_element_set_state(bin, GST_STATE_NULL);
		if (player_station) {
			if (!tried_fallback && player_station->fallback && strcmp(player_station->fallback, player_station->url)) {
				tried_fallback = TRUE;
				retry_id = g_timeout_add(300, retry_station, NULL);
				break;
			}
			player_playing = FALSE;
			g_free(player_stream_title);
			player_stream_title = g_strdup("This station isn't playing just now. Try another.");
			announce();
		} else if (player_track) {
			g_autofree char *msg = g_strdup_printf("“%s” couldn't be played.", player_track->title);
			ui_status(msg);
			if (g_str_has_prefix(player_track->path, "cdda:") && !player_have("cdparanoiasrc")) {
				ui_show_error("This CD can't be played yet",
					      "Playing CDs needs GStreamer's CD plug-in (gst-plugins-cdparanoia).");
				player_stop();
			} else if (++errors < 3 && following(pos, TRUE) >= 0) {
				g_timeout_add(500, skip_on, NULL);
			} else {
				player_stop();
			}
		}
		break;
	}
	default:
		break;
	}
	return G_SOURCE_CONTINUE;
}

void player_init(void)
{
	order = g_array_new(FALSE, FALSE, sizeof(int));
	bin = gst_element_factory_make("playbin", "music");
	if (!bin) {
		g_printerr("music: GStreamer's playbin is missing\n");
		exit(1);
	}
	g_object_set(bin, "flags", FLAG_AUDIO | FLAG_SOFT_VOLUME, NULL);
	g_signal_connect(bin, "about-to-finish", G_CALLBACK(on_about_to_finish), NULL);
	g_signal_connect(bin, "source-setup", G_CALLBACK(on_source_setup), NULL);
	GstBus *b = gst_element_get_bus(bin);
	gst_bus_add_watch(b, on_bus, NULL);
	gst_object_unref(b);
	double v = g_key_file_get_double(settings, "Music", "volume", NULL);
	if (g_key_file_has_key(settings, "Music", "volume", NULL))
		volume = CLAMP(v, 0, 1);
	if (g_getenv("G4_MUSIC_VOLUME"))
		volume = CLAMP(g_ascii_strtod(g_getenv("G4_MUSIC_VOLUME"), NULL), 0, 1);
	g_object_set(bin, "volume", volume * volume, NULL);
	player_shuffle = g_key_file_get_boolean(settings, "Music", "shuffle", NULL);
	player_repeat = CLAMP(g_key_file_get_integer(settings, "Music", "repeat", NULL), REPEAT_OFF, REPEAT_ONE);
}

void player_shutdown(void)
{
	if (bin)
		gst_element_set_state(bin, GST_STATE_NULL);
}
