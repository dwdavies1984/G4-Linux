/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The index: SQLite, ~/.local/share/g4linux/photos/library.db (WAL, so the scanner's
 * thread writes while the window reads). A row per picture under ~/Pictures: where it is,
 * its time and size (to see it change), when it was taken, its size in pixels, camera,
 * exposure and place; and what's ours alone: favourite, the import it came in, its
 * contents' hash (made only when an import needs it), and, once deleted, its name in the
 * Trash. Albums are lists of rows; imports, a row each.
 *
 * Each thread has its own connection (a Db): the window's is main_db.
 */
#include "photos.h"
#include "db.h"

#include <glib/gstdio.h>
#include <string.h>

struct Db {
	sqlite3 *s;
};

static Db *main_db;

static const char SCHEMA[] =
	"PRAGMA journal_mode=WAL;"
	"PRAGMA synchronous=NORMAL;"
	"CREATE TABLE IF NOT EXISTS photos("
	"  id INTEGER PRIMARY KEY, path TEXT UNIQUE NOT NULL, mtime INTEGER, size INTEGER, taken INTEGER,"
	"  width INTEGER, height INTEGER, orient INTEGER, make TEXT, model TEXT, lens TEXT,"
	"  exposure REAL, fnumber REAL, focal REAL, iso INTEGER, lat REAL, lon REAL, alt REAL, gps INTEGER DEFAULT 0,"
	"  fav INTEGER NOT NULL DEFAULT 0, import_id INTEGER NOT NULL DEFAULT 0, hash TEXT,"
	"  trash TEXT, deleted INTEGER NOT NULL DEFAULT 0);"
	"CREATE INDEX IF NOT EXISTS photos_size ON photos(size);"
	"CREATE INDEX IF NOT EXISTS photos_taken ON photos(taken);"
	"CREATE TABLE IF NOT EXISTS albums(id INTEGER PRIMARY KEY, name TEXT NOT NULL, created INTEGER);"
	"CREATE TABLE IF NOT EXISTS album_photos(album INTEGER NOT NULL, photo INTEGER NOT NULL, pos INTEGER,"
	"  PRIMARY KEY(album, photo));"
	"CREATE TABLE IF NOT EXISTS imports(id INTEGER PRIMARY KEY, time INTEGER, source TEXT, count INTEGER);";

char *db_path(void)
{
	const char *over = g_getenv("G4_PHOTOS_DB");   /* (the tests') */
	if (over)
		return g_strdup(over);
	return g_build_filename(g_get_user_data_dir(), "g4linux", "photos", "library.db", NULL);
}

static Db *open_one(GError **err)
{
	g_autofree char *p = db_path();
	g_autofree char *dir = g_path_get_dirname(p);
	g_mkdir_with_parents(dir, 0700);
	Db *d = g_new0(Db, 1);
	if (sqlite3_open_v2(p, &d->s, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, NULL) != SQLITE_OK) {
		g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "The library couldn’t be opened: %s", sqlite3_errmsg(d->s));
		sqlite3_close(d->s);
		g_free(d);
		return NULL;
	}
	sqlite3_busy_timeout(d->s, 10000);
	char *msg = NULL;
	if (sqlite3_exec(d->s, SCHEMA, NULL, NULL, &msg) != SQLITE_OK) {
		g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "The library couldn’t be read: %s", msg);
		sqlite3_free(msg);
		sqlite3_close(d->s);
		g_free(d);
		return NULL;
	}
	g_chmod(p, 0600);
	return d;
}

gboolean db_open(GError **err)
{
	main_db = open_one(err);
	return main_db != NULL;
}

void db_close(void)
{
	if (main_db) {
		sqlite3_close(main_db->s);
		g_free(main_db);
		main_db = NULL;
	}
}

Db *db_thread_open(void)
{
	return open_one(NULL);
}

void db_thread_close(Db *d)
{
	if (d) {
		sqlite3_close(d->s);
		g_free(d);
	}
}

Db *db_main(void)
{
	return main_db;
}

static sqlite3_stmt *prep(Db *d, const char *sql)
{
	sqlite3_stmt *st = NULL;
	if (sqlite3_prepare_v2(d->s, sql, -1, &st, NULL) != SQLITE_OK) {
		g_warning("photos: %s: %s", sql, sqlite3_errmsg(d->s));
		return NULL;
	}
	return st;
}

static void run(Db *d, const char *sql, gint64 a, gint64 b, const char *t)
{
	sqlite3_stmt *st = prep(d, sql);
	if (!st)
		return;
	int n = sqlite3_bind_parameter_count(st);
	if (n >= 1)
		sqlite3_bind_int64(st, 1, a);
	if (n >= 2)
		sqlite3_bind_int64(st, 2, b);
	if (n >= 3) {
		if (t)
			sqlite3_bind_text(st, 3, t, -1, SQLITE_TRANSIENT);
		else
			sqlite3_bind_null(st, 3);
	}
	sqlite3_step(st);
	sqlite3_finalize(st);
}

void db_begin(Db *d)
{
	sqlite3_exec(d->s, "BEGIN", NULL, NULL, NULL);
}

void db_commit(Db *d)
{
	sqlite3_exec(d->s, "COMMIT", NULL, NULL, NULL);
}

/* ---- Photos ---- */

Photo *photo_new(void)
{
	Photo *p = g_new0(Photo, 1);
	p->ref = 1;
	return p;
}

Photo *photo_ref(Photo *p)
{
	p->ref++;
	return p;
}

void photo_free(Photo *p)
{
	if (!p || --p->ref > 0)
		return;
	g_free(p->path);
	g_free(p->trash);
	g_free(p);
}

const char *photo_name(const Photo *p)
{
	const char *s = strrchr(p->path, '/');
	return s ? s + 1 : p->path;
}

static Photo *row_photo(sqlite3_stmt *st)
{
	Photo *p = photo_new();
	p->id = sqlite3_column_int64(st, 0);
	p->path = g_strdup((const char *)sqlite3_column_text(st, 1));
	p->mtime = sqlite3_column_int64(st, 2);
	p->size = sqlite3_column_int64(st, 3);
	p->taken = sqlite3_column_int64(st, 4);
	int w = sqlite3_column_int(st, 5), h = sqlite3_column_int(st, 6);
	p->orient = (guint8)sqlite3_column_int(st, 7);
	gboolean turned = p->orient >= 5;
	p->w = turned ? h : w;
	p->h = turned ? w : h;
	p->fav = sqlite3_column_int(st, 8) != 0;
	p->import_id = sqlite3_column_int64(st, 9);
	if (sqlite3_column_type(st, 10) == SQLITE_TEXT)
		p->trash = g_strdup((const char *)sqlite3_column_text(st, 10));
	p->deleted = sqlite3_column_int64(st, 11);
	return p;
}

#define PHOTO_COLS "id, path, mtime, size, taken, width, height, orient, fav, import_id, trash, deleted"

GPtrArray *db_library(void)
{
	GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)photo_free);
	sqlite3_stmt *st = prep(main_db, "SELECT " PHOTO_COLS " FROM photos WHERE deleted = 0 ORDER BY taken, id");
	while (st && sqlite3_step(st) == SQLITE_ROW)
		g_ptr_array_add(a, row_photo(st));
	sqlite3_finalize(st);
	return a;
}

GPtrArray *db_deleted(void)
{
	GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)photo_free);
	sqlite3_stmt *st = prep(main_db, "SELECT " PHOTO_COLS " FROM photos WHERE deleted != 0 ORDER BY deleted DESC, id");
	while (st && sqlite3_step(st) == SQLITE_ROW)
		g_ptr_array_add(a, row_photo(st));
	sqlite3_finalize(st);
	return a;
}

Photo *db_photo(Db *d, gint64 id)
{
	sqlite3_stmt *st = prep(d, "SELECT " PHOTO_COLS " FROM photos WHERE id = ?1");
	Photo *p = NULL;
	if (st) {
		sqlite3_bind_int64(st, 1, id);
		if (sqlite3_step(st) == SQLITE_ROW)
			p = row_photo(st);
		sqlite3_finalize(st);
	}
	return p;
}

/* What Info shows: the camera, lens, exposure and place. */
gboolean db_details(gint64 id, Exif *x)
{
	memset(x, 0, sizeof *x);
	sqlite3_stmt *st = prep(main_db, "SELECT make, model, lens, exposure, fnumber, focal, iso, lat, lon, alt, gps, width, height, orient"
					 " FROM photos WHERE id = ?1");
	gboolean ok = FALSE;
	if (st) {
		sqlite3_bind_int64(st, 1, id);
		if (sqlite3_step(st) == SQLITE_ROW) {
			g_strlcpy(x->make, sqlite3_column_text(st, 0) ? (const char *)sqlite3_column_text(st, 0) : "", sizeof x->make);
			g_strlcpy(x->model, sqlite3_column_text(st, 1) ? (const char *)sqlite3_column_text(st, 1) : "", sizeof x->model);
			g_strlcpy(x->lens, sqlite3_column_text(st, 2) ? (const char *)sqlite3_column_text(st, 2) : "", sizeof x->lens);
			x->exposure = sqlite3_column_double(st, 3);
			x->fnumber = sqlite3_column_double(st, 4);
			x->focal = sqlite3_column_double(st, 5);
			x->iso = sqlite3_column_int(st, 6);
			x->lat = sqlite3_column_double(st, 7);
			x->lon = sqlite3_column_double(st, 8);
			x->alt = sqlite3_column_double(st, 9);
			x->has_gps = sqlite3_column_int(st, 10) != 0;
			x->w = sqlite3_column_int(st, 11);
			x->h = sqlite3_column_int(st, 12);
			x->orient = sqlite3_column_int(st, 13);
			ok = TRUE;
		}
		sqlite3_finalize(st);
	}
	return ok;
}

void db_set_favourite(gint64 id, gboolean on)
{
	run(main_db, "UPDATE photos SET fav = ?2 WHERE id = ?1", id, on, NULL);
}

void db_set_deleted(gint64 id, const char *trash_name, gint64 when)
{
	sqlite3_stmt *st = prep(main_db, "UPDATE photos SET trash = ?2, deleted = ?3 WHERE id = ?1");
	if (!st)
		return;
	sqlite3_bind_int64(st, 1, id);
	if (trash_name)
		sqlite3_bind_text(st, 2, trash_name, -1, SQLITE_TRANSIENT);
	else
		sqlite3_bind_null(st, 2);
	sqlite3_bind_int64(st, 3, trash_name ? when : 0);
	sqlite3_step(st);
	sqlite3_finalize(st);
}

void db_forget(gint64 id)
{
	run(main_db, "DELETE FROM album_photos WHERE photo = ?1", id, 0, NULL);
	run(main_db, "DELETE FROM photos WHERE id = ?1", id, 0, NULL);
}

/* Turned: its new time, size and orientation (the file's head again). */
void db_update_after_turn(Photo *p)
{
	GStatBuf st;
	Exif x;
	if (g_stat(p->path, &st) < 0 || !exif_read(p->path, &x))
		return;
	sqlite3_stmt *s = prep(main_db, "UPDATE photos SET mtime = ?2, size = ?3, width = ?4, height = ?5, orient = ?6, hash = NULL WHERE id = ?1");
	if (!s)
		return;
	sqlite3_bind_int64(s, 1, p->id);
	sqlite3_bind_int64(s, 2, (gint64)st.st_mtime);
	sqlite3_bind_int64(s, 3, (gint64)st.st_size);
	sqlite3_bind_int(s, 4, x.w);
	sqlite3_bind_int(s, 5, x.h);
	sqlite3_bind_int(s, 6, x.orient);
	sqlite3_step(s);
	sqlite3_finalize(s);
	p->mtime = st.st_mtime;
	p->size = st.st_size;
	p->orient = (guint8)x.orient;
	p->w = x.orient >= 5 ? x.h : x.w;
	p->h = x.orient >= 5 ? x.w : x.h;
}

int db_count(void)
{
	sqlite3_stmt *st = prep(main_db, "SELECT COUNT(*) FROM photos WHERE deleted = 0");
	int n = st && sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int(st, 0) : 0;
	sqlite3_finalize(st);
	return n;
}

/* ---- The scanner's ---- */

GHashTable *db_known(Db *d)
{
	GHashTable *h = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	sqlite3_stmt *st = prep(d, "SELECT path, mtime, size FROM photos WHERE deleted = 0");
	while (st && sqlite3_step(st) == SQLITE_ROW) {
		Known *k = g_new0(Known, 1);
		k->mtime = sqlite3_column_int64(st, 1);
		k->size = sqlite3_column_int64(st, 2);
		g_hash_table_insert(h, g_strdup((const char *)sqlite3_column_text(st, 0)), k);
	}
	sqlite3_finalize(st);
	return h;
}

static void bind_text_or_null(sqlite3_stmt *st, int i, const char *s)
{
	if (s && *s)
		sqlite3_bind_text(st, i, s, -1, SQLITE_TRANSIENT);
	else
		sqlite3_bind_null(st, i);
}

/* New or changed: its row (a changed one keeps its favourite and albums; its hash goes). */
gint64 db_put_full(Db *d, const char *path, gint64 mtime, gint64 size, const Exif *x, gint64 import_id, const char *hash)
{
	sqlite3_stmt *st = prep(d,
		"INSERT INTO photos(path, mtime, size, taken, width, height, orient, make, model, lens, exposure, fnumber, focal, iso,"
		"  lat, lon, alt, gps, import_id, hash) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20)"
		" ON CONFLICT(path) DO UPDATE SET mtime=excluded.mtime, size=excluded.size, taken=excluded.taken,"
		"  width=excluded.width, height=excluded.height, orient=excluded.orient, make=excluded.make, model=excluded.model,"
		"  lens=excluded.lens, exposure=excluded.exposure, fnumber=excluded.fnumber, focal=excluded.focal, iso=excluded.iso,"
		"  lat=excluded.lat, lon=excluded.lon, alt=excluded.alt, gps=excluded.gps, hash=excluded.hash,"
		"  import_id=CASE WHEN excluded.import_id != 0 THEN excluded.import_id ELSE import_id END,"
		"  trash=NULL, deleted=0");
	if (!st)
		return 0;
	sqlite3_bind_text(st, 1, path, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(st, 2, mtime);
	sqlite3_bind_int64(st, 3, size);
	sqlite3_bind_int64(st, 4, x->taken ? x->taken : mtime);
	sqlite3_bind_int(st, 5, x->w);
	sqlite3_bind_int(st, 6, x->h);
	sqlite3_bind_int(st, 7, x->orient);
	bind_text_or_null(st, 8, x->make);
	bind_text_or_null(st, 9, x->model);
	bind_text_or_null(st, 10, x->lens);
	sqlite3_bind_double(st, 11, x->exposure);
	sqlite3_bind_double(st, 12, x->fnumber);
	sqlite3_bind_double(st, 13, x->focal);
	sqlite3_bind_int(st, 14, x->iso);
	sqlite3_bind_double(st, 15, x->lat);
	sqlite3_bind_double(st, 16, x->lon);
	sqlite3_bind_double(st, 17, x->alt);
	sqlite3_bind_int(st, 18, x->has_gps);
	sqlite3_bind_int64(st, 19, import_id);
	bind_text_or_null(st, 20, hash);
	sqlite3_step(st);
	sqlite3_finalize(st);
	sqlite3_stmt *q = prep(d, "SELECT id FROM photos WHERE path = ?1");
	gint64 id = 0;
	if (q) {
		sqlite3_bind_text(q, 1, path, -1, SQLITE_TRANSIENT);
		if (sqlite3_step(q) == SQLITE_ROW)
			id = sqlite3_column_int64(q, 0);
		sqlite3_finalize(q);
	}
	return id;
}

void db_put(Db *d, const char *path, gint64 mtime, gint64 size, const Exif *x)
{
	db_put_full(d, path, mtime, size, x, 0, NULL);
}

void db_drop(Db *d, const char *path)
{
	sqlite3_stmt *st = prep(d, "DELETE FROM album_photos WHERE photo IN (SELECT id FROM photos WHERE path = ?1 AND deleted = 0)");
	if (st) {
		sqlite3_bind_text(st, 1, path, -1, SQLITE_TRANSIENT);
		sqlite3_step(st);
		sqlite3_finalize(st);
	}
	st = prep(d, "DELETE FROM photos WHERE path = ?1 AND deleted = 0");
	if (st) {
		sqlite3_bind_text(st, 1, path, -1, SQLITE_TRANSIENT);
		sqlite3_step(st);
		sqlite3_finalize(st);
	}
}

/* ---- Duplicates (Import's thread) ---- */

GArray *db_same_size(Db *d, gint64 size)
{
	GArray *a = g_array_new(FALSE, FALSE, sizeof(gint64));
	sqlite3_stmt *st = prep(d, "SELECT id FROM photos WHERE size = ?1 AND deleted = 0");
	if (st) {
		sqlite3_bind_int64(st, 1, size);
		while (sqlite3_step(st) == SQLITE_ROW) {
			gint64 id = sqlite3_column_int64(st, 0);
			g_array_append_val(a, id);
		}
		sqlite3_finalize(st);
	}
	return a;
}

char *file_md5(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	GChecksum *c = g_checksum_new(G_CHECKSUM_MD5);
	guint8 *buf = g_malloc(256 * 1024);
	size_t n;
	while ((n = fread(buf, 1, 256 * 1024, f)) > 0)
		g_checksum_update(c, buf, (gssize)n);
	gboolean bad = ferror(f);
	fclose(f);
	g_free(buf);
	char *r = bad ? NULL : g_strdup(g_checksum_get_string(c));
	g_checksum_free(c);
	return r;
}

char *db_hash(Db *d, gint64 id)
{
	sqlite3_stmt *st = prep(d, "SELECT hash, path FROM photos WHERE id = ?1");
	if (!st)
		return NULL;
	sqlite3_bind_int64(st, 1, id);
	char *h = NULL, *path = NULL;
	if (sqlite3_step(st) == SQLITE_ROW) {
		if (sqlite3_column_type(st, 0) == SQLITE_TEXT)
			h = g_strdup((const char *)sqlite3_column_text(st, 0));
		path = g_strdup((const char *)sqlite3_column_text(st, 1));
	}
	sqlite3_finalize(st);
	if (!h && path) {
		h = file_md5(path);
		if (h)
			run(d, "UPDATE photos SET hash = ?3 WHERE id = ?1", id, 0, h);
	}
	g_free(path);
	return h;
}

/* ---- Albums ---- */

void album_free(Album *a)
{
	if (a) {
		g_free(a->name);
		g_free(a);
	}
}

GPtrArray *db_albums(void)
{
	GPtrArray *r = g_ptr_array_new_with_free_func((GDestroyNotify)album_free);
	sqlite3_stmt *st = prep(main_db,
		"SELECT a.id, a.name,"
		" (SELECT COUNT(*) FROM album_photos ap JOIN photos p ON p.id = ap.photo WHERE ap.album = a.id AND p.deleted = 0),"
		" (SELECT ap.photo FROM album_photos ap JOIN photos p ON p.id = ap.photo WHERE ap.album = a.id AND p.deleted = 0"
		"   ORDER BY ap.pos LIMIT 1)"
		" FROM albums a ORDER BY a.name COLLATE NOCASE");
	while (st && sqlite3_step(st) == SQLITE_ROW) {
		Album *a = g_new0(Album, 1);
		a->id = sqlite3_column_int64(st, 0);
		a->name = g_strdup((const char *)sqlite3_column_text(st, 1));
		a->count = sqlite3_column_int(st, 2);
		a->key_photo = sqlite3_column_int64(st, 3);
		g_ptr_array_add(r, a);
	}
	sqlite3_finalize(st);
	return r;
}

gint64 db_album_new(const char *name)
{
	sqlite3_stmt *st = prep(main_db, "INSERT INTO albums(name, created) VALUES(?1, ?2)");
	if (!st)
		return 0;
	sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(st, 2, g_get_real_time() / G_USEC_PER_SEC);
	sqlite3_step(st);
	sqlite3_finalize(st);
	return sqlite3_last_insert_rowid(main_db->s);
}

void db_album_rename(gint64 id, const char *name)
{
	run(main_db, "UPDATE albums SET name = ?3 WHERE id = ?1", id, 0, name);
}

void db_album_delete(gint64 id)
{
	run(main_db, "DELETE FROM album_photos WHERE album = ?1", id, 0, NULL);
	run(main_db, "DELETE FROM albums WHERE id = ?1", id, 0, NULL);
}

void db_album_add(gint64 album, gint64 photo)
{
	run(main_db, "INSERT OR IGNORE INTO album_photos(album, photo, pos)"
		     " VALUES(?1, ?2, (SELECT COALESCE(MAX(pos), 0) + 1 FROM album_photos WHERE album = ?1))",
	    album, photo, NULL);
}

void db_album_remove(gint64 album, gint64 photo)
{
	run(main_db, "DELETE FROM album_photos WHERE album = ?1 AND photo = ?2", album, photo, NULL);
}

GArray *db_album_photos(gint64 album)
{
	GArray *a = g_array_new(FALSE, FALSE, sizeof(gint64));
	sqlite3_stmt *st = prep(main_db, "SELECT photo FROM album_photos WHERE album = ?1 ORDER BY pos");
	if (st) {
		sqlite3_bind_int64(st, 1, album);
		while (sqlite3_step(st) == SQLITE_ROW) {
			gint64 id = sqlite3_column_int64(st, 0);
			g_array_append_val(a, id);
		}
		sqlite3_finalize(st);
	}
	return a;
}

/* ---- Imports ---- */

void import_free(Import *i)
{
	if (i) {
		g_free(i->source);
		g_free(i);
	}
}

GPtrArray *db_imports(void)
{
	GPtrArray *r = g_ptr_array_new_with_free_func((GDestroyNotify)import_free);
	sqlite3_stmt *st = prep(main_db, "SELECT id, time, source, count FROM imports ORDER BY time, id");
	while (st && sqlite3_step(st) == SQLITE_ROW) {
		Import *i = g_new0(Import, 1);
		i->id = sqlite3_column_int64(st, 0);
		i->time = sqlite3_column_int64(st, 1);
		i->source = g_strdup(sqlite3_column_text(st, 2) ? (const char *)sqlite3_column_text(st, 2) : "");
		i->count = sqlite3_column_int(st, 3);
		g_ptr_array_add(r, i);
	}
	sqlite3_finalize(st);
	return r;
}

gint64 db_import_begin(Db *d, const char *source)
{
	sqlite3_stmt *st = prep(d, "INSERT INTO imports(time, source, count) VALUES(?1, ?2, 0)");
	if (!st)
		return 0;
	sqlite3_bind_int64(st, 1, g_get_real_time() / G_USEC_PER_SEC);
	sqlite3_bind_text(st, 2, source, -1, SQLITE_TRANSIENT);
	sqlite3_step(st);
	sqlite3_finalize(st);
	return sqlite3_last_insert_rowid(d->s);
}

void db_import_end(Db *d, gint64 id, int count)
{
	if (count)
		run(d, "UPDATE imports SET count = ?2 WHERE id = ?1", id, count, NULL);
	else
		run(d, "DELETE FROM imports WHERE id = ?1", id, 0, NULL);
}
