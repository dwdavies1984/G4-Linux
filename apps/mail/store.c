/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The local cache: one SQLite file, ~/.local/share/g4linux/mail/cache.db, readable
 * only by its owner. It keeps each folder's message headers (for the list, search and
 * threads) and the messages read recently (the last 300, so going back to one is
 * instant and works without the network). It's only a cache: deleting it loses
 * nothing that's on the server.
 *
 * Each thread opens its own connection; WAL lets the window read while a worker
 * writes. */
#include "mail.h"
#include <glib/gstdio.h>

#define KEEP_BODIES 300
#define MAX_BODY (24 << 20)

static const char *SCHEMA =
	"CREATE TABLE IF NOT EXISTS folders(id INTEGER PRIMARY KEY, account TEXT NOT NULL, path TEXT NOT NULL,"
	" name TEXT, delim TEXT, role INTEGER DEFAULT 0, flags INTEGER DEFAULT 0, uidvalidity INTEGER DEFAULT 0,"
	" uidnext INTEGER DEFAULT 0, modseq INTEGER DEFAULT 0, unseen INTEGER DEFAULT 0, total INTEGER DEFAULT 0,"
	" UNIQUE(account, path));"
	"CREATE TABLE IF NOT EXISTS msgs(id INTEGER PRIMARY KEY, folder INTEGER NOT NULL, uid INTEGER NOT NULL,"
	" flags INTEGER DEFAULT 0, date INTEGER DEFAULT 0, size INTEGER DEFAULT 0, from_name TEXT, from_addr TEXT,"
	" to_list TEXT, cc_list TEXT, reply_to TEXT, subject TEXT, msgid TEXT, in_reply_to TEXT, refs TEXT,"
	" thread INTEGER DEFAULT 0, preview TEXT, attach INTEGER DEFAULT 0, UNIQUE(folder, uid));"
	"CREATE INDEX IF NOT EXISTS msgs_date ON msgs(folder, date);"
	"CREATE INDEX IF NOT EXISTS msgs_thread ON msgs(thread);"
	"CREATE INDEX IF NOT EXISTS msgs_msgid ON msgs(msgid);"
	"CREATE TABLE IF NOT EXISTS bodies(msg INTEGER PRIMARY KEY, raw BLOB, at INTEGER);"
	"PRAGMA user_version = 1;";

void folder_free(Folder *f)
{
	if (!f)
		return;
	g_free(f->account);
	g_free(f->path);
	g_free(f->name);
	g_free(f);
}

void msg_free(Msg *m)
{
	if (!m)
		return;
	g_free(m->from_name);
	g_free(m->from_addr);
	g_free(m->to_list);
	g_free(m->cc_list);
	g_free(m->reply_to);
	g_free(m->subject);
	g_free(m->msgid);
	g_free(m->in_reply_to);
	g_free(m->refs);
	g_free(m->preview);
	g_free(m);
}

static void exec(sqlite3 *db, const char *sql)
{
	char *e = NULL;
	if (sqlite3_exec(db, sql, NULL, NULL, &e) != SQLITE_OK) {
		g_printerr("g4-mail: cache: %s\n", e ? e : "?");
		sqlite3_free(e);
	}
}

static sqlite3_stmt *prep(sqlite3 *db, const char *sql)
{
	sqlite3_stmt *s = NULL;
	if (sqlite3_prepare_v2(db, sql, -1, &s, NULL) != SQLITE_OK)
		g_printerr("g4-mail: cache: %s\n", sqlite3_errmsg(db));
	return s;
}

static char *col_str(sqlite3_stmt *s, int i)
{
	const unsigned char *t = sqlite3_column_text(s, i);
	return t ? g_strdup((const char *)t) : NULL;
}

sqlite3 *store_open(void)
{
	char *path = g_build_filename(dir_data(), "cache.db", NULL);
	sqlite3 *db = NULL;
	if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, NULL) != SQLITE_OK) {
		g_printerr("g4-mail: can't open the cache %s: %s\n", path, db ? sqlite3_errmsg(db) : "?");
		sqlite3_close(db);
		/* a cache in memory, then: Mail still works, it just forgets */
		sqlite3_open(":memory:", &db);
	}
	g_chmod(path, 0600);
	g_free(path);
	sqlite3_busy_timeout(db, 15000);
	exec(db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA cache_size=-3000; PRAGMA temp_store=MEMORY;");
	exec(db, SCHEMA);
	return db;
}

void store_close(sqlite3 *db)
{
	if (db)
		sqlite3_close(db);
}

gboolean store_begin(sqlite3 *db)
{
	return sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
}

void store_commit(sqlite3 *db)
{
	exec(db, "COMMIT");
}

/* ---- Folders ---- */

#define FOLDER_COLS "id, account, path, name, delim, role, flags, uidvalidity, uidnext, modseq, unseen, total"

static Folder *folder_row(sqlite3_stmt *s)
{
	Folder *f = g_new0(Folder, 1);
	f->id = sqlite3_column_int64(s, 0);
	f->account = col_str(s, 1);
	f->path = col_str(s, 2);
	f->name = col_str(s, 3);
	const unsigned char *d = sqlite3_column_text(s, 4);
	f->delim = d ? (char)d[0] : 0;
	f->role = sqlite3_column_int(s, 5);
	f->flags = sqlite3_column_int(s, 6);
	f->uidvalidity = sqlite3_column_int64(s, 7);
	f->uidnext = sqlite3_column_int64(s, 8);
	f->modseq = sqlite3_column_int64(s, 9);
	f->unseen = sqlite3_column_int(s, 10);
	f->total = sqlite3_column_int(s, 11);
	return f;
}

Folder *store_folder(sqlite3 *db, gint64 id)
{
	sqlite3_stmt *s = prep(db, "SELECT " FOLDER_COLS " FROM folders WHERE id=?");
	sqlite3_bind_int64(s, 1, id);
	Folder *f = sqlite3_step(s) == SQLITE_ROW ? folder_row(s) : NULL;
	sqlite3_finalize(s);
	return f;
}

Folder *store_folder_by_path(sqlite3 *db, const char *acct, const char *path)
{
	sqlite3_stmt *s = prep(db, "SELECT " FOLDER_COLS " FROM folders WHERE account=? AND path=?");
	sqlite3_bind_text(s, 1, acct, -1, SQLITE_TRANSIENT);
	sqlite3_bind_text(s, 2, path, -1, SQLITE_TRANSIENT);
	Folder *f = sqlite3_step(s) == SQLITE_ROW ? folder_row(s) : NULL;
	sqlite3_finalize(s);
	return f;
}

GPtrArray *store_folders(sqlite3 *db, const char *acct)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)folder_free);
	sqlite3_stmt *s = prep(db, acct ? "SELECT " FOLDER_COLS " FROM folders WHERE account=? ORDER BY path COLLATE NOCASE"
					: "SELECT " FOLDER_COLS " FROM folders ORDER BY account, path COLLATE NOCASE");
	if (acct)
		sqlite3_bind_text(s, 1, acct, -1, SQLITE_TRANSIENT);
	while (sqlite3_step(s) == SQLITE_ROW)
		g_ptr_array_add(out, folder_row(s));
	sqlite3_finalize(s);
	return out;
}

gint64 store_folder_role(sqlite3 *db, const char *acct, int role)
{
	sqlite3_stmt *s = prep(db, "SELECT id FROM folders WHERE account=? AND role=? LIMIT 1");
	sqlite3_bind_text(s, 1, acct, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int(s, 2, role);
	gint64 id = sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
	sqlite3_finalize(s);
	return id;
}

static void forget_folder(sqlite3 *db, gint64 id)
{
	sqlite3_stmt *s = prep(db, "DELETE FROM bodies WHERE msg IN (SELECT id FROM msgs WHERE folder=?)");
	sqlite3_bind_int64(s, 1, id);
	sqlite3_step(s);
	sqlite3_finalize(s);
	s = prep(db, "DELETE FROM msgs WHERE folder=?");
	sqlite3_bind_int64(s, 1, id);
	sqlite3_step(s);
	sqlite3_finalize(s);
}

void store_sync_folders(sqlite3 *db, const char *acct, GPtrArray *list)
{
	store_begin(db);
	GPtrArray *old = store_folders(db, acct);
	sqlite3_stmt *up = prep(db, "INSERT INTO folders(account, path, name, delim, role, flags) VALUES(?,?,?,?,?,?) "
				"ON CONFLICT(account, path) DO UPDATE SET name=excluded.name, delim=excluded.delim, "
				"role=excluded.role, flags=excluded.flags");
	sqlite3_stmt *cnt = prep(db, "UPDATE folders SET unseen=?, total=? WHERE account=? AND path=?");
	for (guint i = 0; i < list->len; i++) {
		ImapFolder *f = list->pdata[i];
		char d[2] = {f->delim, 0};
		sqlite3_reset(up);
		sqlite3_bind_text(up, 1, acct, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(up, 2, f->path, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(up, 3, f->name, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(up, 4, d, -1, SQLITE_TRANSIENT);
		sqlite3_bind_int(up, 5, f->role);
		sqlite3_bind_int(up, 6, f->flags);
		sqlite3_step(up);
		if (f->unseen >= 0 && f->total >= 0) {
			sqlite3_reset(cnt);
			sqlite3_bind_int(cnt, 1, f->unseen);
			sqlite3_bind_int(cnt, 2, f->total);
			sqlite3_bind_text(cnt, 3, acct, -1, SQLITE_TRANSIENT);
			sqlite3_bind_text(cnt, 4, f->path, -1, SQLITE_TRANSIENT);
			sqlite3_step(cnt);
		}
	}
	sqlite3_finalize(up);
	sqlite3_finalize(cnt);
	/* folders gone from the server go from the cache */
	for (guint i = 0; i < old->len; i++) {
		Folder *f = old->pdata[i];
		gboolean still = FALSE;
		for (guint j = 0; j < list->len && !still; j++)
			still = !strcmp(((ImapFolder *)list->pdata[j])->path, f->path);
		if (!still) {
			forget_folder(db, f->id);
			sqlite3_stmt *d = prep(db, "DELETE FROM folders WHERE id=?");
			sqlite3_bind_int64(d, 1, f->id);
			sqlite3_step(d);
			sqlite3_finalize(d);
		}
	}
	g_ptr_array_free(old, TRUE);
	store_commit(db);
}

void store_folder_set_state(sqlite3 *db, gint64 id, gint64 uidvalidity, gint64 uidnext, gint64 modseq)
{
	sqlite3_stmt *s = prep(db, "UPDATE folders SET uidvalidity=?, uidnext=?, modseq=? WHERE id=?");
	sqlite3_bind_int64(s, 1, uidvalidity);
	sqlite3_bind_int64(s, 2, uidnext);
	sqlite3_bind_int64(s, 3, modseq);
	sqlite3_bind_int64(s, 4, id);
	sqlite3_step(s);
	sqlite3_finalize(s);
}

void store_folder_set_counts(sqlite3 *db, gint64 id, int unseen, int total)
{
	sqlite3_stmt *s = prep(db, "UPDATE folders SET unseen=?, total=? WHERE id=?");
	sqlite3_bind_int(s, 1, unseen);
	sqlite3_bind_int(s, 2, total);
	sqlite3_bind_int64(s, 3, id);
	sqlite3_step(s);
	sqlite3_finalize(s);
}

void store_folder_recount(sqlite3 *db, gint64 id)
{
	sqlite3_stmt *s = prep(db, "UPDATE folders SET unseen=(SELECT COUNT(*) FROM msgs WHERE folder=?1 AND (flags & 9)=0),"
				   " total=(SELECT COUNT(*) FROM msgs WHERE folder=?1) WHERE id=?1");
	sqlite3_bind_int64(s, 1, id);
	sqlite3_step(s);
	sqlite3_finalize(s);
}

void store_folder_clear(sqlite3 *db, gint64 id)
{
	store_begin(db);
	forget_folder(db, id);
	store_commit(db);
}

void store_forget_account(sqlite3 *db, const char *acct)
{
	GPtrArray *fs = store_folders(db, acct);
	store_begin(db);
	for (guint i = 0; i < fs->len; i++)
		forget_folder(db, ((Folder *)fs->pdata[i])->id);
	sqlite3_stmt *s = prep(db, "DELETE FROM folders WHERE account=?");
	sqlite3_bind_text(s, 1, acct, -1, SQLITE_TRANSIENT);
	sqlite3_step(s);
	sqlite3_finalize(s);
	store_commit(db);
	g_ptr_array_free(fs, TRUE);
}

/* ---- Messages ---- */

GArray *store_uids(sqlite3 *db, gint64 folder)
{
	GArray *a = g_array_new(FALSE, FALSE, sizeof(guint32));
	sqlite3_stmt *s = prep(db, "SELECT uid FROM msgs WHERE folder=? ORDER BY uid");
	sqlite3_bind_int64(s, 1, folder);
	while (sqlite3_step(s) == SQLITE_ROW) {
		guint32 u = (guint32)sqlite3_column_int64(s, 0);
		g_array_append_val(a, u);
	}
	sqlite3_finalize(s);
	return a;
}

guint32 store_max_uid(sqlite3 *db, gint64 folder)
{
	sqlite3_stmt *s = prep(db, "SELECT MAX(uid) FROM msgs WHERE folder=?");
	sqlite3_bind_int64(s, 1, folder);
	guint32 u = sqlite3_step(s) == SQLITE_ROW ? (guint32)sqlite3_column_int64(s, 0) : 0;
	sqlite3_finalize(s);
	return u;
}

/* The conversation a message belongs to: the first of its References (the thread's
 * first message), or what it replies to, or itself. A reply that only says what it
 * replies to joins its parent's conversation if we have the parent. */
static gint64 thread_of(sqlite3 *db, sqlite3_stmt *by_id, ImapHeader *h, gint64 folder)
{
	if (h->in_reply_to && *h->in_reply_to && (!h->refs || !*h->refs)) {
		sqlite3_reset(by_id);
		sqlite3_bind_text(by_id, 1, h->in_reply_to, -1, SQLITE_TRANSIENT);
		if (sqlite3_step(by_id) == SQLITE_ROW)
			return sqlite3_column_int64(by_id, 0);
	}
	(void)db;
	char *key = NULL;
	if (h->refs && *h->refs) {
		const char *a = strchr(h->refs, '<'), *b = a ? strchr(a, '>') : NULL;
		if (a && b)
			key = g_strndup(a, b - a + 1);
	}
	if (!key && h->in_reply_to && *h->in_reply_to)
		key = g_strdup(h->in_reply_to);
	if (!key && h->msgid && *h->msgid)
		key = g_strdup(h->msgid);
	if (!key)
		key = g_strdup_printf("uid:%" G_GINT64_FORMAT ":%u", folder, h->uid);
	gint64 t = (gint64)hash64(key);
	g_free(key);
	return t;
}

void store_add_headers(sqlite3 *db, gint64 folder, GPtrArray *hs)
{
	store_begin(db);
	sqlite3_stmt *ins = prep(db, "INSERT INTO msgs(folder, uid, flags, date, size, from_name, from_addr, to_list, cc_list,"
				 " reply_to, subject, msgid, in_reply_to, refs, thread, preview, attach)"
				 " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)"
				 " ON CONFLICT(folder, uid) DO UPDATE SET flags=excluded.flags,"
				 " preview=COALESCE(excluded.preview, msgs.preview)");
	sqlite3_stmt *by_id = prep(db, "SELECT thread FROM msgs WHERE msgid=? LIMIT 1");
	for (guint i = 0; i < hs->len; i++) {
		ImapHeader *h = hs->pdata[i];
		sqlite3_reset(ins);
		sqlite3_bind_int64(ins, 1, folder);
		sqlite3_bind_int64(ins, 2, h->uid);
		sqlite3_bind_int(ins, 3, h->flags);
		sqlite3_bind_int64(ins, 4, h->date);
		sqlite3_bind_int64(ins, 5, h->size);
		sqlite3_bind_text(ins, 6, h->from_name, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(ins, 7, h->from_addr, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(ins, 8, h->to_list, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(ins, 9, h->cc_list, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(ins, 10, h->reply_to, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(ins, 11, h->subject, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(ins, 12, h->msgid, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(ins, 13, h->in_reply_to, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(ins, 14, h->refs, -1, SQLITE_TRANSIENT);
		sqlite3_bind_int64(ins, 15, thread_of(db, by_id, h, folder));
		sqlite3_bind_text(ins, 16, h->preview, -1, SQLITE_TRANSIENT);
		sqlite3_bind_int(ins, 17, h->attach);
		if (sqlite3_step(ins) != SQLITE_DONE)
			g_printerr("g4-mail: cache: %s\n", sqlite3_errmsg(db));
	}
	sqlite3_finalize(ins);
	sqlite3_finalize(by_id);
	store_commit(db);
}

void store_set_preview(sqlite3 *db, gint64 folder, guint32 uid, const char *preview)
{
	sqlite3_stmt *s = prep(db, "UPDATE msgs SET preview=? WHERE folder=? AND uid=?");
	sqlite3_bind_text(s, 1, preview, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(s, 2, folder);
	sqlite3_bind_int64(s, 3, uid);
	sqlite3_step(s);
	sqlite3_finalize(s);
}

void store_remove_uids(sqlite3 *db, gint64 folder, const guint32 *uids, guint n)
{
	store_begin(db);
	sqlite3_stmt *b = prep(db, "DELETE FROM bodies WHERE msg=(SELECT id FROM msgs WHERE folder=? AND uid=?)");
	sqlite3_stmt *m = prep(db, "DELETE FROM msgs WHERE folder=? AND uid=?");
	for (guint i = 0; i < n; i++) {
		sqlite3_reset(b);
		sqlite3_bind_int64(b, 1, folder);
		sqlite3_bind_int64(b, 2, uids[i]);
		sqlite3_step(b);
		sqlite3_reset(m);
		sqlite3_bind_int64(m, 1, folder);
		sqlite3_bind_int64(m, 2, uids[i]);
		sqlite3_step(m);
	}
	sqlite3_finalize(b);
	sqlite3_finalize(m);
	store_commit(db);
}

void store_set_flags_uid(sqlite3 *db, gint64 folder, guint32 uid, int flags)
{
	sqlite3_stmt *s = prep(db, "UPDATE msgs SET flags=? WHERE folder=? AND uid=?");
	sqlite3_bind_int(s, 1, flags);
	sqlite3_bind_int64(s, 2, folder);
	sqlite3_bind_int64(s, 3, uid);
	sqlite3_step(s);
	sqlite3_finalize(s);
}

void store_set_flags(sqlite3 *db, gint64 msg, int flags)
{
	sqlite3_stmt *s = prep(db, "UPDATE msgs SET flags=? WHERE id=?");
	sqlite3_bind_int(s, 1, flags);
	sqlite3_bind_int64(s, 2, msg);
	sqlite3_step(s);
	sqlite3_finalize(s);
}

void store_remove_msg(sqlite3 *db, gint64 msg)
{
	sqlite3_stmt *s = prep(db, "DELETE FROM bodies WHERE msg=?");
	sqlite3_bind_int64(s, 1, msg);
	sqlite3_step(s);
	sqlite3_finalize(s);
	s = prep(db, "DELETE FROM msgs WHERE id=?");
	sqlite3_bind_int64(s, 1, msg);
	sqlite3_step(s);
	sqlite3_finalize(s);
}

Msg *store_msg(sqlite3 *db, gint64 id)
{
	sqlite3_stmt *s = prep(db, "SELECT id, folder, uid, flags, date, size, thread, from_name, from_addr, to_list, cc_list,"
				   " reply_to, subject, msgid, in_reply_to, refs, preview, attach FROM msgs WHERE id=?");
	sqlite3_bind_int64(s, 1, id);
	Msg *m = NULL;
	if (sqlite3_step(s) == SQLITE_ROW) {
		m = g_new0(Msg, 1);
		m->id = sqlite3_column_int64(s, 0);
		m->folder = sqlite3_column_int64(s, 1);
		m->uid = (guint32)sqlite3_column_int64(s, 2);
		m->flags = sqlite3_column_int(s, 3);
		m->date = sqlite3_column_int64(s, 4);
		m->size = sqlite3_column_int64(s, 5);
		m->thread = sqlite3_column_int64(s, 6);
		m->from_name = col_str(s, 7);
		m->from_addr = col_str(s, 8);
		m->to_list = col_str(s, 9);
		m->cc_list = col_str(s, 10);
		m->reply_to = col_str(s, 11);
		m->subject = col_str(s, 12);
		m->msgid = col_str(s, 13);
		m->in_reply_to = col_str(s, 14);
		m->refs = col_str(s, 15);
		m->preview = col_str(s, 16);
		m->attach = sqlite3_column_int(s, 17);
	}
	sqlite3_finalize(s);
	return m;
}

GBytes *store_body(sqlite3 *db, gint64 msg)
{
	sqlite3_stmt *s = prep(db, "SELECT raw FROM bodies WHERE msg=?");
	sqlite3_bind_int64(s, 1, msg);
	GBytes *b = NULL;
	if (sqlite3_step(s) == SQLITE_ROW)
		b = g_bytes_new(sqlite3_column_blob(s, 0), sqlite3_column_bytes(s, 0));
	sqlite3_finalize(s);
	if (b) {
		s = prep(db, "UPDATE bodies SET at=? WHERE msg=?");
		sqlite3_bind_int64(s, 1, g_get_real_time() / G_USEC_PER_SEC);
		sqlite3_bind_int64(s, 2, msg);
		sqlite3_step(s);
		sqlite3_finalize(s);
	}
	return b;
}

void store_put_body(sqlite3 *db, gint64 msg, GBytes *raw)
{
	gsize n;
	const void *d = g_bytes_get_data(raw, &n);
	if (n > MAX_BODY)
		return;
	sqlite3_stmt *s = prep(db, "INSERT OR REPLACE INTO bodies(msg, raw, at) VALUES(?,?,?)");
	sqlite3_bind_int64(s, 1, msg);
	sqlite3_bind_blob(s, 2, d ? d : "", (int)n, SQLITE_TRANSIENT);
	sqlite3_bind_int64(s, 3, g_get_real_time() / G_USEC_PER_SEC);
	sqlite3_step(s);
	sqlite3_finalize(s);
	exec(db, "DELETE FROM bodies WHERE msg NOT IN (SELECT msg FROM bodies ORDER BY at DESC LIMIT 300)");
}

GArray *store_thread(sqlite3 *db, gint64 thread, const gint64 *folders, int n)
{
	GArray *a = g_array_new(FALSE, FALSE, sizeof(gint64));
	GString *q = g_string_new("SELECT id FROM msgs WHERE thread=? AND folder IN (");
	for (int i = 0; i < n; i++)
		g_string_append_printf(q, "%s%" G_GINT64_FORMAT, i ? "," : "", folders[i]);
	g_string_append(q, ") ORDER BY date DESC, uid DESC LIMIT 200");
	sqlite3_stmt *s = prep(db, q->str);
	sqlite3_bind_int64(s, 1, thread);
	while (s && sqlite3_step(s) == SQLITE_ROW) {
		gint64 id = sqlite3_column_int64(s, 0);
		g_array_append_val(a, id);
	}
	sqlite3_finalize(s);
	g_string_free(q, TRUE);
	return a;
}

int store_unseen(sqlite3 *db, const gint64 *folders, int n)
{
	int total = 0;
	sqlite3_stmt *s = prep(db, "SELECT unseen FROM folders WHERE id=?");
	for (int i = 0; i < n; i++) {
		sqlite3_reset(s);
		sqlite3_bind_int64(s, 1, folders[i]);
		if (sqlite3_step(s) == SQLITE_ROW)
			total += sqlite3_column_int(s, 0);
	}
	sqlite3_finalize(s);
	return total;
}

GPtrArray *store_recent_addresses(sqlite3 *db, int max)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	/* the people written to first, then those who wrote */
	sqlite3_stmt *s = prep(db, "SELECT to_list, cc_list FROM msgs WHERE folder IN (SELECT id FROM folders WHERE role=3)"
				   " ORDER BY date DESC LIMIT 2000");
	while (sqlite3_step(s) == SQLITE_ROW && (int)out->len < max) {
		for (int c = 0; c < 2; c++) {
			const char *t = (const char *)sqlite3_column_text(s, c);
			GPtrArray *l = addr_parse(t);
			for (guint i = 0; i < l->len; i++) {
				Addr *a = l->pdata[i];
				char *k = g_ascii_strdown(a->addr, -1);
				if (!g_hash_table_contains(seen, k)) {
					g_hash_table_add(seen, k);
					g_ptr_array_add(out, addr_format(a));
				} else {
					g_free(k);
				}
			}
			addr_list_free(l);
		}
	}
	sqlite3_finalize(s);
	s = prep(db, "SELECT from_name, from_addr FROM msgs WHERE from_addr IS NOT NULL GROUP BY lower(from_addr)"
		     " ORDER BY COUNT(*) DESC LIMIT ?");
	sqlite3_bind_int(s, 1, max);
	while (sqlite3_step(s) == SQLITE_ROW && (int)out->len < max) {
		Addr a = {(char *)sqlite3_column_text(s, 0), (char *)sqlite3_column_text(s, 1)};
		char *k = g_ascii_strdown(a.addr, -1);
		if (!g_hash_table_contains(seen, k)) {
			g_hash_table_add(seen, k);
			g_ptr_array_add(out, addr_format(&a));
		} else {
			g_free(k);
		}
	}
	sqlite3_finalize(s);
	g_hash_table_unref(seen);
	return out;
}
