/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The index's own functions for the threads that write it (scan.c, import.c): each
 * thread passes its own connection (db_thread_open). */
#ifndef G4_PHOTOS_DB_H
#define G4_PHOTOS_DB_H

#include <sqlite3.h>

typedef struct {
	gint64 mtime, size;
	gboolean seen;
} Known;

Db *db_main(void);
Photo *db_photo(Db *d, gint64 id);
gboolean db_details(gint64 id, Exif *x);
gint64 db_put_full(Db *d, const char *path, gint64 mtime, gint64 size, const Exif *x, gint64 import_id, const char *hash);
GArray *db_same_size(Db *d, gint64 size);
char *db_hash(Db *d, gint64 id);
char *file_md5(const char *path);
gint64 db_import_begin(Db *d, const char *source);
void db_import_end(Db *d, gint64 id, int count);

#endif
