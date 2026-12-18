/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Searches: Recents and the tags' places in the sidebar. Each is a place like a folder
 * (a GFile of its own, g4-recents:/// or g4-tag:///Red, which GIO never opens), whose
 * Loader is filled from a search here instead of reading one folder.
 *
 *  - Recents: what programs said they opened (GtkRecentManager, from
 *    ~/.local/share/recently-used.xbel), and documents changed in the last month in
 *    the home folder and the folders in it (Desktop, Documents...), two levels down.
 *    No indexer: a shallow look, a few thousand stat calls at most.
 *  - A tag: every item under home with that tag. The first look reads every item's
 *    user.xdg.tags (one getxattr each, skipping hidden folders); what it finds is kept
 *    for a minute, and Files' own changes to tags are written into it, so going from
 *    tag to tag costs nothing.
 *
 * Both run in a thread, and only the items found are read with GIO.
 */
#include "files.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#define RECENT_DAYS 30
#define RECENT_MAX 250
#define WALK_DIRS_MAX 6000
#define WALK_ITEMS_MAX 150000

gboolean file_is_virtual(GFile *f)
{
	return f && (g_file_has_uri_scheme(f, "g4-recents") || g_file_has_uri_scheme(f, "g4-tag"));
}

int virtual_tag(GFile *f)
{
	if (!f || !g_file_has_uri_scheme(f, "g4-tag"))
		return -1;
	char *uri = g_file_get_uri(f);
	const char *name = strlen(uri) > strlen(TAG_URI) ? uri + strlen(TAG_URI) : "";
	int i = tag_index(name);
	g_free(uri);
	return i;
}

/* GIO's own local VFS makes these: a GFile that only holds its URI (gvfs would try to
 * find a backend for the unknown scheme). */
GFile *virtual_place(int tag)
{
	char *uri = tag < 0 ? g_strdup(RECENTS_URI) : g_strconcat(TAG_URI, tag_names[tag], NULL);
	GFile *f = g_vfs_get_file_for_uri(g_vfs_get_local(), uri);
	g_free(uri);
	return f;
}

/* ---- Places being shown, so they can be read again when something changes ---- */

static GList *live;   /* Loader ids, as pointers */
static GtkRecentManager *recent;

static void refresh_kind(gboolean tags)
{
	for (GList *l = live; l; l = l->next) {
		Loader *ld = loader_by_id(GPOINTER_TO_UINT(l->data));
		if (ld && (virtual_tag(ld->dir) >= 0) == tags)
			loader_refresh_soon(ld);
	}
}

static void on_recent_changed(GtkRecentManager *m, gpointer u)
{
	(void)m;
	(void)u;
	refresh_kind(FALSE);
}

void search_forget(Loader *l)
{
	live = g_list_remove(live, GUINT_TO_POINTER(l->id));
}

/* ---- In the thread ---- */

typedef struct {
	char *path;
	gint64 when;
} Hit;

static void hit_free(gpointer p)
{
	Hit *h = p;
	g_free(h->path);
	g_free(h);
}

typedef struct {
	int tag;              /* -1: Recents */
	guint loader;
	GPtrArray *recent;    /* Hit: what programs opened, from GtkRecentManager */
	char *home;
	char **roots;         /* Recents: the folders looked through */
} Job;

static void job_free(gpointer p)
{
	Job *j = p;
	if (j->recent)
		g_ptr_array_unref(j->recent);
	g_free(j->home);
	g_strfreev(j->roots);
	g_free(j);
}

static gboolean skip_name(const char *n)
{
	if (n[0] == '.')
		return TRUE;
	size_t len = strlen(n);
	return (len && n[len - 1] == '~') || g_str_has_suffix(n, ".part") || g_str_has_suffix(n, ".crdownload");
}

/* Recents: files changed in the last month, depth levels down from dir. */
static void walk_recent(const char *dir, int depth, gint64 since, GHashTable *found, int *dirs, int *items, GCancellable *c)
{
	if (++*dirs > WALK_DIRS_MAX || g_cancellable_is_cancelled(c))
		return;
	int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return;
	DIR *d = fdopendir(fd);
	if (!d) {
		close(fd);
		return;
	}
	struct dirent *de;
	GPtrArray *sub = g_ptr_array_new_with_free_func(g_free);
	while ((de = readdir(d)) && ++*items < WALK_ITEMS_MAX) {
		if (skip_name(de->d_name))
			continue;
		struct stat st;
		if (fstatat(fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0)
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (depth > 0)
				g_ptr_array_add(sub, g_build_filename(dir, de->d_name, NULL));
		} else if (S_ISREG(st.st_mode) && (gint64)st.st_mtime >= since) {
			char *p = g_build_filename(dir, de->d_name, NULL);
			Hit *h = g_hash_table_lookup(found, p);
			if (!h) {
				h = g_new0(Hit, 1);
				h->path = p;
				g_hash_table_insert(found, h->path, h);
			} else
				g_free(p);
			h->when = MAX(h->when, (gint64)st.st_mtime);
		}
	}
	closedir(d);
	for (guint i = 0; i < sub->len; i++)
		walk_recent(sub->pdata[i], depth - 1, since, found, dirs, items, c);
	g_ptr_array_unref(sub);
}

/* ---- The tag tag_idx: path -> tags, for everything under home that has any ---- */

static GMutex index_lock;
static GHashTable *tag_idx;     /* path -> GUINT_TO_POINTER(tags) */
static gint64 index_made;
#define INDEX_KEEP_US (60 * G_USEC_PER_SEC)

static void walk_tags(GString *path, int depth, GHashTable *out, int *dirs, int *items, GCancellable *c)
{
	if (++*dirs > WALK_DIRS_MAX || g_cancellable_is_cancelled(c))
		return;
	DIR *d = opendir(path->str);
	if (!d)
		return;
	gsize len = path->len;
	gboolean no_xattrs = FALSE;
	char buf[1024];
	struct dirent *de;
	GPtrArray *sub = g_ptr_array_new_with_free_func(g_free);
	while ((de = readdir(d)) && ++*items < WALK_ITEMS_MAX) {
		if (de->d_name[0] == '.')
			continue;
		g_string_truncate(path, len);
		g_string_append_c(path, '/');
		g_string_append(path, de->d_name);
		if (!no_xattrs) {
			ssize_t n = getxattr(path->str, "user.xdg.tags", buf, sizeof buf - 1);
			if (n > 0) {
				buf[n] = 0;
				/* The tag_idx holds what GIO would show: escaped the same way. */
				char *names[2] = {buf, NULL};
				char *esc = tags_join(names);
				guint8 m = tags_from_string(esc);
				g_free(esc);
				if (m)
					g_hash_table_insert(out, g_strdup(path->str), GUINT_TO_POINTER(m));
			} else if (n < 0 && (errno == ENOTSUP || errno == EOPNOTSUPP))
				no_xattrs = TRUE;   /* a disk without them: none in this folder */
		}
		gboolean dir = de->d_type == DT_DIR;
		if (de->d_type == DT_UNKNOWN) {
			struct stat st;
			dir = lstat(path->str, &st) == 0 && S_ISDIR(st.st_mode);
		}
		if (dir && depth > 0)
			g_ptr_array_add(sub, g_strdup(path->str));
	}
	closedir(d);
	for (guint i = 0; i < sub->len; i++) {
		g_string_assign(path, sub->pdata[i]);
		walk_tags(path, depth - 1, out, dirs, items, c);
	}
	g_string_truncate(path, len);
	g_ptr_array_unref(sub);
}

static void add_info(GPtrArray *out, const char *path, gint64 when, gboolean files_only)
{
	GFile *f = g_file_new_for_path(path);
	GFileInfo *i = g_file_query_info(f, loader_attrs(FALSE), 0, NULL, NULL);
	g_object_unref(f);
	if (!i)
		return;
	if (files_only && g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY) {
		g_object_unref(i);
		return;
	}
	g_file_info_set_attribute_byte_string(i, "g4::path", path);
	g_file_info_set_attribute_int64(i, "g4::when", when);
	g_ptr_array_add(out, i);
}

static int newest_first(gconstpointer a, gconstpointer b)
{
	const Hit *x = *(Hit *const *)a, *y = *(Hit *const *)b;
	return (x->when < y->when) - (x->when > y->when);
}

static void search_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	Job *j = data;
	GPtrArray *out = g_ptr_array_new_with_free_func(g_object_unref);
	int dirs = 0, items = 0;
	gint64 t0 = g_get_monotonic_time();
	if (j->tag < 0) {
		GHashTable *found = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, hit_free);
		gint64 since = g_get_real_time() / G_USEC_PER_SEC - RECENT_DAYS * 86400;
		walk_recent(j->home, 0, since, found, &dirs, &items, c);
		for (char **r = j->roots; r && *r; r++)
			walk_recent(*r, 2, since, found, &dirs, &items, c);
		for (guint i = 0; i < j->recent->len; i++) {
			Hit *r = j->recent->pdata[i];
			Hit *h = g_hash_table_lookup(found, r->path);
			if (!h) {
				h = g_new0(Hit, 1);
				h->path = g_strdup(r->path);
				g_hash_table_insert(found, h->path, h);
			}
			h->when = MAX(h->when, r->when);
		}
		GPtrArray *all = g_ptr_array_new();
		GHashTableIter hi;
		gpointer k, v;
		g_hash_table_iter_init(&hi, found);
		while (g_hash_table_iter_next(&hi, &k, &v))
			g_ptr_array_add(all, v);
		g_ptr_array_sort(all, newest_first);
		for (guint i = 0; i < all->len && out->len < RECENT_MAX && !g_cancellable_is_cancelled(c); i++) {
			Hit *h = all->pdata[i];
			add_info(out, h->path, h->when, TRUE);
		}
		g_ptr_array_free(all, TRUE);
		g_hash_table_destroy(found);
	} else {
		g_mutex_lock(&index_lock);
		gboolean fresh = tag_idx && g_get_monotonic_time() - index_made < INDEX_KEEP_US;
		g_mutex_unlock(&index_lock);
		if (!fresh) {
			GHashTable *made = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
			GString *p = g_string_new(j->home);
			walk_tags(p, 12, made, &dirs, &items, c);
			g_string_free(p, TRUE);
			g_mutex_lock(&index_lock);
			if (!g_cancellable_is_cancelled(c)) {
				if (tag_idx)
					g_hash_table_destroy(tag_idx);
				tag_idx = made;
				index_made = g_get_monotonic_time();
				made = NULL;
			}
			g_mutex_unlock(&index_lock);
			if (made)
				g_hash_table_destroy(made);
		}
		GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
		g_mutex_lock(&index_lock);
		if (tag_idx) {
			GHashTableIter hi;
			gpointer k, v;
			g_hash_table_iter_init(&hi, tag_idx);
			while (g_hash_table_iter_next(&hi, &k, &v))
				if (GPOINTER_TO_UINT(v) & (1u << j->tag))
					g_ptr_array_add(paths, g_strdup(k));
		}
		g_mutex_unlock(&index_lock);
		for (guint i = 0; i < paths->len && !g_cancellable_is_cancelled(c); i++)
			add_info(out, paths->pdata[i], 0, FALSE);
		g_ptr_array_unref(paths);
	}
	if (debug_fps)
		g_printerr("search %s: %d folders, %d items looked at, %u found in %.0f ms\n", j->tag < 0 ? "Recents" : tag_names[j->tag], dirs,
			   items, out->len, (g_get_monotonic_time() - t0) / 1000.0);
	g_task_return_pointer(t, out, (GDestroyNotify)g_ptr_array_unref);
}

static void search_done(GObject *src, GAsyncResult *res, gpointer p)
{
	(void)src;
	guint id = GPOINTER_TO_UINT(p);
	GError *err = NULL;
	GPtrArray *infos = g_task_propagate_pointer(G_TASK(res), &err);
	loader_search_done(id, infos, err);
}

/* ---- Starting one ---- */

void search_start(Loader *l)
{
	if (!g_list_find(live, GUINT_TO_POINTER(l->id)))
		live = g_list_prepend(live, GUINT_TO_POINTER(l->id));
	Job *j = g_new0(Job, 1);
	j->tag = virtual_tag(l->dir);
	j->loader = l->id;
	j->home = g_strdup(g_get_home_dir());
	if (j->tag < 0) {
		if (!recent) {
			recent = gtk_recent_manager_get_default();
			g_signal_connect(recent, "changed", G_CALLBACK(on_recent_changed), NULL);
		}
		/* GtkRecentManager belongs to this thread: what it holds is copied for the search. */
		j->recent = g_ptr_array_new_with_free_func(hit_free);
		GList *items = gtk_recent_manager_get_items(recent);
		for (GList *i = items; i; i = i->next) {
			GtkRecentInfo *ri = i->data;
			const char *uri = gtk_recent_info_get_uri(ri);
			char *path = uri && g_str_has_prefix(uri, "file://") ? g_filename_from_uri(uri, NULL, NULL) : NULL;
			if (path) {
				Hit *h = g_new0(Hit, 1);
				h->path = path;
				h->when = MAX((gint64)gtk_recent_info_get_visited(ri), (gint64)gtk_recent_info_get_modified(ri));
				g_ptr_array_add(j->recent, h);
			}
		}
		g_list_free_full(items, (GDestroyNotify)gtk_recent_info_unref);
		static const GUserDirectory dirs[] = {G_USER_DIRECTORY_DESKTOP, G_USER_DIRECTORY_DOCUMENTS, G_USER_DIRECTORY_DOWNLOAD,
						      G_USER_DIRECTORY_MUSIC, G_USER_DIRECTORY_PICTURES, G_USER_DIRECTORY_VIDEOS};
		GPtrArray *roots = g_ptr_array_new();
		for (guint i = 0; i < G_N_ELEMENTS(dirs); i++) {
			const char *d = g_get_user_special_dir(dirs[i]);
			if (d && strcmp(d, g_get_home_dir()) && g_file_test(d, G_FILE_TEST_IS_DIR))
				g_ptr_array_add(roots, g_strdup(d));
		}
		g_ptr_array_add(roots, NULL);
		j->roots = (char **)g_ptr_array_free(roots, FALSE);
	}
	GTask *t = g_task_new(NULL, l->cancel, search_done, GUINT_TO_POINTER(l->id));
	g_task_set_task_data(t, j, job_free);
	g_task_run_in_thread(t, search_thread);
	g_object_unref(t);
}

/* Files changed some tags: the tag_idx learns them, and the tags' places are read again. */
void search_tags_changed(GList *files, guint8 *tags)
{
	g_mutex_lock(&index_lock);
	int k = 0;
	for (GList *l = files; l && tag_idx; l = l->next, k++) {
		const char *p = g_file_peek_path(l->data);
		if (!p)
			continue;
		if (tags[k])
			g_hash_table_insert(tag_idx, g_strdup(p), GUINT_TO_POINTER(tags[k]));
		else
			g_hash_table_remove(tag_idx, p);
	}
	g_mutex_unlock(&index_lock);
	refresh_kind(TRUE);
}
