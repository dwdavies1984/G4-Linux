/* SPDX-License-Identifier: GPL-2.0-or-later */
/* store.c: the keychain's file, ~/.local/share/g4linux/keychain.db (SQLite), made 0600 in
 * a folder only its owner can open. Only g4-keychaind opens it. Secrets are kept sealed
 * (crypto.c); the names beside them (kind, service, account, label) aren't, so the list
 * shows while the keychain is locked. secure_delete: what's deleted is overwritten. */
#include "kc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char SCHEMA[] =
	"CREATE TABLE IF NOT EXISTS meta (k TEXT PRIMARY KEY, v BLOB);"
	"CREATE TABLE IF NOT EXISTS items (id INTEGER PRIMARY KEY, kind TEXT NOT NULL, service TEXT NOT NULL,"
	" account TEXT NOT NULL, label TEXT, created INTEGER, modified INTEGER, secret BLOB NOT NULL,"
	" UNIQUE (kind, service, account));";

sqlite3 *kc_store_open(const char *path)
{
	/* made by its owner, for its owner: the file before SQLite opens it, and SQLite's
	 * journal beside it takes the file's mode */
	mode_t old = umask(077);
	int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd >= 0) {
		struct stat st;
		if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid()) {
			close(fd);
			umask(old);
			return NULL;
		}
		if (st.st_mode & 077)
			fchmod(fd, 0600);
		close(fd);
	}
	sqlite3 *db = NULL;
	int rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW, NULL);
	umask(old);
	if (rc != SQLITE_OK) {
		sqlite3_close(db);
		return NULL;
	}
	sqlite3_busy_timeout(db, 2000);
	if (sqlite3_exec(db, "PRAGMA secure_delete = ON; PRAGMA journal_mode = DELETE;", NULL, NULL, NULL) != SQLITE_OK ||
	    sqlite3_exec(db, SCHEMA, NULL, NULL, NULL) != SQLITE_OK) {
		sqlite3_close(db);
		return NULL;
	}
	return db;
}

int kc_meta_get(sqlite3 *db, const char *k, void *buf, size_t size, size_t *len)
{
	sqlite3_stmt *s = NULL;
	int found = -1;
	if (sqlite3_prepare_v2(db, "SELECT v FROM meta WHERE k = ?", -1, &s, NULL) != SQLITE_OK)
		return -1;
	sqlite3_bind_text(s, 1, k, -1, SQLITE_STATIC);
	if (sqlite3_step(s) == SQLITE_ROW) {
		size_t n = (size_t)sqlite3_column_bytes(s, 0);
		const void *v = sqlite3_column_blob(s, 0);
		if (n <= size && (v || n == 0)) {
			if (n)
				memcpy(buf, v, n);
			*len = n;
			found = 0;
		}
	}
	sqlite3_finalize(s);
	return found;
}

int kc_meta_set(sqlite3 *db, const char *k, const void *v, size_t len)
{
	sqlite3_stmt *s = NULL;
	if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO meta (k, v) VALUES (?, ?)", -1, &s, NULL) != SQLITE_OK)
		return -1;
	sqlite3_bind_text(s, 1, k, -1, SQLITE_STATIC);
	sqlite3_bind_blob(s, 2, v, (int)len, SQLITE_STATIC);
	int rc = sqlite3_step(s);
	sqlite3_finalize(s);
	return rc == SQLITE_DONE ? 0 : -1;
}

int kc_meta_int(sqlite3 *db, const char *k, sqlite3_int64 *v)
{
	char buf[32];
	size_t n = 0;
	if (kc_meta_get(db, k, buf, sizeof buf - 1, &n) != 0)
		return -1;
	buf[n] = 0;
	char *end = NULL;
	long long x = strtoll(buf, &end, 10);
	if (!n || *end)
		return -1;
	*v = x;
	return 0;
}

int kc_meta_set_int(sqlite3 *db, const char *k, sqlite3_int64 v)
{
	char buf[32];
	int n = snprintf(buf, sizeof buf, "%lld", (long long)v);
	return kc_meta_set(db, k, buf, (size_t)n);
}

size_t kc_item_aad(const char *kind, const char *service, const char *account, char *out, size_t size)
{
	/* "g4kc1" NUL kind NUL service NUL account: each name's end is marked, so no two
	 * rows' names give the same AAD */
	const char *parts[] = {"g4kc1", kind, service, account};
	size_t n = 0;
	for (int i = 0; i < 4; i++) {
		size_t l = strlen(parts[i]) + 1;
		if (n + l > size)
			return 0;
		memcpy(out + n, parts[i], l);
		n += l;
	}
	return n;
}

int kc_item_secret(sqlite3 *db, const char *kind, const char *service, const char *account,
		   unsigned char *buf, size_t size, size_t *len)
{
	sqlite3_stmt *s = NULL;
	int found = -1;
	if (sqlite3_prepare_v2(db, "SELECT secret FROM items WHERE kind = ? AND service = ? AND account = ?", -1, &s, NULL) != SQLITE_OK)
		return -1;
	sqlite3_bind_text(s, 1, kind, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, service, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 3, account, -1, SQLITE_STATIC);
	if (sqlite3_step(s) == SQLITE_ROW) {
		size_t n = (size_t)sqlite3_column_bytes(s, 0);
		if (n <= size) {
			memcpy(buf, sqlite3_column_blob(s, 0), n);
			*len = n;
			found = 0;
		}
	}
	sqlite3_finalize(s);
	return found;
}

static char *dup_text(sqlite3_stmt *s, int col)
{
	const unsigned char *t = sqlite3_column_text(s, col);
	return strdup(t ? (const char *)t : "");
}

static void row_from(sqlite3_stmt *s, KcRow *row)
{
	row->id = sqlite3_column_int64(s, 0);
	row->kind = dup_text(s, 1);
	row->service = dup_text(s, 2);
	row->account = dup_text(s, 3);
	row->label = dup_text(s, 4);
	row->created = sqlite3_column_int64(s, 5);
	row->modified = sqlite3_column_int64(s, 6);
}

void kc_row_free(KcRow *row)
{
	free(row->kind);
	free(row->service);
	free(row->account);
	free(row->label);
	memset(row, 0, sizeof *row);
}

int kc_item_by_id(sqlite3 *db, sqlite3_int64 id, KcRow *row, unsigned char *buf, size_t size, size_t *len)
{
	sqlite3_stmt *s = NULL;
	int found = -1;
	if (sqlite3_prepare_v2(db, "SELECT id, kind, service, account, label, created, modified, secret FROM items WHERE id = ?",
			       -1, &s, NULL) != SQLITE_OK)
		return -1;
	sqlite3_bind_int64(s, 1, id);
	if (sqlite3_step(s) == SQLITE_ROW) {
		size_t n = (size_t)sqlite3_column_bytes(s, 7);
		if (n <= size) {
			row_from(s, row);
			memcpy(buf, sqlite3_column_blob(s, 7), n);
			*len = n;
			found = 0;
		}
	}
	sqlite3_finalize(s);
	return found;
}

sqlite3_int64 kc_item_put(sqlite3 *db, const char *kind, const char *service, const char *account,
			  const char *label, const unsigned char *sealed, size_t len)
{
	sqlite3_stmt *s = NULL;
	sqlite3_int64 now = (sqlite3_int64)time(NULL), id = -1;
	/* a row with these names keeps its id and when it was made */
	if (sqlite3_prepare_v2(db,
			       "INSERT INTO items (kind, service, account, label, created, modified, secret) VALUES (?, ?, ?, ?, ?, ?, ?)"
			       " ON CONFLICT (kind, service, account) DO UPDATE SET label = excluded.label,"
			       " modified = excluded.modified, secret = excluded.secret RETURNING id",
			       -1, &s, NULL) != SQLITE_OK)
		return -1;
	sqlite3_bind_text(s, 1, kind, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, service, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 3, account, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 4, label ? label : "", -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 5, now);
	sqlite3_bind_int64(s, 6, now);
	sqlite3_bind_blob(s, 7, sealed, (int)len, SQLITE_STATIC);
	if (sqlite3_step(s) == SQLITE_ROW)
		id = sqlite3_column_int64(s, 0);
	while (sqlite3_step(s) == SQLITE_ROW)
		;
	sqlite3_finalize(s);
	return id;
}

int kc_item_delete(sqlite3 *db, const char *kind, const char *service, const char *account)
{
	sqlite3_stmt *s = NULL;
	if (sqlite3_prepare_v2(db, "DELETE FROM items WHERE kind = ? AND service = ? AND account = ?", -1, &s, NULL) != SQLITE_OK)
		return -1;
	sqlite3_bind_text(s, 1, kind, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, service, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 3, account, -1, SQLITE_STATIC);
	int rc = sqlite3_step(s);
	sqlite3_finalize(s);
	return rc == SQLITE_DONE && sqlite3_changes(db) > 0 ? 0 : -1;
}

int kc_item_delete_id(sqlite3 *db, sqlite3_int64 id)
{
	sqlite3_stmt *s = NULL;
	if (sqlite3_prepare_v2(db, "DELETE FROM items WHERE id = ?", -1, &s, NULL) != SQLITE_OK)
		return -1;
	sqlite3_bind_int64(s, 1, id);
	int rc = sqlite3_step(s);
	sqlite3_finalize(s);
	return rc == SQLITE_DONE && sqlite3_changes(db) > 0 ? 0 : -1;
}

int kc_item_list(sqlite3 *db, const char *kind, void (*f)(const KcRow *row, void *data), void *data)
{
	sqlite3_stmt *s = NULL;
	const char *q = kind && *kind
		? "SELECT id, kind, service, account, label, created, modified FROM items WHERE kind = ? ORDER BY service, account"
		: "SELECT id, kind, service, account, label, created, modified FROM items ORDER BY kind, service, account";
	if (sqlite3_prepare_v2(db, q, -1, &s, NULL) != SQLITE_OK)
		return -1;
	if (kind && *kind)
		sqlite3_bind_text(s, 1, kind, -1, SQLITE_STATIC);
	while (sqlite3_step(s) == SQLITE_ROW) {
		KcRow row;
		row_from(s, &row);
		f(&row, data);
		kc_row_free(&row);
	}
	sqlite3_finalize(s);
	return 0;
}
