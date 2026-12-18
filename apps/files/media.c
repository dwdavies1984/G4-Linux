/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What's in a file, cheaply: a picture's size from its header, and a song's or film's
 * length from the few bytes that say it (FLAC's STREAMINFO, an MP3's Xing header or
 * its bit rate, Ogg's last page, MP4's mvhd, Matroska's Info, AVI's avih, WAV's data
 * size). Anything else asks ffprobe, if it is there. The preview pane calls these in
 * a thread; none of them reads more than a little of the file.
 */
#include "files.h"
#include <fcntl.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define HEAD 65536

static gsize read_at(int fd, goffset off, guint8 *buf, gsize n)
{
	ssize_t r = pread(fd, buf, n, off);
	return r > 0 ? (gsize)r : 0;
}

static guint32 be32(const guint8 *p) { return (guint32)p[0] << 24 | (guint32)p[1] << 16 | (guint32)p[2] << 8 | p[3]; }
static guint32 le32(const guint8 *p) { return (guint32)p[3] << 24 | (guint32)p[2] << 16 | (guint32)p[1] << 8 | p[0]; }
static guint16 le16(const guint8 *p) { return (guint16)(p[1] << 8 | p[0]); }
static guint64 be64(const guint8 *p) { return (guint64)be32(p) << 32 | be32(p + 4); }
static guint64 le64(const guint8 *p) { return (guint64)le32(p + 4) << 32 | le32(p); }

/* ---- A JPEG's EXIF orientation (1 to 8; 0: none), and where its value is ---- */

int media_jpeg_orientation(const char *path, goffset *where, gboolean *big_endian);
int media_jpeg_orientation(const char *path, goffset *where, gboolean *big_endian)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	guint8 *b = g_malloc(HEAD);
	gsize n = read_at(fd, 0, b, HEAD);
	close(fd);
	int result = 0;
	if (n < 4 || b[0] != 0xff || b[1] != 0xd8)
		goto out;
	gsize p = 2;
	while (p + 4 <= n && b[p] == 0xff) {
		int marker = b[p + 1];
		gsize len = (gsize)(b[p + 2] << 8 | b[p + 3]);
		if (marker == 0xda || marker == 0xd9 || len < 2)
			break;
		if (marker == 0xe1 && p + 4 + 14 <= n && !memcmp(b + p + 4, "Exif\0\0", 6)) {
			gsize t = p + 10;   /* the TIFF header */
			gsize end = MIN(n, p + 2 + len);
			if (t + 8 > end)
				break;
			gboolean be = b[t] == 'M';
			guint32 ifd = be ? be32(b + t + 4) : le32(b + t + 4);
			gsize q = t + ifd;
			if (q + 2 > end)
				break;
			int count = be ? (b[q] << 8 | b[q + 1]) : le16(b + q);
			for (int i = 0; i < count && q + 2 + (i + 1) * 12 <= end; i++) {
				const guint8 *e = b + q + 2 + i * 12;
				int tag = be ? (e[0] << 8 | e[1]) : le16(e);
				if (tag == 0x0112) {
					int v = be ? (e[8] << 8 | e[9]) : le16(e + 8);
					if (v >= 1 && v <= 8) {
						result = v;
						if (where)
							*where = (goffset)(e + 8 - b);
						if (big_endian)
							*big_endian = be;
					}
					break;
				}
			}
			break;
		}
		p += 2 + len;
	}
out:
	g_free(b);
	return result;
}

gboolean media_dimensions(const char *path, const char *type, int *w, int *h)
{
	if (!path || !type || !g_str_has_prefix(type, "image/"))
		return FALSE;
	int pw = 0, ph = 0;
	if (!gdk_pixbuf_get_file_info(path, &pw, &ph) || pw <= 0 || ph <= 0)
		return FALSE;
	if (!strcmp(type, "image/jpeg") && media_jpeg_orientation(path, NULL, NULL) >= 5) {
		int t = pw;   /* turned a quarter: as it is shown */
		pw = ph;
		ph = t;
	}
	*w = pw;
	*h = ph;
	return TRUE;
}

gboolean media_is_timed(const char *type)
{
	return type && (g_str_has_prefix(type, "audio/") || g_str_has_prefix(type, "video/") || strstr(type, "ogg") != NULL);
}

/* ---- Lengths ---- */

static gint64 flac_ms(const guint8 *b, gsize n)
{
	gsize p = 0;
	if (n >= 10 && !memcmp(b, "ID3", 3))
		p = 10 + ((b[6] & 127) << 21 | (b[7] & 127) << 14 | (b[8] & 127) << 7 | (b[9] & 127));
	if (p + 4 + 4 + 18 > n || memcmp(b + p, "fLaC", 4))
		return -1;
	const guint8 *s = b + p + 8;   /* STREAMINFO */
	guint32 rate = (guint32)s[10] << 12 | (guint32)s[11] << 4 | s[12] >> 4;
	guint64 samples = (guint64)(s[13] & 15) << 32 | be32(s + 14);
	return rate && samples ? (gint64)(samples * 1000 / rate) : -1;
}

static gint64 wav_ms(const guint8 *b, gsize n, goffset size)
{
	if (n < 12 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4))
		return -1;
	guint32 byterate = 0;
	for (gsize p = 12; p + 8 <= n;) {
		guint32 len = le32(b + p + 4);
		if (!memcmp(b + p, "fmt ", 4) && p + 16 <= n)
			byterate = le32(b + p + 16);
		else if (!memcmp(b + p, "data", 4) && byterate) {
			guint64 data = MIN((guint64)len, (guint64)(size - (goffset)p - 8));
			return (gint64)(data * 1000 / byterate);
		}
		p += 8 + len + (len & 1);
	}
	return -1;
}

static gint64 avi_ms(const guint8 *b, gsize n)
{
	if (n < 12 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "AVI ", 4))
		return -1;
	const guint8 *h = memmem(b, n, "avih", 4);
	if (!h || h + 8 + 20 > b + n)
		return -1;
	guint32 us = le32(h + 8), frames = le32(h + 8 + 16);
	return us && frames ? (gint64)((guint64)us * frames / 1000) : -1;
}

static const int mp3_rates[3][4] = {{44100, 48000, 32000, 0}, {22050, 24000, 16000, 0}, {11025, 12000, 8000, 0}};
static const int mp3_kbps[2][3][16] = {
	{{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 0},
	 {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0},
	 {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0}},
	{{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256, 0},
	 {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},
	 {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0}}};

static gint64 mp3_ms(const guint8 *b, gsize n, goffset size)
{
	gsize p = 0;
	if (n >= 10 && !memcmp(b, "ID3", 3))
		p = 10 + ((b[6] & 127) << 21 | (b[7] & 127) << 14 | (b[8] & 127) << 7 | (b[9] & 127));
	/* The first frame: 11 bits set, then version, layer, bit rate, sample rate. */
	for (; p + 4 <= n; p++) {
		if (b[p] != 0xff || (b[p + 1] & 0xe0) != 0xe0)
			continue;
		int ver = (b[p + 1] >> 3) & 3, layer = (b[p + 1] >> 1) & 3, bri = b[p + 2] >> 4, sri = (b[p + 2] >> 2) & 3;
		if (ver == 1 || layer == 0 || bri == 0 || bri == 15 || sri == 3)
			continue;
		int vi = ver == 3 ? 0 : ver == 2 ? 1 : 2;   /* MPEG 1, 2, 2.5 */
		int li = 3 - layer;                         /* Layer I, II, III */
		int rate = mp3_rates[vi][sri], kbps = mp3_kbps[vi ? 1 : 0][li][bri];
		int mono = (b[p + 3] >> 6) == 3;
		int spf = li == 0 ? 384 : (li == 2 && vi) ? 576 : 1152;
		/* A Xing or Info header (variable bit rate) gives the number of frames. */
		gsize side = vi == 0 ? (mono ? 17 : 32) : (mono ? 9 : 17);
		gsize x = p + 4 + side;
		if (x + 12 <= n && (!memcmp(b + x, "Xing", 4) || !memcmp(b + x, "Info", 4)) && (be32(b + x + 4) & 1)) {
			guint32 frames = be32(b + x + 8);
			return frames ? (gint64)((guint64)frames * spf * 1000 / rate) : -1;
		}
		if (p + 4 + 32 + 18 <= n && !memcmp(b + p + 4 + 32, "VBRI", 4)) {
			guint32 frames = be32(b + p + 4 + 32 + 14);
			return frames ? (gint64)((guint64)frames * spf * 1000 / rate) : -1;
		}
		/* Otherwise a constant bit rate: its length follows from the file's. */
		return kbps ? (gint64)((guint64)(size - (goffset)p) * 8 / kbps) : -1;
	}
	return -1;
}

static gint64 ogg_ms(int fd, const guint8 *b, gsize n, goffset size)
{
	if (n < 64 || memcmp(b, "OggS", 4))
		return -1;
	const guint8 *pkt = b + 27 + b[26];   /* after the segment table */
	if (pkt + 20 > b + n)
		return -1;
	guint32 rate = 0;
	guint64 skip = 0;
	if (!memcmp(pkt, "\x01vorbis", 7))
		rate = le32(pkt + 12);
	else if (!memcmp(pkt, "OpusHead", 8)) {
		rate = 48000;
		skip = le16(pkt + 10);
	} else if (!memcmp(pkt, "\x7f" "FLAC", 5) && pkt + 9 + 8 + 18 <= b + n) {
		const guint8 *s = pkt + 9 + 8;
		rate = (guint32)s[10] << 12 | (guint32)s[11] << 4 | s[12] >> 4;
	}
	if (!rate)
		return -1;
	/* The last page's granule position is the number of samples. */
	gsize tail = (gsize)MIN((goffset)HEAD, size);
	guint8 *t = g_malloc(tail);
	gsize got = read_at(fd, size - (goffset)tail, t, tail);
	gint64 ms = -1;
	for (gssize i = (gssize)got - 14; i >= 0; i--)
		if (!memcmp(t + i, "OggS", 4)) {
			guint64 g = le64(t + i + 6);
			if (g != G_MAXUINT64 && g > skip)
				ms = (gint64)((g - skip) * 1000 / rate);
			break;
		}
	g_free(t);
	return ms;
}

/* MP4, M4A, MOV: the movie header (mvhd) inside moov, which may be at the file's end. */
static gint64 mp4_ms(int fd, goffset size)
{
	guint8 h[16];
	goffset p = 0;
	for (int boxes = 0; p + 8 <= size && boxes < 64; boxes++) {
		if (read_at(fd, p, h, 16) < 8)
			return -1;
		guint64 len = be32(h);
		gsize hdr = 8;
		if (len == 1) {
			len = be64(h + 8);
			hdr = 16;
		} else if (len == 0)
			len = (guint64)(size - p);
		if (len < hdr)
			return -1;
		if (!memcmp(h + 4, "moov", 4)) {
			gsize ml = (gsize)MIN(len, (guint64)4 * 1024 * 1024);
			guint8 *m = g_malloc(ml);
			gsize got = read_at(fd, p, m, ml);
			gint64 ms = -1;
			for (gsize q = hdr; q + 8 <= got;) {
				guint32 bl = be32(m + q);
				if (bl < 8)
					break;
				if (!memcmp(m + q + 4, "mvhd", 4) && q + 32 <= got) {
					const guint8 *v = m + q + 8;
					guint32 scale;
					guint64 dur;
					if (v[0] == 1) {
						scale = be32(v + 20);
						dur = be64(v + 24);
					} else {
						scale = be32(v + 12);
						dur = be32(v + 16);
					}
					if (scale)
						ms = (gint64)(dur * 1000 / scale);
					break;
				}
				q += bl;
			}
			g_free(m);
			return ms;
		}
		p += (goffset)len;
	}
	return -1;
}

/* Matroska and WebM: Segment > Info > Duration (a float, in TimecodeScale steps). */
static guint64 ebml_num(const guint8 *b, gsize n, gsize *p, gboolean keep_marker, int *width)
{
	if (*p >= n)
		return 0;
	int w = 1;
	guint8 first = b[*p];
	while (w <= 8 && !(first & (0x80 >> (w - 1))))
		w++;
	if (w > 8 || *p + w > n)
		return 0;
	guint64 v = keep_marker ? first : (first & (0xff >> w));
	for (int i = 1; i < w; i++)
		v = v << 8 | b[*p + i];
	*p += w;
	if (width)
		*width = w;
	return v;
}

static gint64 mkv_ms(const guint8 *b, gsize n)
{
	if (n < 4 || be32(b) != 0x1a45dfa3)
		return -1;
	gsize p = 0;
	guint64 scale = 1000000;
	double dur = -1;
	int depth_guard = 0;
	while (p < n && depth_guard++ < 4096) {
		guint64 id = ebml_num(b, n, &p, TRUE, NULL);
		int w = 0;
		guint64 len = ebml_num(b, n, &p, FALSE, &w);
		gboolean unknown = len == ((guint64)1 << (7 * w)) - 1;
		if (!id)
			break;
		/* Into the containers that lead to Info; over everything else. */
		if (id == 0x18538067 || id == 0x1549a966)
			continue;
		if (id == 0x2ad7b1 && p + len <= n) {
			scale = 0;
			for (guint64 i = 0; i < len; i++)
				scale = scale << 8 | b[p + i];
		} else if (id == 0x4489 && p + len <= n) {
			if (len == 4) {
				union { guint32 u; float f; } x = {be32(b + p)};
				dur = x.f;
			} else if (len == 8) {
				union { guint64 u; double d; } x = {be64(b + p)};
				dur = x.d;
			}
		} else if (id == 0x1f43b675)   /* the first Cluster: Info has been passed */
			break;
		if (unknown)
			break;
		p += (gsize)len;
	}
	return dur >= 0 && scale ? (gint64)(dur * (double)scale / 1e6) : -1;
}

static gint64 ffprobe_ms(const char *path)
{
	static int have = -1;
	if (have < 0) {
		char *p = g_find_program_in_path("ffprobe");
		have = p != NULL;
		g_free(p);
	}
	if (!have)
		return -1;
	char *t = g_find_program_in_path("timeout");
	const char *argv[] = {t ? t : "ffprobe", t ? "5" : NULL, "ffprobe", "-v", "error", "-show_entries", "format=duration",
			      "-of", "default=nw=1:nk=1", path, NULL};
	char **args = (char **)(t ? argv : argv + 2);
	char *out = NULL;
	int status = -1;
	gint64 ms = -1;
	if (g_spawn_sync(NULL, args, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL, &status, NULL) &&
	    g_spawn_check_wait_status(status, NULL) && out) {
		double d = g_ascii_strtod(out, NULL);
		if (d > 0 && isfinite(d))
			ms = (gint64)(d * 1000);
	}
	g_free(out);
	g_free(t);
	return ms;
}

gint64 media_duration_ms(const char *path, const char *type)
{
	if (!path || !media_is_timed(type))
		return -1;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	struct stat st;
	if (fstat(fd, &st) < 0 || st.st_size < 16) {
		close(fd);
		return -1;
	}
	guint8 *b = g_malloc(HEAD);
	gsize n = read_at(fd, 0, b, HEAD);
	gint64 ms = -1;
	if (n >= 12) {
		if (!memcmp(b, "fLaC", 4) || (!memcmp(b, "ID3", 3) && strstr(type, "flac")))
			ms = flac_ms(b, n);
		else if (!memcmp(b, "RIFF", 4))
			ms = !memcmp(b + 8, "AVI ", 4) ? avi_ms(b, n) : wav_ms(b, n, st.st_size);
		else if (!memcmp(b, "OggS", 4))
			ms = ogg_ms(fd, b, n, st.st_size);
		else if (!memcmp(b + 4, "ftyp", 4) || !memcmp(b + 4, "moov", 4) || !memcmp(b + 4, "mdat", 4) || !memcmp(b + 4, "wide", 4))
			ms = mp4_ms(fd, st.st_size);
		else if (be32(b) == 0x1a45dfa3)
			ms = mkv_ms(b, n);
		else if (!strcmp(type, "audio/mpeg") || !memcmp(b, "ID3", 3) || (b[0] == 0xff && (b[1] & 0xe0) == 0xe0))
			ms = mp3_ms(b, n, st.st_size);
	}
	g_free(b);
	close(fd);
	if (ms < 0)
		ms = ffprobe_ms(path);
	return ms;
}
