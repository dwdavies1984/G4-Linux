/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Discs in the drive, mounted or not: a video DVD (its ISO 9660 side, which every
 * DVD-Video has beside its UDF, holds a VIDEO_TS folder; its volume name is the label) or
 * an audio CD (the drive says so from the disc's table of contents). Asked for each time
 * the library looks, but the disc itself is read only when the drive says it changed,
 * so a disc isn't spun up over and over.
 */
#include "videos.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/cdrom.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

typedef struct {
	char *dev;
	int kind;
	char *label;
} Seen;

static GPtrArray *seen;        /* Seen, what each drive held when last read */

static void seen_free(Seen *s)
{
	g_free(s->dev);
	g_free(s->label);
	g_free(s);
}

static gboolean read_at(int fd, off_t at, void *buf, size_t n)
{
	return pread(fd, buf, n, at) == (ssize_t)n;
}

static guint32 le32(const guint8 *p)
{
	return (guint32)p[0] | (guint32)p[1] << 8 | (guint32)p[2] << 16 | (guint32)p[3] << 24;
}

/* ISO 9660: the primary volume descriptor (sector 16) gives the label and where the root
 * folder is; the root folder is looked through for VIDEO_TS. */
static gboolean iso_video_ts(int fd, char **label)
{
	guint8 pvd[2048];
	if (!read_at(fd, 16 * 2048, pvd, sizeof pvd) || pvd[0] != 1 || memcmp(pvd + 1, "CD001", 5))
		return FALSE;
	char vol[33];
	memcpy(vol, pvd + 40, 32);
	vol[32] = 0;
	g_strchomp(vol);
	const guint8 *root = pvd + 156;
	guint32 extent = le32(root + 2), size = le32(root + 10);
	if (size == 0 || size > 1024 * 1024)
		return FALSE;
	guint8 *dir = g_malloc(size);
	gboolean found = FALSE;
	if (read_at(fd, (off_t)extent * 2048, dir, size)) {
		for (guint32 p = 0; p + 33 < size;) {
			guint len = dir[p];
			if (len == 0) {
				p = (p / 2048 + 1) * 2048;   /* (records don't cross sectors) */
				continue;
			}
			guint nlen = dir[p + 32];
			if (p + 33 + nlen <= size && nlen >= 8 && !g_ascii_strncasecmp((const char *)dir + p + 33, "VIDEO_TS", 8) &&
			    (dir[p + 25] & 2)) {
				found = TRUE;
				break;
			}
			p += len;
		}
	}
	g_free(dir);
	if (found && label)
		*label = g_strdup(*vol ? vol : "DVD");
	return found;
}

static int read_disc(const char *dev, char **label)
{
	int fd = open(dev, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return DISC_NONE;
	int kind = DISC_NONE;
	int st = ioctl(fd, CDROM_DRIVE_STATUS, CDSL_CURRENT);
	if (st < 0 && errno == ENOTTY) {
		/* (not a drive: a disc's image, read as one) */
		if (iso_video_ts(fd, label))
			kind = DISC_DVD;
	} else if (st == CDS_DISC_OK) {
		int ds = ioctl(fd, CDROM_DISC_STATUS, 0);
		if (ds == CDS_AUDIO || ds == CDS_MIXED) {
			kind = DISC_CD;
			*label = g_strdup("Audio CD");
		} else if (iso_video_ts(fd, label))
			kind = DISC_DVD;
	}
	close(fd);
	return kind;
}

/* Whether the drive's disc changed since it was last asked (the drive keeps count). */
static gboolean changed(const char *dev)
{
	int fd = open(dev, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return TRUE;
	int r = ioctl(fd, CDROM_MEDIA_CHANGED, CDSL_CURRENT);
	close(fd);
	return r != 0;   /* (1: changed; -1: can't say, so read it) */
}

GPtrArray *disc_list(void)
{
	if (!seen)
		seen = g_ptr_array_new_with_free_func((GDestroyNotify)seen_free);
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)disc_free);
	const char *test = g_getenv("G4_VIDEOS_DRIVES");   /* (the tests': devices, by colons) */
	g_auto(GStrv) devs = test ? g_strsplit(test, ":", -1) : g_strsplit("/dev/sr0:/dev/sr1", ":", -1);
	for (int i = 0; devs[i]; i++) {
		if (!*devs[i] || !g_file_test(devs[i], G_FILE_TEST_EXISTS))
			continue;
		Seen *s = NULL;
		for (guint k = 0; k < seen->len; k++)
			if (!strcmp(((Seen *)seen->pdata[k])->dev, devs[i]))
				s = seen->pdata[k];
		if (!s || changed(devs[i])) {
			if (!s) {
				s = g_new0(Seen, 1);
				s->dev = g_strdup(devs[i]);
				g_ptr_array_add(seen, s);
			}
			g_clear_pointer(&s->label, g_free);
			s->kind = read_disc(devs[i], &s->label);
		}
		if (s->kind != DISC_NONE) {
			Disc *d = g_new0(Disc, 1);
			d->dev = g_strdup(s->dev);
			d->kind = s->kind;
			d->label = g_strdup(s->label);
			g_ptr_array_add(out, d);
		}
	}
	return out;
}

void disc_free(Disc *d)
{
	if (d) {
		g_free(d->dev);
		g_free(d->label);
		g_free(d);
	}
}

/* A DVD's label, for a player's title ("TGIS2_D1" -> "TGIS2 D1"). */
char *disc_title(const char *dev)
{
	g_autoptr(GPtrArray) all = disc_list();
	for (guint i = 0; i < all->len; i++) {
		Disc *d = all->pdata[i];
		if (!strcmp(d->dev, dev))
			return g_strdelimit(g_strdup(d->label), "_", ' ');
	}
	return NULL;
}
