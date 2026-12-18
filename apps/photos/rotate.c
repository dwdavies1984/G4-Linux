/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Turning a photo a quarter to the left, losing nothing, as Files does (apps/files/ops.c):
 *  - a JPEG by jpegtran, which moves its compressed blocks without decoding them; its
 *    EXIF orientation is taken into account, then set upright. One whose size isn't a
 *    whole number of blocks has only its EXIF orientation changed, if it has one;
 *    otherwise the part blocks at its edges go (jpegtran -trim), as any lossless turn's
 *    must;
 *  - a PNG of 8 bits a colour by gdk-pixbuf, which keeps every pixel.
 * Either is written beside the original and moved over it only once it's complete.
 */
#include "photos.h"

#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* What jpegtran must do so the photo, as shown, turns left and needs no orientation any
 * more: by the EXIF orientation it had (1 to 8). (Files' table.) */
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
	Exif x;
	if (!exif_read(path, &x) || x.orient < 1 || x.orient_at <= 0)
		return FALSE;
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return FALSE;
	unsigned char v[2] = {x.orient_be ? 0 : (unsigned char)value, x.orient_be ? (unsigned char)value : 0};
	gboolean ok = pwrite(fd, v, 2, (off_t)x.orient_at) == 2;
	return close(fd) == 0 && ok;
}

static gboolean is_jpeg_name(const char *path)
{
	const char *dot = strrchr(path, '.');
	return dot && (!g_ascii_strcasecmp(dot, ".jpg") || !g_ascii_strcasecmp(dot, ".jpeg") || !g_ascii_strcasecmp(dot, ".jpe"));
}

static gboolean is_png_name(const char *path)
{
	const char *dot = strrchr(path, '.');
	return dot && !g_ascii_strcasecmp(dot, ".png");
}

gboolean can_rotate(const Photo *p)
{
	if (!p || p->trash || access(p->path, W_OK) != 0)
		return FALSE;
	if (is_jpeg_name(p->path)) {
		g_autofree char *jt = g_find_program_in_path("jpegtran");
		return jt != NULL;
	}
	return is_png_name(p->path);
}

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

/* (any thread) */
gboolean rotate_file(const char *path, GError **err)
{
	struct stat st;
	if (stat(path, &st) < 0) {
		int e = errno;
		g_set_error_literal(err, G_IO_ERROR, g_io_error_from_errno(e), g_strerror(e));
		return FALSE;
	}
	g_autofree char *dir = g_path_get_dirname(path), *base = g_path_get_basename(path);
	g_autofree char *tmpl = g_strdup_printf("%s/.%s.turning-XXXXXX", dir, base);
	int fd = g_mkstemp_full(tmpl, O_RDWR | O_CLOEXEC, 0600);
	gboolean ok = fd >= 0;
	if (!ok) {
		int e = errno;
		g_set_error(err, G_IO_ERROR, g_io_error_from_errno(e), "A copy couldn’t be made beside it: %s", g_strerror(e));
		return FALSE;
	}
	close(fd);
	if (is_jpeg_name(path)) {
		Exif x;
		int o = exif_read(path, &x) ? CLAMP(x.orient, 0, 8) : 0;
		if (run_jpegtran(path, tmpl, o, "-perfect", NULL)) {
			if (o > 1)
				set_orientation(tmpl, 1);   /* the copy kept the old one: it's upright now */
		} else if (o >= 1) {
			/* Its size isn't a whole number of blocks, so they can't all be moved; but it
			 * says which way up it goes, and that alone changes: nothing lost. */
			GFile *from = g_file_new_for_path(path), *to = g_file_new_for_path(tmpl);
			ok = g_file_copy(from, to, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, err) && set_orientation(tmpl, orient_turned_left(o));
			g_object_unref(from);
			g_object_unref(to);
		} else
			ok = run_jpegtran(path, tmpl, o, "-trim", err);
	} else {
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
		/* A second turn within the same second must still look changed (thumbnails go
		 * by the time to the second). */
		struct stat now;
		if (ok && stat(path, &now) == 0 && now.st_mtime <= st.st_mtime)
			g_file_set_attribute_uint64(to, G_FILE_ATTRIBUTE_TIME_MODIFIED, (guint64)st.st_mtime + 1, 0, NULL, NULL);
		g_object_unref(from);
		g_object_unref(to);
	}
	if (!ok)
		g_remove(tmpl);   /* only the copy made here */
	return ok;
}

/* (the window's thread) */
gboolean rotate_left(Photo *p, GError **err)
{
	if (!rotate_file(p->path, err))
		return FALSE;
	thumbs_forget_photo(p);
	db_update_after_turn(p);
	return TRUE;
}
