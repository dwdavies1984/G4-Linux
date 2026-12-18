/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The library: the songs in the Music folder and the folders added in Preferences.
 *
 * A thread walks the folders and reads the tags of each song with TagLib (GStreamer's
 * discoverer for the few files TagLib can't read). What it learns is kept in
 * ~/.cache/g4linux/music/library.json, so the next start shows the library at once;
 * after that only files whose size or time changed are read again. A second thread
 * finds each album's cover: a picture in its folder (cover.jpg, folder.jpg, front.jpg
 * ...) or one inside a song, scaled to 256 pixels square and kept in
 * ~/.cache/g4linux/music/covers/. Play counts and playlists are the person's own, in
 * ~/.local/share/g4linux/music/.
 */
#include "music.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <taglib/tag_c.h>
#include <gst/pbutils/pbutils.h>

#define INDEX_VERSION 3      /* (3: album keys folded without accents) */
#define COVER_SIZE 256

GPtrArray *lib_tracks, *lib_albums, *lib_playlists;
guint lib_generation;                /* one more each time the albums are made again */
gboolean lib_scanning, lib_loaded;

static GHashTable *by_path;        /* path -> Track* (the library's) */
static GHashTable *stats;          /* path -> gint64[2]: plays, last played */
static GHashTable *art;            /* album key -> "src\tsig" */
static gboolean had_index;
static gboolean scan_again;
static guint stats_save_id;

static const char *const AUDIO[] = {"mp3", "m4a", "m4b", "m4p", "aac", "alac", "mp4", "flac", "ogg", "oga", "opus",
				    "wav", "wave", "aif", "aiff", "aifc", "wma", "asf", "mp2", "mpc", "ape", "wv", "spx", NULL};

gboolean lib_is_audio(const char *name)
{
	const char *dot = strrchr(name, '.');
	if (!dot || name[0] == '.')
		return FALSE;
	for (int i = 0; AUDIO[i]; i++)
		if (!g_ascii_strcasecmp(dot + 1, AUDIO[i]))
			return TRUE;
	return FALSE;
}

/* ---- Tracks ---- */

Track *track_ref(Track *t)
{
	if (t)
		g_atomic_int_inc(&t->ref);
	return t;
}

void track_unref(Track *t)
{
	if (!t || !g_atomic_int_dec_and_test(&t->ref))
		return;
	g_free(t->path); g_free(t->title); g_free(t->artist); g_free(t->album); g_free(t->album_artist);
	g_free(t->genre); g_free(t->composer); g_free(t->k_title); g_free(t->k_artist); g_free(t->k_album);
	g_free(t->k_genre); g_free(t->hay); g_free(t->akey);
	g_free(t);
}

/* Lower case and without accents, for sorting, searching and grouping: "Māori"
 * is "maori". Most names are plain ASCII, done at once; the rest are taken apart
 * (NFKD) and their marks dropped. Cheap on a G4, unlike the locale's collation
 * (strxfrm), which made a cached library of a few thousand songs open slowly. */
char *fold(const char *s)
{
	if (!s)
		return g_strdup("");
	const unsigned char *p = (const unsigned char *)s;
	while (*p && *p < 0x80)
		p++;
	if (!*p)
		return g_ascii_strdown(s, -1);
	g_autofree char *n = g_utf8_normalize(s, -1, G_NORMALIZE_NFKD);
	if (!n)
		return g_utf8_casefold(s, -1);
	GString *o = g_string_sized_new(strlen(n));
	for (const char *q = n; *q; q = g_utf8_next_char(q)) {
		gunichar c = g_utf8_get_char(q);
		GUnicodeType t = g_unichar_type(c);
		if (t != G_UNICODE_NON_SPACING_MARK && t != G_UNICODE_SPACING_MARK && t != G_UNICODE_ENCLOSING_MARK)
			g_string_append_unichar(o, c);
	}
	char *f = g_utf8_casefold(o->str, o->len);
	g_string_free(o, TRUE);
	return f;
}

/* For sorting, as iTunes did: without case or accents, and without a leading "The ". */
char *sort_key(const char *s)
{
	g_autofree char *f = fold(s);
	const char *p = f;
	while (*p == ' ' || *p == '"' || *p == '\'' || *p == '(' || *p == '[' || *p == '.' || *p == '-')
		p++;
	if (g_str_has_prefix(p, "the ") && p[4])
		p += 4;
	if (!*p)
		return g_strdup("\xff");        /* the nameless last */
	return g_strdup(p);
}

/* Songs on several discs often sit in "Disc 1", "CD2" folders: one album still. */
static char *album_dir(const char *dir)
{
	g_autofree char *base = g_path_get_basename(dir), *b = g_ascii_strdown(base, -1);
	const char *p = b;
	if (g_str_has_prefix(p, "disc") || g_str_has_prefix(p, "disk"))
		p += 4;
	else if (g_str_has_prefix(p, "cd"))
		p += 2;
	else
		return g_strdup(dir);
	while (*p == ' ' || *p == '_' || *p == '-')
		p++;
	if (!g_ascii_isdigit(*p))
		return g_strdup(dir);
	return g_path_get_dirname(dir);
}

char *lib_album_key(const char *album_artist, const char *album, const char *dir)
{
	g_autofree char *who = NULL, *what = fold(album);
	if (album_artist && *album_artist)
		who = fold(album_artist);
	else {
		g_autofree char *d = album_dir(dir ? dir : "");
		who = g_strconcat("/", d, NULL);
	}
	return g_strconcat(who, "\x1f", what, NULL);
}

static void finish_track(Track *t)
{
	if (!t->title || !*t->title) {
		g_free(t->title);
		g_autofree char *base = g_path_get_basename(t->path);
		char *dot = strrchr(base, '.');
		if (dot && dot != base)
			*dot = 0;
		/* "03 - Song" -> "Song" */
		const char *p = base;
		while (g_ascii_isdigit(*p))
			p++;
		if (p != base && (*p == ' ' || *p == '-' || *p == '.' || *p == '_')) {
			while (*p == ' ' || *p == '-' || *p == '.' || *p == '_')
				p++;
			if (!t->number)
				t->number = atoi(base);
		} else
			p = base;
		t->title = g_strdup(*p ? p : base);
	}
	t->k_title = sort_key(t->title);
	t->k_artist = sort_key(t->album_artist && *t->album_artist ? t->album_artist : t->artist);
	t->k_album = sort_key(t->album);
	t->k_genre = sort_key(t->genre);
	g_autofree char *words = g_strjoin(" ", t->title, t->artist ? t->artist : "", t->album ? t->album : "",
					   t->album_artist ? t->album_artist : "", t->genre ? t->genre : "",
					   t->composer ? t->composer : "", NULL);
	t->hay = fold(words);
	if (!t->akey) {
		g_autofree char *dir = g_path_get_dirname(t->path);
		t->akey = lib_album_key(t->album_artist, t->album, dir);
	}
}

static char *take(char *s)
{
	if (!s)
		return NULL;
	char *r = *s ? g_strstrip(g_strdup(s)) : NULL;
	taglib_free(s);
	if (r && !*r) {
		g_free(r);
		r = NULL;
	}
	return r;
}

static char *prop(TagLib_File *f, const char *name)
{
	char **v = taglib_property_get(f, name);
	char *r = v && v[0] && *v[0] ? g_strstrip(g_strdup(v[0])) : NULL;
	if (v)
		taglib_property_free(v);
	return r;
}

/* For a file TagLib can't read: ask GStreamer what it is. */
static void discover(Track *t)
{
	g_autoptr(GstDiscoverer) d = gst_discoverer_new(5 * GST_SECOND, NULL);
	if (!d)
		return;
	g_autofree char *uri = g_filename_to_uri(t->path, NULL, NULL);
	g_autoptr(GstDiscovererInfo) info = uri ? gst_discoverer_discover_uri(d, uri, NULL) : NULL;
	if (!info)
		return;
	GstClockTime len = gst_discoverer_info_get_duration(info);
	if (GST_CLOCK_TIME_IS_VALID(len))
		t->length = (int)((len + GST_SECOND / 2) / GST_SECOND);
	const GstTagList *tags = gst_discoverer_info_get_tags(info);
	if (!tags)
		return;
	char *s;
	if (!t->title && gst_tag_list_get_string(tags, GST_TAG_TITLE, &s)) t->title = s;
	if (!t->artist && gst_tag_list_get_string(tags, GST_TAG_ARTIST, &s)) t->artist = s;
	if (!t->album && gst_tag_list_get_string(tags, GST_TAG_ALBUM, &s)) t->album = s;
	if (!t->album_artist && gst_tag_list_get_string(tags, GST_TAG_ALBUM_ARTIST, &s)) t->album_artist = s;
	if (!t->genre && gst_tag_list_get_string(tags, GST_TAG_GENRE, &s)) t->genre = s;
	guint n;
	if (!t->number && gst_tag_list_get_uint(tags, GST_TAG_TRACK_NUMBER, &n)) t->number = n;
	if (!t->disc && gst_tag_list_get_uint(tags, GST_TAG_ALBUM_VOLUME_NUMBER, &n)) t->disc = n;
	GDate *date;
	if (!t->year && gst_tag_list_get_date(tags, GST_TAG_DATE, &date)) {
		if (g_date_valid(date))
			t->year = g_date_get_year(date);
		g_date_free(date);
	}
}

static Track *read_track(const char *path, const struct stat *st, gint64 dmtime)
{
	Track *t = g_new0(Track, 1);
	t->ref = 1;
	t->path = g_strdup(path);
	t->mtime = st->st_mtime;
	t->size = st->st_size;
	t->dmtime = dmtime;
	TagLib_File *f = taglib_file_new(path);
	gboolean ok = f && taglib_file_is_valid(f);
	if (ok) {
		TagLib_Tag *tag = taglib_file_tag(f);
		if (tag) {
			t->title = take(taglib_tag_title(tag));
			t->artist = take(taglib_tag_artist(tag));
			t->album = take(taglib_tag_album(tag));
			t->genre = take(taglib_tag_genre(tag));
			t->year = taglib_tag_year(tag);
			t->number = taglib_tag_track(tag);
		}
		const TagLib_AudioProperties *ap = taglib_file_audioproperties(f);
		if (ap)
			t->length = taglib_audioproperties_length(ap);
		t->album_artist = prop(f, "ALBUMARTIST");
		t->composer = prop(f, "COMPOSER");
		g_autofree char *disc = prop(f, "DISCNUMBER");
		if (disc)
			t->disc = atoi(disc);
	}
	if (f)
		taglib_file_free(f);
	/* TagLib can't read it, or can't tell its length (a VBR MP3 without a Xing
	 * header): GStreamer can. */
	if (!ok || t->length <= 0)
		discover(t);
	finish_track(t);
	return t;
}

Track *track_new_from_file(const char *path)
{
	struct stat st;
	if (stat(path, &st) || !S_ISREG(st.st_mode))
		return NULL;
	return read_track(path, &st, 0);
}

/* ---- Where things are kept ---- */

char *lib_cache_dir(void)
{
	char *d = g_build_filename(g_get_user_cache_dir(), "g4linux", "music", NULL);
	g_mkdir_with_parents(d, 0755);
	return d;
}

char *lib_data_dir(void)
{
	char *d = g_build_filename(g_get_user_data_dir(), "g4linux", "music", NULL);
	g_mkdir_with_parents(d, 0755);
	return d;
}

static char *index_file(void)
{
	g_autofree char *d = lib_cache_dir();
	/* A test library (--library) keeps its own index. */
	if (library_override) {
		g_autofree char *h = g_compute_checksum_for_string(G_CHECKSUM_MD5, library_override, -1);
		g_autofree char *name = g_strdup_printf("library-%.8s.json", h);
		return g_build_filename(d, name, NULL);
	}
	return g_build_filename(d, "library.json", NULL);
}

char *lib_cover_file(const char *akey)
{
	g_autofree char *d = lib_cache_dir(), *h = g_compute_checksum_for_string(G_CHECKSUM_MD5, akey, -1);
	g_autofree char *covers = g_build_filename(d, "covers", NULL);
	g_mkdir_with_parents(covers, 0755);
	g_autofree char *name = g_strconcat(h, ".jpg", NULL);
	return g_build_filename(covers, name, NULL);
}

GStrv lib_folders(void)
{
	GPtrArray *a = g_ptr_array_new();
	if (library_override)
		g_ptr_array_add(a, g_strdup(library_override));
	else {
		const char *m = g_get_user_special_dir(G_USER_DIRECTORY_MUSIC);
		g_ptr_array_add(a, m && strcmp(m, g_get_home_dir()) ? g_strdup(m)
								  : g_build_filename(g_get_home_dir(), "Music", NULL));
		g_auto(GStrv) more = g_key_file_get_string_list(settings, "Library", "folders", NULL, NULL);
		for (char **f = more; f && *f; f++)
			if (**f && strcmp(*f, a->pdata[0]))
				g_ptr_array_add(a, g_strdup(*f));
	}
	g_ptr_array_add(a, NULL);
	return (GStrv)g_ptr_array_free(a, FALSE);
}

/* ---- JSON out ---- */

static void put_str(GString *o, const char *s)
{
	g_string_append_c(o, '"');
	for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
		if (*p == '"' || *p == '\\')
			g_string_append_c(o, '\\'), g_string_append_c(o, *p);
		else if (*p < 0x20)
			g_string_append_printf(o, "\\u%04x", *p);
		else
			g_string_append_c(o, *p);
	}
	g_string_append_c(o, '"');
}

static void put_field(GString *o, const char *name, const char *s)
{
	if (!s || !*s)
		return;
	g_string_append_printf(o, ",\"%s\":", name);
	put_str(o, s);
}

static void save_index(void)
{
	GString *o = g_string_sized_new(256 * (lib_tracks->len + 4));
	g_string_append_printf(o, "{\"version\":%d,\"tracks\":[", INDEX_VERSION);
	for (guint i = 0; i < lib_tracks->len; i++) {
		Track *t = lib_tracks->pdata[i];
		g_string_append(o, i ? ",\n{\"p\":" : "\n{\"p\":");
		put_str(o, t->path);
		put_field(o, "t", t->title);
		put_field(o, "a", t->artist);
		put_field(o, "al", t->album);
		put_field(o, "aa", t->album_artist);
		put_field(o, "g", t->genre);
		put_field(o, "c", t->composer);
		g_string_append_printf(o, ",\"n\":%d,\"d\":%d,\"y\":%d,\"l\":%d,\"m\":%" G_GINT64_FORMAT ",\"s\":%" G_GINT64_FORMAT
				       ",\"dm\":%" G_GINT64_FORMAT ",\"ad\":%" G_GINT64_FORMAT "}",
				       t->number, t->disc, t->year, t->length, t->mtime, t->size, t->dmtime, t->added);
	}
	g_string_append(o, "],\n\"art\":{");
	GHashTableIter it;
	gpointer k, v;
	gboolean first = TRUE;
	g_hash_table_iter_init(&it, art);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		g_string_append(o, first ? "\n" : ",\n");
		first = FALSE;
		put_str(o, k);
		g_string_append_c(o, ':');
		put_str(o, v);
	}
	g_string_append(o, "}}\n");
	g_autofree char *f = index_file();
	g_file_set_contents(f, o->str, o->len, NULL);
	g_string_free(o, TRUE);
}

/* ---- The scanner ---- */

typedef struct {
	gint64 mtime, size;
} Seen;

enum { MSG_CACHED, MSG_PROGRESS, MSG_DONE };

typedef struct {
	int kind;
	GPtrArray *tracks;         /* Track*, owned */
	GHashTable *art;           /* MSG_CACHED: the index's covers */
	GHashTable *seen;          /* MSG_DONE: every path found */
	GStrv missing;             /* folders that couldn't be read */
	int count;
	gboolean had_index;
} ScanMsg;

typedef struct {
	GStrv folders;
	char *index;
	GHashTable *known;         /* path -> Seen* (NULL: read the index) */
	GPtrArray *changed;
	GHashTable *seen;
	GHashTable *dirs_visited;
	int count;
	gint64 last_post;
} Scan;

static gboolean on_scan_msg(gpointer data);

static void post(ScanMsg *m)
{
	/* The library from the index straight away, before the window's first drawing;
	 * progress and the rest when the window has nothing better to do. */
	g_idle_add_full(m->kind == MSG_CACHED ? G_PRIORITY_DEFAULT : G_PRIORITY_DEFAULT_IDLE, on_scan_msg, m, NULL);
}

static const char *jstr(JsonObject *o, const char *k)
{
	JsonNode *n = json_object_get_member(o, k);
	return n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : NULL;
}

static gint64 jint(JsonObject *o, const char *k)
{
	JsonNode *n = json_object_get_member(o, k);
	return n && JSON_NODE_HOLDS_VALUE(n) ? json_node_get_int(n) : 0;
}

static char *jdup(JsonObject *o, const char *k)
{
	const char *s = jstr(o, k);
	return s && *s ? g_strdup(s) : NULL;
}

static void load_index(Scan *s)
{
	s->known = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	g_autoptr(JsonParser) p = json_parser_new();
	gint64 t0 = g_get_monotonic_time();
	if (!json_parser_load_from_mapped_file(p, s->index, NULL))
		return;
	if (g_getenv("G4_MUSIC_DEBUG"))
		g_printerr("music: index parsed in %.2f s\n", (g_get_monotonic_time() - t0) / 1e6);
	JsonNode *root = json_parser_get_root(p);
	if (!root || !JSON_NODE_HOLDS_OBJECT(root))
		return;
	JsonObject *r = json_node_get_object(root);
	if (jint(r, "version") != INDEX_VERSION)
		return;
	JsonArray *a = json_object_has_member(r, "tracks") ? json_object_get_array_member(r, "tracks") : NULL;
	ScanMsg *m = g_new0(ScanMsg, 1);
	m->kind = MSG_CACHED;
	m->had_index = TRUE;
	m->tracks = g_ptr_array_new();
	m->art = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	for (guint i = 0; a && i < json_array_get_length(a); i++) {
		JsonObject *o = json_array_get_object_element(a, i);
		const char *path = o ? jstr(o, "p") : NULL;
		if (!path)
			continue;
		Track *t = g_new0(Track, 1);
		t->ref = 1;
		t->path = g_strdup(path);
		t->title = jdup(o, "t");
		t->artist = jdup(o, "a");
		t->album = jdup(o, "al");
		t->album_artist = jdup(o, "aa");
		t->genre = jdup(o, "g");
		t->composer = jdup(o, "c");
		t->number = jint(o, "n");
		t->disc = jint(o, "d");
		t->year = jint(o, "y");
		t->length = jint(o, "l");
		t->mtime = jint(o, "m");
		t->size = jint(o, "s");
		t->dmtime = jint(o, "dm");
		t->added = jint(o, "ad");
		finish_track(t);
		Seen *k = g_new(Seen, 1);
		k->mtime = t->mtime;
		k->size = t->size;
		g_hash_table_replace(s->known, g_strdup(path), k);
		g_ptr_array_add(m->tracks, t);
	}
	if (g_getenv("G4_MUSIC_DEBUG"))
		g_printerr("music: index made into %u songs in %.2f s (in the background)\n", m->tracks->len,
			   (g_get_monotonic_time() - t0) / 1e6);
	JsonObject *ao = json_object_has_member(r, "art") ? json_object_get_object_member(r, "art") : NULL;
	if (ao) {
		g_autoptr(GList) keys = json_object_get_members(ao);
		for (GList *l = keys; l; l = l->next) {
			const char *v = jstr(ao, l->data);
			if (v)
				g_hash_table_replace(m->art, g_strdup(l->data), g_strdup(v));
		}
	}
	post(m);
}

static void progress(Scan *s)
{
	gint64 now = g_get_monotonic_time();
	if (now - s->last_post < 400000)
		return;
	s->last_post = now;
	ScanMsg *m = g_new0(ScanMsg, 1);
	m->kind = MSG_PROGRESS;
	m->count = s->count;
	post(m);
}

static void walk(Scan *s, const char *dir, int depth)
{
	if (depth > 24)
		return;
	int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return;
	struct stat dst;
	if (fstat(fd, &dst)) {
		close(fd);
		return;
	}
	/* Links can make loops: each folder once. */
	g_autofree char *id = g_strdup_printf("%lx:%lx", (unsigned long)dst.st_dev, (unsigned long)dst.st_ino);
	if (!g_hash_table_add(s->dirs_visited, g_steal_pointer(&id))) {
		close(fd);
		return;
	}
	DIR *d = fdopendir(fd);
	if (!d) {
		close(fd);
		return;
	}
	GPtrArray *subdirs = g_ptr_array_new_with_free_func(g_free);
	struct dirent *e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.')
			continue;
		gboolean is_dir = e->d_type == DT_DIR, is_file = e->d_type == DT_REG;
		struct stat st;
		gboolean have_st = FALSE;
		if (e->d_type == DT_UNKNOWN || e->d_type == DT_LNK) {
			if (fstatat(fd, e->d_name, &st, 0))
				continue;
			have_st = TRUE;
			is_dir = S_ISDIR(st.st_mode);
			is_file = S_ISREG(st.st_mode);
		}
		if (is_dir) {
			/* Voice Memos keeps its recordings in Music/Voice Memos; they aren't songs. */
			if (!strcmp(e->d_name, "Voice Memos"))
				continue;
			g_ptr_array_add(subdirs, g_build_filename(dir, e->d_name, NULL));
			continue;
		}
		if (!is_file || !lib_is_audio(e->d_name))
			continue;
		if (!have_st && fstatat(fd, e->d_name, &st, 0))
			continue;
		char *path = g_build_filename(dir, e->d_name, NULL);
		Seen *k = g_hash_table_lookup(s->known, path);
		if (!k || k->mtime != st.st_mtime || k->size != st.st_size) {
			if (g_getenv("G4_MUSIC_DEBUG"))
				g_printerr("music: reading %s (%s)\n", path, k ? "changed" : "new");
			g_ptr_array_add(s->changed, read_track(path, &st, dst.st_mtime));
		}
		g_hash_table_add(s->seen, path);
		s->count++;
		progress(s);
	}
	closedir(d);
	g_ptr_array_sort(subdirs, (GCompareFunc)g_strcmp0);
	for (guint i = 0; i < subdirs->len; i++)
		walk(s, subdirs->pdata[i], depth + 1);
	g_ptr_array_unref(subdirs);
}

static gpointer scan_thread(gpointer data)
{
	Scan *s = data;
	if (!s->known)
		load_index(s);
	s->changed = g_ptr_array_new();
	s->seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	s->dirs_visited = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GPtrArray *missing = g_ptr_array_new();
	for (char **f = s->folders; *f; f++) {
		if (!g_file_test(*f, G_FILE_TEST_IS_DIR))
			g_ptr_array_add(missing, g_strdup(*f));
		else
			walk(s, *f, 0);
	}
	g_ptr_array_add(missing, NULL);
	ScanMsg *m = g_new0(ScanMsg, 1);
	m->kind = MSG_DONE;
	m->tracks = s->changed;
	m->seen = s->seen;
	m->count = s->count;
	m->missing = (GStrv)g_ptr_array_free(missing, FALSE);
	post(m);
	g_hash_table_unref(s->known);
	g_hash_table_unref(s->dirs_visited);
	g_strfreev(s->folders);
	g_free(s->index);
	g_free(s);
	return NULL;
}

/* ---- Albums ---- */

static void album_free(Album *a)
{
	g_free(a->key); g_free(a->title); g_free(a->artist); g_free(a->genre); g_free(a->k_sort); g_free(a->cover);
	g_ptr_array_unref(a->tracks);
	g_free(a);
}

static int by_disc_track(gconstpointer pa, gconstpointer pb)
{
	const Track *a = *(Track **)pa, *b = *(Track **)pb;
	if (a->disc != b->disc)
		return a->disc - b->disc;
	if (a->number != b->number)
		return a->number - b->number;
	return strcmp(a->k_title, b->k_title);
}

static int by_artist_album(gconstpointer pa, gconstpointer pb)
{
	const Album *a = *(Album **)pa, *b = *(Album **)pb;
	return strcmp(a->k_sort, b->k_sort);
}

/* What a cover's source must still match: the album's songs, and their folders. */
static guint64 album_sig(Album *a)
{
	guint64 h = a->tracks->len;
	for (guint i = 0; i < a->tracks->len; i++) {
		Track *t = a->tracks->pdata[i];
		h = h * 1000003u ^ (guint64)t->mtime ^ ((guint64)t->dmtime << 20) ^ g_str_hash(t->path);
	}
	return h;
}

static void cover_worker_start(void);
static GPtrArray *cover_wanted;    /* Album keys */

static void build_albums(void)
{
	GPtrArray *old = lib_albums;
	lib_generation++;
	GHashTable *keyed = g_hash_table_new(g_str_hash, g_str_equal);
	lib_albums = g_ptr_array_new_with_free_func((GDestroyNotify)album_free);
	for (guint i = 0; i < lib_tracks->len; i++) {
		Track *t = lib_tracks->pdata[i];
		if (t->path[0] != '/')
			continue;
		Album *a = g_hash_table_lookup(keyed, t->akey);
		if (!a) {
			a = g_new0(Album, 1);
			a->key = g_strdup(t->akey);
			a->title = g_strdup(t->album ? t->album : "Unknown Album");
			a->artist = g_strdup(t->album_artist ? t->album_artist : t->artist ? t->artist : "Unknown Artist");
			a->tracks = g_ptr_array_new();
			g_hash_table_insert(keyed, a->key, a);
			g_ptr_array_add(lib_albums, a);
		} else if (!t->album_artist && g_strcmp0(a->artist, t->artist ? t->artist : "Unknown Artist") &&
			   strcmp(a->artist, "Various Artists")) {
			g_free(a->artist);
			a->artist = g_strdup("Various Artists");
		}
		if (t->year > a->year)
			a->year = t->year;
		if (!a->genre && t->genre)
			a->genre = g_strdup(t->genre);
		a->length += t->length;
		g_ptr_array_add(a->tracks, t);
		t->alb = a;
	}
	if (!cover_wanted)
		cover_wanted = g_ptr_array_new_with_free_func(g_free);
	for (guint i = 0; i < lib_albums->len; i++) {
		Album *a = lib_albums->pdata[i];
		g_ptr_array_sort(a->tracks, by_disc_track);
		g_autofree char *ka = sort_key(strcmp(a->artist, "Various Artists") ? a->artist : "\xef\xbf\xbf");
		g_autofree char *kt = sort_key(a->title);
		a->k_sort = g_strconcat(ka, "\x01\x01", kt, NULL);
		g_autofree char *file = lib_cover_file(a->key);
		if (g_file_test(file, G_FILE_TEST_EXISTS))
			a->cover = g_strdup(file);
		/* Look (again) for its cover when its songs or folder changed. */
		const char *was = g_hash_table_lookup(art, a->key);
		g_autofree char *sig = g_strdup_printf("%" G_GINT64_MODIFIER "x", album_sig(a));
		const char *tab = was ? strchr(was, '\t') : NULL;
		if (!tab || strcmp(tab + 1, sig))
			g_ptr_array_add(cover_wanted, g_strdup(a->key));
		else if (!a->cover)
			online_want_cover(a);
	}
	g_ptr_array_sort(lib_albums, by_artist_album);
	g_hash_table_unref(keyed);
	if (old)
		g_ptr_array_unref(old);
	if (cover_wanted->len)
		cover_worker_start();
}

/* ---- Taking in what the scanner found ---- */

static void adopt(Track *t)
{
	gint64 *st = g_hash_table_lookup(stats, t->path);
	if (st) {
		t->plays = st[0];
		t->last_played = st[1];
	}
	g_hash_table_replace(by_path, t->path, t);
	g_ptr_array_add(lib_tracks, t);
}

static void start_scan(GHashTable *known);

static gint64 scan_began;

static void timed(const char *what, int n, gint64 since)
{
	if (g_getenv("G4_MUSIC_DEBUG"))
		g_printerr("music: %s: %d songs, %.2f s\n", what, n, (g_get_monotonic_time() - since) / 1e6);
}

static gboolean on_scan_msg(gpointer data)
{
	ScanMsg *m = data;
	if (m->kind == MSG_PROGRESS) {
		g_autofree char *s = g_strdup_printf("Looking for music… %d songs", m->count);
		ui_status(s);
	} else if (m->kind == MSG_CACHED) {
		had_index = TRUE;
		g_hash_table_remove_all(by_path);
		g_ptr_array_set_size(lib_tracks, 0);
		for (guint i = 0; i < m->tracks->len; i++)
			adopt(m->tracks->pdata[i]);
		g_hash_table_unref(art);
		art = g_hash_table_ref(m->art);
		timed("index read", m->tracks->len, scan_began);
		gint64 t = g_get_monotonic_time();
		build_albums();
		lib_loaded = TRUE;
		player_library_changed();
		ui_library_changed();
		timed("albums made and shown", m->tracks->len, t);
	} else {
		gboolean changed = m->tracks->len > 0;
		int nread = m->tracks->len;
		gint64 now = g_get_real_time() / G_USEC_PER_SEC;
		for (guint i = 0; i < m->tracks->len; i++) {
			Track *t = m->tracks->pdata[i], *was = g_hash_table_lookup(by_path, t->path);
			if (was) {
				t->added = was->added;
				g_hash_table_remove(by_path, was->path);
				g_ptr_array_remove_fast(lib_tracks, was);   /* (drops its ref) */
			} else {
				t->added = had_index ? now : t->mtime;
			}
			adopt(t);
		}
		/* Songs no longer there go, unless their whole folder is missing (a disk
		 * not plugged in): those stay until it's back. */
		for (guint i = lib_tracks->len; i-- > 0;) {
			Track *t = lib_tracks->pdata[i];
			if (t->path[0] != '/' || g_hash_table_contains(m->seen, t->path))
				continue;
			gboolean away = FALSE;
			for (char **f = m->missing; *f && !away; f++)
				away = g_str_has_prefix(t->path, *f);
			if (away)
				continue;
			g_hash_table_remove(by_path, t->path);
			g_ptr_array_remove_index_fast(lib_tracks, i);
			changed = TRUE;
		}
		g_ptr_array_unref(m->tracks);
		m->tracks = NULL;
		g_hash_table_unref(m->seen);
		g_strfreev(m->missing);
		lib_scanning = FALSE;
		timed("looked at the folders", m->count, scan_began);
		if (g_getenv("G4_MUSIC_DEBUG"))
			g_printerr("music: %d of them read anew\n", nread);
		gint64 t = g_get_monotonic_time();
		if (changed || !lib_loaded) {
			build_albums();
			lib_loaded = TRUE;
			save_index();
			player_library_changed();
			ui_library_changed();
			timed("albums made, index saved and shown", lib_tracks->len, t);
		} else if (!had_index) {
			save_index();
		}
		had_index = TRUE;
		ui_status(NULL);
		if (scan_again) {
			scan_again = FALSE;
			lib_scan();
		}
	}
	if (m->tracks)
		g_ptr_array_unref(m->tracks);
	if (m->art)
		g_hash_table_unref(m->art);
	g_free(m);
	return G_SOURCE_REMOVE;
}

static void start_scan(GHashTable *known)
{
	Scan *s = g_new0(Scan, 1);
	s->folders = lib_folders();
	s->index = index_file();
	s->known = known;
	lib_scanning = TRUE;
	scan_began = g_get_monotonic_time();
	g_thread_unref(g_thread_new("music-scan", scan_thread, s));
}

void lib_scan(void)
{
	if (lib_scanning) {
		scan_again = TRUE;
		return;
	}
	if (!lib_loaded) {
		start_scan(NULL);
		return;
	}
	GHashTable *known = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	for (guint i = 0; i < lib_tracks->len; i++) {
		Track *t = lib_tracks->pdata[i];
		Seen *k = g_new(Seen, 1);
		k->mtime = t->mtime;
		k->size = t->size;
		g_hash_table_replace(known, g_strdup(t->path), k);
	}
	start_scan(known);
}

Track *lib_find(const char *path)
{
	return path ? g_hash_table_lookup(by_path, path) : NULL;
}

/* ---- Covers ---- */

GdkPixbuf *lib_square(GdkPixbuf *src, int size)
{
	int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src), s = MIN(w, h);
	g_autoptr(GdkPixbuf) sq = gdk_pixbuf_new_subpixbuf(src, (w - s) / 2, (h - s) / 2, s, s);
	GdkPixbuf *out = gdk_pixbuf_scale_simple(sq, size, size, GDK_INTERP_BILINEAR);
	if (out && gdk_pixbuf_get_has_alpha(out)) {
		/* JPEG has no alpha: put it on white. */
		GdkPixbuf *flat = gdk_pixbuf_composite_color_simple(out, size, size, GDK_INTERP_NEAREST, 255, 8, 0xffffff, 0xffffff);
		g_object_unref(out);
		out = flat;
	}
	return out;
}

gboolean lib_save_cover_jpeg(GdkPixbuf *src, const char *file)
{
	g_autoptr(GdkPixbuf) sq = lib_square(src, COVER_SIZE);
	if (!sq)
		return FALSE;
	g_autofree char *tmp = g_strconcat(file, ".part", NULL);
	if (!gdk_pixbuf_save(sq, tmp, "jpeg", NULL, "quality", "90", NULL))
		return FALSE;
	return rename(tmp, file) == 0;
}

static void on_size_prepared(GdkPixbufLoader *l, int w, int h, gpointer u)
{
	(void)u;
	int s = MIN(w, h);
	if (s > COVER_SIZE * 2) {
		double k = COVER_SIZE * 2.0 / s;
		gdk_pixbuf_loader_set_size(l, MAX(1, (int)(w * k)), MAX(1, (int)(h * k)));
	}
}

static GdkPixbuf *pixbuf_from_data(const void *data, gsize len)
{
	g_autoptr(GdkPixbufLoader) l = gdk_pixbuf_loader_new();
	g_signal_connect(l, "size-prepared", G_CALLBACK(on_size_prepared), NULL);
	gboolean ok = gdk_pixbuf_loader_write(l, data, len, NULL);
	ok = gdk_pixbuf_loader_close(l, NULL) && ok;
	GdkPixbuf *p = ok ? gdk_pixbuf_loader_get_pixbuf(l) : NULL;
	return p ? g_object_ref(p) : NULL;
}

static GdkPixbuf *pixbuf_from_file(const char *file)
{
	int w, h;
	if (!gdk_pixbuf_get_file_info(file, &w, &h) || w < 16 || h < 16)
		return NULL;
	int s = MIN(w, h);
	if (s > COVER_SIZE * 2) {
		double k = COVER_SIZE * 2.0 / s;
		return gdk_pixbuf_new_from_file_at_scale(file, MAX(1, (int)(w * k)), MAX(1, (int)(h * k)), FALSE, NULL);
	}
	return gdk_pixbuf_new_from_file(file, NULL);
}

static int image_rank(const char *name)
{
	const char *dot = strrchr(name, '.');
	if (!dot || (g_ascii_strcasecmp(dot, ".jpg") && g_ascii_strcasecmp(dot, ".jpeg") && g_ascii_strcasecmp(dot, ".png")))
		return 0;
	static const char *const best[] = {"cover", "folder", "front", "albumart", "album", "artwork", "art", "scan", NULL};
	g_autofree char *low = g_ascii_strdown(name, dot - name);
	for (int i = 0; best[i]; i++)
		if (!strcmp(low, best[i]))
			return 100 - i;
	for (int i = 0; best[i]; i++)
		if (strstr(low, best[i]))
			return 50 - i;
	return 1;
}

static char *folder_image(const char *dir)
{
	g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
	if (!d)
		return NULL;
	const char *n, *pick = NULL;
	char *picked = NULL;
	int best = 0, any = 0;
	while ((n = g_dir_read_name(d))) {
		int r = image_rank(n);
		if (r)
			any++;
		if (r > best) {
			best = r;
			pick = n;
			g_free(picked);
			picked = g_build_filename(dir, pick, NULL);
		}
	}
	/* A lone picture of no particular name counts; one of many doesn't. */
	if (best == 1 && any > 1) {
		g_free(picked);
		return NULL;
	}
	return picked;
}

static GdkPixbuf *embedded_picture(const char *path)
{
	TagLib_File *f = taglib_file_new(path);
	GdkPixbuf *p = NULL;
	if (f && taglib_file_is_valid(f)) {
		TagLib_Complex_Property_Attribute ***props = taglib_complex_property_get(f, "PICTURE");
		if (props) {
			TagLib_Complex_Property_Picture_Data pic = {0};
			taglib_picture_from_complex_property(props, &pic);
			if (pic.data && pic.size > 64)
				p = pixbuf_from_data(pic.data, pic.size);
			taglib_complex_property_free(props);
		}
	}
	if (f)
		taglib_file_free(f);
	return p;
}

typedef struct {
	char *key, *sig, *file;
	GStrv paths;
	char *how;                  /* file, embedded, none */
} CoverJob;

static GAsyncQueue *cover_done;
static gboolean cover_running;

static void cover_job_free(CoverJob *j)
{
	g_free(j->key); g_free(j->sig); g_free(j->file); g_strfreev(j->paths); g_free(j->how);
	g_free(j);
}

void lib_cover_found(const char *akey, const char *how)
{
	for (guint i = 0; i < lib_albums->len; i++) {
		Album *a = lib_albums->pdata[i];
		if (strcmp(a->key, akey))
			continue;
		g_autofree char *file = lib_cover_file(a->key);
		g_free(a->cover);
		a->cover = g_file_test(file, G_FILE_TEST_EXISTS) ? g_strdup(file) : NULL;
		g_autofree char *sig = g_strdup_printf("%" G_GINT64_MODIFIER "x", album_sig(a));
		g_hash_table_replace(art, g_strdup(a->key), g_strdup_printf("%s\t%s", how, sig));
		ui_set_cover_for_album(a);
		break;
	}
}

static gboolean on_cover_done(gpointer u)
{
	(void)u;
	CoverJob *j;
	while ((j = g_async_queue_try_pop(cover_done))) {
		if (!strcmp(j->how, "end")) {
			cover_running = FALSE;
			save_index();
			cover_job_free(j);
			if (cover_wanted->len)
				cover_worker_start();
			continue;
		}
		const char *was = g_hash_table_lookup(art, j->key);
		/* A cover found on the internet stays until one turns up here. */
		if (!strcmp(j->how, "none") && was && g_str_has_prefix(was, "online\t") && g_file_test(j->file, G_FILE_TEST_EXISTS)) {
			g_hash_table_replace(art, g_strdup(j->key), g_strdup_printf("online\t%s", j->sig));
		} else {
			if (!strcmp(j->how, "none"))
				unlink(j->file);
			g_hash_table_replace(art, g_strdup(j->key), g_strdup_printf("%s\t%s", j->how, j->sig));
		}
		for (guint i = 0; i < lib_albums->len; i++) {
			Album *a = lib_albums->pdata[i];
			if (strcmp(a->key, j->key))
				continue;
			g_free(a->cover);
			a->cover = g_file_test(j->file, G_FILE_TEST_EXISTS) ? g_strdup(j->file) : NULL;
			ui_set_cover_for_album(a);
			if (!a->cover)
				online_want_cover(a);
			break;
		}
		cover_job_free(j);
	}
	return G_SOURCE_REMOVE;
}

static gpointer cover_thread(gpointer data)
{
	GPtrArray *jobs = data;
	for (guint i = 0; i < jobs->len; i++) {
		CoverJob *j = jobs->pdata[i];
		g_autoptr(GdkPixbuf) pix = NULL;
		g_autoptr(GHashTable) dirs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		for (char **p = j->paths; *p && !pix; p++) {
			char *dir = g_path_get_dirname(*p);
			if (!g_hash_table_add(dirs, dir))
				continue;
			g_autofree char *img = folder_image(dir);
			if (img && (pix = pixbuf_from_file(img)))
				j->how = g_strdup("file");
		}
		for (int k = 0; j->paths[k] && k < 4 && !pix; k++)
			if ((pix = embedded_picture(j->paths[k])))
				j->how = g_strdup("embedded");
		if (pix && !lib_save_cover_jpeg(pix, j->file)) {
			g_free(j->how);
			j->how = NULL;
		}
		if (!j->how)
			j->how = g_strdup("none");
		jobs->pdata[i] = NULL;
		g_async_queue_push(cover_done, j);
		g_idle_add(on_cover_done, NULL);
	}
	CoverJob *end = g_new0(CoverJob, 1);
	end->how = g_strdup("end");
	g_async_queue_push(cover_done, end);
	g_idle_add(on_cover_done, NULL);
	g_ptr_array_unref(jobs);
	return NULL;
}

static void cover_worker_start(void)
{
	if (cover_running || !cover_wanted->len)
		return;
	if (!cover_done)
		cover_done = g_async_queue_new();
	GHashTable *want = g_hash_table_new(g_str_hash, g_str_equal);
	for (guint i = 0; i < cover_wanted->len; i++)
		g_hash_table_add(want, cover_wanted->pdata[i]);
	GPtrArray *jobs = g_ptr_array_new();
	for (guint i = 0; i < lib_albums->len; i++) {
		Album *a = lib_albums->pdata[i];
		if (!g_hash_table_contains(want, a->key))
			continue;
		CoverJob *j = g_new0(CoverJob, 1);
		j->key = g_strdup(a->key);
		j->sig = g_strdup_printf("%" G_GINT64_MODIFIER "x", album_sig(a));
		j->file = lib_cover_file(a->key);
		j->paths = g_new0(char *, a->tracks->len + 1);
		for (guint k = 0; k < a->tracks->len; k++)
			j->paths[k] = g_strdup(((Track *)a->tracks->pdata[k])->path);
		g_ptr_array_add(jobs, j);
	}
	g_hash_table_unref(want);
	g_ptr_array_set_size(cover_wanted, 0);
	if (!jobs->len) {
		g_ptr_array_unref(jobs);
		return;
	}
	cover_running = TRUE;
	g_thread_unref(g_thread_new("music-covers", cover_thread, jobs));
}

/* ---- Play counts ---- */

static char *stats_file(void)
{
	g_autofree char *d = lib_data_dir();
	return g_build_filename(d, "plays.json", NULL);
}

static void load_stats(void)
{
	stats = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	g_autoptr(JsonParser) p = json_parser_new();
	g_autofree char *f = stats_file();
	if (!json_parser_load_from_file(p, f, NULL))
		return;
	JsonNode *root = json_parser_get_root(p);
	if (!root || !JSON_NODE_HOLDS_OBJECT(root))
		return;
	JsonObject *o = json_node_get_object(root);
	g_autoptr(GList) keys = json_object_get_members(o);
	for (GList *l = keys; l; l = l->next) {
		JsonNode *n = json_object_get_member(o, l->data);
		if (!JSON_NODE_HOLDS_ARRAY(n))
			continue;
		JsonArray *a = json_node_get_array(n);
		gint64 *v = g_new0(gint64, 2);
		v[0] = json_array_get_length(a) > 0 ? json_array_get_int_element(a, 0) : 0;
		v[1] = json_array_get_length(a) > 1 ? json_array_get_int_element(a, 1) : 0;
		g_hash_table_replace(stats, g_strdup(l->data), v);
	}
}

void lib_save_stats(void)
{
	GString *o = g_string_new("{");
	GHashTableIter it;
	gpointer k, v;
	gboolean first = TRUE;
	g_hash_table_iter_init(&it, stats);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		gint64 *s = v;
		g_string_append(o, first ? "\n" : ",\n");
		first = FALSE;
		put_str(o, k);
		g_string_append_printf(o, ":[%" G_GINT64_FORMAT ",%" G_GINT64_FORMAT "]", s[0], s[1]);
	}
	g_string_append(o, "\n}\n");
	g_autofree char *f = stats_file();
	g_file_set_contents(f, o->str, o->len, NULL);
	g_string_free(o, TRUE);
}

static gboolean save_stats_later(gpointer u)
{
	(void)u;
	stats_save_id = 0;
	lib_save_stats();
	return G_SOURCE_REMOVE;
}

void lib_played(Track *t)
{
	if (!t || t->path[0] != '/')
		return;
	Track *in = lib_find(t->path);
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	t->plays++;
	t->last_played = now;
	if (in && in != t) {
		in->plays = t->plays;
		in->last_played = now;
	}
	gint64 *v = g_hash_table_lookup(stats, t->path);
	if (!v) {
		v = g_new0(gint64, 2);
		g_hash_table_replace(stats, g_strdup(t->path), v);
	}
	v[0] = t->plays;
	v[1] = now;
	if (!stats_save_id)
		stats_save_id = g_timeout_add_seconds(3, save_stats_later, NULL);
	ui_refresh_rows();
}

/* ---- Playlists ---- */

static char *playlists_file(void)
{
	g_autofree char *d = lib_data_dir();
	return g_build_filename(d, library_override ? "playlists-test.json" : "playlists.json", NULL);
}

Playlist *playlist_new(const char *name)
{
	Playlist *p = g_new0(Playlist, 1);
	p->name = g_strdup(name);
	p->paths = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(lib_playlists, p);
	return p;
}

void playlist_add(Playlist *p, Track *t)
{
	if (t && t->path[0] == '/')
		g_ptr_array_add(p->paths, g_strdup(t->path));
}

static void load_playlists(void)
{
	g_autoptr(JsonParser) p = json_parser_new();
	g_autofree char *f = playlists_file();
	if (!json_parser_load_from_file(p, f, NULL))
		return;
	JsonNode *root = json_parser_get_root(p);
	if (!root || !JSON_NODE_HOLDS_ARRAY(root))
		return;
	JsonArray *a = json_node_get_array(root);
	for (guint i = 0; i < json_array_get_length(a); i++) {
		JsonObject *o = json_array_get_object_element(a, i);
		const char *name = o ? jstr(o, "name") : NULL;
		if (!name)
			continue;
		Playlist *pl = playlist_new(name);
		JsonArray *paths = json_object_has_member(o, "paths") ? json_object_get_array_member(o, "paths") : NULL;
		for (guint k = 0; paths && k < json_array_get_length(paths); k++) {
			const char *s = json_array_get_string_element(paths, k);
			if (s)
				g_ptr_array_add(pl->paths, g_strdup(s));
		}
	}
}

void lib_save_playlists(void)
{
	GString *o = g_string_new("[");
	for (guint i = 0; i < lib_playlists->len; i++) {
		Playlist *p = lib_playlists->pdata[i];
		g_string_append(o, i ? ",\n{\"name\":" : "\n{\"name\":");
		put_str(o, p->name);
		g_string_append(o, ",\"paths\":[");
		for (guint k = 0; k < p->paths->len; k++) {
			if (k)
				g_string_append_c(o, ',');
			put_str(o, p->paths->pdata[k]);
		}
		g_string_append(o, "]}");
	}
	g_string_append(o, "\n]\n");
	g_autofree char *f = playlists_file();
	g_file_set_contents(f, o->str, o->len, NULL);
	g_string_free(o, TRUE);
}

GPtrArray *lib_playlist_tracks(Playlist *p)
{
	GPtrArray *a = g_ptr_array_new();
	for (guint i = 0; i < p->paths->len; i++) {
		Track *t = lib_find(p->paths->pdata[i]);
		if (t)
			g_ptr_array_add(a, t);
	}
	return a;
}

static int by_added(gconstpointer pa, gconstpointer pb)
{
	const Track *a = *(Track **)pa, *b = *(Track **)pb;
	if (a->added != b->added)
		return a->added > b->added ? -1 : 1;
	return strcmp(a->path, b->path);
}

GPtrArray *lib_recent(void)
{
	GPtrArray *a = g_ptr_array_new();
	for (guint i = 0; i < lib_tracks->len; i++)
		g_ptr_array_add(a, lib_tracks->pdata[i]);
	g_ptr_array_sort(a, by_added);
	if (a->len > 100)
		g_ptr_array_set_size(a, 100);
	return a;
}

/* Albums by when their newest song came, newest first (Recently Added). */
GPtrArray *lib_recent_albums(guint max)
{
	g_autoptr(GPtrArray) t = g_ptr_array_new();
	for (guint i = 0; i < lib_tracks->len; i++)
		g_ptr_array_add(t, lib_tracks->pdata[i]);
	g_ptr_array_sort(t, by_added);
	GHashTable *seen = g_hash_table_new(NULL, NULL);
	GPtrArray *a = g_ptr_array_new();
	for (guint i = 0; i < t->len && a->len < max; i++) {
		Album *al = ((Track *)t->pdata[i])->alb;
		if (al && g_hash_table_add(seen, al))
			g_ptr_array_add(a, al);
	}
	g_hash_table_unref(seen);
	return a;
}

static int by_plays(gconstpointer pa, gconstpointer pb)
{
	const Track *a = *(Track **)pa, *b = *(Track **)pb;
	if (a->plays != b->plays)
		return b->plays - a->plays;
	return a->last_played > b->last_played ? -1 : a->last_played < b->last_played;
}

GPtrArray *lib_most_played(void)
{
	GPtrArray *a = g_ptr_array_new();
	for (guint i = 0; i < lib_tracks->len; i++)
		if (((Track *)lib_tracks->pdata[i])->plays > 0)
			g_ptr_array_add(a, lib_tracks->pdata[i]);
	g_ptr_array_sort(a, by_plays);
	if (a->len > 25)
		g_ptr_array_set_size(a, 25);
	return a;
}

GPtrArray *lib_albums_of(GPtrArray *tracks)
{
	GHashTable *in = g_hash_table_new(NULL, NULL);
	for (guint i = 0; i < tracks->len; i++) {
		Track *t = tracks->pdata[i];
		if (t->alb)
			g_hash_table_add(in, t->alb);
	}
	GPtrArray *a = g_ptr_array_new();
	for (guint i = 0; i < lib_albums->len; i++)
		if (g_hash_table_contains(in, lib_albums->pdata[i]))
			g_ptr_array_add(a, lib_albums->pdata[i]);
	g_hash_table_unref(in);
	return a;
}

void lib_init(void)
{
	taglib_set_string_management_enabled(0);
	taglib_set_strings_unicode(1);
	lib_tracks = g_ptr_array_new_with_free_func((GDestroyNotify)track_unref);
	lib_albums = g_ptr_array_new_with_free_func((GDestroyNotify)album_free);
	lib_playlists = g_ptr_array_new();
	by_path = g_hash_table_new(g_str_hash, g_str_equal);
	art = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	load_stats();
	load_playlists();
	lib_scan();
}
