/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Archive Utility's work, each job in a thread of its own.
 *
 * Expanding: libarchive reads most archives (zip, tar and its compressed forms, 7z,
 * cpio, ISO, RAR, cab, LHA, xar), and single compressed files (notes.txt.gz). The
 * classic Mac's archives and disks (StuffIt 1.5 to 5, Compact Pro, BinHex,
 * MacBinary, AppleSingle, HFS disk images) are read here, by macarc.c, keeping each
 * file's resource fork and type and creator in a "._" AppleDouble file beside it;
 * StuffIt X goes to The Unarchiver's unar if it is installed, and modern disk
 * images (.dmg) to 7-Zip. Everything is expanded into a hidden folder beside the
 * archive, which is then moved into place: as the archive's name if it held several
 * things, or as the one thing it held. Nothing is written outside that folder: no
 * absolute paths, no "..", nothing through a link, no device files, no owners or
 * set-user-ID bits. A zip's Mac leftovers (__MACOSX folders and their "._" files)
 * are dropped, and names in the old encodings of DOS and the classic Mac OS are made
 * readable.
 *
 * Compressing: a .zip beside the items, in the zip format everything reads, with
 * names in UTF-8 (and said to be), written under a hidden name and renamed at the end. */
#define _GNU_SOURCE
#include "arc.h"
#include "macarc.h"

#include <archive.h>
#include <archive_entry.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLOCK (64 * 1024)

/* The umask, read once on the main thread (reading it means setting it, which is no
 * thing to do while other threads make files). */
static mode_t the_umask = 022;

/* Tests only: G4_ARCHIVE_TEST_SLOW=N waits N microseconds after each block, so a job
 * lasts long enough to see its progress and stop it. */
static int slow_us = -1;

static void maybe_slow(void)
{
	if (slow_us < 0) {
		const char *s = g_getenv("G4_ARCHIVE_TEST_SLOW");
		slow_us = s ? atoi(s) : 0;
	}
	if (slow_us > 0)
		g_usleep(slow_us);
}

/* ---- Progress ---- */

static void set_progress(Job *j, guint64 done, guint64 total)
{
	g_mutex_lock(&j->lock);
	if (done > j->done)
		j->done = done;
	if (total)
		j->total = total;
	if (j->done > j->total && j->total)
		j->done = j->total;
	g_mutex_unlock(&j->lock);
}

static void set_note(Job *j, const char *note)
{
	g_mutex_lock(&j->lock);
	g_free(j->note);
	j->note = g_strdup(note);
	g_mutex_unlock(&j->lock);
}

static gboolean stopped(Job *j)
{
	return g_cancellable_is_cancelled(j->cancel);
}

/* ---- Files and folders ---- */

static int unlink_one(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
	(void)st; (void)flag; (void)ftw;
	remove(path);
	return 0;
}

static int open_up(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
	(void)ftw;
	if (flag == FTW_D && (st->st_mode & 0700) != 0700)
		chmod(path, (st->st_mode & 07777) | 0700);
	return 0;
}

/* rm -rf, without following links. */
static void remove_tree(const char *path)
{
	if (!path)
		return;
	nftw(path, open_up, 16, FTW_PHYS);              /* folders it couldn't empty otherwise */
	nftw(path, unlink_one, 16, FTW_PHYS | FTW_DEPTH);
}

/* NAME, or "NAME 2", "NAME 3"… ("photo 2.jpg" for a file with an extension). */
static char *numbered(const char *name, int n, gboolean is_dir)
{
	if (n < 2)
		return g_strdup(name);
	const char *dot = is_dir ? NULL : strrchr(name, '.');
	if (dot && dot != name && dot[1] && strlen(dot) <= 8)
		return g_strdup_printf("%.*s %d%s", (int)(dot - name), name, n, dot);
	return g_strdup_printf("%s %d", name, n);
}

/* Move SRC into DIR as NAME, or the first numbered name not taken; without ever
 * replacing anything that is there. The path it ends up at, or NULL (errno set). */
static char *move_into_place(const char *src, const char *dir, const char *name, gboolean is_dir)
{
	for (int n = 1; n < 10000; n++) {
		g_autofree char *nm = numbered(name, n, is_dir);
		char *dst = g_build_filename(dir, nm, NULL);
		if (renameat2(AT_FDCWD, src, AT_FDCWD, dst, RENAME_NOREPLACE) == 0)
			return dst;
		int e = errno;
		if (e == EINVAL || e == ENOSYS || e == ENOTSUP) {
			/* A file system that can't promise not to replace: look first. */
			struct stat st;
			if (lstat(dst, &st) != 0 && rename(src, dst) == 0)
				return dst;
			if (lstat(dst, &st) != 0) {
				g_free(dst);
				return NULL;
			}
			e = EEXIST;
		}
		g_free(dst);
		if (e != EEXIST && e != ENOTEMPTY) {
			errno = e;
			return NULL;
		}
	}
	errno = EEXIST;
	return NULL;
}

/* Where an archive's contents go: beside it, or, if that folder can't be written
 * (a CD, someone else's folder), the Downloads folder. */
static char *where_for(const char *path)
{
	g_autofree char *dir = g_path_get_dirname(path);
	if (access(dir, W_OK | X_OK) == 0)
		return g_steal_pointer(&dir);
	const char *dl = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
	if (dl && access(dl, W_OK | X_OK) == 0)
		return g_strdup(dl);
	char *home_dl = g_build_filename(g_get_home_dir(), "Downloads", NULL);
	if (access(home_dl, W_OK | X_OK) == 0)
		return home_dl;
	g_free(home_dl);
	return g_strdup(g_get_home_dir());
}

/* ---- Names ---- */

/* The endings archives have, longest first within each kind. */
static const char *const EXTS[] = {
	".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lz4", ".tar.lzma", ".tar.lz", ".tar.Z",
	".sit.hqx", ".sea.hqx", ".cpt.hqx", ".sit.bin", ".sea.bin",
	".tgz", ".tbz", ".tbz2", ".txz", ".tzst", ".tlz", ".taz",
	".zip", ".tar", ".gz", ".bz2", ".xz", ".zst", ".lz4", ".lzma", ".lz", ".Z", ".7z", ".rar",
	".cpio", ".iso", ".sitx", ".sit", ".sea", ".hqx", ".bin", ".cpt", ".dmg", ".lha", ".lzh",
	".cab", ".xar", ".pkg", ".ar", ".zipx", ".001", NULL,
};

char *strip_archive_ext(const char *name)
{
	size_t len = strlen(name);
	for (int i = 0; EXTS[i]; i++) {
		size_t k = strlen(EXTS[i]);
		if (len > k && !g_ascii_strcasecmp(name + len - k, EXTS[i]))
			return g_strndup(name, len - k);
	}
	const char *dot = strrchr(name, '.');
	if (dot && dot != name)
		return g_strndup(name, dot - name);
	return g_strdup(name);
}

/* How readable a name looks once converted: letters used in European languages
 * count for it; box-drawing characters, control characters, stray symbols and a
 * capital in the middle of a word count against it. */
static int name_score(const char *s)
{
	static const char COMMON[] = "éèêàáâäöüóòôúùñçíìîïßåøæÉÈÀÁÄÖÜÓÑÇÍÅØÆ";
	int score = 0;
	gunichar prev = 0;
	for (const char *p = s; *p; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char(p);
		if (c >= 0x80) {
			char buf[8] = {0};
			g_unichar_to_utf8(c, buf);
			if (strstr(COMMON, buf))
				score += 3;
			else if (g_unichar_isalpha(c) && ((c >= 0xC0 && c <= 0xFF) || c == 0x152 || c == 0x153))
				score += 1;
			else if (g_unichar_isalpha(c))
				score += 0;
			else if (c >= 0x2500 && c <= 0x25A0)
				score -= 4;
			else if (g_unichar_iscntrl(c))
				score -= 5;
			else if (c == 0x2013 || c == 0x2014 || (c >= 0x2018 && c <= 0x201D) || c == 0x2026 || c == 0x2022)
				score += 1;         /* the Mac's typographic quotes and dashes */
			else
				score -= 1;
			if (g_unichar_isupper(c) && prev && g_unichar_isalpha(prev))
				score -= 3;
		}
		prev = c;
	}
	return score;
}

/* A name (one part of a path) that isn't UTF-8, in DOS's or the classic Mac's
 * encoding, whichever reads better. Each part is decided once per archive, so a
 * folder's name comes out the same for everything in it. */
static char *fix_component(GHashTable *cache, const char *raw)
{
	/* The Mac writes names decomposed (e and a combining accent); Linux expects
	 * them composed, as typed. */
	if (g_utf8_validate(raw, -1, NULL))
		return g_utf8_normalize(raw, -1, G_NORMALIZE_DEFAULT_COMPOSE);
	const char *known = cache ? g_hash_table_lookup(cache, raw) : NULL;
	if (known)
		return g_strdup(known);
	static const char *const ENCODINGS[] = {"CP437", "CP850", "MACINTOSH"};
	char *best = NULL;
	int best_score = G_MININT;
	for (guint i = 0; i < G_N_ELEMENTS(ENCODINGS); i++) {
		char *s = g_convert(raw, -1, "UTF-8", ENCODINGS[i], NULL, NULL, NULL);
		if (!s)
			continue;
		int sc = name_score(s);
		if (sc > best_score) {
			g_free(best);
			best = s;
			best_score = sc;
		} else {
			g_free(s);
		}
	}
	if (!best)
		best = g_utf8_make_valid(raw, -1);
	if (cache)
		g_hash_table_insert(cache, g_strdup(raw), g_strdup(best));
	return best;
}

/* Is this part of the Mac's leftovers: a __MACOSX folder, or a "._" file? */
static gboolean is_junk(char **parts, int n)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(parts[i], "__MACOSX"))
			return TRUE;
	return n > 0 && g_str_has_prefix(parts[n - 1], "._");
}

typedef enum { PATH_OK, PATH_JUNK, PATH_UNSAFE, PATH_EMPTY } PathKind;

/* An archive's path for something, made safe and readable: relative, without "."
 * or "..", each part in UTF-8. *OUT is the path under BASE. */
static PathKind clean_path(GHashTable *cache, const char *base, const char *raw, char **out)
{
	*out = NULL;
	g_auto(GStrv) parts = g_strsplit(raw, "/", -1);
	GPtrArray *keep = g_ptr_array_new_with_free_func(g_free);
	PathKind kind = PATH_OK;
	for (int i = 0; parts[i]; i++) {
		if (!parts[i][0] || !strcmp(parts[i], "."))
			continue;
		if (!strcmp(parts[i], "..")) {
			kind = PATH_UNSAFE;
			break;
		}
		g_ptr_array_add(keep, fix_component(cache, parts[i]));
	}
	if (kind == PATH_OK && !keep->len)
		kind = PATH_EMPTY;
	if (kind == PATH_OK && is_junk((char **)keep->pdata, keep->len))
		kind = PATH_JUNK;
	if (kind == PATH_OK) {
		g_ptr_array_add(keep, NULL);
		g_autofree char *rel = g_strjoinv("/", (char **)keep->pdata);
		*out = g_build_filename(base, rel, NULL);
	}
	g_ptr_array_unref(keep);
	return kind;
}

/* ---- Telling what went wrong, in plain words ---- */

static char *disk_reason(int err, const char *dir_name)
{
	switch (err) {
	case ENOSPC:
	case EDQUOT:
		return g_strdup("There isn't enough space on the disk.");
	case EACCES:
	case EPERM:
		return g_strdup_printf("You don't have permission to write in “%s”.", dir_name);
	case EROFS:
		return g_strdup_printf("“%s” can't be written to: it is on a locked or read-only disk.", dir_name);
	default:
		return g_strdup_printf("It couldn't be written to the disk: %s.", g_strerror(err));
	}
}

static gboolean disk_errno(int err)
{
	return err == ENOSPC || err == EDQUOT || err == EACCES || err == EPERM || err == EROFS || err == EIO;
}

/* What libarchive said, for someone who doesn't know what libarchive is. */
static char *read_reason(struct archive *a, Job *j)
{
	const char *m = archive_error_string(a);
	if (m)
		g_printerr("g4-archive: %s: %s\n", j->name, m);
	if (m && (strstr(m, "assphrase") || strstr(m, "ncrypt") || strstr(m, "assword"))) {
		if (strstr(m, "ncorrect") || strstr(m, "rong"))
			return g_strdup("The password isn't right.");
		if (strstr(m, "not supported") || strstr(m, "unsupported"))
			return g_strdup("It is protected by a password, in a way Archive Utility can't open.");
		return g_strdup("It is protected by a password.");
	}
	if (m && (strstr(m, "Unrecognized archive format") || strstr(m, "unrecognized")))
		return g_strdup("Archive Utility can't read this kind of file.");
	int e = archive_errno(a);
	if (disk_errno(e) && e != EIO)
		return disk_reason(e, j->dir_name);
	return g_strdup("The archive is damaged or incomplete.");
}

/* ---- Expanding with libarchive ---- */

typedef enum { TRY_OK, TRY_STOPPED, TRY_FAILED, TRY_UNREADABLE } TryResult;

static const char *passphrase(struct archive *a, void *data)
{
	(void)a;
	Job *j = data;
	if (stopped(j))
		return NULL;
	set_note(j, "Waiting for the password…");
	char *pw = arc_ask_password(j);
	set_note(j, NULL);
	j->pw_tries++;
	g_free(j->pw);
	j->pw = pw;
	return pw;
}

/* Expand PATH into TMP. *RAW: it was one compressed file (notes.txt.gz), not an
 * archive. *REASON: why it failed. TRY_UNREADABLE: libarchive doesn't know it. */
static TryResult expand_libarchive(Job *j, const char *path, const char *tmp, gboolean *raw, char **reason)
{
	struct archive *a = archive_read_new();
	archive_read_support_filter_all(a);
	/* Every archive format but mtree (a list of files, which any line of text looks
	 * like: a notes.txt.xz would come out as an empty file named after its text). */
	archive_read_support_format_7zip(a);
	archive_read_support_format_ar(a);
	archive_read_support_format_cab(a);
	archive_read_support_format_cpio(a);
	archive_read_support_format_iso9660(a);
	archive_read_support_format_lha(a);
	archive_read_support_format_rar(a);
	archive_read_support_format_rar5(a);
	archive_read_support_format_tar(a);
	archive_read_support_format_xar(a);
	archive_read_support_format_zip(a);
	archive_read_support_format_raw(a);
	archive_read_set_passphrase_callback(a, j, passphrase);
	struct archive *w = archive_write_disk_new();
	archive_write_disk_set_options(w, ARCHIVE_EXTRACT_TIME | ARCHIVE_EXTRACT_SECURE_NODOTDOT |
					  ARCHIVE_EXTRACT_SECURE_SYMLINKS);
	GHashTable *names = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	TryResult res = TRY_OK;
	struct stat ast;
	guint64 total = stat(path, &ast) == 0 ? (guint64)ast.st_size : 0;
	g_autofree char *base = g_path_get_basename(path);
	int entries = 0, skipped = 0;

	*raw = FALSE;
	set_progress(j, 0, total);
	if (archive_read_open_filename(a, path, BLOCK) != ARCHIVE_OK) {
		int e = archive_errno(a);
		if (e == ENOENT || e == EACCES || e == EPERM) {
			*reason = g_strdup(e == ENOENT ? "It can't be found." : "You don't have permission to read it.");
			res = TRY_FAILED;
		} else {
			*reason = read_reason(a, j);
			res = TRY_UNREADABLE;
		}
		goto out;
	}
	for (;;) {
		struct archive_entry *e;
		int r = archive_read_next_header(a, &e);
		if (r == ARCHIVE_EOF)
			break;
		if (r == ARCHIVE_RETRY)
			continue;
		if (stopped(j)) {
			res = TRY_STOPPED;
			break;
		}
		if (r < ARCHIVE_WARN) {
			*reason = read_reason(a, j);
			const char *m = archive_error_string(a);
			res = !entries && m && strstr(m, "nrecognized") ? TRY_UNREADABLE : TRY_FAILED;
			break;
		}
		if (archive_format(a) == ARCHIVE_FORMAT_RAW) {
			/* A file that is only compressed. Without a compression it isn't
			 * anything libarchive knows. */
			if (archive_filter_count(a) <= 1) {
				*reason = g_strdup("Archive Utility can't read this kind of file.");
				res = TRY_UNREADABLE;
				break;
			}
			*raw = TRUE;
			g_autofree char *nm = strip_archive_ext(base);
			archive_entry_set_pathname(e, nm);
			archive_entry_set_filetype(e, AE_IFREG);
			archive_entry_set_perm(e, 0644);
			archive_entry_set_mtime(e, ast.st_mtime, 0);
		}
		entries++;

		/* Where it goes, if anywhere. */
		const char *rawname = archive_entry_pathname(e);
		if (!rawname)
			rawname = archive_entry_pathname_utf8(e);
		mode_t type = archive_entry_filetype(e);
		char *dst = NULL;
		PathKind pk = rawname ? clean_path(names, tmp, rawname, &dst) : PATH_EMPTY;
		if (pk != PATH_OK || (type != AE_IFREG && type != AE_IFDIR && type != AE_IFLNK)) {
			if (pk == PATH_UNSAFE || (pk == PATH_OK && type != AE_IFREG && type != AE_IFDIR && type != AE_IFLNK))
				skipped++;
			g_free(dst);
			archive_read_data_skip(a);
			continue;
		}
		archive_entry_set_pathname(e, dst);
		g_free(dst);
		const char *hl = archive_entry_hardlink(e);
		if (hl) {
			char *to = NULL;
			if (clean_path(names, tmp, hl, &to) != PATH_OK) {
				skipped++;
				archive_read_data_skip(a);
				continue;
			}
			archive_entry_set_hardlink(e, to);
			g_free(to);
		}
		const char *sl = type == AE_IFLNK ? archive_entry_symlink(e) : NULL;
		if (sl && !g_utf8_validate(sl, -1, NULL)) {
			g_auto(GStrv) parts = g_strsplit(sl, "/", -1);
			for (int i = 0; parts[i]; i++) {
				char *f = fix_component(names, parts[i]);
				g_free(parts[i]);
				parts[i] = f;
			}
			g_autofree char *fixed = g_strjoinv("/", parts);
			archive_entry_set_symlink(e, fixed);
		}
		/* Readable and writable by its owner, never set-user-ID or sticky; and with
		 * no permissions at all (archives from DOS), as anything new would be. */
		mode_t perm = archive_entry_perm(e) & 0777;
		if (!perm)
			perm = type == AE_IFDIR ? 0755 : 0644;
		archive_entry_set_perm(e, perm | (type == AE_IFDIR ? 0700 : 0600));
		archive_entry_set_uid(e, getuid());
		archive_entry_set_gid(e, getgid());
		archive_entry_xattr_clear(e);
		archive_entry_acl_clear(e);
		archive_entry_set_fflags(e, 0, 0);

		r = archive_write_header(w, e);
		if (r < ARCHIVE_WARN) {
			int err = archive_errno(w);
			if (disk_errno(err)) {
				*reason = disk_reason(err, j->dir_name);
				res = TRY_FAILED;
				break;
			}
			/* Something it wouldn't write safely (through a link): leave it out. */
			g_printerr("g4-archive: %s: left out %s: %s\n", j->name, archive_entry_pathname(e),
				   archive_error_string(w));
			skipped++;
			archive_read_data_skip(a);
			continue;
		}
		if (type != AE_IFREG) {
			archive_write_finish_entry(w);
			continue;
		}
		for (;;) {
			const void *buf;
			size_t size;
			la_int64_t off;
			r = archive_read_data_block(a, &buf, &size, &off);
			if (r == ARCHIVE_EOF)
				break;
			if (r < ARCHIVE_WARN) {
				*reason = read_reason(a, j);
				res = stopped(j) ? TRY_STOPPED : TRY_FAILED;
				break;
			}
			if (archive_write_data_block(w, buf, size, off) < ARCHIVE_WARN) {
				int err = archive_errno(w);
				*reason = disk_reason(err ? err : EIO, j->dir_name);
				res = TRY_FAILED;
				break;
			}
			set_progress(j, archive_filter_bytes(a, -1), total);
			if (stopped(j)) {
				res = TRY_STOPPED;
				break;
			}
			maybe_slow();
		}
		if (res != TRY_OK)
			break;
		if (archive_write_finish_entry(w) < ARCHIVE_WARN && disk_errno(archive_errno(w))) {
			*reason = disk_reason(archive_errno(w), j->dir_name);
			res = TRY_FAILED;
			break;
		}
		set_progress(j, archive_filter_bytes(a, -1), total);
	}
out:
	if (archive_write_close(w) < ARCHIVE_WARN && res == TRY_OK && disk_errno(archive_errno(w))) {
		*reason = disk_reason(archive_errno(w), j->dir_name);
		res = TRY_FAILED;
	}
	archive_write_free(w);
	archive_read_free(a);
	g_hash_table_unref(names);
	if (stopped(j))
		res = TRY_STOPPED;
	if (res == TRY_OK && skipped)
		g_printerr("g4-archive: %s: %d item(s) left out (unsafe paths or device files)\n", j->name, skipped);
	return res;
}

/* ---- Tidying what other programs expanded ---- */

/* Names an HFS or HFS+ volume keeps for itself, which the Finder never shows. */
static gboolean volume_junk(const char *name)
{
	static const char *const JUNK[] = {
		".HFS+ Private Directory Data\r", "[HFS+ Private Data]", ".journal", ".journal_info_block",
		".fseventsd", ".Trashes", ".Spotlight-V100", ".DocumentRevisions-V100", ".TemporaryItems",
		".DS_Store", ".VolumeIcon.icns", ".HFS+ Private Directory Data", NULL,
	};
	for (int i = 0; JUNK[i]; i++)
		if (!strcmp(name, JUNK[i]))
			return TRUE;
	return g_str_has_prefix(name, ".HFS+ Private") || g_str_has_prefix(name, "\xe2\x90\x80");
}

/* Drop the Mac's leftovers in DIR (and, in a disk image's volume, its private files:
 * VOLUME is how many levels down they may still be), and give every name that isn't
 * UTF-8 a readable one. */
static void tidy_tree(GHashTable *cache, const char *dir, int volume)
{
	GDir *d = g_dir_open(dir, 0, NULL);
	if (!d)
		return;
	GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
	for (const char *n; (n = g_dir_read_name(d));)
		g_ptr_array_add(names, g_strdup(n));
	g_dir_close(d);
	for (guint i = 0; i < names->len; i++) {
		const char *n = names->pdata[i];
		g_autofree char *path = g_build_filename(dir, n, NULL);
		struct stat st;
		if (lstat(path, &st) != 0)
			continue;
		/* A "._" file beside the file it belongs to holds that file's resource fork
		 * and Finder details: kept. Alone, it is a leftover. */
		gboolean companion = FALSE;
		if (g_str_has_prefix(n, "._") && n[2]) {
			g_autofree char *owner = g_build_filename(dir, n + 2, NULL);
			struct stat ost;
			companion = lstat(owner, &ost) == 0;
		}
		if (!strcmp(n, "__MACOSX") || (g_str_has_prefix(n, "._") && !companion) || (volume > 0 && volume_junk(n))) {
			remove_tree(path);
			continue;
		}
		if (S_ISDIR(st.st_mode)) {
			if ((st.st_mode & 0700) != 0700)
				chmod(path, (st.st_mode & 0777) | 0700);
			tidy_tree(cache, path, volume - 1);
		} else if (!S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode)) {
			remove(path);               /* devices and pipes: never */
			continue;
		} else if (S_ISREG(st.st_mode) && (st.st_mode & 07000)) {
			chmod(path, st.st_mode & 0777);
		}
		if (!g_utf8_validate(n, -1, NULL)) {
			g_autofree char *fixed = fix_component(cache, n);
			g_autofree char *dirpath = g_path_get_dirname(path);
			g_autofree char *moved = move_into_place(path, dirpath, fixed, S_ISDIR(st.st_mode));
			(void)moved;
		}
	}
	g_ptr_array_unref(names);
}

/* ---- Running other programs (unar, 7-Zip) ---- */

gboolean have_unar(void)
{
	g_autofree char *p = g_find_program_in_path("unar");
	return p != NULL;
}

static char *seven_zip(void)
{
	static const char *const NAMES[] = {"7zz", "7z", "7za", NULL};
	for (int i = 0; NAMES[i]; i++) {
		char *p = g_find_program_in_path(NAMES[i]);
		if (p)
			return p;
	}
	return NULL;
}

/* Run ARGV, reading what it prints a piece at a time: LINE is called with each
 * piece (lines, or 7-Zip's progress, which it rubs out with backspaces). Stop kills
 * it. Its exit status, or -1 if it couldn't start or was stopped. OUTPUT: the last
 * lines it printed, for its complaint. */
static int run_tool(Job *j, const char *const *argv, void (*line)(Job *j, const char *text, gpointer data),
		    gpointer data, char **output)
{
	GError *err = NULL;
	GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, &err);
	if (!p) {
		g_printerr("g4-archive: %s: %s\n", argv[0], err->message);
		g_error_free(err);
		return -1;
	}
	GInputStream *in = g_subprocess_get_stdout_pipe(p);
	GString *acc = g_string_new(NULL), *tail = g_string_new(NULL);
	char buf[4096];
	gssize n;
	while ((n = g_input_stream_read(in, buf, sizeof buf, j->cancel, NULL)) > 0) {
		for (gssize i = 0; i < n; i++) {
			char c = buf[i];
			if (c == '\n' || c == '\r' || c == '\b') {
				if (acc->len) {
					line(j, acc->str, data);
					if (c == '\n') {
						g_string_append_printf(tail, "%s\n", acc->str);
						if (tail->len > 2000)
							g_string_erase(tail, 0, tail->len - 1000);
					}
				}
				g_string_truncate(acc, 0);
			} else {
				g_string_append_c(acc, c);
			}
		}
	}
	if (acc->len) {
		line(j, acc->str, data);
		g_string_append(tail, acc->str);
	}
	int status = -1;
	if (stopped(j)) {
		g_subprocess_force_exit(p);
		g_subprocess_wait(p, NULL, NULL);
	} else if (g_subprocess_wait(p, NULL, NULL)) {
		status = g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : -1;
	}
	g_object_unref(p);
	g_string_free(acc, TRUE);
	if (output)
		*output = g_string_free(tail, FALSE);
	else
		g_string_free(tail, TRUE);
	return status;
}

typedef struct {
	int ok;                     /* things it expanded */
	GPtrArray *failed;          /* char *: the names of those it couldn't */
} UnarCount;

/* unar prints "  name  (123 B)... OK." for each thing: show the name, and count. A
 * resource fork ("(332 B, rsrc)") is dropped anyway, so its failing doesn't count. */
static void unar_line(Job *j, const char *text, gpointer data)
{
	UnarCount *uc = data;
	if (strncmp(text, "  ", 2))
		return;
	const char *s = text + 2;
	const char *end = strstr(s, "  (");
	if (!end)
		end = strstr(s, "... ");
	g_autofree char *name = end ? g_strndup(s, end - s) : g_strdup(s);
	g_autofree char *base = g_path_get_basename(name);
	g_autofree char *shown = g_utf8_make_valid(base, -1);
	set_note(j, shown);
	if (strstr(text, "... OK."))
		uc->ok++;
	else if (strstr(text, "... Failed") && !strstr(text, " rsrc)"))
		g_ptr_array_add(uc->failed, g_strdup(shown));
}

static TryResult expand_unar(Job *j, const char *path, const char *tmp, char **reason)
{
	g_autofree char *unar = g_find_program_in_path("unar");
	if (!unar)
		return TRY_UNREADABLE;
	set_note(j, NULL);
	g_mutex_lock(&j->lock);
	j->total = 0;               /* unar doesn't say how far it has got: the bar pulses */
	g_mutex_unlock(&j->lock);
	/* -D: no folder of its own (this one is). Resource forks come out as "._" files,
	 * as macarc.c writes them. A .sitx.hqx comes out in one go: unar opens what it
	 * finds inside a BinHex or MacBinary file. */
	const char *argv[] = {unar, "-o", tmp, "-D", "-f", "-k", "hidden", "--", path, NULL};
	g_autofree char *out = NULL;
	UnarCount uc = {0, g_ptr_array_new_with_free_func(g_free)};
	int st = run_tool(j, argv, unar_line, &uc, &out);
	if (stopped(j)) {
		g_ptr_array_unref(uc.failed);
		return TRY_STOPPED;
	}
	if (st != 0 || uc.failed->len)
		g_printerr("g4-archive: unar on %s said:\n%s\n", j->name, out ? out : "");
	if (uc.ok && (st == 0 || uc.failed->len)) {
		/* Some (or all) of it: keep what there is, and say what is missing. */
		if (uc.failed->len) {
			g_ptr_array_add(uc.failed, NULL);
			g_autofree char *list = g_strjoinv(", ", (char **)uc.failed->pdata);
			j->warning = g_strdup_printf("%u of the items in it couldn't be expanded: %s.", uc.failed->len - 1, list);
		}
		g_ptr_array_unref(uc.failed);
		return TRY_OK;
	}
	g_ptr_array_unref(uc.failed);
	if (st == 0)
		return TRY_OK;
	if (out && (strstr(out, "ouldn't recognize") || strstr(out, "not recognized")))
		return TRY_UNREADABLE;
	if (out && strstr(out, "assword"))
		*reason = g_strdup("It is protected by a password.");
	else
		*reason = g_strdup("The archive is damaged or incomplete.");
	return TRY_FAILED;
}

typedef struct {
	guint64 size;
} SevenProgress;

/* 7-Zip's progress: " 42% 3 - name". */
static void seven_line(Job *j, const char *text, gpointer data)
{
	SevenProgress *sp = data;
	const char *pc = strchr(text, '%');
	if (!pc || pc == text)
		return;
	const char *s = pc;
	while (s > text && g_ascii_isdigit(s[-1]))
		s--;
	if (s == pc)
		return;
	int v = atoi(s);
	if (v >= 0 && v <= 100 && sp->size)
		set_progress(j, sp->size * (guint64)v / 100, sp->size);
	const char *dash = strstr(pc, " - ");
	if (dash && dash[3]) {
		g_autofree char *base = g_path_get_basename(dash + 3);
		g_autofree char *shown = g_utf8_make_valid(base, -1);
		set_note(j, shown);
	}
}

static TryResult expand_7zip(Job *j, const char *path, const char *tmp, char **reason)
{
	g_autofree char *sz = seven_zip();
	if (!sz)
		return TRY_UNREADABLE;
	struct stat st;
	SevenProgress sp = {stat(path, &st) == 0 ? (guint64)st.st_size : 0};
	set_progress(j, 0, sp.size);
	g_autofree char *o = g_strconcat("-o", tmp, NULL);
	/* -snl: links as links; -p-: never ask for a password (none was given). */
	const char *argv[] = {sz, "x", "-y", "-bso0", "-bse1", "-bsp1", "-snl", "-p-", o, "--", path, NULL};
	g_autofree char *out = NULL;
	int r = run_tool(j, argv, seven_line, &sp, &out);
	if (stopped(j))
		return TRY_STOPPED;
	if (r == 0)
		return TRY_OK;
	g_printerr("g4-archive: 7-Zip on %s said:\n%s\n", j->name, out ? out : "");
	if (out && (strstr(out, "Wrong password") || strstr(out, "ncrypted") || strstr(out, "assword")))
		*reason = g_strdup("It is protected by a password, which Archive Utility can't open yet.");
	else if (out && (strstr(out, "an not open the file as") || strstr(out, "annot open the file as") ||
			 strstr(out, "Is not archive")))
		return TRY_UNREADABLE;
	else if (out && (strstr(out, "No space left") || strstr(out, "Disk full")))
		*reason = disk_reason(ENOSPC, j->dir_name);
	else
		*reason = g_strdup("The archive is damaged or incomplete.");
	return TRY_FAILED;
}

/* What 7-Zip makes of a disk image may be the image's partitions (or one volume, as
 * a file) rather than its files: if so, the biggest is the volume. Expand that too. */
static char *volume_file(const char *dir)
{
	GDir *d = g_dir_open(dir, 0, NULL);
	if (!d)
		return NULL;
	char *best = NULL;
	off_t best_size = -1;
	int files = 0, partition_like = 0, others = 0;
	for (const char *n; (n = g_dir_read_name(d));) {
		g_autofree char *p = g_build_filename(dir, n, NULL);
		struct stat st;
		if (lstat(p, &st) != 0)
			continue;
		if (!S_ISREG(st.st_mode)) {
			others++;
			continue;
		}
		files++;
		g_autofree char *low = g_ascii_strdown(n, -1);
		if (g_str_has_suffix(low, ".hfs") || g_str_has_suffix(low, ".hfsx") || g_str_has_suffix(low, ".apfs") ||
		    g_str_has_suffix(low, ".img") || strstr(low, "apple_") || g_str_has_suffix(low, ".ddm") ||
		    strstr(low, "partition") || strstr(low, "driver") || strstr(low, "patches") || strstr(low, "free"))
			partition_like++;
		if (st.st_size > best_size) {
			g_free(best);
			best = g_strdup(p);
			best_size = st.st_size;
		}
	}
	g_dir_close(d);
	if (others || !files || partition_like < (files + 1) / 2) {
		g_free(best);
		return NULL;
	}
	return best;
}

static TryResult expand_dmg(Job *j, const char *path, const char *tmp, char **reason)
{
	TryResult r = expand_7zip(j, path, tmp, reason);
	if (r != TRY_OK)
		return r;
	g_autofree char *vol = volume_file(tmp);
	if (!vol)
		return TRY_OK;
	g_autofree char *inner = g_strconcat(tmp, "/.volume", NULL);
	if (mkdir(inner, 0700) != 0)
		return TRY_OK;
	char *why = NULL;
	r = expand_7zip(j, vol, inner, &why);
	if (r == TRY_STOPPED) {
		g_free(why);
		return r;
	}
	if (r != TRY_OK) {
		/* Not a volume 7-Zip can open: keep what the first pass made. */
		g_free(why);
		remove_tree(inner);
		return TRY_OK;
	}
	/* The volume's files take the place of the partitions. */
	GDir *d = g_dir_open(tmp, 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));)
		if (strcmp(n, ".volume")) {
			g_autofree char *p = g_build_filename(tmp, n, NULL);
			remove_tree(p);
		}
	if (d)
		g_dir_close(d);
	d = g_dir_open(inner, 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));) {
		g_autofree char *from = g_build_filename(inner, n, NULL), *to = g_build_filename(tmp, n, NULL);
		rename(from, to);
	}
	if (d)
		g_dir_close(d);
	remove_tree(inner);
	return TRY_OK;
}

/* ---- The classic Mac's archives and disks (macarc.c) ---- */

static gboolean mac_stopped(gpointer data)
{
	return stopped(data);
}

static void mac_note(gpointer data, const char *name)
{
	set_note(data, name);
}

static void mac_progress(gpointer data, guint64 done, guint64 total)
{
	set_progress(data, done, total);
	maybe_slow();   /* (the tests' pause, G4_ARCHIVE_TEST_SLOW, for old Mac archives too) */
}

static TryResult expand_mac(Job *j, const char *path, const char *tmp, char **reason)
{
	MacArcHooks hooks = {mac_stopped, mac_note, mac_progress, j};
	char *warning = NULL;
	MacArcResult r = macarc_expand(path, tmp, &hooks, reason, &warning);
	set_note(j, NULL);
	switch (r) {
	case MACARC_OK:
		j->warning = warning;
		return TRY_OK;
	case MACARC_STOPPED:
		return TRY_STOPPED;
	case MACARC_FAILED:
		return TRY_FAILED;
	case MACARC_NOT_MINE:
		break;
	}
	return TRY_UNREADABLE;
}

/* ---- What kind of file is it? ---- */

typedef enum { KIND_OTHER, KIND_MAC, KIND_MAC_OLD, KIND_DMG, KIND_DMG_LOCKED } Kind;

static Kind sniff(const char *path)
{
	unsigned char head[128] = {0}, tail[512] = {0};
	struct stat st;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || fstat(fd, &st) != 0) {
		if (fd >= 0)
			close(fd);
		return KIND_OTHER;
	}
	ssize_t n = read(fd, head, sizeof head);
	gboolean koly = FALSE;
	if (st.st_size >= 512 && pread(fd, tail, 512, st.st_size - 512) == 512)
		koly = !memcmp(tail, "koly", 4);
	close(fd);
	g_autofree char *low = g_ascii_strdown(path, -1);
	/* An encrypted disk image: "encrcdsa" at the start (or "cdsaencr" at the end). */
	if ((n >= 8 && !memcmp(head, "encrcdsa", 8)) || (st.st_size >= 512 && !memcmp(tail + 512 - 8, "cdsaencr", 8)))
		return KIND_DMG_LOCKED;
	if (koly)
		return KIND_DMG;
	/* The classic Mac's: read here (macarc.c), by what the file holds. */
	if (macarc_recognise(path))
		return KIND_MAC;
	if (g_str_has_suffix(low, ".dmg") || g_str_has_suffix(low, ".smi"))
		return KIND_DMG;
	/* What macarc.c doesn't read, or not yet: StuffIt X ("StuffIt!"), anything else
	 * with an old Mac archive's name. unar gets those, if it is installed. */
	if (n >= 8 && (!memcmp(head, "StuffIt!", 8) || !memcmp(head, "StuffIt?", 8)))
		return KIND_MAC_OLD;
	static const char *const OLD[] = {".sit", ".sitx", ".sea", ".hqx", ".cpt", ".pit", ".dd", ".sit.hqx", NULL};
	for (int i = 0; OLD[i]; i++)
		if (g_str_has_suffix(low, OLD[i]))
			return KIND_MAC_OLD;
	return KIND_OTHER;
}

/* ---- Putting the result in place ---- */

static char *place(Job *j, const char *tmp, const char *archive_name, char **reason)
{
	GDir *d = g_dir_open(tmp, 0, NULL);
	char *only = NULL;
	int count = 0;
	/* A "._" file beside its file is part of it, not a thing of its own. */
	for (const char *n; d && (n = g_dir_read_name(d));) {
		if (g_str_has_prefix(n, "._") && n[2]) {
			g_autofree char *owner = g_build_filename(tmp, n + 2, NULL);
			if (g_file_test(owner, G_FILE_TEST_EXISTS))
				continue;
		}
		count++;
		if (count == 1)
			only = g_strdup(n);
	}
	if (d)
		g_dir_close(d);
	char *made = NULL;
	if (count == 1) {
		/* One thing: that thing, under its own name (and its "._" file with it). */
		g_autofree char *from = g_build_filename(tmp, only, NULL);
		struct stat st;
		gboolean is_dir = lstat(from, &st) == 0 && S_ISDIR(st.st_mode);
		made = move_into_place(from, j->dir, only, is_dir);
		if (made) {
			g_autofree char *ad_name = g_strconcat("._", only, NULL);
			g_autofree char *ad = g_build_filename(tmp, ad_name, NULL);
			if (g_file_test(ad, G_FILE_TEST_EXISTS)) {
				g_autofree char *base = g_path_get_basename(made);
				g_autofree char *to_name = g_strconcat("._", base, NULL);
				g_autofree char *to = g_build_filename(j->dir, to_name, NULL);
				if (renameat2(AT_FDCWD, ad, AT_FDCWD, to, RENAME_NOREPLACE) != 0)
					unlink(ad);     /* a stray "._" of the same name there: keep that */
			}
			remove_tree(tmp);           /* empty now */
		}
	} else {
		/* Several (or none): the folder they're in, named after the archive. */
		g_autofree char *name = strip_archive_ext(archive_name);
		chmod(tmp, 0777 & ~the_umask);
		made = move_into_place(tmp, j->dir, name[0] ? name : "Archive", TRUE);
	}
	g_free(only);
	if (!made)
		*reason = disk_reason(errno, j->dir_name);
	return made;
}

static void expand(Job *j)
{
	const char *path = j->paths[0];
	g_autofree char *tmp = g_build_filename(j->dir, ".Archive Utility XXXXXX", NULL);
	if (!g_mkdtemp_full(tmp, 0700)) {
		j->error = disk_reason(errno, j->dir_name);
		return;
	}
	/* The real path: anything through a link from here on is the archive's doing. */
	char *real = realpath(tmp, NULL);
	g_autofree char *work = real ? g_strdup(real) : g_strdup(tmp);
	free(real);

	char *reason = NULL;
	gboolean raw = FALSE, from_libarchive = FALSE, tidy = TRUE;
	TryResult r;
	Kind kind = sniff(path);
	if (kind == KIND_DMG_LOCKED) {
		reason = g_strdup("It is protected by a password, which Archive Utility can't open.");
		r = TRY_FAILED;
	} else if (kind == KIND_DMG) {
		r = expand_dmg(j, path, work, &reason);
		if (r == TRY_UNREADABLE) {
			g_clear_pointer(&reason, g_free);
			r = expand_libarchive(j, path, work, &raw, &reason);
			from_libarchive = TRUE;
		}
		if (r == TRY_UNREADABLE) {
			g_clear_pointer(&reason, g_free);
			g_autofree char *sz = seven_zip();
			reason = sz ? g_strdup("It may be protected by a password, or be a kind of disk image 7-Zip can't read.")
				    : g_strdup("Disk images need 7-Zip, which isn't installed.");
			r = TRY_FAILED;
		}
	} else if (kind == KIND_MAC && (r = expand_mac(j, path, work, &reason)) != TRY_UNREADABLE) {
		tidy = FALSE;                   /* its names are clean, and its "._" files are kept */
	} else if (kind == KIND_MAC_OLD && have_unar()) {
		r = expand_unar(j, path, work, &reason);
	} else {
		r = expand_libarchive(j, path, work, &raw, &reason);
		from_libarchive = TRUE;
		if (r == TRY_UNREADABLE && have_unar()) {
			/* unar knows many old formats libarchive doesn't. */
			remove_tree(work);
			mkdir(work, 0700);
			g_clear_pointer(&reason, g_free);
			r = expand_unar(j, path, work, &reason);
			from_libarchive = FALSE;
		}
		if (r == TRY_UNREADABLE && kind == KIND_MAC_OLD) {
			g_clear_pointer(&reason, g_free);
			reason = g_strdup(macarc_is_stuffit_x(path)
					  ? "StuffIt X archives (.sitx) need The Unarchiver's unar, which isn't installed."
					  : "This old Mac archive isn't one Archive Utility reads. The Unarchiver's unar "
					    "may, but it isn't installed.");
			r = TRY_FAILED;
		}
		if (r == TRY_UNREADABLE) {
			g_autofree char *sz = seven_zip();
			if (sz) {
				remove_tree(work);
				mkdir(work, 0700);
				g_clear_pointer(&reason, g_free);
				r = expand_7zip(j, path, work, &reason);
			}
		}
		if (r == TRY_UNREADABLE) {
			g_clear_pointer(&reason, g_free);
			reason = g_strdup("Archive Utility can't read this kind of file.");
			r = TRY_FAILED;
		}
	}
	if (r == TRY_OK && !stopped(j)) {
		if (!from_libarchive && tidy) {
			GHashTable *cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
			/* A disk image's volume is its top, or one folder down (named after it). */
			tidy_tree(cache, work, kind == KIND_DMG ? 2 : 0);
			g_hash_table_unref(cache);
		}
		g_autofree char *base = g_path_get_basename(path);
		j->result = place(j, work, base, &reason);
		if (j->result)
			return;
	}
	remove_tree(work);
	if (stopped(j)) {
		j->stopped = TRUE;
		g_free(reason);
		return;
	}
	j->error = reason ? reason : g_strdup("The archive is damaged or incomplete.");
}

/* ---- Compressing ---- */

typedef struct {
	char *path;                 /* on disk */
	char *name;                 /* in the zip */
	struct stat st;
} Item;

static void item_free(gpointer p)
{
	Item *it = p;
	g_free(it->path);
	g_free(it->name);
	g_free(it);
}

static int by_name(gconstpointer a, gconstpointer b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static gboolean gather(Job *j, GPtrArray *items, const char *path, const char *name, guint64 *total, char **reason)
{
	if (stopped(j))
		return FALSE;
	Item *it = g_new0(Item, 1);
	if (lstat(path, &it->st) != 0) {
		g_autofree char *shown = g_filename_display_basename(path);
		*reason = g_strdup_printf("“%s” couldn't be read: %s.", shown, g_strerror(errno));
		g_free(it);
		return FALSE;
	}
	it->path = g_strdup(path);
	it->name = g_utf8_make_valid(name, -1);
	g_ptr_array_add(items, it);
	if (S_ISREG(it->st.st_mode))
		*total += it->st.st_size;
	if (!S_ISDIR(it->st.st_mode))
		return TRUE;
	GDir *d = g_dir_open(path, 0, NULL);
	if (!d) {
		g_autofree char *shown = g_filename_display_basename(path);
		*reason = g_strdup_printf("You don't have permission to read “%s”.", shown);
		return FALSE;
	}
	GPtrArray *kids = g_ptr_array_new_with_free_func(g_free);
	for (const char *n; (n = g_dir_read_name(d));)
		g_ptr_array_add(kids, g_strdup(n));
	g_dir_close(d);
	g_ptr_array_sort(kids, by_name);
	gboolean ok = TRUE;
	for (guint i = 0; ok && i < kids->len; i++) {
		g_autofree char *p = g_build_filename(path, kids->pdata[i], NULL);
		g_autofree char *nm = g_strconcat(name, "/", kids->pdata[i], NULL);
		ok = gather(j, items, p, nm, total, reason);
	}
	g_ptr_array_unref(kids);
	return ok;
}

char *compress_name_for(char **paths)
{
	if (!paths[0])
		return g_strdup("Archive.zip");
	if (paths[1])
		return g_strdup("Archive.zip");
	g_autofree char *base = g_path_get_basename(paths[0]);
	if (!strcmp(base, "/") || !strcmp(base, "."))
		return g_strdup("Archive.zip");
	return g_strconcat(base, ".zip", NULL);
}

static void compress(Job *j)
{
	GPtrArray *items = g_ptr_array_new_with_free_func(item_free);
	guint64 total = 0;
	char *reason = NULL;
	set_note(j, "Preparing…");
	for (int i = 0; j->paths[i]; i++) {
		g_autofree char *base = g_path_get_basename(j->paths[i]);
		if (!gather(j, items, j->paths[i], base, &total, &reason))
			break;
	}
	set_note(j, NULL);
	set_progress(j, 0, total ? total : 1);
	g_autofree char *tmp = g_build_filename(j->dir, ".Archive Utility XXXXXX.zip", NULL);
	int fd = -1;
	if (!reason && !stopped(j)) {
		fd = g_mkstemp_full(tmp, O_RDWR | O_CLOEXEC, 0600);
		if (fd < 0)
			reason = disk_reason(errno, j->dir_name);
	}
	struct archive *a = NULL;
	if (fd >= 0) {
		a = archive_write_new();
		archive_write_set_format_zip(a);
		archive_write_set_options(a, "zip:hdrcharset=UTF-8");
		if (archive_write_open_fd(a, fd) != ARCHIVE_OK)
			reason = disk_reason(archive_errno(a) ? archive_errno(a) : EIO, j->dir_name);
	}
	guint64 done = 0;
	char *buf = g_malloc(BLOCK);
	for (guint i = 0; a && !reason && !stopped(j) && i < items->len; i++) {
		Item *it = items->pdata[i];
		struct archive_entry *e = archive_entry_new();
		archive_entry_copy_stat(e, &it->st);
		archive_entry_set_pathname_utf8(e, it->name);
		archive_entry_set_uid(e, 0);
		archive_entry_set_gid(e, 0);
		archive_entry_set_perm(e, it->st.st_mode & 0777);
		if (S_ISDIR(it->st.st_mode))
			archive_entry_set_size(e, 0);
		int fdin = -1;
		if (S_ISLNK(it->st.st_mode)) {
			g_autofree char *target = g_file_read_link(it->path, NULL);
			archive_entry_set_symlink(e, target ? target : "");
			archive_entry_set_size(e, 0);
		} else if (S_ISREG(it->st.st_mode)) {
			fdin = open(it->path, O_RDONLY | O_CLOEXEC);
			if (fdin < 0) {
				g_autofree char *shown = g_filename_display_basename(it->path);
				reason = g_strdup_printf("You don't have permission to read “%s”.", shown);
				archive_entry_free(e);
				break;
			}
		} else if (!S_ISDIR(it->st.st_mode)) {
			archive_entry_free(e);      /* devices and pipes: not in a zip */
			continue;
		}
		if (archive_write_header(a, e) < ARCHIVE_WARN)
			reason = disk_reason(archive_errno(a) ? archive_errno(a) : EIO, j->dir_name);
		archive_entry_free(e);
		while (fdin >= 0 && !reason) {
			ssize_t n = read(fdin, buf, BLOCK);
			if (n < 0) {
				g_autofree char *shown = g_filename_display_basename(it->path);
				reason = g_strdup_printf("“%s” couldn't be read: %s.", shown, g_strerror(errno));
				break;
			}
			if (n == 0)
				break;
			if (archive_write_data(a, buf, n) < 0) {
				reason = disk_reason(archive_errno(a) ? archive_errno(a) : EIO, j->dir_name);
				break;
			}
			done += n;
			set_progress(j, done, total);
			if (stopped(j))
				break;
			maybe_slow();
		}
		if (fdin >= 0)
			close(fdin);
	}
	g_free(buf);
	if (a) {
		if (archive_write_close(a) != ARCHIVE_OK && !reason && !stopped(j))
			reason = disk_reason(archive_errno(a) ? archive_errno(a) : EIO, j->dir_name);
		archive_write_free(a);
	}
	if (fd >= 0) {
		if (!reason && !stopped(j) && fsync(fd) != 0)
			reason = disk_reason(errno, j->dir_name);
		close(fd);
	}
	g_ptr_array_unref(items);
	if (!reason && !stopped(j)) {
		chmod(tmp, 0666 & ~the_umask);
		g_autofree char *name = compress_name_for(j->paths);
		j->result = move_into_place(tmp, j->dir, name, FALSE);
		if (j->result)
			return;
		reason = disk_reason(errno, j->dir_name);
	}
	if (fd >= 0)
		unlink(tmp);
	if (stopped(j)) {
		j->stopped = TRUE;
		g_free(reason);
		return;
	}
	j->error = reason;
}

/* ---- Jobs ---- */

Job *job_new(JobKind kind, char **paths)
{
	static gsize once;
	if (g_once_init_enter(&once)) {
		the_umask = umask(022);
		umask(the_umask);
		g_once_init_leave(&once, 1);
	}
	Job *j = g_new0(Job, 1);
	j->kind = kind;
	j->paths = g_strdupv(paths);
	j->cancel = g_cancellable_new();
	g_mutex_init(&j->lock);
	g_cond_init(&j->pw_cond);
	if (kind == JOB_EXPAND) {
		j->dir = where_for(paths[0]);
		j->name = g_filename_display_basename(paths[0]);
		g_autofree char *ctype = g_content_type_guess(paths[0], NULL, 0, NULL);
		j->icon = g_content_type_get_icon(ctype);
	} else {
		j->dir = g_path_get_dirname(paths[0]);
		if (paths[1]) {
			j->name = g_strdup_printf("%u items", g_strv_length(paths));
			j->icon = g_content_type_get_icon("application/zip");
		} else {
			j->name = g_filename_display_basename(paths[0]);
			g_autoptr(GFile) f = g_file_new_for_path(paths[0]);
			g_autoptr(GFileInfo) fi = g_file_query_info(f, G_FILE_ATTRIBUTE_STANDARD_ICON, 0, NULL, NULL);
			j->icon = fi && g_file_info_get_icon(fi) ? g_object_ref(g_file_info_get_icon(fi)) : g_content_type_get_icon("application/zip");
		}
	}
	j->dir_name = g_filename_display_basename(j->dir);
	return j;
}

void job_free(Job *j)
{
	g_strfreev(j->paths);
	g_free(j->dir);
	g_free(j->name);
	g_free(j->dir_name);
	g_clear_object(&j->icon);
	g_clear_object(&j->cancel);
	g_free(j->note);
	g_free(j->result);
	g_free(j->error);
	g_free(j->warning);
	g_free(j->pw);
	g_mutex_clear(&j->lock);
	g_cond_clear(&j->pw_cond);
	g_free(j);
}

static void job_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
	(void)src; (void)c;
	Job *j = data;
	if (j->kind == JOB_EXPAND)
		expand(j);
	else
		compress(j);
	g_task_return_boolean(task, TRUE);
}

void job_run(Job *j, GAsyncReadyCallback done, gpointer data)
{
	j->started = g_get_monotonic_time();
	GTask *t = g_task_new(NULL, NULL, done, data);
	g_task_set_task_data(t, j, NULL);
	g_task_run_in_thread(t, job_thread);
	g_object_unref(t);
}
