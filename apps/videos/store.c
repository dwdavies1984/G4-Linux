/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What's remembered: for each video seen, its length and size (found when its thumbnail
 * is made), where you stopped and when, in ~/.local/share/g4linux/videos/library.ini, a
 * group a file (named by its path's MD5: paths may hold anything). And the settings,
 * ~/.config/g4linux/videos.ini.
 */
#include "videos.h"

#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

VSettings vset;
static GHashTable *videos;     /* path -> Video */
static gboolean dirty;

void video_free(Video *v)
{
	if (v) {
		g_free(v->path);
		g_free(v);
	}
}

char *store_info_file(void)
{
	return g_build_filename(g_get_user_data_dir(), "g4linux", "videos", "library.ini", NULL);
}

void store_load(void)
{
	if (videos)
		return;
	videos = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, (GDestroyNotify)video_free);
	g_autofree char *f = store_info_file();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
		return;
	g_auto(GStrv) groups = g_key_file_get_groups(k, NULL);
	for (int i = 0; groups[i]; i++) {
		char *path = g_key_file_get_string(k, groups[i], "path", NULL);
		if (!path)
			continue;
		Video *v = g_new0(Video, 1);
		v->path = path;
		v->mtime = g_key_file_get_int64(k, groups[i], "mtime", NULL);
		v->size = g_key_file_get_int64(k, groups[i], "size", NULL);
		v->duration = g_key_file_get_double(k, groups[i], "duration", NULL);
		v->w = g_key_file_get_integer(k, groups[i], "width", NULL);
		v->h = g_key_file_get_integer(k, groups[i], "height", NULL);
		v->audio_only = g_key_file_get_boolean(k, groups[i], "audio-only", NULL);
		v->position = g_key_file_get_double(k, groups[i], "position", NULL);
		v->watched = g_key_file_get_int64(k, groups[i], "watched", NULL);
		v->finished = g_key_file_get_boolean(k, groups[i], "finished", NULL);
		g_hash_table_replace(videos, v->path, v);
	}
}

void store_save(void)
{
	if (!dirty || !videos)
		return;
	g_autoptr(GKeyFile) k = g_key_file_new();
	GHashTableIter it;
	gpointer key, val;
	g_hash_table_iter_init(&it, videos);
	while (g_hash_table_iter_next(&it, &key, &val)) {
		Video *v = val;
		/* (gone from the disk: forgotten) */
		if (!g_file_test(v->path, G_FILE_TEST_EXISTS))
			continue;
		g_autofree char *g = g_compute_checksum_for_string(G_CHECKSUM_MD5, v->path, -1);
		g_key_file_set_string(k, g, "path", v->path);
		g_key_file_set_int64(k, g, "mtime", v->mtime);
		g_key_file_set_int64(k, g, "size", v->size);
		if (v->duration > 0)
			g_key_file_set_double(k, g, "duration", v->duration);
		if (v->w > 0) {
			g_key_file_set_integer(k, g, "width", v->w);
			g_key_file_set_integer(k, g, "height", v->h);
		}
		if (v->audio_only)
			g_key_file_set_boolean(k, g, "audio-only", TRUE);
		if (v->position > 0)
			g_key_file_set_double(k, g, "position", v->position);
		if (v->watched)
			g_key_file_set_int64(k, g, "watched", v->watched);
		if (v->finished)
			g_key_file_set_boolean(k, g, "finished", TRUE);
	}
	g_autofree char *f = store_info_file();
	g_autofree char *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0700);
	g_key_file_save_to_file(k, f, NULL);
	dirty = FALSE;
}

Video *store_get(const char *path)
{
	store_load();
	return g_hash_table_lookup(videos, path);
}

static Video *get_or_add(const char *path)
{
	store_load();
	Video *v = g_hash_table_lookup(videos, path);
	if (!v) {
		v = g_new0(Video, 1);
		v->path = g_strdup(path);
		g_hash_table_replace(videos, v->path, v);
		dirty = TRUE;
	}
	return v;
}

/* Found on the disk: a changed file's length and size are found again. */
void store_seen(const char *path, gint64 mtime, gint64 size)
{
	Video *v = get_or_add(path);
	if (v->mtime != mtime || v->size != size) {
		if (v->mtime || v->size) {
			v->duration = 0;
			v->w = v->h = 0;
			v->position = 0;
			v->finished = FALSE;
		}
		v->mtime = mtime;
		v->size = size;
		dirty = TRUE;
	}
}

void store_set_info(const char *path, double duration, int w, int h, gboolean audio_only)
{
	Video *v = get_or_add(path);
	if (duration > 0)
		v->duration = duration;
	v->w = w;
	v->h = h;
	v->audio_only = audio_only;
	dirty = TRUE;
}

/* Where you stopped: near the end counts as finished (and starts again next time); in
 * the first ten seconds, as not started. */
void store_set_position(const char *path, double position, double duration)
{
	Video *v = get_or_add(path);
	if (duration > 0)
		v->duration = duration;
	v->watched = g_get_real_time() / G_USEC_PER_SEC;
	double d = v->duration;
	gboolean near_end = d > 0 && (position > d - MIN(20, d * 0.05) || position >= d * 0.95);
	v->finished = v->finished || near_end;
	v->position = near_end || position < 10 ? 0 : position;
	if (!near_end && position >= 10)
		v->finished = FALSE;
	dirty = TRUE;
	store_save();
}

double store_resume_at(const char *path)
{
	Video *v = store_get(path);
	return v ? v->position : 0;
}

GPtrArray *store_all(void)
{
	store_load();
	GPtrArray *a = g_ptr_array_new();
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, videos);
	while (g_hash_table_iter_next(&it, &k, &v))
		g_ptr_array_add(a, v);
	return a;
}

/* ---- Settings ---- */

static char *settings_file(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "videos.ini", NULL);
}

void vset_load(void)
{
	vset = (VSettings){OUT_AUTO, 100, 880, 600, NULL};
	g_autofree char *f = settings_file();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
		return;
	g_autofree char *out = g_key_file_get_string(k, "Videos", "show-video-with", NULL);
	static const char *const outs[] = {"automatic", "xvideo", "software", "opengl"};
	for (int i = 0; out && i < 4; i++)
		if (!strcmp(out, outs[i]))
			vset.output = i;
	if (g_key_file_has_key(k, "Videos", "volume", NULL))
		vset.volume = CLAMP(g_key_file_get_double(k, "Videos", "volume", NULL), 0, 100);
	vset.recent = g_key_file_get_string_list(k, "Videos", "recent-locations", NULL, NULL);
	int w = g_key_file_get_integer(k, "Videos", "library-width", NULL), h = g_key_file_get_integer(k, "Videos", "library-height", NULL);
	if (w >= 400 && h >= 300) {
		vset.lib_w = w;
		vset.lib_h = h;
	}
}

void vset_save(void)
{
	g_autofree char *f = settings_file();
	g_autofree char *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_autoptr(GKeyFile) k = g_key_file_new();
	static const char *const outs[] = {"automatic", "xvideo", "software", "opengl"};
	g_key_file_set_string(k, "Videos", "show-video-with", outs[CLAMP(vset.output, 0, 3)]);
	g_key_file_set_double(k, "Videos", "volume", floor(vset.volume + .5));
	g_key_file_set_integer(k, "Videos", "library-width", vset.lib_w);
	g_key_file_set_integer(k, "Videos", "library-height", vset.lib_h);
	if (vset.recent && *vset.recent)
		g_key_file_set_string_list(k, "Videos", "recent-locations", (const char *const *)vset.recent, g_strv_length(vset.recent));
	g_key_file_save_to_file(k, f, NULL);
}

/* ---- Words ---- */

char *time_words(double secs, gboolean long_form)
{
	if (!(secs >= 0) || isinf(secs))
		secs = 0;
	int s = (int)floor(secs + 0.5), h = s / 3600, m = s / 60 % 60;
	if (h || long_form)
		return g_strdup_printf("%d:%02d:%02d", h, m, s % 60);
	return g_strdup_printf("%d:%02d", m, s % 60);
}

static gboolean ends_with_any(const char *name, const char *const *ends)
{
	const char *dot = strrchr(name, '.');
	if (!dot || name[0] == '.')
		return FALSE;
	for (int i = 0; ends[i]; i++)
		if (!g_ascii_strcasecmp(dot + 1, ends[i]))
			return TRUE;
	return FALSE;
}

gboolean is_video_name(const char *name)
{
	static const char *const ends[] = {"mp4", "m4v", "mov", "mkv", "webm", "avi", "mpg", "mpeg", "vob", "ogv", "wmv",
					   "flv", "3gp", "ts", "mts", "m2ts", "divx", "dv", NULL};
	return ends_with_any(name, ends);
}

gboolean is_playlist_name(const char *name)
{
	static const char *const ends[] = {"m3u", "m3u8", "pls", NULL};
	return ends_with_any(name, ends);
}

/* An address to stream from (http, https, rtsp...), not a file. */
gboolean is_url(const char *path)
{
	const char *c = strstr(path, "://");
	if (!c || c == path || g_str_has_prefix(path, "file://") || g_str_has_prefix(path, "cdda://"))
		return FALSE;
	for (const char *p = path; p < c; p++)
		if (!g_ascii_isalnum(*p) && *p != '+' && *p != '-' && *p != '.')
			return FALSE;
	return TRUE;
}

gboolean is_audio_name(const char *name)
{
	static const char *const ends[] = {"opus", "ogg", "oga", "mp3", "m4a", "flac", "wav", "aac", NULL};
	return ends_with_any(name, ends);
}
