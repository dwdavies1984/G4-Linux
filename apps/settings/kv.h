/* SPDX-License-Identifier: GPL-2.0-or-later */
/* kv.h: key=value settings files that keep their comments and the lines they don't
 * know, for g4-lock's ~/.config/g4linux/lock and System Settings' own. GLib only. */
#pragma once

#include <glib.h>

typedef struct KvFile KvFile;

/* The file at path; if there's none yet, one that will start with header (a comment). */
KvFile *kv_load(const char *path, const char *header);
gboolean kv_exists(KvFile *kv);                         /* was there a file? */
/* NULL: not set. Kept until that key's value changes, or the file is freed. */
const char *kv_get(KvFile *kv, const char *key);
int kv_get_int(KvFile *kv, const char *key, int fallback);
gboolean kv_get_bool(KvFile *kv, const char *key, gboolean fallback);
void kv_set(KvFile *kv, const char *key, const char *value);
void kv_set_int(KvFile *kv, const char *key, int value);
void kv_set_bool(KvFile *kv, const char *key, gboolean value);
gboolean kv_save(KvFile *kv);                           /* written whole, then renamed into place */
void kv_free(KvFile *kv);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(KvFile, kv_free)

gboolean kv_yes(const char *v);                         /* yes, true, on, 1 */
