/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Two-way sync of vdir folders with CalDAV and CardDAV servers, and the folders
 * themselves.
 *
 * Each folder of an account's has ".g4sync.ini": the collection's address on the
 * server, its ctag when last synced (a tag that changes with anything in it: if it
 * hasn't, and nothing changed here, there's nothing to do), and for each file the
 * server's etag, the file's SHA-1 then, and its address. A file whose SHA-1 differs
 * was changed here and is sent; one whose etag differs on the server was changed there
 * and is fetched; one that's gone was deleted. When both sides changed the same item,
 * the server's copy wins (it's what every other device sees).
 *
 * Changes made here to the folders themselves wait for the next sync: a new calendar
 * on an account is a folder marked "create", a renamed one "rename", a deleted one
 * "deleted" (and hidden until the server is told).
 *
 * It runs in a thread of its own, one sync at a time per program; two programs (the
 * window and the alert daemon) don't sync one account at once: each holds a lock on
 * it (flock) while it works. */
#include "dav.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>
#include <glib/gstdio.h>

#define STATE ".g4sync.ini"
#define MAX_ITEM (8 * 1024 * 1024)

/* ---- Folders ---- */

char *vdir_root(DavKind kind)
{
	return g_build_filename(g_get_user_data_dir(), "g4linux", kind == DAV_CALDAV ? "calendars" : "contacts", NULL);
}

static char *read_line_file(const char *dir, const char *name)
{
	g_autofree char *path = g_build_filename(dir, name, NULL);
	char *s = NULL;
	if (!g_file_get_contents(path, &s, NULL, NULL))
		return NULL;
	g_strstrip(s);
	if (!*s || !g_utf8_validate(s, -1, NULL)) {
		g_free(s);
		return NULL;
	}
	return s;
}

static gboolean write_line_file(const char *dir, const char *name, const char *value, GError **err)
{
	g_autofree char *path = g_build_filename(dir, name, NULL);
	g_autofree char *data = g_strconcat(value, "\n", NULL);
	return g_file_set_contents_full(path, data, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, err);
}

static GKeyFile *state_load(const char *dir)
{
	GKeyFile *k = g_key_file_new();
	g_autofree char *path = g_build_filename(dir, STATE, NULL);
	g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL);
	return k;
}

static gboolean state_save(const char *dir, GKeyFile *k, GError **err)
{
	g_autofree char *path = g_build_filename(dir, STATE, NULL);
	gsize len;
	g_autofree char *data = g_key_file_to_data(k, &len, NULL);
	return g_file_set_contents_full(path, data, len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, err);
}

static gboolean state_bool(GKeyFile *k, const char *key)
{
	return g_key_file_get_boolean(k, "Collection", key, NULL);
}

void vdir_info_free(VdirInfo *i)
{
	if (!i)
		return;
	g_free(i->dir);
	g_free(i->name);
	g_free(i->color);
	g_free(i->account);
	g_free(i->href);
	g_free(i);
}

VdirInfo *vdir_info(const char *dir)
{
	VdirInfo *i = g_new0(VdirInfo, 1);
	i->dir = g_strdup(dir);
	i->name = read_line_file(dir, "displayname");
	if (!i->name)
		i->name = g_path_get_basename(dir);
	i->color = read_line_file(dir, "color");
	g_autoptr(GKeyFile) k = state_load(dir);
	i->account = g_key_file_get_string(k, "Collection", "account", NULL);
	if (i->account && !*i->account)
		g_clear_pointer(&i->account, g_free);
	i->href = g_key_file_get_string(k, "Collection", "href", NULL);
	i->readonly = state_bool(k, "readonly");
	i->deleted = state_bool(k, "deleted");
	return i;
}

static gint by_name(gconstpointer a, gconstpointer b)
{
	const VdirInfo *x = *(VdirInfo *const *)a, *y = *(VdirInfo *const *)b;
	g_autofree char *kx = g_utf8_collate_key(x->name, -1), *ky = g_utf8_collate_key(y->name, -1);
	return strcmp(kx, ky);
}

GPtrArray *vdir_list(const char *root)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)vdir_info_free);
	GDir *d = g_dir_open(root, 0, NULL);
	const char *name;
	while (d && (name = g_dir_read_name(d))) {
		if (name[0] == '.')
			continue;
		g_autofree char *path = g_build_filename(root, name, NULL);
		if (!g_file_test(path, G_FILE_TEST_IS_DIR) || g_file_test(path, G_FILE_TEST_IS_SYMLINK))
			continue;
		VdirInfo *i = vdir_info(path);
		if (i->deleted)
			vdir_info_free(i);
		else
			g_ptr_array_add(out, i);
	}
	if (d)
		g_dir_close(d);
	g_ptr_array_sort(out, by_name);
	return out;
}

static gboolean safe_name(const char *n)
{
	if (!n || !*n || n[0] == '.' || strlen(n) > 200)
		return FALSE;
	for (const char *p = n; *p; p++)
		if (!g_ascii_isalnum(*p) && !strchr("._@+-", *p))
			return FALSE;
	return TRUE;
}

char *vdir_item_name(const char *uid, const char *ext)
{
	if (uid && safe_name(uid) && strlen(uid) < 120)
		return g_strconcat(uid, ext, NULL);
	g_autofree char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, uid ? uid : "", -1);
	return g_strconcat(sum, ext, NULL);
}

gboolean vdir_write(const char *path, const char *data, gsize len, GError **err)
{
	return g_file_set_contents_full(path, data, (gssize)len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, err);
}

char *vdir_create(const char *root, const char *account, const char *name, const char *color, GError **err)
{
	g_mkdir_with_parents(root, 0700);
	g_autofree char *id = g_uuid_string_random();
	id[8] = 0;
	g_autofree char *base = account ? g_strdup_printf("%s-new-%s", account, id) : g_strdup_printf("local-%s", id);
	char *dir = g_build_filename(root, base, NULL);
	if (g_mkdir(dir, 0700) != 0) {
		g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno), "Couldn't make %s: %s", dir, g_strerror(errno));
		g_free(dir);
		return NULL;
	}
	if (!write_line_file(dir, "displayname", name, err) || (color && !write_line_file(dir, "color", color, err))) {
		g_free(dir);
		return NULL;
	}
	if (account) {
		g_autoptr(GKeyFile) k = g_key_file_new();
		g_key_file_set_string(k, "Collection", "account", account);
		g_key_file_set_boolean(k, "Collection", "create", TRUE);
		if (!state_save(dir, k, err)) {
			g_free(dir);
			return NULL;
		}
	}
	return dir;
}

gboolean vdir_set_name(const char *dir, const char *name, const char *color, GError **err)
{
	if (name && !write_line_file(dir, "displayname", name, err))
		return FALSE;
	if (color && !write_line_file(dir, "color", color, err))
		return FALSE;
	g_autoptr(GKeyFile) k = state_load(dir);
	if (g_key_file_has_group(k, "Collection") && !state_bool(k, "create")) {
		g_key_file_set_boolean(k, "Collection", "rename", TRUE);
		return state_save(dir, k, err);
	}
	return TRUE;
}

/* Remove a folder and what's in it (it holds only files; links aren't followed). */
static void remove_tree(const char *dir)
{
	GDir *d = g_dir_open(dir, 0, NULL);
	const char *name;
	while (d && (name = g_dir_read_name(d))) {
		g_autofree char *p = g_build_filename(dir, name, NULL);
		if (g_file_test(p, G_FILE_TEST_IS_DIR) && !g_file_test(p, G_FILE_TEST_IS_SYMLINK))
			remove_tree(p);
		else
			g_unlink(p);
	}
	if (d)
		g_dir_close(d);
	g_rmdir(dir);
}

gboolean vdir_delete(const char *dir, GError **err)
{
	g_autoptr(GKeyFile) k = state_load(dir);
	g_autofree char *account = g_key_file_get_string(k, "Collection", "account", NULL);
	if (!account || !*account || state_bool(k, "create")) {
		remove_tree(dir);
		return TRUE;
	}
	g_key_file_set_boolean(k, "Collection", "deleted", TRUE);
	return state_save(dir, k, err);
}

void vdir_forget_account(const char *root, const char *account_id)
{
	GDir *d = g_dir_open(root, 0, NULL);
	const char *name;
	while (d && (name = g_dir_read_name(d))) {
		g_autofree char *path = g_build_filename(root, name, NULL);
		if (name[0] == '.' || !g_file_test(path, G_FILE_TEST_IS_DIR))
			continue;
		g_autoptr(GKeyFile) k = state_load(path);
		g_autofree char *acc = g_key_file_get_string(k, "Collection", "account", NULL);
		if (acc && !strcmp(acc, account_id))
			remove_tree(path);
	}
	if (d)
		g_dir_close(d);
	g_autofree char *lock = g_strdup_printf("%s/.sync-%s.lock", root, account_id);
	g_unlink(lock);
}

/* ---- Syncing one collection ---- */

typedef struct {
	char *etag, *sha, *href;
} ItemState;

static void item_free(ItemState *s)
{
	g_free(s->etag);
	g_free(s->sha);
	g_free(s->href);
	g_free(s);
}

typedef struct {
	const SyncTarget *t;
	DavClient *client;
	const char *dir, *coll;
	GHashTable *items;              /* file -> ItemState */
	GHashTable *file_of;            /* path key -> file */
	gboolean changed;
	int fetched, sent, deleted;
	gboolean readonly;
	GKeyFile *state;                /* its .g4sync.ini, for checkpoints */
} Coll;

static const char *ext_of(const SyncTarget *t) { return t->kind == DAV_CALDAV ? ".ics" : ".vcf"; }
static const char *ctype_of(const SyncTarget *t)
{
	return t->kind == DAV_CALDAV ? "text/calendar; charset=utf-8" : "text/vcard; charset=utf-8";
}

/* The path part of an address, unescaped: how two ways of writing one href compare. */
static char *href_key(const char *coll, const char *href)
{
	g_autofree char *abs = dav_resolve(coll, href);
	g_autoptr(GUri) u = g_uri_parse(abs, G_URI_FLAGS_ENCODED, NULL);
	const char *path = u ? g_uri_get_path(u) : abs;
	char *p = g_uri_unescape_string(path, NULL);
	return p ? p : g_strdup(path);
}

static char *file_sha(const char *dir, const char *file)
{
	g_autofree char *path = g_build_filename(dir, file, NULL);
	g_autofree char *data = NULL;
	gsize len;
	if (!g_file_get_contents(path, &data, &len, NULL))
		return NULL;
	return g_compute_checksum_for_data(G_CHECKSUM_SHA1, (const guchar *)data, len);
}

/* A new file's name, from the server's name for it. */
static char *name_for_href(Coll *c, const char *href)
{
	g_autofree char *key = href_key(c->coll, href);
	const char *slash = strrchr(key, '/');
	const char *base = slash ? slash + 1 : key;
	GString *s = g_string_new("");
	for (const char *p = base; *p && s->len < 100; p++)
		g_string_append_c(s, g_ascii_isalnum(*p) || strchr("._@+-", *p) ? *p : '_');
	while (s->len && s->str[0] == '.')
		g_string_erase(s, 0, 1);
	const char *ext = ext_of(c->t);
	if (!g_str_has_suffix(s->str, ext)) {
		if (s->len > 4 && s->str[s->len - 4] == '.')
			g_string_truncate(s, s->len - 4);
		g_string_append(s, ext);
	}
	if (s->len <= 4) {
		g_autofree char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, key, -1);
		g_string_assign(s, sum);
		g_string_append(s, ext);
	}
	/* Not one already used. */
	g_autofree char *stem = g_strndup(s->str, s->len - 4);
	for (int n = 2; ; n++) {
		g_autofree char *path = g_build_filename(c->dir, s->str, NULL);
		if (!g_hash_table_contains(c->items, s->str) && !g_file_test(path, G_FILE_TEST_EXISTS))
			break;
		g_string_printf(s, "%s-%d%s", stem, n, ext);
	}
	return g_string_free(s, FALSE);
}

static gboolean looks_right(const SyncTarget *t, const char *data, gsize len)
{
	if (len > MAX_ITEM || !g_utf8_validate(data, (gssize)len, NULL))
		return FALSE;
	const char *p = data;
	if (len >= 3 && (guchar)p[0] == 0xef && (guchar)p[1] == 0xbb && (guchar)p[2] == 0xbf)
		p += 3;
	while (*p && g_ascii_isspace(*p))
		p++;
	return !g_ascii_strncasecmp(p, t->kind == DAV_CALDAV ? "BEGIN:VCALENDAR" : "BEGIN:VCARD",
				    t->kind == DAV_CALDAV ? 15 : 11);
}

static void save_items(Coll *c, GKeyFile *k);

static void got_item(const char *href, const char *etag, const char *data, gsize len, gpointer user)
{
	Coll *c = user;
	if (!looks_right(c->t, data, len))
		return;
	g_autofree char *key = href_key(c->coll, href);
	const char *known = g_hash_table_lookup(c->file_of, key);
	g_autofree char *file = known ? g_strdup(known) : name_for_href(c, href);
	g_autofree char *path = g_build_filename(c->dir, file, NULL);
	if (!vdir_write(path, data, len, NULL))
		return;
	ItemState *s = g_new0(ItemState, 1);
	s->etag = g_strdup(etag);
	s->sha = g_compute_checksum_for_data(G_CHECKSUM_SHA1, (const guchar *)data, len);
	s->href = g_strdup(href);
	g_hash_table_replace(c->items, g_strdup(file), s);
	g_hash_table_replace(c->file_of, g_strdup(key), g_strdup(file));
	c->changed = TRUE;
	c->fetched++;
	if (c->state && c->fetched % 50 == 0) {
		save_items(c, c->state);
		state_save(c->dir, c->state, NULL);
	}
}

static void load_items(Coll *c, GKeyFile *k)
{
	g_auto(GStrv) keys = g_key_file_get_keys(k, "Items", NULL, NULL);
	for (int i = 0; keys && keys[i]; i++) {
		gsize n = 0;
		g_auto(GStrv) v = g_key_file_get_string_list(k, "Items", keys[i], &n, NULL);
		if (n < 3)
			continue;
		ItemState *s = g_new0(ItemState, 1);
		s->etag = g_strdup(v[0]);
		s->sha = g_strdup(v[1]);
		s->href = g_strdup(v[2]);
		g_hash_table_replace(c->items, g_strdup(keys[i]), s);
		g_hash_table_replace(c->file_of, href_key(c->coll, s->href), g_strdup(keys[i]));
	}
}

static void save_items(Coll *c, GKeyFile *k)
{
	g_key_file_remove_group(k, "Items", NULL);
	GHashTableIter it;
	gpointer key, val;
	g_hash_table_iter_init(&it, c->items);
	while (g_hash_table_iter_next(&it, &key, &val)) {
		ItemState *s = val;
		const char *v[3] = {s->etag ? s->etag : "", s->sha ? s->sha : "", s->href ? s->href : ""};
		g_key_file_set_string_list(k, "Items", key, v, 3);
	}
}

/* The item files here: name -> SHA-1 now. */
static GHashTable *local_files(Coll *c)
{
	GHashTable *out = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	GDir *d = g_dir_open(c->dir, 0, NULL);
	const char *name;
	while (d && (name = g_dir_read_name(d))) {
		if (!safe_name(name) || !g_str_has_suffix(name, ext_of(c->t)))
			continue;
		char *sha = file_sha(c->dir, name);
		if (sha)
			g_hash_table_replace(out, g_strdup(name), sha);
	}
	if (d)
		g_dir_close(d);
	return out;
}

static gboolean has_local_changes(Coll *c, GHashTable *files)
{
	GHashTableIter it;
	gpointer key, val;
	g_hash_table_iter_init(&it, files);
	while (g_hash_table_iter_next(&it, &key, &val)) {
		ItemState *s = g_hash_table_lookup(c->items, key);
		if (!s || g_strcmp0(s->sha, val))
			return TRUE;
	}
	g_hash_table_iter_init(&it, c->items);
	while (g_hash_table_iter_next(&it, &key, &val))
		if (!g_hash_table_contains(files, key))
			return TRUE;
	return FALSE;
}

static void drop_file(Coll *c, const char *file)
{
	g_autofree char *path = g_build_filename(c->dir, file, NULL);
	if (g_unlink(path) == 0) {
		c->changed = TRUE;
		c->deleted++;
	}
	g_hash_table_remove(c->items, file);
}

static gboolean send_file(Coll *c, const char *file, const char *href, const char *if_match, gboolean create, GError **err)
{
	g_autofree char *path = g_build_filename(c->dir, file, NULL);
	g_autofree char *data = NULL;
	gsize len;
	if (!g_file_get_contents(path, &data, &len, err))
		return FALSE;
	g_autofree char *url = dav_resolve(c->coll, href);
	char *etag = NULL;
	if (!dav_put(c->client, url, ctype_of(c->t), data, len, if_match, create, &etag, err))
		return FALSE;
	ItemState *s = g_new0(ItemState, 1);
	/* Without an etag from the server, the next sync fetches it back (servers may
	 * change what they're sent); that costs one fetch, and loses nothing. */
	s->etag = etag ? etag : g_strdup("");
	s->sha = g_compute_checksum_for_data(G_CHECKSUM_SHA1, (const guchar *)data, len);
	s->href = g_strdup(href);
	g_hash_table_replace(c->items, g_strdup(file), s);
	g_hash_table_replace(c->file_of, href_key(c->coll, href), g_strdup(file));
	c->sent++;
	return TRUE;
}

/* Record what's been done so far, every so often in a long sync: if it's cut short
 * (the Mac sleeps, the program quits), the next one carries on rather than starts over. */
static void checkpoint(Coll *c, GKeyFile *k)
{
	static int n;
	if (++n % 50)
		return;
	save_items(c, k);
	state_save(c->dir, k, NULL);
}

/* The work of a sync, once the folder's state is loaded. FALSE (and err) if it failed
 * part way: what was done so far is still recorded. */
static gboolean sync_items(Coll *c, DavCollection *col, GHashTable *files, gboolean force,
			   const char *old_ctag, GKeyFile *k, GError **err)
{
	const SyncTarget *t = c->t;
	DavClient *client = c->client;
	gboolean local = has_local_changes(c, files);
	if (!force && !local && col->ctag && old_ctag && !strcmp(col->ctag, old_ctag))
		return TRUE;

	g_autoptr(GHashTable) remote = dav_list(client, col->href, err);
	if (!remote)
		return FALSE;
	/* path key -> href, as the server wrote it */
	g_autoptr(GHashTable) rkey = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GHashTableIter it;
	gpointer key, val;
	g_hash_table_iter_init(&it, remote);
	while (g_hash_table_iter_next(&it, &key, &val))
		g_hash_table_replace(rkey, href_key(col->href, key), key);
	g_autoptr(GHashTable) done_keys = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autoptr(GPtrArray) fetch = g_ptr_array_new_with_free_func(g_free);

	/* What we had at the last sync. */
	g_autoptr(GPtrArray) known = g_ptr_array_new_with_free_func(g_free);
	g_hash_table_iter_init(&it, c->items);
	while (g_hash_table_iter_next(&it, &key, &val))
		g_ptr_array_add(known, g_strdup(key));
	for (guint i = 0; i < known->len; i++) {
		const char *file = known->pdata[i];
		ItemState *s = g_hash_table_lookup(c->items, file);
		g_autofree char *hk = href_key(col->href, s->href);
		const char *rhref = g_hash_table_lookup(rkey, hk);
		const char *retag = rhref ? g_hash_table_lookup(remote, rhref) : NULL;
		const char *now = g_hash_table_lookup(files, file);
		g_hash_table_add(done_keys, g_strdup(hk));
		GError *e = NULL;
		if (!now) {
			/* Deleted here. */
			g_autofree char *url = dav_resolve(col->href, s->href);
			if (rhref && !c->readonly && dav_delete(client, url, s->etag, &e)) {
				c->deleted++;
				checkpoint(c, k);
			} else if (rhref) {
				if (e && !(e->domain == DAV_ERROR && (e->code == DAV_ERR_CONFLICT || e->code == DAV_ERR_AUTH))) {
					g_propagate_error(err, e);
					return FALSE;
				}
				g_clear_error(&e);
				g_ptr_array_add(fetch, g_strdup(rhref));       /* changed there: keep theirs */
			}
			g_hash_table_remove(c->items, file);
		} else if (g_strcmp0(now, s->sha)) {
			/* Changed here. */
			if (!rhref) {
				drop_file(c, file);                             /* and deleted there */
				g_hash_table_remove(files, file);
			} else if (c->readonly) {
				g_ptr_array_add(fetch, g_strdup(rhref));
			} else if (!send_file(c, file, s->href, s->etag, FALSE, &e)) {
				if (e->domain == DAV_ERROR && (e->code == DAV_ERR_CONFLICT || e->code == DAV_ERR_NOT_FOUND ||
							       e->code == DAV_ERR_AUTH)) {
					g_clear_error(&e);
					g_ptr_array_add(fetch, g_strdup(rhref));
				} else {
					g_propagate_error(err, e);
					return FALSE;
				}
			}
		} else if (!rhref) {
			drop_file(c, file);                                     /* deleted there */
			g_hash_table_remove(files, file);
		} else if (g_strcmp0(retag, s->etag) || !*s->etag) {
			g_ptr_array_add(fetch, g_strdup(rhref));                /* changed there */
		}
	}
	/* New here. */
	g_hash_table_iter_init(&it, files);
	while (g_hash_table_iter_next(&it, &key, &val)) {
		if (g_hash_table_contains(c->items, key) || c->readonly)
			continue;
		GError *e = NULL;
		g_autofree char *esc = g_uri_escape_string(key, "@+", FALSE);
		g_autofree char *hk = href_key(col->href, esc);
		if (!send_file(c, key, esc, NULL, TRUE, &e)) {
			if (e->domain == DAV_ERROR && e->code == DAV_ERR_CONFLICT) {
				/* It's there already (an earlier sync was cut short after sending it):
				 * this file is that item. Take the server's copy of it. */
				g_clear_error(&e);
				ItemState *s = g_new0(ItemState, 1);
				s->etag = g_strdup("");
				s->sha = g_strdup(val);
				s->href = g_strdup(esc);
				g_hash_table_replace(c->items, g_strdup(key), s);
				g_hash_table_replace(c->file_of, g_strdup(hk), g_strdup(key));
			} else if (e->domain == DAV_ERROR && e->code == DAV_ERR_AUTH) {
				g_clear_error(&e);              /* not allowed: left for the next sync */
				g_hash_table_add(done_keys, g_strdup(hk));
			} else {
				g_propagate_error(err, e);
				return FALSE;
			}
		} else {
			g_hash_table_add(done_keys, g_strdup(hk));
			checkpoint(c, k);
		}
	}
	/* New there. */
	g_hash_table_iter_init(&it, rkey);
	while (g_hash_table_iter_next(&it, &key, &val))
		if (!g_hash_table_contains(done_keys, key))
			g_ptr_array_add(fetch, g_strdup(val));
	if (fetch->len && !dav_fetch(client, t->kind, col->href, fetch, got_item, c, err))
		return FALSE;
	/* The collection's tag now (it changed if we sent anything). */
	if (c->sent || c->deleted) {
		DavCollection *now = dav_collection_info(client, col->href, NULL);
		if (now) {
			g_free(col->ctag);
			col->ctag = g_strdup(now->ctag);
			dav_collection_free(now);
		}
	}
	if (col->ctag)
		g_key_file_set_string(k, "Collection", "ctag", col->ctag);
	return TRUE;
}

static gboolean sync_collection(const SyncTarget *t, DavClient *client, const char *dir, DavCollection *col,
				gboolean force, SyncResult *res, GError **err)
{
	Coll c = {
		.t = t, .client = client, .dir = dir, .coll = col->href, .readonly = col->readonly,
		.items = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)item_free),
		.file_of = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free),
	};
	g_autoptr(GKeyFile) k = state_load(dir);
	c.state = k;
	load_items(&c, k);
	g_autoptr(GHashTable) files = local_files(&c);
	g_autofree char *old_ctag = g_key_file_get_string(k, "Collection", "ctag", NULL);
	gboolean ok = sync_items(&c, col, files, force, old_ctag, k, err);
	save_items(&c, k);
	state_save(dir, k, NULL);
	if (c.changed)
		g_ptr_array_add(res->changed, g_strdup(dir));
	res->fetched += c.fetched;
	res->sent += c.sent;
	res->deleted += c.deleted;
	g_hash_table_unref(c.items);
	g_hash_table_unref(c.file_of);
	return ok;
}

/* ---- Syncing an account ---- */

static gboolean wants(const SyncTarget *t, DavCollection *col)
{
	if (t->kind == DAV_CARDDAV)
		return TRUE;
	return t->component && !strcmp(t->component, "VTODO") ? col->todos : col->events;
}

static char *folder_for(const char *root, const Account *a, const char *href)
{
	g_autofree char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, href, -1);
	sum[10] = 0;
	g_autofree char *base = g_strdup_printf("%s-%s", a->id, sum);
	return g_build_filename(root, base, NULL);
}

/* Everything for one account, once signed in. */
static gboolean account_body(const SyncTarget *t, const Account *a, DavClient *client, gboolean force,
			     SyncResult *res, GError **err)
{
	g_autoptr(GPtrArray) cols = dav_discover(client, t->kind, err);
	if (!cols)
		return FALSE;

	/* This account's folders here. */
	g_autoptr(GHashTable) here = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);  /* href key -> dir */
	g_autoptr(GPtrArray) pending = g_ptr_array_new_with_free_func(g_free);
	GDir *d = g_dir_open(t->root, 0, NULL);
	const char *name;
	while (d && (name = g_dir_read_name(d))) {
		if (name[0] == '.')
			continue;
		g_autofree char *dir = g_build_filename(t->root, name, NULL);
		if (!g_file_test(dir, G_FILE_TEST_IS_DIR))
			continue;
		g_autoptr(GKeyFile) k = state_load(dir);
		g_autofree char *acc = g_key_file_get_string(k, "Collection", "account", NULL);
		if (g_strcmp0(acc, a->id))
			continue;
		g_autofree char *href = g_key_file_get_string(k, "Collection", "href", NULL);
		if (state_bool(k, "create") && (!href || !*href)) {
			g_ptr_array_add(pending, g_strdup(dir));
		} else if (state_bool(k, "deleted")) {
			GError *e = NULL;
			if (href && *href && !dav_delete(client, href, NULL, &e) && e->code != DAV_ERR_NOT_FOUND) {
				g_clear_error(&e);
				continue;               /* try again next time */
			}
			g_clear_error(&e);
			remove_tree(dir);
			g_ptr_array_add(res->removed, g_strdup(dir));
			for (guint i = 0; i < cols->len; i++)
				if (href && !g_strcmp0(((DavCollection *)cols->pdata[i])->href, href))
					g_ptr_array_remove_index(cols, i--);
		} else if (href && *href) {
			g_hash_table_replace(here, href_key(NULL, href), g_strdup(dir));
		}
	}
	if (d)
		g_dir_close(d);

	/* Calendars made here: make them on the server. */
	for (guint i = 0; t->kind == DAV_CALDAV && i < pending->len; i++) {
		const char *dir = pending->pdata[i];
		g_autofree char *nm = read_line_file(dir, "displayname");
		g_autofree char *colr = read_line_file(dir, "color");
		g_autofree char *href = NULL;
		GError *e = NULL;
		if (!dav_make_calendar(client, nm ? nm : "Calendar", colr, &href, &e)) {
			g_hash_table_replace(res->errors, g_strdup(a->id),
					     g_strdup_printf("Couldn't make the calendar \"%s\" on %s: %s", nm ? nm : "", a->name, e->message));
			g_clear_error(&e);
			continue;
		}
		g_autoptr(GKeyFile) k = state_load(dir);
		g_key_file_set_string(k, "Collection", "href", href);
		g_key_file_remove_key(k, "Collection", "create", NULL);
		state_save(dir, k, NULL);
		g_hash_table_replace(here, href_key(NULL, href), g_strdup(dir));
		DavCollection *col = g_new0(DavCollection, 1);
		col->href = g_strdup(href);
		col->name = g_strdup(nm);
		col->color = g_strdup(colr);
		col->events = TRUE;
		g_ptr_array_add(cols, col);
	}

	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (guint i = 0; i < cols->len; i++) {
		DavCollection *col = cols->pdata[i];
		if (!wants(t, col))
			continue;
		g_autofree char *hk = href_key(NULL, col->href);
		g_hash_table_add(seen, g_strdup(hk));
		const char *dir = g_hash_table_lookup(here, hk);
		g_autofree char *made = NULL;
		gboolean renamed = FALSE;
		if (!dir) {
			made = folder_for(t->root, a, col->href);
			g_mkdir_with_parents(made, 0700);
			g_autoptr(GKeyFile) k = g_key_file_new();
			g_key_file_set_string(k, "Collection", "account", a->id);
			g_key_file_set_string(k, "Collection", "href", col->href);
			state_save(made, k, NULL);
			dir = made;
			g_ptr_array_add(res->changed, g_strdup(dir));
		}
		g_autoptr(GKeyFile) k = state_load(dir);
		if (state_bool(k, "rename")) {
			/* Renamed or recoloured here: tell the server. */
			g_autofree char *nm = read_line_file(dir, "displayname");
			g_autofree char *colr = read_line_file(dir, "color");
			GError *e = NULL;
			if (dav_set_props(client, col->href, nm, colr, &e))
				g_key_file_remove_key(k, "Collection", "rename", NULL);
			g_clear_error(&e);
		} else {
			g_autofree char *nm = read_line_file(dir, "displayname");
			g_autofree char *colr = read_line_file(dir, "color");
			const char *want_name = col->name ? col->name : (t->kind == DAV_CALDAV ? "Calendar" : "Contacts");
			if (g_strcmp0(nm, want_name)) {
				write_line_file(dir, "displayname", want_name, NULL);
				renamed = TRUE;
			}
			if (col->color && g_strcmp0(colr, col->color)) {
				write_line_file(dir, "color", col->color, NULL);
				renamed = TRUE;
			}
		}
		g_key_file_set_boolean(k, "Collection", "readonly", col->readonly);
		state_save(dir, k, NULL);
		if (renamed)
			g_ptr_array_add(res->changed, g_strdup(dir));
		if (!sync_collection(t, client, dir, col, force, res, err))
			return FALSE;
	}
	/* Gone from the server: gone from here too. */
	GHashTableIter it;
	gpointer key, val;
	g_hash_table_iter_init(&it, here);
	while (g_hash_table_iter_next(&it, &key, &val)) {
		if (g_hash_table_contains(seen, key))
			continue;
		remove_tree(val);
		g_ptr_array_add(res->removed, g_strdup(val));
	}
	return TRUE;
}

static void sync_account(const SyncTarget *t, const Account *a, gboolean force, SyncResult *res)
{
	g_mkdir_with_parents(t->root, 0700);
	g_autofree char *lockpath = g_strdup_printf("%s/.sync-%s.lock", t->root, a->id);
	int lock = open(lockpath, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (lock < 0)
		return;
	if (flock(lock, LOCK_EX | LOCK_NB) != 0) {
		close(lock);                    /* another program is syncing it now */
		return;
	}
	g_autofree char *password = password_get(a->id);
	if (!password) {
		g_hash_table_replace(res->errors, g_strdup(a->id),
				     g_strdup_printf("No password is saved for %s. Sign in again in Settings, Accounts.", a->name));
		close(lock);
		return;
	}
	DavClient *client = dav_client_new(a, password);
	memset(password, 0, strlen(password));
	GError *err = NULL;
	if (!account_body(t, a, client, force, res, &err)) {
		g_hash_table_replace(res->errors, g_strdup(a->id), g_strdup_printf("%s: %s", a->name, err->message));
		g_error_free(err);
	}
	dav_client_free(client);
	close(lock);
}

void sync_result_free(SyncResult *r)
{
	if (!r)
		return;
	g_ptr_array_unref(r->changed);
	g_ptr_array_unref(r->removed);
	g_hash_table_unref(r->errors);
	g_free(r);
}

SyncResult *sync_now(const SyncTarget *t, const char *account_id, gboolean force)
{
	SyncResult *res = g_new0(SyncResult, 1);
	res->changed = g_ptr_array_new_with_free_func(g_free);
	res->removed = g_ptr_array_new_with_free_func(g_free);
	res->errors = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	g_autoptr(GPtrArray) accounts = accounts_load();
	for (guint i = 0; i < accounts->len; i++) {
		Account *a = accounts->pdata[i];
		if (account_id && strcmp(a->id, account_id))
			continue;
		if (t->kind == DAV_CALDAV ? !a->calendars || !*a->caldav : !a->contacts || !*a->carddav)
			continue;
		sync_account(t, a, force, res);
	}
	return res;
}

/* ---- In a thread ---- */

typedef struct {
	SyncTarget t;
	char *account;
	gboolean force;
	SyncDone done;
	gpointer user;
} Job;

static int running;
static GQueue queued = G_QUEUE_INIT;       /* jobs waiting, one per target */

static void job_free(Job *j)
{
	g_free(j->t.root);
	g_free(j->account);
	g_free(j);
}

static void job_thread(GTask *task, gpointer src, gpointer data, GCancellable *cancel)
{
	(void)src; (void)cancel;
	Job *j = data;
	g_task_return_pointer(task, sync_now(&j->t, j->account, j->force), (GDestroyNotify)sync_result_free);
}

static void run(Job *j);

static void job_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)src; (void)data;
	Job *j = g_task_get_task_data(G_TASK(res));
	SyncResult *r = g_task_propagate_pointer(G_TASK(res), NULL);
	running--;
	if (j->done && r)
		j->done(r, j->user);
	sync_result_free(r);
	if (!running && !g_queue_is_empty(&queued))
		run(g_queue_pop_head(&queued));
}

static void run(Job *j)
{
	running++;
	GTask *task = g_task_new(NULL, NULL, job_done, NULL);
	g_task_set_task_data(task, j, (GDestroyNotify)job_free);
	g_task_run_in_thread(task, job_thread);
	g_object_unref(task);
}

gboolean sync_running(void)
{
	return running > 0;
}

void sync_start(const SyncTarget *t, const char *account_id, gboolean force, SyncDone done, gpointer user)
{
	Job *j = g_new0(Job, 1);
	j->t = *t;
	j->t.root = g_strdup(t->root);
	j->account = g_strdup(account_id);
	j->force = force;
	j->done = done;
	j->user = user;
	if (!running) {
		run(j);
		return;
	}
	/* One at a time. A request for a target already waiting is folded into it (as
	 * "every account", if they asked for different ones). */
	for (GList *l = queued.head; l; l = l->next) {
		Job *q = l->data;
		if (q->t.kind != j->t.kind || g_strcmp0(q->t.root, j->t.root) || g_strcmp0(q->t.component, j->t.component))
			continue;
		if (g_strcmp0(q->account, j->account))
			g_clear_pointer(&j->account, g_free);
		j->force |= q->force;
		job_free(q);
		l->data = j;
		return;
	}
	g_queue_push_tail(&queued, j);
}
