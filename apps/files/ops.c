/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Operations: everything that changes files, and only through GIO.
 *
 * Rules, because these are people's files:
 *  - Copy, move, rename, new folder, trash, put back and empty trash are GIO calls
 *    (g_file_copy, g_file_move, g_file_set_display_name, g_file_make_directory,
 *    g_file_trash, g_file_delete); a folder is copied by making its folders and
 *    copying its files one by one with them. No bytes are copied here.
 *  - Nothing is ever overwritten without asking: copies and moves are made without
 *    G_FILE_COPY_OVERWRITE, and when a name is taken the person chooses Replace, Keep
 *    Both or Stop. Replace moves the old item to the Trash first; only where a disk
 *    has no Trash, and only for a file replacing a file, is it overwritten.
 *  - Nothing is ever deleted except by Empty Trash, after the person confirms, and
 *    then only the items in trash:///. Items that can't go to the Trash stay put.
 *  - A move that can't be a simple rename (another disk) copies and leaves the
 *    original, and says so.
 *  - Put Back, and dragging out of the Trash, move the item's file out of the Trash
 *    folder on the disk and remove its .trashinfo here, as gvfs would, rather than
 *    through trash:///. gvfs (1.60.3, trash_item_restore) drops an item it moves out
 *    from its list of items but not from its list of names, so while nothing watches
 *    trash:/// an item trashed again under that name is never listed or emptied.
 *  - A file's AppleDouble companion, "._NAME" beside it (the classic Mac's resource
 *    fork and Finder details, as macOS and Archive Utility write them), goes where
 *    the file goes: moved, copied, duplicated, renamed, sent to the Trash and put
 *    back with it, as the Finder does. A stray one where the file is going belongs
 *    to nothing (or to what was replaced), so it goes to the Trash first.
 * Long operations run in a thread with a progress window and a Stop button.
 *
 * Two more that change files, at the person's asking:
 *  - Tags are the user.xdg.tags extended attribute, set through GIO's xattr::
 *    namespace (and taken away with removexattr when none are left).
 *  - Rotate Left turns a picture a quarter turn. A JPEG is turned by jpegtran, which
 *    moves the compressed blocks without decoding them, so nothing is lost (its EXIF
 *    orientation is taken into account and then set upright). One whose size isn't a
 *    whole number of blocks has only its EXIF orientation changed, if it has one;
 *    otherwise the part blocks at its edges go (jpegtran -trim). A PNG of 8 bits a
 *    channel is turned by gdk-pixbuf, which keeps every pixel. Either is written beside
 *    the original and moved over it only once it is complete.
 */
#include "files.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdarg.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

const GtkTargetEntry uri_targets[] = {{"text/uri-list", 0, 0}};
const int n_uri_targets = 1;
GList *dnd_own;

typedef enum { ASK_NONE, ASK_REPLACE, ASK_KEEP, ASK_STOP } Answer;

typedef struct Job {
	OpKind kind;
	GList *sources;
	GFile *dest;
	GCancellable *cancel;
	GtkWindow *parent;
	GMutex lock;
	GCond cond;
	char *what;
	guint64 done_bytes, total_bytes, file_base;
	int done_items, total_items;
	gboolean finished, counting;
	Answer answer, all;
	gboolean waiting;
	GFile *ask_src, *ask_dst;
	GString *errors, *notes;
	GList *created;
	GtkWidget *row, *label, *sub, *bar;
	gint64 started;
	GThread *thread;
} Job;

static GList *jobs;
static GtkWidget *progress_win, *progress_box;
static guint progress_timer;

/* ---- Names ---- */

static char *item_name(GFile *f)
{
	if (g_file_is_native(f)) {
		char *b = g_file_get_basename(f);
		char *u = g_filename_display_name(b);
		g_free(b);
		return u;
	}
	GFileInfo *i = g_file_query_info(f, G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME, 0, NULL, NULL);
	char *n = i && g_file_info_get_display_name(i) ? g_strdup(g_file_info_get_display_name(i)) : g_file_get_basename(f);
	g_clear_object(&i);
	if (n)
		g_strdelimit(n, "/", '-');
	return n ? n : g_strdup("item");
}

/* "photo.jpg" -> "photo", ".jpg"; folders and names without one have no extension. */
static void split_ext(const char *name, gboolean is_dir, char **stem, const char **ext)
{
	const char *dot = is_dir ? NULL : strrchr(name, '.');
	if (dot && dot != name && strlen(dot) <= 8 && !strchr(dot, ' ')) {
		const char *tar = dot - 4 >= name && dot - 4 > name ? dot - 4 : NULL;
		if (tar && !g_ascii_strncasecmp(tar, ".tar", 4))
			dot = tar;
		*stem = g_strndup(name, dot - name);
		*ext = dot;
	} else {
		*stem = g_strdup(name);
		*ext = "";
	}
}

/* A free name in dir: "name 2.ext", or for copies "name copy.ext", "name copy 2.ext". */
static GFile *unique_child(GFile *dir, const char *name, gboolean is_dir, gboolean copy)
{
	char *stem;
	const char *ext;
	split_ext(name, is_dir, &stem, &ext);
	GFile *f = NULL;
	for (int n = 1; n < 100000; n++) {
		char *cand = copy ? (n == 1 ? g_strdup_printf("%s copy%s", stem, ext) : g_strdup_printf("%s copy %d%s", stem, n, ext))
				  : g_strdup_printf("%s %d%s", stem, n + 1, ext);
		f = g_file_get_child_for_display_name(dir, cand, NULL);
		if (!f)
			f = g_file_get_child(dir, cand);
		g_free(cand);
		if (!g_file_query_exists(f, NULL))
			break;
		g_clear_object(&f);
	}
	g_free(stem);
	return f;
}

/* Where src goes in dir: under its own name, byte for byte, when it has one on disk
 * (a name that isn't valid UTF-8 survives); else under the name it shows. */
static GFile *child_for(GFile *dir, GFile *src, const char *display)
{
	if (g_file_is_native(src) && g_file_is_native(dir)) {
		char *b = g_file_get_basename(src);
		GFile *f = b ? g_file_get_child(dir, b) : NULL;
		g_free(b);
		if (f)
			return f;
	}
	GFile *f = g_file_get_child_for_display_name(dir, display, NULL);
	return f ? f : g_file_get_child(dir, display);
}

static GFile *child_named(GFile *dir, const char *name)
{
	GFile *f = g_file_get_child_for_display_name(dir, name, NULL);
	return f ? f : g_file_get_child(dir, name);
}

/* ---- The thread's side ---- */

static void set_what(Job *j, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void set_what(Job *j, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	char *s = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	g_mutex_lock(&j->lock);
	g_free(j->what);
	j->what = s;
	g_mutex_unlock(&j->lock);
}

static void add_error(Job *j, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void add_error(Job *j, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	char *s = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	g_mutex_lock(&j->lock);
	if (j->errors->len)
		g_string_append_c(j->errors, '\n');
	g_string_append(j->errors, s);
	g_mutex_unlock(&j->lock);
	g_free(s);
}

static void add_note(Job *j, const char *s)
{
	g_mutex_lock(&j->lock);
	if (j->notes->len)
		g_string_append_c(j->notes, '\n');
	g_string_append(j->notes, s);
	g_mutex_unlock(&j->lock);
}

/* ---- AppleDouble companions ("._NAME") ---- */

gboolean ops_test_mode;                 /* g4-files --op: no dialogs, answers from the environment */
static Answer test_answer = ASK_NONE;

/* Where F's companion is, or would be: "._NAME" in F's folder. NULL for the Trash's
 * own items (theirs are found by where they came from) and for companions. */
static GFile *appledouble_path(GFile *f)
{
	if (!f || file_is_trash(f) || file_is_virtual(f))
		return NULL;
	GFile *dir = g_file_get_parent(f);
	char *base = g_file_get_basename(f);
	GFile *c = NULL;
	if (dir && base && !name_is_appledouble(base) && strcmp(base, "/")) {
		char *n = g_strconcat("._", base, NULL);
		c = g_file_get_child(dir, n);
		g_free(n);
	}
	g_free(base);
	g_clear_object(&dir);
	return c;
}

GFile *appledouble_of(GFile *f)
{
	GFile *c = appledouble_path(f);
	if (c && g_file_query_file_type(c, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) != G_FILE_TYPE_REGULAR)
		g_clear_object(&c);
	return c;
}

/* The item in the Trash that came from ORIG (the newest, if there are several). */
GFile *ops_trash_item_from(const char *orig, GCancellable *cancel)
{
	GFile *trash = g_file_new_for_uri("trash:///"), *best = NULL;
	char *best_date = NULL;
	GFileEnumerator *en = g_file_enumerate_children(trash, "standard::name,trash::orig-path,trash::deletion-date",
							G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, NULL);
	GFileInfo *ci;
	GFile *child;
	while (en && g_file_enumerator_iterate(en, &ci, &child, cancel, NULL) && ci) {
		const char *o = g_file_info_get_attribute_byte_string(ci, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
		const char *d = g_file_info_get_attribute_string(ci, G_FILE_ATTRIBUTE_TRASH_DELETION_DATE);
		if (o && !strcmp(o, orig) && (!best || g_strcmp0(d, best_date) > 0)) {
			g_set_object(&best, child);
			g_free(best_date);
			best_date = g_strdup(d);
		}
	}
	g_clear_object(&en);
	g_object_unref(trash);
	g_free(best_date);
	return best;
}

/* The Trash folder holding what was at WANT, read from the disk as the freedesktop.org
 * Trash spec has it: TDIR/info/NAME.trashinfo says where TDIR/files/NAME came from
 * (relative to TOPDIR for a disk's own Trash). gvfs's trash:/// can miss an item put
 * back and trashed again under the same name, so companions aren't looked for there. */
static void trash_dir_find(const char *tdir, const char *topdir, const char *want, char **file, char **info, char **date)
{
	char *idir = g_build_filename(tdir, "info", NULL);
	GDir *d = g_dir_open(idir, 0, NULL);
	const char *n;
	while (d && (n = g_dir_read_name(d))) {
		if (!g_str_has_suffix(n, ".trashinfo"))
			continue;
		char *ip = g_build_filename(idir, n, NULL);
		GKeyFile *kf = g_key_file_new();
		char *path = NULL, *when = NULL, *u = NULL, *abs = NULL;
		if (g_key_file_load_from_file(kf, ip, G_KEY_FILE_NONE, NULL)) {
			path = g_key_file_get_string(kf, "Trash Info", "Path", NULL);
			when = g_key_file_get_string(kf, "Trash Info", "DeletionDate", NULL);
			u = path ? g_uri_unescape_string(path, NULL) : NULL;
			abs = !u ? NULL : u[0] == '/' ? g_strdup(u) : topdir ? g_build_filename(topdir, u, NULL) : NULL;
		}
		struct stat st;
		char *name = g_strndup(n, strlen(n) - strlen(".trashinfo"));
		char *fp = g_build_filename(tdir, "files", name, NULL);
		if (abs && !strcmp(abs, want) && (!*info || g_strcmp0(when, *date) > 0) && !lstat(fp, &st) && S_ISREG(st.st_mode)) {
			g_free(*file);
			g_free(*info);
			g_free(*date);
			*file = g_steal_pointer(&fp);
			*info = g_steal_pointer(&ip);
			*date = g_strdup(when);
		}
		g_free(fp);
		g_free(name);
		g_free(abs);
		g_free(u);
		g_free(when);
		g_free(path);
		g_free(ip);
		g_key_file_free(kf);
	}
	if (d)
		g_dir_close(d);
	g_free(idir);
}

/* The companion trashed from WANT: the home Trash, then the disk's own. */
static GFile *trashed_companion(const char *want, char **info)
{
	char *file = NULL, *date = NULL;
	char *home = g_build_filename(g_get_user_data_dir(), "Trash", NULL);
	trash_dir_find(home, NULL, want, &file, info, &date);
	g_free(home);
	/* The disk's top: the last folder up from WANT's that is still on its disk. */
	char *top = g_path_get_dirname(want);
	struct stat st, pst;
	if (!stat(top, &st)) {
		for (;;) {
			char *up = g_path_get_dirname(top);
			if (!strcmp(up, top) || stat(up, &pst) || pst.st_dev != st.st_dev) {
				g_free(up);
				break;
			}
			g_free(top);
			top = up;
		}
		char *uid = g_strdup_printf("%u", (unsigned)getuid()), *dash = g_strconcat(".Trash-", uid, NULL);
		char *t1 = g_build_filename(top, ".Trash", uid, NULL), *t2 = g_build_filename(top, dash, NULL);
		trash_dir_find(t1, top, want, &file, info, &date);
		trash_dir_find(t2, top, want, &file, info, &date);
		g_free(t1);
		g_free(t2);
		g_free(dash);
		g_free(uid);
	}
	g_free(top);
	g_free(date);
	GFile *f = file ? g_file_new_for_path(file) : NULL;
	g_free(file);
	return f;
}

/* The file on the disk behind ITEM, an item at the top of trash:///, with INFO set to
 * its .trashinfo; NULL for anything else. gvfs names an item in the home Trash after
 * its file there ("`" first if the name starts with "\" or "`"), and one in a disk's
 * own Trash by its file:// URI's path with each "/" as "\" ("`" before a "\" or "`"
 * of its own): trashlib's trash_item_escape_name. */
static GFile *trash_item_on_disk(GFile *item, char **info)
{
	*info = NULL;
	if (!file_is_trash(item))
		return NULL;
	GFile *parent = g_file_get_parent(item);
	char *puri = parent ? g_file_get_uri(parent) : NULL;
	gboolean top = puri && !strcmp(puri, "trash:///");
	g_free(puri);
	g_clear_object(&parent);
	char *name = top ? g_file_get_basename(item) : NULL;
	if (!name || !name[0]) {
		g_free(name);
		return NULL;
	}
	char *path;
	if (name[0] == '\\') {
		GString *p = g_string_new(NULL);
		for (const char *c = name; *c; c++) {
			if (*c == '`' && (c[1] == '\\' || c[1] == '`'))
				g_string_append_c(p, *++c);
			else
				g_string_append_c(p, *c == '\\' ? '/' : *c);
		}
		path = g_uri_unescape_string(p->str, NULL);   /* NULL if it isn't a URI's path */
		g_string_free(p, TRUE);
	} else
		path = g_build_filename(g_get_user_data_dir(), "Trash", "files", name[0] == '`' ? name + 1 : name, NULL);
	g_free(name);
	if (!path)
		return NULL;
	/* .../files/NAME, with .../info/NAME.trashinfo beside it. */
	char *files = g_path_get_dirname(path), *base = g_path_get_basename(path);
	char *trashdir = g_path_get_dirname(files), *fbase = g_path_get_basename(files);
	char *iname = g_strconcat(base, ".trashinfo", NULL);
	char *ipath = g_build_filename(trashdir, "info", iname, NULL);
	struct stat st;
	GFile *f = NULL;
	if (!strcmp(fbase, "files") && !lstat(path, &st) && !lstat(ipath, &st) && S_ISREG(st.st_mode)) {
		f = g_file_new_for_path(path);
		*info = g_steal_pointer(&ipath);
	}
	g_free(ipath);
	g_free(iname);
	g_free(fbase);
	g_free(trashdir);
	g_free(base);
	g_free(files);
	g_free(path);
	return f;
}

/* SRC's companion: beside it, or (for an item in the Trash) the one trashed from
 * beside where it came from, with INFO set to its .trashinfo. */
static GFile *companion_of_source(GFile *src, GCancellable *cancel, char **info)
{
	*info = NULL;
	if (!file_is_trash(src))
		return appledouble_of(src);
	GFileInfo *i = g_file_query_info(src, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH, 0, cancel, NULL);
	const char *orig = i ? g_file_info_get_attribute_byte_string(i, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH) : NULL;
	GFile *c = NULL;
	if (orig) {
		char *dir = g_path_get_dirname(orig), *base = g_path_get_basename(orig);
		char *name = g_strconcat("._", base, NULL), *want = g_build_filename(dir, name, NULL);
		if (!name_is_appledouble(base))
			c = trashed_companion(want, info);
		g_free(dir);
		g_free(base);
		g_free(name);
		g_free(want);
	}
	g_clear_object(&i);
	return c;
}

/* Bring FROM, the companion of what is now DST, beside it: moved with a move, copied
 * with a copy (out of the Trash, its INFO goes too). With none, a stray one there goes. */
static void carry_appledouble(Job *j, GFile *from, const char *info, GFile *dst, gboolean move)
{
	GFile *to = appledouble_path(dst);
	if (!to || (from && g_file_equal(from, to))) {
		g_clear_object(&to);
		return;
	}
	GFileCopyFlags fl = G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA;
	if (g_file_query_file_type(to, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_REGULAR) {
		/* A stray one there belonged to nothing, and would now seem to be the new
		 * item's: to the Trash, or (a disk with no Trash) replaced by the real one. */
		if (!g_file_trash(to, NULL, NULL) && from)
			fl |= G_FILE_COPY_OVERWRITE;
	}
	if (!from) {
		g_object_unref(to);
		return;
	}
	GError *err = NULL;
	gboolean ok = move ? g_file_move(from, to, fl, NULL, NULL, NULL, &err) : g_file_copy(from, to, fl, NULL, NULL, NULL, &err);
	if (ok && move && info)
		g_unlink(info);
	if (!ok) {
		char *name = item_name(dst);
		add_error(j, "“%s” lost its classic Mac details (its resource fork, type and creator): %s", name, err->message);
		g_free(name);
		g_error_free(err);
	}
	g_object_unref(to);
}

static guint32 be32(const guint8 *p)
{
	return (guint32)p[0] << 24 | (guint32)p[1] << 16 | (guint32)p[2] << 8 | p[3];
}

/* The Finder's details from F's companion (see files.h): its entries are an id, an
 * offset and a length each; 9 is the Finder's info (type, creator, flags first), 2 the
 * resource fork. */
gboolean appledouble_read(GFile *f, MacInfo *mi)
{
	memset(mi, 0, sizeof *mi);
	GFile *c = appledouble_of(f);
	const char *path = c ? g_file_peek_path(c) : NULL;
	int fd = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
	g_clear_object(&c);
	if (fd < 0)
		return FALSE;
	guint8 h[26 + 12 * 16];
	ssize_t n = pread(fd, h, sizeof h, 0);
	gboolean ok = FALSE;
	guint32 magic = n >= 26 ? be32(h) : 0;
	if (magic == 0x00051607 || magic == 0x00051600) {   /* AppleDouble, AppleSingle */
		int count = MIN((h[24] << 8) | h[25], 16);
		for (int k = 0; k < count && 26 + 12 * (k + 1) <= n; k++) {
			const guint8 *e = h + 26 + 12 * k;
			guint32 id = be32(e), off = be32(e + 4), len = be32(e + 8);
			guint8 fi[10];
			if (id == 9 && len >= 10 && pread(fd, fi, 10, off) == 10) {
				memcpy(mi->type, fi, 4);
				memcpy(mi->creator, fi + 4, 4);
				mi->flags = (fi[8] << 8) | fi[9];
				ok = TRUE;
			} else if (id == 2) {
				mi->rsrc = len;
				ok = TRUE;
			}
		}
	}
	close(fd);
	return ok;
}

static void progress_cb(goffset cur, goffset total, gpointer p)
{
	(void)total;
	Job *j = p;
	g_mutex_lock(&j->lock);
	j->done_bytes = j->file_base + cur;
	g_mutex_unlock(&j->lock);
}

static gboolean ask_main(gpointer p);

/* A name is taken: the person decides, the thread waits. */
static Answer ask(Job *j, GFile *src, GFile *dst)
{
	if (ops_test_mode && test_answer != ASK_NONE)
		return test_answer;
	if (j->all != ASK_NONE)
		return j->all;
	g_mutex_lock(&j->lock);
	j->ask_src = src;
	j->ask_dst = dst;
	j->answer = ASK_NONE;
	j->waiting = TRUE;
	g_idle_add(ask_main, j);
	while (j->answer == ASK_NONE && !g_cancellable_is_cancelled(j->cancel))
		g_cond_wait(&j->cond, &j->lock);
	Answer a = j->answer == ASK_NONE ? ASK_STOP : j->answer;
	j->waiting = FALSE;
	g_mutex_unlock(&j->lock);
	return a;
}

static void count_tree(Job *j, GFile *f)
{
	if (g_cancellable_is_cancelled(j->cancel))
		return;
	GFileInfo *i = g_file_query_info(f, "standard::type,standard::size", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, NULL);
	if (!i)
		return;
	j->total_items++;
	if (g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY) {
		GFileEnumerator *en = g_file_enumerate_children(f, "standard::name,standard::type,standard::size",
								G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, NULL);
		GFileInfo *ci;
		GFile *child;
		while (en && g_file_enumerator_iterate(en, &ci, &child, j->cancel, NULL) && ci) {
			if (g_file_info_get_file_type(ci) == G_FILE_TYPE_DIRECTORY)
				count_tree(j, child);
			else {
				j->total_items++;
				j->total_bytes += g_file_info_get_size(ci);
			}
		}
		g_clear_object(&en);
	} else
		j->total_bytes += g_file_info_get_size(i);
	g_object_unref(i);
}

/* Copy src to dst (which must not exist): a file with g_file_copy, a folder by making
 * it and copying what is in it. */
static gboolean copy_tree(Job *j, GFile *src, GFile *dst, GError **err)
{
	if (g_cancellable_set_error_if_cancelled(j->cancel, err))
		return FALSE;
	GFileInfo *info = g_file_query_info(src, "standard::type,standard::size,standard::display-name",
					    G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, err);
	if (!info)
		return FALSE;
	gboolean ok;
	if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {
		ok = g_file_make_directory(dst, j->cancel, err);
		if (ok) {
			GFileEnumerator *en = g_file_enumerate_children(src, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, err);
			ok = en != NULL;
			while (ok) {
				GFileInfo *ci;
				GFile *child;
				if (!g_file_enumerator_iterate(en, &ci, &child, j->cancel, err)) {
					ok = FALSE;
					break;
				}
				if (!ci)
					break;
				GFile *cd = g_file_get_child(dst, g_file_info_get_name(ci));
				ok = copy_tree(j, child, cd, err);
				g_object_unref(cd);
			}
			g_clear_object(&en);
			/* The folder's dates and permissions last, so a read-only one is filled first. */
			if (ok)
				g_file_copy_attributes(src, dst, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA, j->cancel, NULL);
		}
		g_mutex_lock(&j->lock);
		j->done_items++;
		g_mutex_unlock(&j->lock);
	} else {
		ok = g_file_copy(src, dst, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA, j->cancel, progress_cb, j, err);
		g_mutex_lock(&j->lock);
		j->file_base += g_file_info_get_size(info);
		j->done_bytes = j->file_base;
		j->done_items++;
		g_mutex_unlock(&j->lock);
	}
	g_object_unref(info);
	return ok;
}

static gboolean is_regular(GFile *f)
{
	return g_file_query_file_type(f, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_REGULAR;
}

/* One item to dst, asking when the name is taken. Returns FALSE to stop the job. */
static gboolean transfer(Job *j, GFile *src, GFile *dst_in, gboolean move, gboolean allow_fallback)
{
	GFile *dst = g_object_ref(dst_in);
	gboolean overwrite = FALSE, result = FALSE, copied = FALSE;
	char *name = item_name(src);
	/* Found first: an item's companion in the Trash is known by where they both came
	 * from, which is forgotten once the item is out. */
	char *ad_info;
	GFile *ad = companion_of_source(src, j->cancel, &ad_info);
	/* Out of the Trash: its file on the disk, and the .trashinfo to remove after. */
	char *src_info = NULL;
	GFile *disk = move ? trash_item_on_disk(src, &src_info) : NULL;
	GFile *const orig_src = src;
	if (disk)
		src = disk;
	for (;;) {
		GError *err = NULL;
		gboolean ok;
		GFileCopyFlags fl = G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA | (overwrite ? G_FILE_COPY_OVERWRITE : 0);
		if (move) {
			ok = g_file_move(src, dst, fl | (allow_fallback ? 0 : G_FILE_COPY_NO_FALLBACK_FOR_MOVE), j->cancel, progress_cb, j, &err);
			if (!ok && !allow_fallback &&
			    (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED) || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_WOULD_RECURSE))) {
				/* Another disk after all: copy, and leave the original. */
				g_clear_error(&err);
				ok = overwrite && is_regular(src) ? g_file_copy(src, dst, fl, j->cancel, progress_cb, j, &err) : copy_tree(j, src, dst, &err);
				copied = ok;
				if (ok) {
					char *n = g_strdup_printf("“%s” was copied rather than moved, because it is on another disk; the original is still where it was.", name);
					add_note(j, n);
					g_free(n);
				}
			} else if (ok) {
				g_mutex_lock(&j->lock);
				j->done_items++;
				g_mutex_unlock(&j->lock);
			}
		} else if (overwrite)
			ok = g_file_copy(src, dst, fl, j->cancel, progress_cb, j, &err);
		else
			ok = copy_tree(j, src, dst, &err);
		if (ok) {
			g_mutex_lock(&j->lock);
			j->created = g_list_append(j->created, g_object_ref(dst));
			g_mutex_unlock(&j->lock);
			carry_appledouble(j, ad, ad_info, dst, move && !copied);
			if (src_info && !copied)
				g_unlink(src_info);
			result = TRUE;
			break;
		}
		if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
			g_error_free(err);
			break;
		}
		if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_EXISTS) && !overwrite) {
			g_error_free(err);
			Answer a = ask(j, orig_src, dst);
			if (a == ASK_STOP) {
				g_cancellable_cancel(j->cancel);
				break;
			}
			GFile *parent = g_file_get_parent(dst);
			if (a == ASK_KEEP) {
				char *dn = item_name(dst);
				gboolean dir = g_file_query_file_type(src, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_DIRECTORY;
				GFile *n = unique_child(parent, dn, dir, FALSE);
				g_free(dn);
				g_object_unref(dst);
				dst = n;
				g_object_unref(parent);
				continue;
			}
			g_object_unref(parent);
			/* Replace: the old one goes to the Trash, where it can be got back. */
			if (g_file_equal(src, dst) || g_file_has_prefix(src, dst)) {
				/* Never trash the item being moved, or a folder it is in. */
				add_error(j, "“%s” can’t replace an item that contains it.", name);
				break;
			}
			GError *te = NULL;
			GFile *old_ad = appledouble_of(dst);
			if (g_file_trash(dst, j->cancel, &te)) {
				/* The replaced item's companion goes with it. */
				if (old_ad)
					g_file_trash(old_ad, NULL, NULL);
				g_clear_object(&old_ad);
				continue;
			}
			g_clear_object(&old_ad);
			gboolean no_trash = g_error_matches(te, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
			if (no_trash && is_regular(src) && is_regular(dst)) {
				/* This disk keeps no Trash: the person chose Replace, so overwrite the file. */
				g_clear_error(&te);
				overwrite = TRUE;
				continue;
			}
			add_error(j, "“%s” couldn’t be replaced: %s", name,
				  no_trash ? "the disk has no Trash to keep the old one in, so both were left as they were." : te->message);
			g_clear_error(&te);
			break;
		}
		add_error(j, "“%s” couldn’t be %s: %s", name, move ? "moved" : "copied", err->message);
		g_error_free(err);
		break;
	}
	g_free(name);
	g_clear_object(&ad);
	g_free(ad_info);
	g_clear_object(&disk);
	g_free(src_info);
	g_object_unref(dst);
	return result || !g_cancellable_is_cancelled(j->cancel);
}

static gboolean job_finished(gpointer p);

static gpointer job_thread(gpointer p)
{
	Job *j = p;
	int n = g_list_length(j->sources);
	switch (j->kind) {
	case OP_COPY:
	case OP_DUPLICATE: {
		j->counting = TRUE;
		for (GList *l = j->sources; l; l = l->next)
			count_tree(j, l->data);
		j->counting = FALSE;
		for (GList *l = j->sources; l && !g_cancellable_is_cancelled(j->cancel); l = l->next) {
			GFile *src = l->data;
			char *name = item_name(src);
			GFile *parent = g_file_get_parent(src);
			GFile *dir = j->kind == OP_DUPLICATE ? parent : j->dest;
			if (!dir) {
				g_free(name);
				continue;
			}
			if (g_file_equal(src, dir) || g_file_has_prefix(dir, src)) {
				add_error(j, "“%s” can’t be copied into itself.", name);
			} else {
				gboolean is_dir = g_file_query_file_type(src, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_DIRECTORY;
				/* Into its own folder: "name copy", as the Mac does, never a question. */
				gboolean same = parent && g_file_equal(parent, dir);
				GFile *dst = same ? unique_child(dir, name, is_dir, TRUE) : child_for(dir, src, name);
				char *dn = file_display_name(dir);
				if (n > 1)
					set_what(j, "Copying %d items to “%s”", n, dn);
				else
					set_what(j, "Copying “%s” to “%s”", name, dn);
				g_free(dn);
				if (!transfer(j, src, dst, FALSE, FALSE)) {
					g_object_unref(dst);
					g_clear_object(&parent);
					g_free(name);
					break;
				}
				g_object_unref(dst);
			}
			g_clear_object(&parent);
			g_free(name);
		}
		break;
	}
	case OP_MOVE:
	case OP_PUT_BACK: {
		j->total_items = n;
		for (GList *l = j->sources; l && !g_cancellable_is_cancelled(j->cancel); l = l->next) {
			GFile *src = l->data, *dst = NULL;
			char *name = item_name(src);
			if (j->kind == OP_PUT_BACK) {
				GFileInfo *i = g_file_query_info(src, "trash::orig-path", 0, j->cancel, NULL);
				const char *orig = i ? g_file_info_get_attribute_byte_string(i, "trash::orig-path") : NULL;
				if (orig)
					dst = g_file_new_for_path(orig);
				g_clear_object(&i);
				GFile *pp = dst ? g_file_get_parent(dst) : NULL;
				if (!dst || !pp || !g_file_query_exists(pp, NULL)) {
					add_error(j, "“%s” can’t be put back, because the folder it came from is gone.", name);
					g_clear_object(&dst);
				}
				g_clear_object(&pp);
			} else {
				GFile *parent = g_file_get_parent(src);
				if (g_file_equal(src, j->dest) || g_file_has_prefix(j->dest, src))
					add_error(j, "“%s” can’t be moved into itself.", name);
				else if (!(parent && g_file_equal(parent, j->dest)))
					dst = child_for(j->dest, src, name);
				g_clear_object(&parent);
			}
			if (dst) {
				char *dn = j->dest ? file_display_name(j->dest) : NULL;
				if (j->kind == OP_PUT_BACK)
					set_what(j, "Putting back “%s”", name);
				else
					set_what(j, "Moving “%s” to “%s”", name, dn);
				g_free(dn);
				gboolean go = transfer(j, src, dst, TRUE, file_is_trash(src));
				g_object_unref(dst);
				if (!go) {
					g_free(name);
					break;
				}
			}
			g_free(name);
		}
		break;
	}
	case OP_TRASH: {
		j->total_items = n;
		for (GList *l = j->sources; l && !g_cancellable_is_cancelled(j->cancel); l = l->next) {
			GFile *src = l->data;
			char *name = item_name(src);
			if (n > 1)
				set_what(j, "Moving %d items to the Trash", n);
			else
				set_what(j, "Moving “%s” to the Trash", name);
			GError *err = NULL;
			GFile *ad = appledouble_of(src);
			if (g_file_trash(src, j->cancel, &err)) {
				/* Its companion with it, to come back with it on Put Back. */
				if (ad && !g_file_trash(ad, NULL, NULL))
					add_error(j, "“%s” went to the Trash, but its classic Mac details (its “._” file) "
						  "couldn’t, and were left where it was.", name);
			} else {
				if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED))
					add_error(j, "“%s” can’t go to the Trash: this disk has none. It was left where it is.", name);
				else if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
					add_error(j, "“%s” couldn’t be moved to the Trash: %s", name, err->message);
				g_error_free(err);
			}
			g_clear_object(&ad);
			g_mutex_lock(&j->lock);
			j->done_items++;
			g_mutex_unlock(&j->lock);
			g_free(name);
		}
		break;
	}
	case OP_EMPTY_TRASH: {
		/* Only ever the items in trash:///; the trash backend erases folders whole. */
		GFile *trash = g_file_new_for_uri("trash:///");
		GPtrArray *items = g_ptr_array_new_with_free_func(g_object_unref);
		GError *err = NULL;
		GFileEnumerator *en = g_file_enumerate_children(trash, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, &err);
		GFileInfo *ci;
		GFile *child;
		while (en && g_file_enumerator_iterate(en, &ci, &child, j->cancel, &err) && ci)
			if (g_file_has_parent(child, trash))
				g_ptr_array_add(items, g_object_ref(child));
		g_clear_object(&en);
		if (err && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			add_error(j, "The Trash couldn’t be read: %s", err->message);
		g_clear_error(&err);
		j->total_items = items->len;
		set_what(j, "Emptying the Trash");
		for (guint i = 0; i < items->len && !g_cancellable_is_cancelled(j->cancel); i++) {
			GFile *it = items->pdata[i];
			if (!file_is_trash(it))
				continue;
			if (!g_file_delete(it, j->cancel, &err)) {
				if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
					char *nm = item_name(it);
					add_error(j, "“%s” couldn’t be erased: %s", nm, err->message);
					g_free(nm);
				}
				g_clear_error(&err);
			}
			g_mutex_lock(&j->lock);
			j->done_items++;
			g_mutex_unlock(&j->lock);
		}
		g_ptr_array_unref(items);
		g_object_unref(trash);
		break;
	}
	}
	g_mutex_lock(&j->lock);
	j->finished = TRUE;
	g_mutex_unlock(&j->lock);
	g_idle_add(job_finished, j);
	return NULL;
}

/* ---- The window's side ---- */

static void ask_answer(Job *j, Answer a, gboolean all)
{
	g_mutex_lock(&j->lock);
	j->answer = a;
	if (all && a != ASK_STOP)
		j->all = a;
	g_cond_signal(&j->cond);
	g_mutex_unlock(&j->lock);
}

static char *describe(GFile *f)
{
	GFileInfo *i = g_file_query_info(f, "standard::type,standard::size,time::modified", 0, NULL, NULL);
	if (!i)
		return g_strdup("");
	char *d = format_date((gint64)g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_TIME_MODIFIED));
	char *r;
	if (g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY)
		r = g_strdup_printf("folder, modified %s", d);
	else {
		char *s = g_format_size(g_file_info_get_size(i));
		r = g_strdup_printf("%s, modified %s", s, d);
		g_free(s);
	}
	g_free(d);
	g_object_unref(i);
	return r;
}

static void on_ask_response(GtkDialog *d, int resp, Job *j)
{
	GtkWidget *all = g_object_get_data(G_OBJECT(d), "all");
	gboolean every = all && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(all));
	Answer a = resp == 1 ? ASK_KEEP : resp == 2 ? ASK_REPLACE : ASK_STOP;
	gtk_widget_destroy(GTK_WIDGET(d));
	ask_answer(j, a, every);
}

static gboolean ask_main(gpointer p)
{
	Job *j = p;
	char *name = item_name(j->ask_dst);
	char *dir = NULL;
	GFile *parent = g_file_get_parent(j->ask_dst);
	if (parent) {
		dir = file_display_name(parent);
		g_object_unref(parent);
	}
	gboolean move = j->kind == OP_MOVE || j->kind == OP_PUT_BACK;
	GtkWidget *d = gtk_message_dialog_new(j->parent, GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
					      "An item named “%s” already exists in “%s”. Do you want to replace it with the one you’re %s?",
					      name, dir ? dir : "this location", move ? "moving" : "copying");
	char *old = describe(j->ask_dst), *new = describe(j->ask_src);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
						 "The one there: %s.\nThe one you’re %s: %s.\n\nReplacing it moves the one there to the Trash.",
						 old, move ? "moving" : "copying", new);
	g_free(old);
	g_free(new);
	gtk_window_set_title(GTK_WINDOW(d), "Files");
	gtk_dialog_add_button(GTK_DIALOG(d), "Stop", 0);
	gtk_dialog_add_button(GTK_DIALOG(d), "Keep Both", 1);
	gtk_dialog_add_button(GTK_DIALOG(d), "Replace", 2);
	gtk_dialog_set_default_response(GTK_DIALOG(d), 1);
	if (j->total_items > 1 || g_list_length(j->sources) > 1) {
		GtkWidget *all = gtk_check_button_new_with_label("Apply to all");
		gtk_box_pack_start(GTK_BOX(gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(d))), all, FALSE, FALSE, 0);
		gtk_widget_show(all);
		g_object_set_data(G_OBJECT(d), "all", all);
	}
	g_signal_connect(d, "response", G_CALLBACK(on_ask_response), j);
	gtk_window_set_modal(GTK_WINDOW(d), TRUE);
	gtk_widget_show(d);
	g_free(name);
	g_free(dir);
	return G_SOURCE_REMOVE;
}

static void on_stop(GtkButton *b, Job *j)
{
	(void)b;
	g_cancellable_cancel(j->cancel);
	g_mutex_lock(&j->lock);
	g_cond_signal(&j->cond);
	g_mutex_unlock(&j->lock);
}

static gboolean on_progress_delete(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)e;
	(void)u;
	gtk_widget_hide(w);
	return TRUE;
}

static void make_row(Job *j)
{
	if (!progress_win) {
		progress_win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
		gtk_window_set_title(GTK_WINDOW(progress_win), "Copy");
		gtk_window_set_default_size(GTK_WINDOW(progress_win), 440, -1);
		gtk_window_set_resizable(GTK_WINDOW(progress_win), FALSE);
		add_class(progress_win, "g4-files-aux");
		add_class(progress_win, "progress");
		gtk_window_set_type_hint(GTK_WINDOW(progress_win), GDK_WINDOW_TYPE_HINT_DIALOG);
		progress_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
		gtk_container_add(GTK_CONTAINER(progress_win), progress_box);
		g_signal_connect(progress_win, "delete-event", G_CALLBACK(on_progress_delete), NULL);
		gtk_application_add_window(app, GTK_WINDOW(progress_win));
	}
	j->row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	add_class(j->row, "job");
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	j->label = label_new("", NULL, 0);
	gtk_label_set_ellipsize(GTK_LABEL(j->label), PANGO_ELLIPSIZE_MIDDLE);
	j->bar = gtk_progress_bar_new();
	j->sub = label_new("", "small", 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(j->sub), "key");
	gtk_box_pack_start(GTK_BOX(v), j->label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), j->bar, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), j->sub, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(j->row), v, TRUE, TRUE, 0);
	GtkWidget *stop = gtk_button_new_with_label("Stop");
	gtk_widget_set_valign(stop, GTK_ALIGN_CENTER);
	g_signal_connect(stop, "clicked", G_CALLBACK(on_stop), j);
	gtk_box_pack_start(GTK_BOX(j->row), stop, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(progress_box), j->row, FALSE, FALSE, 0);
	gtk_widget_show_all(progress_win);
	gtk_window_present(GTK_WINDOW(progress_win));
}

static gboolean progress_tick(gpointer u)
{
	(void)u;
	gint64 now = g_get_monotonic_time();
	for (GList *l = jobs; l; l = l->next) {
		Job *j = l->data;
		g_mutex_lock(&j->lock);
		if (!j->row && !j->finished && now - j->started > 700000 && !j->waiting)
			make_row(j);
		if (j->row) {
			gtk_label_set_text(GTK_LABEL(j->label), j->what ? j->what : "Preparing…");
			char *sub;
			if (j->counting)
				sub = g_strdup_printf("Preparing (%d items so far)…", j->total_items);
			else if (j->total_bytes) {
				double f = (double)j->done_bytes / j->total_bytes;
				gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(j->bar), CLAMP(f, 0, 1));
				char *a = g_format_size(j->done_bytes), *b = g_format_size(j->total_bytes);
				double secs = (now - j->started) / 1e6;
				int left = f > .02 ? (int)(secs / f - secs) : -1;
				if (left >= 60)
					sub = g_strdup_printf("%s of %s — about %d minutes", a, b, left / 60 + 1);
				else if (left >= 0)
					sub = g_strdup_printf("%s of %s — about %d seconds", a, b, MAX(1, left));
				else
					sub = g_strdup_printf("%s of %s", a, b);
				g_free(a);
				g_free(b);
			} else {
				if (j->total_items)
					gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(j->bar), (double)j->done_items / j->total_items);
				else
					gtk_progress_bar_pulse(GTK_PROGRESS_BAR(j->bar));
				sub = g_strdup_printf("%d of %d items", j->done_items, j->total_items);
			}
			gtk_label_set_text(GTK_LABEL(j->sub), sub);
			g_free(sub);
		}
		g_mutex_unlock(&j->lock);
	}
	if (!jobs) {
		progress_timer = 0;
		return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

static gboolean job_finished(gpointer p)
{
	Job *j = p;
	g_thread_join(j->thread);
	jobs = g_list_remove(jobs, j);
	if (j->row)
		gtk_widget_destroy(j->row);
	if (progress_win && !jobs)
		gtk_widget_hide(progress_win);
	if (ops_test_mode) {
		if (j->errors->len)
			g_printerr("g4-files --op: %s\n", j->errors->str);
		if (j->notes->len)
			g_printerr("g4-files --op: %s\n", j->notes->str);
		for (GList *l = j->created; l; l = l->next) {
			char *p = g_file_get_parse_name(l->data);
			g_print("made %s\n", p);
			g_free(p);
		}
	} else if (j->errors->len) {
		const char *title = j->kind == OP_TRASH ? "Some items couldn’t be moved to the Trash."
				    : j->kind == OP_EMPTY_TRASH ? "The Trash couldn’t be emptied completely."
				    : "The operation couldn’t be completed.";
		show_error(j->parent, title, j->errors->str);
	} else if (j->notes->len)
		show_error(j->parent, "Some items were copied, not moved.", j->notes->str);
	/* Show the results chosen in the windows looking at where they went. */
	if (j->created) {
		GFile *dir = g_file_get_parent(j->created->data);
		if (dir) {
			win_after_op(dir, j->created, FALSE);
			g_object_unref(dir);
		}
	}
	g_list_free_full(j->created, g_object_unref);
	g_list_free_full(j->sources, g_object_unref);
	g_clear_object(&j->dest);
	g_object_unref(j->cancel);
	if (j->parent)
		g_object_remove_weak_pointer(G_OBJECT(j->parent), (gpointer *)&j->parent);
	g_string_free(j->errors, TRUE);
	g_string_free(j->notes, TRUE);
	g_free(j->what);
	g_mutex_clear(&j->lock);
	g_cond_clear(&j->cond);
	g_free(j);
	g_application_release(G_APPLICATION(app));
	return G_SOURCE_REMOVE;
}

void ops_run(GtkWindow *parent, OpKind kind, GList *sources, GFile *dest)
{
	if (kind != OP_EMPTY_TRASH && !sources)
		return;
	if ((kind == OP_COPY || kind == OP_MOVE) && (!dest || file_is_trash(dest))) {
		if (dest && file_is_trash(dest))
			kind = OP_TRASH;
		else
			return;
	}
	Job *j = g_new0(Job, 1);
	j->kind = kind;
	for (GList *l = sources; l; l = l->next) {
		/* A companion given with its file (dragged in from elsewhere) goes with it. */
		char *base = g_file_get_basename(l->data);
		gboolean with_owner = FALSE;
		if (name_is_appledouble(base) && !file_is_trash(l->data)) {
			GFile *dir = g_file_get_parent(l->data), *owner = dir ? g_file_get_child(dir, base + 2) : NULL;
			for (GList *m = sources; owner && m && !with_owner; m = m->next)
				with_owner = g_file_equal(m->data, owner);
			g_clear_object(&owner);
			g_clear_object(&dir);
		}
		g_free(base);
		if (!with_owner)
			j->sources = g_list_append(j->sources, g_object_ref(l->data));
	}
	if (kind != OP_EMPTY_TRASH && !j->sources) {
		g_free(j);
		return;
	}
	j->dest = dest ? g_object_ref(dest) : NULL;
	j->cancel = g_cancellable_new();
	j->parent = parent;
	if (parent)
		g_object_add_weak_pointer(G_OBJECT(parent), (gpointer *)&j->parent);
	g_mutex_init(&j->lock);
	g_cond_init(&j->cond);
	j->errors = g_string_new(NULL);
	j->notes = g_string_new(NULL);
	j->started = g_get_monotonic_time();
	jobs = g_list_append(jobs, j);
	g_application_hold(G_APPLICATION(app));
	j->thread = g_thread_new("files-op", job_thread, j);
	if (!progress_timer)
		progress_timer = g_timeout_add(200, progress_tick, NULL);
}

/* For tests (g4-files --op, main.c): what to answer when a name is taken. */
void ops_test_answer(const char *answer)
{
	test_answer = !g_strcmp0(answer, "keep") ? ASK_KEEP : !g_strcmp0(answer, "replace") ? ASK_REPLACE
		      : !g_strcmp0(answer, "stop") ? ASK_STOP : ASK_NONE;
}

/* ---- Single quick operations ---- */

typedef struct {
	GtkWindow *parent;
	GFile *dir;
} RenameCtx;

static void rename_done(GObject *src, GAsyncResult *res, gpointer p)
{
	RenameCtx *c = p;
	GError *err = NULL;
	GFile *n = g_file_set_display_name_finish(G_FILE(src), res, &err);
	if (n) {
		/* Its companion takes the new name too. */
		GFile *ad = appledouble_of(G_FILE(src)), *to = ad ? appledouble_path(n) : NULL;
		if (ad && to && !g_file_equal(ad, to)) {
			GFileCopyFlags fl = G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA;
			if (g_file_query_exists(to, NULL) && !g_file_trash(to, NULL, NULL))
				fl |= G_FILE_COPY_OVERWRITE;
			GError *ae = NULL;
			if (!g_file_move(ad, to, fl, NULL, NULL, NULL, &ae)) {
				char *name = item_name(n);
				char *msg = g_strdup_printf("“%s” was renamed, but its classic Mac details couldn’t follow.", name);
				if (ops_test_mode)
					g_printerr("g4-files --op: %s %s\n", msg, ae->message);
				else
					show_error(c->parent, msg, ae->message);
				g_free(msg);
				g_free(name);
				g_error_free(ae);
			}
		}
		g_clear_object(&ad);
		g_clear_object(&to);
		if (ops_test_mode) {
			char *pn = g_file_get_parse_name(n);
			g_print("made %s\n", pn);
			g_free(pn);
		}
		GList *l = g_list_prepend(NULL, n);
		win_after_op(c->dir, l, FALSE);
		g_list_free_full(l, g_object_unref);
	} else {
		char *name = item_name(G_FILE(src));
		char *msg = g_strdup_printf("“%s” couldn’t be renamed.", name);
		if (ops_test_mode)
			g_printerr("g4-files --op: %s %s\n", msg, err->message);
		else
			show_error(c->parent, msg, g_error_matches(err, G_IO_ERROR, G_IO_ERROR_EXISTS)
						     ? "That name is already taken. Please choose a different name."
						     : err->message);
		g_free(msg);
		g_free(name);
		g_error_free(err);
	}
	if (c->parent)
		g_object_remove_weak_pointer(G_OBJECT(c->parent), (gpointer *)&c->parent);
	g_clear_object(&c->dir);
	g_free(c);
	g_application_release(G_APPLICATION(app));
}

void ops_rename(GtkWindow *parent, GFile *file, const char *new_name)
{
	if (!new_name || !*new_name || !strcmp(new_name, ".") || !strcmp(new_name, ".."))
		return;
	if (strchr(new_name, '/')) {
		show_error(parent, "Names can’t contain “/”.", "Please choose a different name.");
		return;
	}
	/* An extension kept when hidden, or a change of extension asked about (Preferences). */
	char *final = prefs_rename_name(parent, file, new_name);
	if (!final)
		return;
	char *base = g_file_get_basename(file);
	gboolean same = !g_strcmp0(base, final);
	g_free(base);
	if (same) {
		g_free(final);
		return;
	}
	new_name = final;
	GFile *dir = g_file_get_parent(file);
	if (!dir) {
		g_free(final);
		return;
	}
	GFile *target = g_file_get_child_for_display_name(dir, new_name, NULL);
	if (target && !g_file_equal(target, file) && g_file_query_exists(target, NULL)) {
		char *msg = g_strdup_printf("The name “%s” is already taken.", new_name);
		show_error(parent, msg, "Please choose a different name.");
		g_free(msg);
		g_object_unref(target);
		g_object_unref(dir);
		g_free(final);
		return;
	}
	g_clear_object(&target);
	RenameCtx *c = g_new0(RenameCtx, 1);
	c->parent = parent;
	if (parent)
		g_object_add_weak_pointer(G_OBJECT(parent), (gpointer *)&c->parent);
	c->dir = dir;
	/* GIO refuses when the name is taken by then; it never replaces. */
	g_application_hold(G_APPLICATION(app));
	g_file_set_display_name_async(file, new_name, G_PRIORITY_DEFAULT, NULL, rename_done, c);
	g_free(final);
}

void ops_new_folder(Win *w)
{
	GFile *dir = win_target_dir(w);
	if (!dir || file_is_trash(dir) || file_is_virtual(dir))
		return;
	for (int n = 1; n < 10000; n++) {
		char *name = n == 1 ? g_strdup("untitled folder") : g_strdup_printf("untitled folder %d", n);
		GFile *f = child_named(dir, name);
		g_free(name);
		GError *err = NULL;
		if (g_file_make_directory(f, NULL, &err)) {
			GList *l = g_list_prepend(NULL, f);
			win_after_op(dir, l, TRUE);
			g_list_free_full(l, g_object_unref);
			return;
		}
		g_object_unref(f);
		if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_EXISTS)) {
			show_error(GTK_WINDOW(w->window), "A new folder couldn’t be made here.", err->message);
			g_error_free(err);
			return;
		}
		g_error_free(err);
	}
}

static void on_empty_response(GtkDialog *d, int resp, gpointer p)
{
	(void)p;
	GtkWindow *parent = gtk_window_get_transient_for(GTK_WINDOW(d));
	gtk_widget_destroy(GTK_WIDGET(d));
	if (resp == GTK_RESPONSE_ACCEPT)
		ops_run(parent, OP_EMPTY_TRASH, NULL, NULL);
}

void ops_empty_trash(GtkWindow *parent)
{
	GFile *trash = g_file_new_for_uri("trash:///");
	GFileInfo *i = g_file_query_info(trash, G_FILE_ATTRIBUTE_TRASH_ITEM_COUNT, 0, NULL, NULL);
	guint32 n = i ? g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_TRASH_ITEM_COUNT) : 1;
	g_clear_object(&i);
	if (!n) {
		g_object_unref(trash);
		return;
	}
	/* The items as the Trash shows them: "._" companions are part of theirs. */
	GFileEnumerator *en = g_file_enumerate_children(trash, "standard::display-name", 0, NULL, NULL);
	guint32 shown = 0;
	GFileInfo *ci;
	while (en && g_file_enumerator_iterate(en, &ci, NULL, NULL, NULL) && ci)
		shown += !name_is_appledouble(g_file_info_get_display_name(ci));
	if (en && shown)
		n = shown;
	g_clear_object(&en);
	g_object_unref(trash);
	if (!prefs.warn_trash) {    /* (Preferences > Advanced: no warning) */
		ops_run(parent, OP_EMPTY_TRASH, NULL, NULL);
		return;
	}
	GtkWidget *d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
					      "Are you sure you want to permanently erase the %s in the Trash?", n == 1 ? "item" : "items");
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%u %s will be erased. You can’t undo this.", n, n == 1 ? "item" : "items");
	gtk_window_set_title(GTK_WINDOW(d), "Empty Trash");
	gtk_dialog_add_button(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL);
	GtkWidget *b = gtk_dialog_add_button(GTK_DIALOG(d), "Empty Trash", GTK_RESPONSE_ACCEPT);
	gtk_style_context_add_class(gtk_widget_get_style_context(b), "destructive-action");
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
	g_signal_connect(d, "response", G_CALLBACK(on_empty_response), NULL);
	gtk_widget_show(d);
}

static void eject_done(GObject *src, GAsyncResult *res, gpointer p)
{
	GtkWindow *parent = p;
	GMount *m = G_MOUNT(src);
	GError *err = NULL;
	gboolean ok = g_mount_can_eject(m) ? g_mount_eject_with_operation_finish(m, res, &err) : g_mount_unmount_with_operation_finish(m, res, &err);
	if (!ok && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED)) {
		char *name = g_mount_get_name(m);
		char *msg = g_strdup_printf("The disk “%s” wasn’t ejected.", name);
		show_error(parent, msg, err ? err->message : NULL);
		g_free(msg);
		g_free(name);
	}
	g_clear_error(&err);
	if (parent)
		g_object_unref(parent);
}

void ops_eject_mount(GtkWindow *parent, GMount *m)
{
	GMountOperation *op = gtk_mount_operation_new(parent);
	if (g_mount_can_eject(m))
		g_mount_eject_with_operation(m, G_MOUNT_UNMOUNT_NONE, op, NULL, eject_done, parent ? g_object_ref(parent) : NULL);
	else if (g_mount_can_unmount(m))
		g_mount_unmount_with_operation(m, G_MOUNT_UNMOUNT_NONE, op, NULL, eject_done, parent ? g_object_ref(parent) : NULL);
	g_object_unref(op);
}

gboolean ops_same_fs(GFile *a, GFile *b)
{
	if (!g_file_is_native(a) || !g_file_is_native(b))
		return FALSE;
	GFileInfo *x = g_file_query_info(a, G_FILE_ATTRIBUTE_ID_FILESYSTEM, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
	GFileInfo *y = g_file_query_info(b, G_FILE_ATTRIBUTE_ID_FILESYSTEM, 0, NULL, NULL);
	gboolean same = x && y &&
			!g_strcmp0(g_file_info_get_attribute_string(x, G_FILE_ATTRIBUTE_ID_FILESYSTEM),
				   g_file_info_get_attribute_string(y, G_FILE_ATTRIBUTE_ID_FILESYSTEM));
	g_clear_object(&x);
	g_clear_object(&y);
	return same;
}

/* ---- Clipboard: Cmd-C and Cmd-V, understood by other file browsers too ---- */

static const GtkTargetEntry clip_targets[] = {
	{"x-special/gnome-copied-files", 0, 0},
	{"text/uri-list", 0, 1},
	{"UTF8_STRING", 0, 2},
	{"text/plain;charset=utf-8", 0, 2},
	{"text/plain", 0, 2},
};

static void clip_get(GtkClipboard *cb, GtkSelectionData *sel, guint info, gpointer data)
{
	(void)cb;
	GList *files = data;
	if (info == 0) {
		GString *s = g_string_new("copy");
		for (GList *l = files; l; l = l->next) {
			char *u = g_file_get_uri(l->data);
			g_string_append_printf(s, "\n%s", u);
			g_free(u);
		}
		gtk_selection_data_set(sel, gtk_selection_data_get_target(sel), 8, (guchar *)s->str, s->len);
		g_string_free(s, TRUE);
	} else if (info == 1) {
		dnd_set_uris(sel, files);
	} else {
		GString *s = g_string_new(NULL);
		for (GList *l = files; l; l = l->next) {
			char *p = g_file_get_parse_name(l->data);
			g_string_append_printf(s, "%s%s", s->len ? "\n" : "", p);
			g_free(p);
		}
		gtk_selection_data_set_text(sel, s->str, -1);
		g_string_free(s, TRUE);
	}
}

static void clip_clear(GtkClipboard *cb, gpointer data)
{
	(void)cb;
	g_list_free_full(data, g_object_unref);
}

void ops_copy_clipboard(GList *files)
{
	if (!files)
		return;
	GList *copy = NULL;
	for (GList *l = files; l; l = l->next)
		copy = g_list_append(copy, g_object_ref(l->data));
	GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
	if (!gtk_clipboard_set_with_data(cb, clip_targets, G_N_ELEMENTS(clip_targets), clip_get, clip_clear, copy))
		g_list_free_full(copy, g_object_unref);
	else
		gtk_clipboard_set_can_store(cb, NULL, 0);
}

typedef struct {
	GtkWindow *parent;
	GFile *dest;
} PasteCtx;

static void paste_free(PasteCtx *c)
{
	if (c->parent)
		g_object_remove_weak_pointer(G_OBJECT(c->parent), (gpointer *)&c->parent);
	g_object_unref(c->dest);
	g_free(c);
}

static void paste_uris(GtkClipboard *cb, char **uris, gpointer p)
{
	(void)cb;
	PasteCtx *c = p;
	GList *files = NULL;
	for (char **u = uris; u && *u; u++)
		files = g_list_append(files, g_file_new_for_uri(*u));
	if (files)
		ops_run(c->parent, OP_COPY, files, c->dest);
	g_list_free_full(files, g_object_unref);
	paste_free(c);
}

static void paste_gnome(GtkClipboard *cb, GtkSelectionData *sel, gpointer p)
{
	PasteCtx *c = p;
	int len = sel ? gtk_selection_data_get_length(sel) : -1;
	if (len <= 0) {
		gtk_clipboard_request_uris(cb, paste_uris, c);
		return;
	}
	char *text = g_strndup((const char *)gtk_selection_data_get_data(sel), len);
	char **lines = g_strsplit(text, "\n", -1);
	gboolean cut = lines[0] && !strcmp(g_strstrip(lines[0]), "cut");
	GList *files = NULL;
	for (int i = 1; lines[i]; i++) {
		char *u = g_strstrip(lines[i]);
		if (*u)
			files = g_list_append(files, g_file_new_for_uri(u));
	}
	if (files)
		ops_run(c->parent, cut ? OP_MOVE : OP_COPY, files, c->dest);
	g_list_free_full(files, g_object_unref);
	g_strfreev(lines);
	g_free(text);
	paste_free(c);
}

void ops_paste(Win *w)
{
	GFile *dest = win_target_dir(w);
	if (!dest || file_is_trash(dest) || file_is_virtual(dest))
		return;
	PasteCtx *c = g_new0(PasteCtx, 1);
	c->parent = GTK_WINDOW(w->window);
	g_object_add_weak_pointer(G_OBJECT(c->parent), (gpointer *)&c->parent);
	c->dest = g_object_ref(dest);
	gtk_clipboard_request_contents(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), gdk_atom_intern_static_string("x-special/gnome-copied-files"),
				       paste_gnome, c);
}

gboolean ops_can_paste(void)
{
	return TRUE;
}

/* ---- Drag and drop ---- */

GList *dnd_files(GtkSelectionData *data)
{
	GList *files = NULL;
	char **uris = gtk_selection_data_get_uris(data);
	for (char **u = uris; u && *u; u++)
		files = g_list_append(files, g_file_new_for_uri(*u));
	g_strfreev(uris);
	return files;
}

void dnd_set_uris(GtkSelectionData *data, GList *files)
{
	GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
	for (GList *l = files; l; l = l->next)
		g_ptr_array_add(a, g_file_get_uri(l->data));
	g_ptr_array_add(a, NULL);
	gtk_selection_data_set_uris(data, (char **)a->pdata);
	g_ptr_array_unref(a);
}

/* The Mac's rules: on the same disk a drag moves, to another disk it copies, Option
 * (Alt) copies; into the Trash it trashes, out of the Trash it moves back. */
GdkDragAction dnd_action(GtkWidget *w, GdkDragContext *ctx, GFile *dest, GList *srcs)
{
	if (!srcs || !dest)
		return 0;
	GdkDragAction allowed = gdk_drag_context_get_actions(ctx);
	if (file_is_virtual(dest))   /* onto a tag: tags them; Recents takes nothing */
		return virtual_tag(dest) >= 0 && g_file_peek_path(srcs->data) ? (allowed & GDK_ACTION_COPY ? GDK_ACTION_COPY : allowed) : 0;
	GdkModifierType mods = 0;
	GdkWindow *win = gtk_widget_get_window(w);
	GdkDevice *dev = gdk_drag_context_get_device(ctx);
	if (win && dev)
		gdk_window_get_device_position(win, dev, NULL, NULL, &mods);
	gboolean all_here = TRUE, from_trash = FALSE;
	for (GList *l = srcs; l; l = l->next) {
		GFile *s = l->data;
		if (g_file_equal(s, dest) || g_file_has_prefix(dest, s))
			return 0;
		GFile *p = g_file_get_parent(s);
		if (!p || !g_file_equal(p, dest))
			all_here = FALSE;
		g_clear_object(&p);
		if (file_is_trash(s))
			from_trash = TRUE;
	}
	if (file_is_trash(dest))
		return from_trash ? 0 : (allowed & GDK_ACTION_MOVE ? GDK_ACTION_MOVE : allowed & GDK_ACTION_COPY);
	if (from_trash)
		return all_here ? 0 : (allowed & GDK_ACTION_MOVE);
	if ((mods & GDK_MOD1_MASK) && (allowed & GDK_ACTION_COPY))
		return GDK_ACTION_COPY;
	if (all_here)
		return 0;
	if ((allowed & GDK_ACTION_MOVE) && ops_same_fs(srcs->data, dest))
		return GDK_ACTION_MOVE;
	if (allowed & GDK_ACTION_COPY)
		return GDK_ACTION_COPY;
	return allowed & GDK_ACTION_MOVE;
}

void dnd_drop(GtkWindow *parent, GtkSelectionData *data, GFile *dest, GdkDragAction action)
{
	GList *files = dnd_files(data);
	if (files && dest && action) {
		if (file_is_virtual(dest))
			ops_tag_drop(parent, files, dest);
		else if (file_is_trash(dest))
			ops_run(parent, OP_TRASH, files, NULL);
		else
			ops_run(parent, action == GDK_ACTION_MOVE ? OP_MOVE : OP_COPY, files, dest);
	}
	g_list_free_full(files, g_object_unref);
}

typedef struct {
	GFile *(*dest)(GtkWidget *, int, int, gpointer);
	void (*hl)(GtkWidget *, int, int, gboolean, gpointer);
	gpointer data;
	GdkDragContext *peek_ctx;
	GList *peek;
	int x, y;
	guint time;
	gboolean dropping;
} Drop;

static void drop_free(Drop *d)
{
	g_clear_object(&d->peek_ctx);
	g_list_free_full(d->peek, g_object_unref);
	g_free(d);
}

static GdkDragAction drop_decide(GtkWidget *w, Drop *d, GdkDragContext *ctx, GList *srcs, GFile **out)
{
	GFile *dest = d->dest(w, d->x, d->y, d->data);
	if (!dest)
		return 0;
	GdkDragAction a = dnd_action(w, ctx, dest, srcs);
	if (out)
		*out = dest;
	else
		g_object_unref(dest);
	return a;
}

static gboolean on_drag_motion(GtkWidget *w, GdkDragContext *ctx, int x, int y, guint time, Drop *d)
{
	d->x = x;
	d->y = y;
	d->time = time;
	GList *srcs = dnd_own;
	if (!srcs) {
		if (d->peek_ctx != ctx) {
			g_clear_object(&d->peek_ctx);
			g_list_free_full(d->peek, g_object_unref);
			d->peek = NULL;
			d->peek_ctx = g_object_ref(ctx);
			d->dropping = FALSE;
			GdkAtom t = gtk_drag_dest_find_target(w, ctx, NULL);
			gdk_drag_status(ctx, 0, time);
			if (t != GDK_NONE)
				gtk_drag_get_data(w, ctx, t, time);
			return TRUE;
		}
		srcs = d->peek;
	}
	GdkDragAction a = drop_decide(w, d, ctx, srcs, NULL);
	gdk_drag_status(ctx, a, time);
	if (d->hl)
		d->hl(w, x, y, a != 0, d->data);
	return TRUE;
}

static void on_drag_leave(GtkWidget *w, GdkDragContext *ctx, guint time, Drop *d)
{
	(void)ctx;
	(void)time;
	if (d->hl)
		d->hl(w, 0, 0, FALSE, d->data);
	g_signal_stop_emission_by_name(w, "drag-leave");
}

static gboolean on_drag_drop(GtkWidget *w, GdkDragContext *ctx, int x, int y, guint time, Drop *d)
{
	d->x = x;
	d->y = y;
	d->dropping = TRUE;
	GdkAtom t = gtk_drag_dest_find_target(w, ctx, NULL);
	if (t == GDK_NONE) {
		gtk_drag_finish(ctx, FALSE, FALSE, time);
		return TRUE;
	}
	gtk_drag_get_data(w, ctx, t, time);
	return TRUE;
}

static void on_drag_received(GtkWidget *w, GdkDragContext *ctx, int x, int y, GtkSelectionData *data, guint info, guint time, Drop *d)
{
	(void)x;
	(void)y;
	(void)info;
	g_signal_stop_emission_by_name(w, "drag-data-received");
	GList *files = dnd_files(data);
	if (!d->dropping) {
		g_list_free_full(d->peek, g_object_unref);
		d->peek = files;
		GdkDragAction a = drop_decide(w, d, ctx, files, NULL);
		gdk_drag_status(ctx, a, d->time);
		if (d->hl)
			d->hl(w, d->x, d->y, a != 0, d->data);
		return;
	}
	d->dropping = FALSE;
	GFile *dest = NULL;
	GdkDragAction a = files ? drop_decide(w, d, ctx, files, &dest) : 0;
	if (d->hl)
		d->hl(w, 0, 0, FALSE, d->data);
	if (a && dest) {
		GtkWidget *top = gtk_widget_get_toplevel(w);
		GtkWindow *parent = GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL;
		if (file_is_virtual(dest))
			ops_tag_drop(parent, files, dest);
		else if (file_is_trash(dest))
			ops_run(parent, OP_TRASH, files, NULL);
		else
			ops_run(parent, a == GDK_ACTION_MOVE ? OP_MOVE : OP_COPY, files, dest);
	}
	/* Never let the program the drag came from delete anything: moves are done here. */
	gtk_drag_finish(ctx, a != 0, FALSE, time);
	g_clear_object(&dest);
	g_list_free_full(files, g_object_unref);
	g_clear_object(&d->peek_ctx);
	g_list_free_full(d->peek, g_object_unref);
	d->peek = NULL;
}

void drop_setup(GtkWidget *w, GFile *(*dest)(GtkWidget *, int, int, gpointer),
		void (*highlight)(GtkWidget *, int, int, gboolean, gpointer), gpointer data)
{
	Drop *d = g_new0(Drop, 1);
	d->dest = dest;
	d->hl = highlight;
	d->data = data;
	g_object_set_data_full(G_OBJECT(w), "g4-drop", d, (GDestroyNotify)drop_free);
	gtk_drag_dest_set(w, 0, uri_targets, n_uri_targets, GDK_ACTION_COPY | GDK_ACTION_MOVE);
	g_signal_connect(w, "drag-motion", G_CALLBACK(on_drag_motion), d);
	g_signal_connect(w, "drag-leave", G_CALLBACK(on_drag_leave), d);
	g_signal_connect(w, "drag-drop", G_CALLBACK(on_drag_drop), d);
	g_signal_connect(w, "drag-data-received", G_CALLBACK(on_drag_received), d);
}

/* ---- Tags ---- */

static gboolean remove_tags(GFile *f, GError **err)
{
	const char *p = g_file_peek_path(f);
	if (!p)
		return g_file_set_attribute_string(f, TAGS_ATTR, "", 0, NULL, err);
	if (removexattr(p, "user.xdg.tags") == 0 || errno == ENODATA)
		return TRUE;
	int e = errno;
	g_set_error_literal(err, G_IO_ERROR, g_io_error_from_errno(e), g_strerror(e));
	return FALSE;
}

/* Puts tag on every file, or takes it off; other tags (and other programs' names for
 * them) stay as they are. */
void ops_set_tag(GtkWindow *parent, GList *files, int tag, gboolean on)
{
	if (tag < 0 || tag >= N_TAGS || !files)
		return;
	int n = g_list_length(files), k = 0;
	guint8 *masks = g_new0(guint8, n);
	GError *first = NULL;
	char *first_name = NULL;
	for (GList *l = files; l; l = l->next, k++) {
		GFile *f = l->data;
		GFileInfo *i = g_file_query_info(f, TAGS_ATTR, 0, NULL, NULL);
		char **names = tags_split(i ? g_file_info_get_attribute_string(i, TAGS_ATTR) : NULL);
		g_clear_object(&i);
		GPtrArray *keep = g_ptr_array_new();
		gboolean had = FALSE;
		for (char **p = names; *p; p++) {
			if (tag_index(*p) == tag) {
				if (had || !on)
					continue;   /* gone, or said twice ("Grey" and "Gray") */
				had = TRUE;
			}
			g_ptr_array_add(keep, *p);
		}
		if (on && !had)
			g_ptr_array_add(keep, (char *)tag_names[tag]);
		g_ptr_array_add(keep, NULL);
		char *value = tags_join((char **)keep->pdata);
		masks[k] = tags_from_string(value);
		GError *err = NULL;
		gboolean ok = *value ? g_file_set_attribute_string(f, TAGS_ATTR, value, 0, NULL, &err) : remove_tags(f, &err);
		if (ok)
			entries_set_tags(f, masks[k]);
		else if (!first) {
			first = err;
			first_name = file_display_name(f);
			err = NULL;
		}
		g_clear_error(&err);
		g_free(value);
		g_ptr_array_free(keep, TRUE);
		g_strfreev(names);
	}
	search_tags_changed(files, masks);
	if (first) {
		char *msg = g_strdup_printf(g_error_matches(first, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED) ? "Tags can’t be kept on “%s”."
													  : "The tags of “%s” couldn’t be changed.",
					    first_name);
		show_error(parent, msg,
			   g_error_matches(first, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED)
				   ? "The disk it is on has no room for them: its kind of file system doesn’t keep extended attributes."
				   : first->message);
		g_free(msg);
		g_error_free(first);
		g_free(first_name);
	}
	g_free(masks);
}

void ops_tag_drop(GtkWindow *parent, GList *files, GFile *tag_place)
{
	ops_set_tag(parent, files, virtual_tag(tag_place), TRUE);
}

/* ---- Rotate Left ---- */

int media_jpeg_orientation(const char *path, goffset *where, gboolean *big_endian);

gboolean ops_can_rotate(Entry *e)
{
	if (!e || e->is_dir || e->is_link || !g_file_peek_path(e->file) || file_is_trash(e->file))
		return FALSE;
	if (!strcmp(e->type, "image/jpeg"))
		return have_jpegtran;
	return !strcmp(e->type, "image/png");
}

/* What jpegtran must do so the picture, as shown, turns left and needs no orientation
 * any more: by the EXIF orientation it had (1 to 8). */
static const char *const jpeg_turn[9][2] = {
	{"-rotate", "270"}, {"-rotate", "270"}, {"-transpose", NULL}, {"-rotate", "90"}, {"-transverse", NULL},
	{"-flip", "vertical"}, {NULL, NULL}, {"-flip", "horizontal"}, {"-rotate", "180"},
};

static gboolean run_jpegtran(const char *src, const char *dst, int orient, const char *edge, GError **err)
{
	const char *argv[12];
	int n = 0;
	argv[n++] = "jpegtran";
	argv[n++] = "-copy";
	argv[n++] = "all";
	argv[n++] = edge;
	if (jpeg_turn[orient][0]) {
		argv[n++] = jpeg_turn[orient][0];
		if (jpeg_turn[orient][1])
			argv[n++] = jpeg_turn[orient][1];
	}
	argv[n++] = "-outfile";
	argv[n++] = dst;
	argv[n++] = src;
	argv[n] = NULL;
	char *errout = NULL;
	int status = -1;
	if (!g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, &errout, &status, err))
		return FALSE;
	gboolean ok = g_spawn_check_wait_status(status, NULL);
	if (!ok)
		g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", errout && *errout ? g_strstrip(errout) : "jpegtran couldn’t turn it.");
	g_free(errout);
	return ok;
}

/* Writes a JPEG's EXIF orientation (which must be there already). */
static gboolean set_orientation(const char *path, int value)
{
	goffset at = 0;
	gboolean be = FALSE;
	if (media_jpeg_orientation(path, &at, &be) < 1 || at <= 0)
		return FALSE;
	FILE *f = fopen(path, "r+b");
	if (!f)
		return FALSE;
	unsigned char v[2] = {be ? 0 : (unsigned char)value, be ? (unsigned char)value : 0};
	gboolean ok = fseeko(f, at, SEEK_SET) == 0 && fwrite(v, 1, 2, f) == 2;
	return fclose(f) == 0 && ok;
}

/* The orientation that shows a picture turned left from how orientation o shows it. */
static const int turned_left[9] = {8, 8, 5, 6, 7, 4, 1, 2, 3};

static gboolean png_deep(const char *path)
{
	guint8 h[26] = {0};
	FILE *f = fopen(path, "rb");
	if (!f)
		return FALSE;
	size_t n = fread(h, 1, sizeof h, f);
	fclose(f);
	return n == sizeof h && !memcmp(h + 12, "IHDR", 4) && h[24] > 8;
}

static gboolean rotate_one(const char *path, const char *type, GError **err)
{
	struct stat st;
	if (stat(path, &st) < 0) {
		int e = errno;
		g_set_error_literal(err, G_IO_ERROR, g_io_error_from_errno(e), g_strerror(e));
		return FALSE;
	}
	char *dir = g_path_get_dirname(path), *base = g_path_get_basename(path);
	char *tmpl = g_strdup_printf("%s/.%s.turning-XXXXXX", dir, base);
	int fd = g_mkstemp_full(tmpl, O_RDWR | O_CLOEXEC, 0600);
	gboolean ok = fd >= 0;
	if (!ok) {
		int e = errno;
		g_set_error(err, G_IO_ERROR, g_io_error_from_errno(e), "A copy couldn’t be made beside it: %s", g_strerror(e));
	} else
		close(fd);
	if (ok && !strcmp(type, "image/jpeg")) {
		int o = CLAMP(media_jpeg_orientation(path, NULL, NULL), 0, 8);
		if (run_jpegtran(path, tmpl, o, "-perfect", NULL)) {
			if (o > 1)
				set_orientation(tmpl, 1);   /* the copy kept the old one: it is upright now */
		} else if (o >= 1) {
			/* Its size isn't a whole number of blocks, so the blocks can't all be moved;
			 * but it says which way up it goes, and that alone changes: nothing lost. */
			GFile *from = g_file_new_for_path(path), *to = g_file_new_for_path(tmpl);
			ok = g_file_copy(from, to, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, err) && set_orientation(tmpl, turned_left[o]);
			g_object_unref(from);
			g_object_unref(to);
		} else
			/* Neither: the part blocks at the edges go, as every lossless turn must. */
			ok = run_jpegtran(path, tmpl, o, "-trim", err);
	} else if (ok) {
		if (png_deep(path)) {
			g_set_error_literal(err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
					    "It has 16 bits a colour, and turning it here would lose half of them.");
			ok = FALSE;
		}
		GdkPixbuf *pb = ok ? gdk_pixbuf_new_from_file(path, err) : NULL;
		GdkPixbuf *r = pb ? gdk_pixbuf_rotate_simple(pb, GDK_PIXBUF_ROTATE_COUNTERCLOCKWISE) : NULL;
		ok = r && gdk_pixbuf_save(r, tmpl, "png", err, NULL);
		g_clear_object(&pb);
		g_clear_object(&r);
	}
	if (ok) {
		chmod(tmpl, st.st_mode & 07777);
		GFile *from = g_file_new_for_path(tmpl), *to = g_file_new_for_path(path);
		ok = g_file_move(from, to, G_FILE_COPY_OVERWRITE | G_FILE_COPY_NO_FALLBACK_FOR_MOVE, NULL, NULL, NULL, err);
		/* A second turn within the same second must still look changed (previews go by
		 * the time to the second). */
		GFileInfo *i = ok ? g_file_query_info(to, G_FILE_ATTRIBUTE_TIME_MODIFIED, 0, NULL, NULL) : NULL;
		if (i && (gint64)g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_TIME_MODIFIED) <= (gint64)st.st_mtime)
			g_file_set_attribute_uint64(to, G_FILE_ATTRIBUTE_TIME_MODIFIED, (guint64)st.st_mtime + 1, 0, NULL, NULL);
		g_clear_object(&i);
		g_object_unref(from);
		g_object_unref(to);
	}
	if (!ok && fd >= 0)
		g_remove(tmpl);   /* only the copy made here */
	g_free(tmpl);
	g_free(dir);
	g_free(base);
	return ok;
}

typedef struct {
	GPtrArray *paths, *types;
	GString *errors;
	GtkWindow *parent;
} Turn;

static void turn_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	(void)c;
	Turn *j = data;
	for (guint i = 0; i < j->paths->len; i++) {
		GError *err = NULL;
		if (!rotate_one(j->paths->pdata[i], j->types->pdata[i], &err)) {
			char *name = g_filename_display_basename(j->paths->pdata[i]);
			g_string_append_printf(j->errors, "%s%s: %s", j->errors->len ? "\n" : "", name, err ? err->message : "");
			g_free(name);
		}
		g_clear_error(&err);
	}
	g_task_return_boolean(t, TRUE);
}

static void turn_done(GObject *src, GAsyncResult *res, gpointer p)
{
	(void)src;
	(void)res;
	Turn *j = p;
	if (j->errors->len)
		show_error(j->parent, "Some pictures couldn’t be turned.", j->errors->str);
	if (j->parent)
		g_object_remove_weak_pointer(G_OBJECT(j->parent), (gpointer *)&j->parent);
	g_ptr_array_unref(j->paths);
	g_ptr_array_unref(j->types);
	g_string_free(j->errors, TRUE);
	g_free(j);
}

/* Entries, as the views give them: only those that can be turned are. */
void ops_rotate_left(GtkWindow *parent, GList *entries)
{
	Turn *j = g_new0(Turn, 1);
	j->paths = g_ptr_array_new_with_free_func(g_free);
	j->types = g_ptr_array_new();
	j->errors = g_string_new(NULL);
	for (GList *l = entries; l; l = l->next) {
		Entry *e = l->data;
		if (!ops_can_rotate(e))
			continue;
		g_ptr_array_add(j->paths, g_file_get_path(e->file));
		g_ptr_array_add(j->types, (gpointer)e->type);
	}
	j->parent = parent;
	if (parent)
		g_object_add_weak_pointer(G_OBJECT(parent), (gpointer *)&j->parent);
	GTask *t = g_task_new(NULL, NULL, turn_done, j);
	g_task_set_task_data(t, j, NULL);
	g_task_run_in_thread(t, turn_thread);
	g_object_unref(t);
}
