/* SPDX-License-Identifier: GPL-2.0-or-later */
/* kv.c: key=value settings files (kv.h).
 *
 * Read as g4-lock reads its file: '#' starts a comment (anywhere on a line), spaces
 * around the key and the value don't count, and a key given twice means its last
 * value. A value set again replaces that line in place; a new key goes at the end.
 * Everything else (comments, blank lines, keys this program doesn't know) stays. */
#include "kv.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

struct KvFile {
	char *path;
	GPtrArray *lines;       /* the file's lines, as they'll be written */
	GHashTable *values;     /* what kv_get has given out (key -> value) */
	gboolean existed;
};

gboolean kv_yes(const char *v)
{
	return v && (!g_ascii_strcasecmp(v, "yes") || !g_ascii_strcasecmp(v, "true") ||
		     !g_ascii_strcasecmp(v, "on") || !strcmp(v, "1"));
}

/* The key of a line, and where its value starts; FALSE for comments and the like. */
static gboolean split_line(const char *line, char **key, const char **value)
{
	const char *s = line;
	while (g_ascii_isspace(*s))
		s++;
	if (!*s || *s == '#')
		return FALSE;
	const char *eq = strchr(s, '=');
	const char *hash = strchr(s, '#');
	if (!eq || (hash && hash < eq))
		return FALSE;
	const char *end = eq;
	while (end > s && g_ascii_isspace(end[-1]))
		end--;
	if (end == s)
		return FALSE;
	*key = g_strndup(s, end - s);
	*value = eq + 1;
	return TRUE;
}

KvFile *kv_load(const char *path, const char *header)
{
	KvFile *kv = g_new0(KvFile, 1);
	kv->path = g_strdup(path);
	kv->lines = g_ptr_array_new_with_free_func(g_free);
	kv->values = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	g_autofree char *text = NULL;
	kv->existed = g_file_get_contents(path, &text, NULL, NULL);
	const char *from = kv->existed ? text : header;
	if (from && *from) {
		g_auto(GStrv) lines = g_strsplit(from, "\n", -1);
		guint n = g_strv_length(lines);
		/* (The last "line" after the final newline is empty: not a line.) */
		if (n && !*lines[n - 1])
			n--;
		for (guint i = 0; i < n; i++)
			g_ptr_array_add(kv->lines, g_strdup(lines[i]));
	}
	return kv;
}

gboolean kv_exists(KvFile *kv) { return kv->existed; }

/* The index of the key's last line, or -1. */
static int find(KvFile *kv, const char *key)
{
	int found = -1;
	for (guint i = 0; i < kv->lines->len; i++) {
		char *k = NULL;
		const char *v;
		if (split_line(kv->lines->pdata[i], &k, &v) && !strcmp(k, key))
			found = (int)i;
		g_free(k);
	}
	return found;
}

const char *kv_get(KvFile *kv, const char *key)
{
	int i = find(kv, key);
	if (i < 0)
		return NULL;
	char *k = NULL;
	const char *v;
	split_line(kv->lines->pdata[i], &k, &v);
	/* The value without its comment and spaces, kept for as long as the file is. */
	char *val = g_strdup(v);
	char *hash = strchr(val, '#');
	if (hash)
		*hash = 0;
	g_strstrip(val);
	char *before = g_hash_table_lookup(kv->values, k);
	if (before && !strcmp(before, val)) {
		g_free(k);
		g_free(val);
		return before;
	}
	g_hash_table_replace(kv->values, k, val);
	return val;
}

int kv_get_int(KvFile *kv, const char *key, int fallback)
{
	const char *v = kv_get(kv, key);
	if (!v || !*v)
		return fallback;
	char *end;
	errno = 0;
	long n = strtol(v, &end, 10);
	return errno || end == v || n < G_MININT || n > G_MAXINT ? fallback : (int)n;
}

gboolean kv_get_bool(KvFile *kv, const char *key, gboolean fallback)
{
	const char *v = kv_get(kv, key);
	return v && *v ? kv_yes(v) : fallback;
}

void kv_set(KvFile *kv, const char *key, const char *value)
{
	char *line = g_strdup_printf("%s=%s", key, value);
	int i = find(kv, key);
	if (i >= 0) {
		g_free(kv->lines->pdata[i]);
		kv->lines->pdata[i] = line;
	} else {
		g_ptr_array_add(kv->lines, line);
	}
}

void kv_set_int(KvFile *kv, const char *key, int value)
{
	char s[16];
	g_snprintf(s, sizeof s, "%d", value);
	kv_set(kv, key, s);
}

void kv_set_bool(KvFile *kv, const char *key, gboolean value) { kv_set(kv, key, value ? "yes" : "no"); }

gboolean kv_save(KvFile *kv)
{
	GString *out = g_string_new(NULL);
	for (guint i = 0; i < kv->lines->len; i++) {
		g_string_append(out, kv->lines->pdata[i]);
		g_string_append_c(out, '\n');
	}
	g_autofree char *dir = g_path_get_dirname(kv->path);
	g_mkdir_with_parents(dir, 0755);
	/* A new file, renamed over the old: g4-lock (which looks at the file's time) never
	 * reads half of one. */
	gboolean ok = g_file_set_contents(kv->path, out->str, out->len, NULL);
	g_string_free(out, TRUE);
	if (ok)
		kv->existed = TRUE;
	return ok;
}

void kv_free(KvFile *kv)
{
	if (!kv)
		return;
	g_free(kv->path);
	g_ptr_array_unref(kv->lines);
	g_hash_table_unref(kv->values);
	g_free(kv);
}
