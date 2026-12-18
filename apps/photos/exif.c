/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What a picture's head says: a JPEG's EXIF (when it was taken, the camera, its lens and
 * exposure, which way up, where) and its size from its frame header, reading only the
 * segments before the picture itself; a TIFF's the same way; PNG's size from IHDR; other
 * kinds' from gdk-pixbuf. EXIF comes in either byte order (Canon's II, Nikon's MM): each
 * value is read by the order the file says, so it's the same on a G4 as on a PC.
 */
#include "photos.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <string.h>
#include <unistd.h>

static guint16 g16(const guint8 *p, gboolean be)
{
	return be ? (guint16)(p[0] << 8 | p[1]) : (guint16)(p[1] << 8 | p[0]);
}

static guint32 g32(const guint8 *p, gboolean be)
{
	return be ? (guint32)p[0] << 24 | (guint32)p[1] << 16 | (guint32)p[2] << 8 | p[3]
		  : (guint32)p[3] << 24 | (guint32)p[2] << 16 | (guint32)p[1] << 8 | p[0];
}

static gssize read_at(int fd, gint64 at, void *buf, gsize n)
{
	gsize got = 0;
	while (got < n) {
		gssize r = pread(fd, (char *)buf + got, n - got, (off_t)(at + (gint64)got));
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		got += (gsize)r;
	}
	return (gssize)got;
}

gboolean image_is_picture(const char *name)
{
	const char *dot = strrchr(name, '.');
	if (!dot || name[0] == '.')
		return FALSE;
	static const char *const ends[] = {"jpg", "jpeg", "jpe", "png", "gif", "tif", "tiff", "webp", "bmp", NULL};
	for (int i = 0; ends[i]; i++)
		if (!g_ascii_strcasecmp(dot + 1, ends[i]))
			return TRUE;
	return FALSE;
}

/* ---- TIFF's directories ---- */

typedef struct {
	const guint8 *t;       /* the TIFF block */
	gsize n;
	gboolean be;
	gint64 base;           /* where it starts in the file */
} Tiff;

/* An entry's value: inline (four bytes or fewer) or elsewhere in the block. */
static const guint8 *value_at(const Tiff *T, const guint8 *e, gsize want)
{
	guint32 count = g32(e + 4, T->be);
	static const int sizes[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
	guint16 type = g16(e + 2, T->be);
	gsize size = type < G_N_ELEMENTS(sizes) ? (gsize)sizes[type] * count : 0;
	if (size < want || size == 0)
		return NULL;
	if (size <= 4)
		return e + 8;
	guint32 off = g32(e + 8, T->be);
	if (off >= T->n || T->n - off < size)
		return NULL;
	return T->t + off;
}

static void ascii(const Tiff *T, const guint8 *e, char *out, gsize room)
{
	guint32 count = g32(e + 4, T->be);
	if (g16(e + 2, T->be) != 2 || count == 0)
		return;
	const guint8 *v = value_at(T, e, count);
	if (!v)
		return;
	gsize n = MIN((gsize)count, room - 1);
	memcpy(out, v, n);
	out[n] = 0;
	g_strstrip(out);
	if (!g_utf8_validate(out, -1, NULL))
		out[0] = 0;
}

static double rational(const Tiff *T, const guint8 *v)
{
	guint32 a = g32(v, T->be), b = g32(v + 4, T->be);
	return b ? (double)a / b : 0;
}

static double rational_of(const Tiff *T, const guint8 *e, int i)
{
	guint16 type = g16(e + 2, T->be);
	if ((type != 5 && type != 10) || g32(e + 4, T->be) <= (guint32)i)
		return 0;
	const guint8 *v = value_at(T, e, (gsize)(i + 1) * 8);
	return v ? rational(T, v + i * 8) : 0;
}

static guint32 number(const Tiff *T, const guint8 *e)
{
	guint16 type = g16(e + 2, T->be);
	if (type == 3)
		return g16(e + 8, T->be);
	if (type == 4)
		return g32(e + 8, T->be);
	if (type == 1)
		return e[8];
	return 0;
}

/* "2026:12:17 09:41:05", and maybe its offset ("+13:00"): seconds since 1970. */
static gint64 exif_time(const char *s, const char *offset)
{
	int Y, M, D, h, m, sec;
	if (sscanf(s, "%d:%d:%d %d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6 || Y < 1900 || M < 1 || M > 12 || D < 1 || D > 31)
		return 0;
	GTimeZone *tz = NULL;
	int oh, om;
	char sign;
	if (offset && sscanf(offset, "%c%d:%d", &sign, &oh, &om) == 3 && (sign == '+' || sign == '-'))
		tz = g_time_zone_new_offset((sign == '-' ? -1 : 1) * (oh * 3600 + om * 60));
	else
		tz = g_time_zone_new_local();   /* (no zone said: the camera's clock, taken as here) */
	GDateTime *d = g_date_time_new(tz, Y, M, D, h, m, sec);
	g_time_zone_unref(tz);
	if (!d)
		return 0;
	gint64 t = g_date_time_to_unix(d);
	g_date_time_unref(d);
	return t;
}

typedef void (*EntryFn)(const Tiff *T, const guint8 *e, guint16 tag, Exif *x, void *u);

static void walk(const Tiff *T, guint32 off, EntryFn fn, Exif *x, void *u)
{
	if (off < 8 || off + 2 > T->n)
		return;
	int count = g16(T->t + off, T->be);
	for (int i = 0; i < count && off + 2 + (gsize)(i + 1) * 12 <= T->n; i++) {
		const guint8 *e = T->t + off + 2 + i * 12;
		fn(T, e, g16(e, T->be), x, u);
	}
}

typedef struct {
	guint32 exif_ifd, gps_ifd;
	char date[24], original[24], offset[12];
	char lat_ref, lon_ref;
	double lat[3], lon[3];
	gboolean have_lat, have_lon;
	int alt_ref;
} Walk;

static void ifd0(const Tiff *T, const guint8 *e, guint16 tag, Exif *x, void *u)
{
	Walk *w = u;
	switch (tag) {
	case 0x010F: ascii(T, e, x->make, sizeof x->make); break;
	case 0x0110: ascii(T, e, x->model, sizeof x->model); break;
	case 0x0112: {
		int v = (int)number(T, e);
		if (v >= 1 && v <= 8 && g16(e + 2, T->be) == 3) {
			x->orient = v;
			x->orient_at = T->base + (e + 8 - T->t);
			x->orient_be = T->be;
		}
		break;
	}
	case 0x0132: ascii(T, e, w->date, sizeof w->date); break;
	case 0x8769: w->exif_ifd = number(T, e); break;
	case 0x8825: w->gps_ifd = number(T, e); break;
	}
}

static void exif_ifd(const Tiff *T, const guint8 *e, guint16 tag, Exif *x, void *u)
{
	Walk *w = u;
	switch (tag) {
	case 0x829A: x->exposure = rational_of(T, e, 0); break;
	case 0x829D: x->fnumber = rational_of(T, e, 0); break;
	case 0x8827: x->iso = (int)number(T, e); break;
	case 0x9003: ascii(T, e, w->original, sizeof w->original); break;
	case 0x9011: ascii(T, e, w->offset, sizeof w->offset); break;
	case 0x920A: x->focal = rational_of(T, e, 0); break;
	case 0xA002: if (!x->w) x->w = (int)number(T, e); break;
	case 0xA003: if (!x->h) x->h = (int)number(T, e); break;
	case 0xA434: ascii(T, e, x->lens, sizeof x->lens); break;
	}
}

static void gps_ifd(const Tiff *T, const guint8 *e, guint16 tag, Exif *x, void *u)
{
	(void)x;
	Walk *w = u;
	switch (tag) {
	case 1: w->lat_ref = (char)e[8]; break;
	case 3: w->lon_ref = (char)e[8]; break;
	case 2:
	case 4: {
		double *d = tag == 2 ? w->lat : w->lon;
		for (int i = 0; i < 3; i++)
			d[i] = rational_of(T, e, i);
		if (tag == 2)
			w->have_lat = TRUE;
		else
			w->have_lon = TRUE;
		break;
	}
	case 5: w->alt_ref = e[8]; break;
	case 6: x->alt = rational_of(T, e, 0); break;
	}
}

gboolean exif_parse_tiff(const guint8 *t, gsize n, Exif *x, gint64 base)
{
	if (n < 8 || !((t[0] == 'I' && t[1] == 'I') || (t[0] == 'M' && t[1] == 'M')))
		return FALSE;
	Tiff T = {t, n, t[0] == 'M', base};
	if (g16(t + 2, T.be) != 42)
		return FALSE;
	Walk w = {0};
	walk(&T, g32(t + 4, T.be), ifd0, x, &w);
	if (w.exif_ifd)
		walk(&T, w.exif_ifd, exif_ifd, x, &w);
	if (w.gps_ifd)
		walk(&T, w.gps_ifd, gps_ifd, x, &w);
	x->taken = exif_time(*w.original ? w.original : w.date, *w.offset ? w.offset : NULL);
	if (w.have_lat && w.have_lon && (w.lat_ref == 'N' || w.lat_ref == 'S') && (w.lon_ref == 'E' || w.lon_ref == 'W')) {
		x->lat = (w.lat[0] + w.lat[1] / 60 + w.lat[2] / 3600) * (w.lat_ref == 'S' ? -1 : 1);
		x->lon = (w.lon[0] + w.lon[1] / 60 + w.lon[2] / 3600) * (w.lon_ref == 'W' ? -1 : 1);
		x->has_gps = fabs(x->lat) <= 90 && fabs(x->lon) <= 180 && (x->lat != 0 || x->lon != 0);
		if (w.alt_ref == 1)
			x->alt = -x->alt;
	}
	return TRUE;
}

/* ---- The files ---- */

static gboolean jpeg(int fd, Exif *x)
{
	guint8 h[4];
	if (read_at(fd, 0, h, 2) != 2 || h[0] != 0xFF || h[1] != 0xD8)
		return FALSE;
	gint64 at = 2;
	gboolean got_exif = FALSE;
	for (int segs = 0; segs < 64; segs++) {
		if (read_at(fd, at, h, 4) != 4 || h[0] != 0xFF)
			break;
		int marker = h[1];
		if (marker == 0xFF) {   /* (padding) */
			at++;
			continue;
		}
		gsize len = (gsize)(h[2] << 8 | h[3]);
		if (marker == 0xDA || marker == 0xD9 || len < 2)
			break;
		/* A frame header: the stored size. */
		if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
			guint8 s[5];
			if (read_at(fd, at + 4, s, 5) == 5) {
				x->h = s[1] << 8 | s[2];
				x->w = s[3] << 8 | s[4];
			}
			break;
		}
		if (marker == 0xE1 && !got_exif && len > 14) {
			guint8 *b = g_malloc(len - 2);
			if (read_at(fd, at + 4, b, len - 2) == (gssize)(len - 2) && !memcmp(b, "Exif\0\0", 6)) {
				int pw = 0, ph = 0;
				Exif tmp = *x;
				if (exif_parse_tiff(b + 6, len - 8, &tmp, at + 4 + 6)) {
					pw = tmp.w;
					ph = tmp.h;
					*x = tmp;
					x->w = x->h = 0;   /* (the frame header's are the true ones) */
					got_exif = TRUE;
				}
				if (!x->w && pw > 0) {
					x->w = pw;
					x->h = ph;
				}
			}
			g_free(b);
		}
		at += 2 + (gint64)len;
	}
	return x->w > 0 && x->h > 0;
}

gboolean exif_read(const char *path, Exif *x)
{
	memset(x, 0, sizeof *x);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return FALSE;
	guint8 head[32] = {0};
	gssize n = read_at(fd, 0, head, sizeof head);
	gboolean ok = FALSE;
	if (n >= 4 && head[0] == 0xFF && head[1] == 0xD8)
		ok = jpeg(fd, x);
	else if (n >= 24 && !memcmp(head, "\x89PNG\r\n\x1a\n", 8) && !memcmp(head + 12, "IHDR", 4)) {
		x->w = (int)g32(head + 16, TRUE);
		x->h = (int)g32(head + 20, TRUE);
		ok = x->w > 0 && x->h > 0;
	} else if (n >= 8 && ((head[0] == 'I' && head[1] == 'I') || (head[0] == 'M' && head[1] == 'M'))) {
		/* A TIFF is its own EXIF. */
		gsize room = 256 * 1024;
		guint8 *b = g_malloc(room);
		gssize got = read_at(fd, 0, b, room);
		if (got > 8)
			exif_parse_tiff(b, (gsize)got, x, 0);
		g_free(b);
	}
	close(fd);
	if (!ok) {
		int w = 0, h = 0;
		if (gdk_pixbuf_get_file_info(path, &w, &h) && w > 0 && h > 0) {
			x->w = w;
			x->h = h;
			ok = TRUE;
		}
	}
	return ok;
}

/* ---- Words ---- */

char *exif_exposure_words(double s)
{
	if (s <= 0)
		return NULL;
	if (s < 0.5)
		return g_strdup_printf("1/%d s", (int)floor(1 / s + .5));
	return g_strdup_printf("%g s", floor(s * 10 + .5) / 10);
}

char *exif_place_words(double lat, double lon)
{
	char a[G_ASCII_DTOSTR_BUF_SIZE], b[G_ASCII_DTOSTR_BUF_SIZE];
	g_ascii_formatd(a, sizeof a, "%.4f", fabs(lat));
	g_ascii_formatd(b, sizeof b, "%.4f", fabs(lon));
	return g_strdup_printf("%s° %s, %s° %s", a, lat < 0 ? "S" : "N", b, lon < 0 ? "W" : "E");
}

/* The orientation that shows a picture turned left from how orientation o shows it
 * (as Files' ops.c). */
int orient_turned_left(int o)
{
	static const int t[9] = {8, 8, 5, 6, 7, 4, 1, 2, 3};
	return t[CLAMP(o, 0, 8)];
}
