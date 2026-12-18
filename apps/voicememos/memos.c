/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The recordings: the .opus (and .ogg) files in ~/Music/Voice Memos. Beside them,
 * outside that folder, Voice Memos remembers each one's date and length (in
 * ~/.local/share/g4linux/voicememos/memos.ini) and its waveform (in
 * ~/.cache/g4linux/voicememos, checked against the file's size and time, and made
 * again by reading the file if it doesn't match). */
#include "voicememos.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <string.h>

static char *dir;

const char *memos_dir(void)
{
	if (!dir) {
		const char *music = g_get_user_special_dir(G_USER_DIRECTORY_MUSIC);
		g_autofree char *m = music ? g_strdup(music) : g_build_filename(g_get_home_dir(), "Music", NULL);
		dir = g_build_filename(m, "Voice Memos", NULL);
	}
	return dir;
}

static char *index_path(void)
{
	return g_build_filename(g_get_user_data_dir(), "g4linux", "voicememos", "memos.ini", NULL);
}

static char *peaks_path(const char *file)
{
	g_autofree char *base = g_path_get_basename(file);
	g_autofree char *name = g_strconcat(base, ".peaks", NULL);
	return g_build_filename(g_get_user_cache_dir(), "g4linux", "voicememos", name, NULL);
}

static GKeyFile *index_load(void)
{
	GKeyFile *k = g_key_file_new();
	g_autofree char *p = index_path();
	g_key_file_load_from_file(k, p, G_KEY_FILE_NONE, NULL);
	return k;
}

static void index_save(GKeyFile *k)
{
	g_autofree char *p = index_path();
	g_autofree char *d = g_path_get_dirname(p);
	g_mkdir_with_parents(d, 0700);
	g_key_file_save_to_file(k, p, NULL);
}

void memo_free(Memo *m)
{
	if (!m)
		return;
	g_free(m->path);
	g_free(m->name);
	if (m->peaks)
		g_byte_array_unref(m->peaks);
	g_free(m);
}

static gboolean is_recording(const char *f)
{
	return f[0] != '.' && (g_str_has_suffix(f, ".opus") || g_str_has_suffix(f, ".ogg") || g_str_has_suffix(f, ".oga"));
}

static gint newest_first(gconstpointer a, gconstpointer b)
{
	const Memo *x = *(Memo **)a, *y = *(Memo **)b;
	return x->recorded < y->recorded ? 1 : x->recorded > y->recorded ? -1 : g_utf8_collate(x->name, y->name);
}

GPtrArray *memos_scan(void)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)memo_free);
	g_mkdir_with_parents(memos_dir(), 0700);
	g_autoptr(GKeyFile) k = index_load();
	GDir *d = g_dir_open(memos_dir(), 0, NULL);
	const char *f;
	while (d && (f = g_dir_read_name(d))) {
		if (!is_recording(f))
			continue;
		Memo *m = g_new0(Memo, 1);
		m->path = g_build_filename(memos_dir(), f, NULL);
		const char *dot = strrchr(f, '.');
		m->name = g_strndup(f, dot - f);
		GStatBuf sb;
		gint64 mtime = g_stat(m->path, &sb) == 0 ? (gint64)sb.st_mtime : 0;
		m->recorded = g_key_file_get_int64(k, f, "recorded", NULL);
		if (!m->recorded)
			m->recorded = mtime;
		m->samples = g_key_file_get_int64(k, f, "samples", NULL);
		g_ptr_array_add(out, m);
	}
	if (d)
		g_dir_close(d);
	g_ptr_array_sort(out, newest_first);
	return out;
}

char *memos_path_for(const char *name)
{
	g_autofree char *file = g_strconcat(name, ".", audio_extension(), NULL);
	return g_build_filename(memos_dir(), file, NULL);
}

static gboolean name_taken(const char *name)
{
	static const char *exts[] = {"opus", "ogg", "oga"};
	for (guint i = 0; i < G_N_ELEMENTS(exts); i++) {
		g_autofree char *file = g_strconcat(name, ".", exts[i], NULL);
		g_autofree char *path = g_build_filename(memos_dir(), file, NULL);
		if (g_file_test(path, G_FILE_TEST_EXISTS))
			return TRUE;
	}
	return FALSE;
}

char *memos_new_name(void)
{
	for (int n = 1;; n++) {
		char *s = n == 1 ? g_strdup("New Recording") : g_strdup_printf("New Recording %d", n);
		if (!name_taken(s))
			return s;
		g_free(s);
	}
}

/* ---- The waveform's cache: "G4PK", the file's size and time, then the points ---- */

typedef struct {
	char magic[4];
	guint32 count;
	gint64 size, mtime;
} PeaksHead;

static gboolean file_id(const char *path, gint64 *size, gint64 *mtime)
{
	GStatBuf sb;
	if (g_stat(path, &sb) != 0)
		return FALSE;
	*size = sb.st_size;
	*mtime = sb.st_mtime;
	return TRUE;
}

gboolean memo_load_peaks(Memo *m)
{
	g_autofree char *p = peaks_path(m->path);
	gchar *data = NULL;
	gsize len = 0;
	PeaksHead h;
	gint64 size, mtime;
	if (!file_id(m->path, &size, &mtime) || !g_file_get_contents(p, &data, &len, NULL))
		return FALSE;
	gboolean ok = len >= sizeof h;
	if (ok) {
		memcpy(&h, data, sizeof h);
		ok = !memcmp(h.magic, "G4PK", 4) && h.size == size && h.mtime == mtime && len == sizeof h + h.count;
	}
	if (ok) {
		if (m->peaks)
			g_byte_array_unref(m->peaks);
		m->peaks = g_byte_array_sized_new(h.count);
		g_byte_array_append(m->peaks, (guint8 *)data + sizeof h, h.count);
	}
	g_free(data);
	return ok;
}

static void save_peaks(Memo *m)
{
	PeaksHead h = {{'G', '4', 'P', 'K'}, 0, 0, 0};
	if (!m->peaks || !file_id(m->path, &h.size, &h.mtime))
		return;
	h.count = m->peaks->len;
	g_autofree char *p = peaks_path(m->path);
	g_autofree char *d = g_path_get_dirname(p);
	g_mkdir_with_parents(d, 0700);
	GByteArray *b = g_byte_array_sized_new(sizeof h + h.count);
	g_byte_array_append(b, (guint8 *)&h, sizeof h);
	g_byte_array_append(b, m->peaks->data, m->peaks->len);
	g_file_set_contents(p, (char *)b->data, b->len, NULL);
	g_byte_array_unref(b);
}

void memo_remember(Memo *m)
{
	g_autoptr(GKeyFile) k = index_load();
	g_autofree char *file = g_path_get_basename(m->path);
	g_key_file_set_int64(k, file, "recorded", m->recorded);
	g_key_file_set_int64(k, file, "samples", m->samples);
	index_save(k);
	save_peaks(m);
}

gboolean memo_rename(Memo *m, const char *name, GError **error)
{
	if (!*name || strchr(name, '/') || name[0] == '.') {
		g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "A name can't have “/” in it, or start with a dot.");
		return FALSE;
	}
	if (!g_strcmp0(name, m->name))
		return TRUE;
	if (name_taken(name)) {
		g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_EXIST, "There's already a recording called “%s”.", name);
		return FALSE;
	}
	const char *dot = strrchr(m->path, '.');
	g_autofree char *file = g_strconcat(name, dot, NULL);
	g_autofree char *to = g_build_filename(memos_dir(), file, NULL);
	if (g_rename(m->path, to) != 0) {
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s", g_strerror(errno));
		return FALSE;
	}
	g_autoptr(GKeyFile) k = index_load();
	g_autofree char *old_file = g_path_get_basename(m->path);
	g_key_file_remove_group(k, old_file, NULL);
	index_save(k);
	g_autofree char *old_peaks = peaks_path(m->path);
	g_unlink(old_peaks);
	g_free(m->path);
	g_free(m->name);
	m->path = g_strdup(to);
	m->name = g_strdup(name);
	memo_remember(m);
	return TRUE;
}

gboolean memo_delete(Memo *m, GError **error)
{
	g_autoptr(GFile) f = g_file_new_for_path(m->path);
	if (!g_file_trash(f, NULL, error)) {
		/* No Trash here (another disc): it goes for good. */
		g_clear_error(error);
		if (!g_file_delete(f, NULL, error))
			return FALSE;
	}
	g_autoptr(GKeyFile) k = index_load();
	g_autofree char *file = g_path_get_basename(m->path);
	g_key_file_remove_group(k, file, NULL);
	index_save(k);
	g_autofree char *p = peaks_path(m->path);
	g_unlink(p);
	return TRUE;
}
