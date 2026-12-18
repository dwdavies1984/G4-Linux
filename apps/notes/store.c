/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Notes' storage: one SQLite file, ~/.local/share/g4linux/notes/notes.db, with the
 * folders and the notes, and the pictures beside it in pictures/ (each as it was
 * given, and a smaller copy to show). A deleted note waits in Recently Deleted for
 * 30 days, as on the Mac. */
#include "notes.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <sqlite3.h>
#include <string.h>
#include <time.h>

static sqlite3 *db;
static char *dir;

#define SCHEMA_VERSION 1

static const char schema[] =
	"CREATE TABLE IF NOT EXISTS folders ("
	"  id INTEGER PRIMARY KEY, name TEXT NOT NULL, created INTEGER NOT NULL);"
	"CREATE TABLE IF NOT EXISTS notes ("
	"  id INTEGER PRIMARY KEY, folder INTEGER NOT NULL,"
	"  title TEXT NOT NULL DEFAULT '', snippet TEXT NOT NULL DEFAULT '',"
	"  plain TEXT NOT NULL DEFAULT '', body TEXT NOT NULL DEFAULT '',"
	"  picture TEXT, pinned INTEGER NOT NULL DEFAULT 0,"
	"  created INTEGER NOT NULL, modified INTEGER NOT NULL, deleted INTEGER NOT NULL DEFAULT 0);"
	"CREATE TABLE IF NOT EXISTS pictures (note INTEGER NOT NULL, name TEXT NOT NULL);"
	"CREATE INDEX IF NOT EXISTS notes_folder ON notes(folder, deleted);"
	"CREATE INDEX IF NOT EXISTS pictures_note ON pictures(note);";

static gint64 now(void) { return (gint64)time(NULL); }

static void warn(const char *what)
{
	g_printerr("g4-notes: %s: %s\n", what, db ? sqlite3_errmsg(db) : "no database");
}

static sqlite3_stmt *prep(const char *sql)
{
	sqlite3_stmt *st = NULL;
	if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) {
		warn(sql);
		return NULL;
	}
	return st;
}

/* Run a statement that returns nothing; NULL-terminated pairs of type and value
 * would be clumsy, so the callers bind for themselves. */
static gboolean done(sqlite3_stmt *st)
{
	if (!st)
		return FALSE;
	int r = sqlite3_step(st);
	sqlite3_finalize(st);
	if (r != SQLITE_DONE && r != SQLITE_ROW) {
		warn("saving");
		return FALSE;
	}
	return TRUE;
}

static void exec(const char *sql)
{
	char *err = NULL;
	if (sqlite3_exec(db, sql, NULL, NULL, &err) != SQLITE_OK) {
		g_printerr("g4-notes: %s\n", err ? err : "database error");
		sqlite3_free(err);
	}
}

static char *col_text(sqlite3_stmt *st, int i)
{
	const unsigned char *s = sqlite3_column_text(st, i);
	return s ? g_strdup((const char *)s) : NULL;
}

const char *store_dir(void)
{
	if (!dir)
		dir = g_build_filename(g_get_user_data_dir(), "g4linux", "notes", NULL);
	return dir;
}

char *store_picture_path(const char *name)
{
	return g_build_filename(store_dir(), "pictures", name, NULL);
}

char *store_picture_view_path(const char *name)
{
	g_autofree char *view = g_strconcat("view-", name, NULL);
	return g_build_filename(store_dir(), "pictures", view, NULL);
}

gboolean store_open(GError **error)
{
	g_autofree char *pics = g_build_filename(store_dir(), "pictures", NULL);
	if (g_mkdir_with_parents(pics, 0700) != 0) {
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "Can't make %s", pics);
		return FALSE;
	}
	g_autofree char *path = g_build_filename(store_dir(), "notes.db", NULL);
	if (sqlite3_open(path, &db) != SQLITE_OK) {
		g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "Can't open %s: %s", path, sqlite3_errmsg(db));
		sqlite3_close(db);
		db = NULL;
		return FALSE;
	}
	sqlite3_busy_timeout(db, 3000);
	/* Quick, safe writes: a journal beside the file, written in order. */
	exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA foreign_keys=OFF;");
	exec(schema);
	sqlite3_stmt *st = prep("PRAGMA user_version");
	int version = st && sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int(st, 0) : 0;
	sqlite3_finalize(st);
	if (version < 1) {
		st = prep("INSERT OR IGNORE INTO folders (id, name, created) VALUES (?, 'Notes', ?)");
		sqlite3_bind_int64(st, 1, FOLDER_NOTES);
		sqlite3_bind_int64(st, 2, now());
		done(st);
		exec("PRAGMA user_version=" G_STRINGIFY(SCHEMA_VERSION));
	}
	return TRUE;
}

void store_close(void)
{
	if (db)
		sqlite3_close(db);
	db = NULL;
}

void folder_free(Folder *f)
{
	if (!f)
		return;
	g_free(f->name);
	g_free(f);
}

void note_info_free(NoteInfo *n)
{
	if (!n)
		return;
	g_free(n->title);
	g_free(n->snippet);
	g_free(n->picture);
	g_free(n);
}

/* ---- Folders ---- */

GPtrArray *store_folders(void)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)folder_free);
	/* "Notes" first, then the others by name, as the Mac lists them. */
	sqlite3_stmt *st = prep("SELECT f.id, f.name, (SELECT count(*) FROM notes n WHERE n.folder = f.id AND n.deleted = 0) "
				"FROM folders f ORDER BY f.id != 1, f.name COLLATE NOCASE");
	while (st && sqlite3_step(st) == SQLITE_ROW) {
		Folder *f = g_new0(Folder, 1);
		f->id = sqlite3_column_int64(st, 0);
		f->name = col_text(st, 1);
		f->count = sqlite3_column_int(st, 2);
		g_ptr_array_add(out, f);
	}
	sqlite3_finalize(st);
	return out;
}

int store_deleted_count(void)
{
	sqlite3_stmt *st = prep("SELECT count(*) FROM notes WHERE deleted != 0");
	int n = st && sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int(st, 0) : 0;
	sqlite3_finalize(st);
	return n;
}

gint64 store_folder_new(const char *name)
{
	sqlite3_stmt *st = prep("INSERT INTO folders (name, created) VALUES (?, ?)");
	if (!st)
		return 0;
	sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(st, 2, now());
	return done(st) ? sqlite3_last_insert_rowid(db) : 0;
}

void store_folder_rename(gint64 id, const char *name)
{
	sqlite3_stmt *st = prep("UPDATE folders SET name = ? WHERE id = ?");
	if (!st)
		return;
	sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(st, 2, id);
	done(st);
}

void store_folder_delete(gint64 id)
{
	if (id == FOLDER_NOTES)
		return;
	exec("BEGIN");
	/* Its notes wait in Recently Deleted; put back, they go to Notes. */
	sqlite3_stmt *st = prep("UPDATE notes SET deleted = CASE deleted WHEN 0 THEN ? ELSE deleted END, folder = 1 WHERE folder = ?");
	if (st) {
		sqlite3_bind_int64(st, 1, now());
		sqlite3_bind_int64(st, 2, id);
		done(st);
	}
	st = prep("DELETE FROM folders WHERE id = ?");
	if (st) {
		sqlite3_bind_int64(st, 1, id);
		done(st);
	}
	exec("COMMIT");
}

char *store_folder_name(gint64 id)
{
	if (id == FOLDER_DELETED)
		return g_strdup("Recently Deleted");
	sqlite3_stmt *st = prep("SELECT name FROM folders WHERE id = ?");
	if (!st)
		return g_strdup("Notes");
	sqlite3_bind_int64(st, 1, id);
	char *name = sqlite3_step(st) == SQLITE_ROW ? col_text(st, 0) : NULL;
	sqlite3_finalize(st);
	return name ? name : g_strdup("Notes");
}

/* ---- Notes ---- */

#define NOTE_COLS "id, folder, title, snippet, picture, pinned, created, modified, deleted"

static NoteInfo *read_info(sqlite3_stmt *st)
{
	NoteInfo *n = g_new0(NoteInfo, 1);
	n->id = sqlite3_column_int64(st, 0);
	n->folder = sqlite3_column_int64(st, 1);
	n->title = col_text(st, 2);
	n->snippet = col_text(st, 3);
	n->picture = col_text(st, 4);
	n->pinned = sqlite3_column_int(st, 5) != 0;
	n->created = sqlite3_column_int64(st, 6);
	n->modified = sqlite3_column_int64(st, 7);
	n->deleted = sqlite3_column_int64(st, 8);
	return n;
}

/* The words searched for, as a LIKE pattern: %, _ and \ taken literally. */
static char *like_pattern(const char *s)
{
	GString *g = g_string_new("%");
	for (; *s; s++) {
		if (*s == '%' || *s == '_' || *s == '\\')
			g_string_append_c(g, '\\');
		g_string_append_c(g, *s);
	}
	g_string_append_c(g, '%');
	return g_string_free(g, FALSE);
}

GPtrArray *store_notes(gint64 folder, const char *search, Sort sort)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)note_info_free);
	const char *order = sort == SORT_TITLE ? "title COLLATE NOCASE, modified DESC"
			  : sort == SORT_CREATED ? "created DESC" : "modified DESC";
	g_autofree char *sql = NULL;
	g_autoptr(GPtrArray) words = g_ptr_array_new_with_free_func(g_free);
	if (search && *search) {
		/* Every word must be there, anywhere in the note (not those deleted). */
		g_auto(GStrv) parts = g_strsplit_set(search, " \t", -1);
		GString *where = g_string_new("deleted = 0");
		for (char **p = parts; *p; p++)
			if (**p) {
				g_string_append(where, " AND plain LIKE ? ESCAPE '\\'");
				g_ptr_array_add(words, like_pattern(*p));
			}
		sql = g_strdup_printf("SELECT " NOTE_COLS " FROM notes WHERE %s ORDER BY %s", where->str, order);
		g_string_free(where, TRUE);
	} else if (folder == FOLDER_DELETED) {
		sql = g_strdup("SELECT " NOTE_COLS " FROM notes WHERE deleted != 0 ORDER BY deleted DESC");
	} else {
		sql = g_strdup_printf("SELECT " NOTE_COLS " FROM notes WHERE folder = ? AND deleted = 0 "
				      "ORDER BY pinned DESC, %s", order);
	}
	sqlite3_stmt *st = prep(sql);
	if (!st)
		return out;
	if (words->len)
		for (guint i = 0; i < words->len; i++)
			sqlite3_bind_text(st, (int)i + 1, words->pdata[i], -1, SQLITE_TRANSIENT);
	else if (folder != FOLDER_DELETED)
		sqlite3_bind_int64(st, 1, folder);
	while (sqlite3_step(st) == SQLITE_ROW)
		g_ptr_array_add(out, read_info(st));
	sqlite3_finalize(st);
	return out;
}

NoteInfo *store_note_info(gint64 id)
{
	sqlite3_stmt *st = prep("SELECT " NOTE_COLS " FROM notes WHERE id = ?");
	if (!st)
		return NULL;
	sqlite3_bind_int64(st, 1, id);
	NoteInfo *n = sqlite3_step(st) == SQLITE_ROW ? read_info(st) : NULL;
	sqlite3_finalize(st);
	return n;
}

gint64 store_note_new(gint64 folder)
{
	if (folder <= 0)
		folder = FOLDER_NOTES;
	sqlite3_stmt *st = prep("INSERT INTO notes (folder, created, modified) VALUES (?, ?, ?)");
	if (!st)
		return 0;
	gint64 t = now();
	sqlite3_bind_int64(st, 1, folder);
	sqlite3_bind_int64(st, 2, t);
	sqlite3_bind_int64(st, 3, t);
	return done(st) ? sqlite3_last_insert_rowid(db) : 0;
}

char *store_note_body(gint64 id)
{
	sqlite3_stmt *st = prep("SELECT body FROM notes WHERE id = ?");
	if (!st)
		return g_strdup("");
	sqlite3_bind_int64(st, 1, id);
	char *body = sqlite3_step(st) == SQLITE_ROW ? col_text(st, 0) : NULL;
	sqlite3_finalize(st);
	return body ? body : g_strdup("");
}

void store_note_save(gint64 id, const char *body, const char *plain, const char *title, const char *snippet,
		     GPtrArray *pictures)
{
	exec("BEGIN");
	sqlite3_stmt *st = prep("UPDATE notes SET body = ?, plain = ?, title = ?, snippet = ?, picture = ?, modified = ? "
				"WHERE id = ?");
	if (st) {
		sqlite3_bind_text(st, 1, body, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(st, 2, plain, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(st, 3, title, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(st, 4, snippet, -1, SQLITE_TRANSIENT);
		if (pictures && pictures->len)
			sqlite3_bind_text(st, 5, pictures->pdata[0], -1, SQLITE_TRANSIENT);
		else
			sqlite3_bind_null(st, 5);
		sqlite3_bind_int64(st, 6, now());
		sqlite3_bind_int64(st, 7, id);
		done(st);
	}
	st = prep("DELETE FROM pictures WHERE note = ?");
	if (st) {
		sqlite3_bind_int64(st, 1, id);
		done(st);
	}
	for (guint i = 0; pictures && i < pictures->len; i++) {
		st = prep("INSERT INTO pictures (note, name) VALUES (?, ?)");
		if (!st)
			break;
		sqlite3_bind_int64(st, 1, id);
		sqlite3_bind_text(st, 2, pictures->pdata[i], -1, SQLITE_TRANSIENT);
		done(st);
	}
	exec("COMMIT");
}

static void by_id(const char *sql, gint64 id)
{
	sqlite3_stmt *st = prep(sql);
	if (!st)
		return;
	sqlite3_bind_int64(st, 1, id);
	done(st);
}

static void set_int(const char *sql, gint64 value, gint64 id)
{
	sqlite3_stmt *st = prep(sql);
	if (!st)
		return;
	sqlite3_bind_int64(st, 1, value);
	sqlite3_bind_int64(st, 2, id);
	done(st);
}

void store_note_pin(gint64 id, gboolean pinned) { set_int("UPDATE notes SET pinned = ? WHERE id = ?", pinned, id); }
void store_note_move(gint64 id, gint64 folder) { set_int("UPDATE notes SET folder = ?, deleted = 0 WHERE id = ?", folder, id); }
void store_note_trash(gint64 id) { set_int("UPDATE notes SET deleted = ?, pinned = 0 WHERE id = ?", now(), id); }

void store_note_restore(gint64 id)
{
	/* Back to its folder, or to Notes if that has gone. */
	set_int("UPDATE notes SET deleted = 0, folder = CASE WHEN EXISTS (SELECT 1 FROM folders WHERE id = folder) "
		"THEN folder ELSE ? END WHERE id = ?", FOLDER_NOTES, id);
}

static void remove_pictures_of(gint64 id)
{
	sqlite3_stmt *st = prep("SELECT name FROM pictures WHERE note = ?");
	if (!st)
		return;
	sqlite3_bind_int64(st, 1, id);
	while (sqlite3_step(st) == SQLITE_ROW) {
		const char *name = (const char *)sqlite3_column_text(st, 0);
		if (!name || strchr(name, '/'))
			continue;
		g_autofree char *a = store_picture_path(name);
		g_autofree char *b = store_picture_view_path(name);
		g_unlink(a);
		g_unlink(b);
	}
	sqlite3_finalize(st);
	by_id("DELETE FROM pictures WHERE note = ?", id);
}

void store_note_destroy(gint64 id)
{
	remove_pictures_of(id);
	by_id("DELETE FROM notes WHERE id = ?", id);
}

void store_tidy(void)
{
	/* Notes deleted more than 30 days ago go for good. */
	sqlite3_stmt *st = prep("SELECT id FROM notes WHERE deleted != 0 AND deleted < ?");
	GArray *old = g_array_new(FALSE, FALSE, sizeof(gint64));
	if (st) {
		sqlite3_bind_int64(st, 1, now() - 30 * 24 * 3600);
		while (sqlite3_step(st) == SQLITE_ROW) {
			gint64 id = sqlite3_column_int64(st, 0);
			g_array_append_val(old, id);
		}
		sqlite3_finalize(st);
	}
	for (guint i = 0; i < old->len; i++)
		store_note_destroy(g_array_index(old, gint64, i));
	g_array_free(old, TRUE);

	/* Pictures taken out of their notes a day or more ago (not sooner: Undo may
	 * want them back). */
	g_autofree char *pics = g_build_filename(store_dir(), "pictures", NULL);
	GDir *d = g_dir_open(pics, 0, NULL);
	if (!d)
		return;
	GHashTable *used = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	st = prep("SELECT name FROM pictures");
	while (st && sqlite3_step(st) == SQLITE_ROW)
		g_hash_table_add(used, col_text(st, 0));
	sqlite3_finalize(st);
	const char *name;
	gint64 day_ago = g_get_real_time() - (gint64)24 * 3600 * G_USEC_PER_SEC;
	while ((name = g_dir_read_name(d))) {
		const char *own = g_str_has_prefix(name, "view-") ? name + 5 : name;
		if (g_hash_table_contains(used, own))
			continue;
		g_autofree char *path = g_build_filename(pics, name, NULL);
		GStatBuf sb;
		if (g_stat(path, &sb) == 0 && (gint64)sb.st_mtime * G_USEC_PER_SEC < day_ago)
			g_unlink(path);
	}
	g_dir_close(d);
	g_hash_table_destroy(used);
}
