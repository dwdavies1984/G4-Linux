/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The classic Mac's archives and disk images, for Archive Utility (see macarc.h).
 *
 * The containers are read from their published descriptions (BinHex 4.0,
 * MacBinary II and III, AppleSingle/AppleDouble, Inside Macintosh's HFS) and, for
 * StuffIt and Compact Pro, the way XADMaster (The Unarchiver) reads them. The
 * decompressors are in macdecomp.c. Everything here distrusts the file: every
 * length is checked against what is really there before it is used. */
#define _GNU_SOURCE
#include "macarc.h"
#include "macdecomp.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_FORK (1u << 30)     /* no fork of a classic Mac file comes near this */
#define MAX_DEPTH 4             /* an archive inside a wrapper inside ... */
#define MAX_FOLDERS 64          /* folders inside folders */

static inline uint16_t be16(const uint8_t *p)
{
	return (uint16_t)(p[0] << 8 | p[1]);
}

static inline uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline void put16(uint8_t *p, uint16_t v)
{
	p[0] = v >> 8;
	p[1] = v;
}

static inline void put32(uint8_t *p, uint32_t v)
{
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
}

/* ---- The job ---- */

typedef struct {
	char *path;
	uint32_t mtime;
} DirTime;

typedef struct {
	const MacArcHooks *h;
	guint64 done, total;
	GPtrArray *failed;          /* the names of things that couldn't be read */
	int locked;                 /* things skipped for having a password */
	int sitx;                   /* StuffIt X archives found inside wrappers */
	char *reason;               /* why it failed outright */
	gboolean stop;
	int depth;
	int written;
	GArray *dirtimes;           /* DirTime: set once their contents are in */
} Ctx;

/* What the Finder knows about a file. */
typedef struct {
	uint8_t finfo[16];          /* type, creator, flags, location, folder */
	uint8_t fxinfo[16];
	uint32_t mtime;             /* seconds since 1904, local time; 0: unknown */
} Meta;

static gboolean is_stopped(Ctx *c)
{
	if (!c->stop && c->h && c->h->stopped && c->h->stopped(c->h->data))
		c->stop = TRUE;
	return c->stop;
}

static void note(Ctx *c, const char *name)
{
	if (c->h && c->h->note)
		c->h->note(c->h->data, name);
}

static void advance(Ctx *c, guint64 n)
{
	c->done += n;
	if (c->h && c->h->progress)
		c->h->progress(c->h->data, c->done, c->total);
}

static void fail(Ctx *c, const char *name)
{
	g_ptr_array_add(c->failed, g_strdup(name));
}

static void disk_failure(Ctx *c, int err)
{
	if (!c->reason)
		c->reason = g_strdup_printf("Its contents couldn't be written: %s.", g_strerror(err));
}

/* ---- Names and times ---- */

/* A Mac name (Mac OS Roman) as a Linux one: UTF-8, composed, "/" as ":" (as macOS
 * shows them), no control characters but the Return of "Icon\r", never "." or "..". */
static char *mac_name(const uint8_t *raw, size_t n)
{
	char *s = n ? g_convert((const char *)raw, n, "UTF-8", "MACINTOSH", NULL, NULL, NULL) : NULL;
	if (!s)
		s = g_utf8_make_valid((const char *)raw, n);
	char *name = g_utf8_normalize(s, -1, G_NORMALIZE_DEFAULT_COMPOSE);
	g_free(s);
	if (!name)
		name = g_strdup("");
	for (char *p = name; *p; p++) {
		if (*p == '/')
			*p = ':';
		else if ((unsigned char)*p < 0x20 && *p != '\r')
			*p = '_';
	}
	if (!name[0] || !strcmp(name, ".") || !strcmp(name, "..")) {
		g_free(name);
		name = g_strdup("Untitled");
	}
	return name;
}

/* Seconds since 1904 in local time, as Unix time. */
static time_t mac_time(uint32_t t)
{
	if (!t)
		return 0;
	time_t u = (time_t)t - (time_t)2082844800;
	struct tm tm;
	if (!gmtime_r(&u, &tm))
		return 0;
	tm.tm_isdst = -1;
	return mktime(&tm);
}

static void set_mtime(const char *path, uint32_t t)
{
	time_t u = mac_time(t);
	if (u <= 0)
		return;
	struct timespec ts[2] = {{u, 0}, {u, 0}};
	utimensat(AT_FDCWD, path, ts, AT_SYMLINK_NOFOLLOW);
}

static gboolean taken(const char *dir, const char *name)
{
	g_autofree char *path = g_build_filename(dir, name, NULL);
	g_autofree char *ad_name = g_strconcat("._", name, NULL);
	g_autofree char *ad = g_build_filename(dir, ad_name, NULL);
	struct stat st;
	return lstat(path, &st) == 0 || lstat(ad, &st) == 0;
}

/* NAME, or "NAME 2" (before any extension) and on, whichever is free in DIR. */
static char *free_name(const char *dir, const char *name)
{
	if (!taken(dir, name))
		return g_strdup(name);
	const char *dot = strrchr(name, '.');
	if (!dot || dot == name || strlen(dot) > 6)
		dot = name + strlen(name);
	for (int n = 2; n < 100000; n++) {
		char *s = g_strdup_printf("%.*s %d%s", (int)(dot - name), name, n, dot);
		if (!taken(dir, s))
			return s;
		g_free(s);
	}
	return NULL;
}

static gboolean write_all(int fd, const uint8_t *p, size_t n)
{
	while (n) {
		ssize_t w = write(fd, p, n > (1 << 20) ? 1 << 20 : n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return FALSE;
		}
		p += w;
		n -= w;
	}
	return TRUE;
}

/* ---- AppleDouble: the "._" file beside each file that has more than data ---- */

static gboolean meta_matters(const Meta *m)
{
	for (int i = 0; i < 10; i++)        /* type, creator, flags */
		if (m->finfo[i])
			return TRUE;
	return FALSE;
}

static gboolean write_appledouble(const char *path, const Meta *m, const uint8_t *rsrc, size_t rlen)
{
	int n = rlen ? 2 : 1;
	uint32_t hdr = 26 + 12 * n;
	uint8_t h[26 + 24] = {0};
	put32(h, 0x00051607);               /* AppleDouble */
	put32(h + 4, 0x00020000);           /* version 2; 16 bytes of filler follow */
	put16(h + 24, n);
	put32(h + 26, 9);                   /* Finder info */
	put32(h + 30, hdr);
	put32(h + 34, 32);
	if (rlen) {
		put32(h + 38, 2);           /* resource fork */
		put32(h + 42, hdr + 32);
		put32(h + 46, rlen);
	}
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
	if (fd < 0)
		return FALSE;
	gboolean ok = write_all(fd, h, hdr) && write_all(fd, m->finfo, 16) && write_all(fd, m->fxinfo, 16) &&
		      (!rlen || write_all(fd, rsrc, rlen));
	if (close(fd) != 0)
		ok = FALSE;
	return ok;
}

/* ---- Writing what comes out ---- */

/* A file, both forks in memory. */
static gboolean put_file(Ctx *c, const char *dir, const char *name, const Meta *m, const uint8_t *data,
			 size_t dlen, const uint8_t *rsrc, size_t rlen)
{
	g_autofree char *leaf = free_name(dir, name);
	if (!leaf) {
		disk_failure(c, EEXIST);
		return FALSE;
	}
	g_autofree char *path = g_build_filename(dir, leaf, NULL);
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
	if (fd < 0) {
		disk_failure(c, errno);
		return FALSE;
	}
	gboolean ok = write_all(fd, data, dlen);
	int err = errno;
	if (close(fd) != 0 && ok) {
		ok = FALSE;
		err = errno;
	}
	if (ok && (rlen || meta_matters(m))) {
		g_autofree char *ad_name = g_strconcat("._", leaf, NULL);
		g_autofree char *ad = g_build_filename(dir, ad_name, NULL);
		ok = write_appledouble(ad, m, rsrc, rlen);
		err = errno;
		if (ok)
			set_mtime(ad, m->mtime);
	}
	if (!ok) {
		disk_failure(c, err);
		return FALSE;
	}
	set_mtime(path, m->mtime);
	c->written++;
	return TRUE;
}

/* A folder; its path (newly allocated), or NULL. */
static char *put_dir(Ctx *c, const char *parent, const char *name, uint32_t mtime)
{
	g_autofree char *leaf = free_name(parent, name);
	if (!leaf) {
		disk_failure(c, EEXIST);
		return NULL;
	}
	char *path = g_build_filename(parent, leaf, NULL);
	if (mkdir(path, 0777) != 0) {
		disk_failure(c, errno);
		g_free(path);
		return NULL;
	}
	if (mtime) {
		DirTime dt = {g_strdup(path), mtime};
		g_array_append_val(c->dirtimes, dt);
	}
	c->written++;
	return path;
}

/* ---- What a buffer holds ---- */

typedef enum { K_NONE, K_SIT, K_SIT5, K_SITX, K_CPT, K_BINHEX, K_MACBINARY, K_APPLESINGLE, K_DISK } Kind;

static gboolean is_sit(const uint8_t *p, size_t n)
{
	if (n < 22 || be32(p + 10) != 0x724c6175)       /* "rLau" */
		return FALSE;
	if (!memcmp(p, "SIT!", 4))
		return TRUE;
	if (p[0] == 'S' && p[1] == 'T') {               /* StuffIt's installers and versions */
		if (p[2] == 'i' && (p[3] == 'n' || g_ascii_isdigit(p[3])))
			return TRUE;
		if (g_ascii_isdigit(p[2]) && g_ascii_isdigit(p[3]))
			return TRUE;
	}
	return FALSE;
}

static gboolean is_sit5(const uint8_t *p, size_t n)
{
	static const char pattern[] =
		"StuffIt (c)1997-\xFF\xFF\xFF\xFF Aladdin Systems, Inc., http://www.aladdinsys.com/StuffIt/\x0d\x0a";
	size_t len = sizeof pattern - 1;
	if (n < 100)
		return FALSE;
	for (size_t i = 0; i < len; i++)
		if ((uint8_t)pattern[i] != 0xFF && p[i] != (uint8_t)pattern[i])
			return FALSE;
	return TRUE;
}

static gboolean is_sitx(const uint8_t *p, size_t n)
{
	return n >= 8 && (!memcmp(p, "StuffIt!", 8) || !memcmp(p, "StuffIt?", 8));
}

/* Compact Pro: a 1, then where its directory is; the directory's CRC-32 must match. */
static gboolean is_cpt(const uint8_t *p, size_t n)
{
	if (n < 8 || p[0] != 1)
		return FALSE;
	uint32_t off = be32(p + 4);
	if (off < 8 || (uint64_t)off + 7 > n)
		return FALSE;
	uint32_t want = be32(p + off);
	size_t at = off + 4;
	int entries = be16(p + at);
	size_t start = at;
	at += 3 + p[at + 2];
	for (int i = 0; i < entries; i++) {
		if (at >= n)
			return FALSE;
		int len = p[at];
		at += 1 + (len & 0x7f) + ((len & 0x80) ? 2 : 45);
		if (at > n)
			return FALSE;
	}
	return crc32_ieee(0, p + start, at - start) == (uint32_t)~want;
}

/* MacBinary: 0 if not, else its version (1, 2 or 3). */
static int macbinary_version(const uint8_t *p, size_t n)
{
	if (n < 128 || p[0] != 0 || p[74] != 0 || p[1] < 1 || p[1] > 63)
		return 0;
	uint32_t dlen = be32(p + 83), rlen = be32(p + 87);
	if (dlen > MAX_FORK || rlen > MAX_FORK)
		return 0;
	size_t sec = (p[122] >= 129) ? be16(p + 120) : 0;
	uint64_t need = 128 + ((sec + 127) & ~(size_t)127) + (((uint64_t)dlen + 127) & ~(uint64_t)127) + rlen;
	if (need > n + 127)                 /* the last fork's padding may be missing */
		return 0;
	if (crc16_xmodem(0, p, 124) == be16(p + 124) && p[82] == 0)
		return !memcmp(p + 102, "mBIN", 4) ? 3 : 2;
	/* MacBinary I: no CRC; the bytes after the header's fields are zero. */
	if (p[82] != 0)
		return 0;
	for (int i = 99; i < 128; i++)
		if (p[i])
			return 0;
	for (int i = 0; i < p[1]; i++)
		if (p[2 + i] < 0x20)
			return 0;
	return 1;
}

static gboolean is_applesingle(const uint8_t *p, size_t n)
{
	return n >= 26 && be32(p) == 0x00051600 && (be32(p + 4) == 0x00020000 || be32(p + 4) == 0x00010000);
}

static const char HQX[] = "!\"#$%&'()*+,-012345689@ABCDEFGHIJKLMNPQRSTUVXYZ[`abcdefhijklmpqr";

/* Where BinHex's encoded part begins (after its opening colon), or 0. */
static size_t binhex_start(const uint8_t *p, size_t n)
{
	static const char marker[] = "(This file must be converted with BinHex";
	size_t limit = MIN(n, (size_t)1 << 20);
	const uint8_t *m = memmem(p, limit, marker, sizeof marker - 1);
	if (m) {
		const uint8_t *eol = m;
		while ((size_t)(eol - p) < n && *eol != '\r' && *eol != '\n')
			eol++;
		while ((size_t)(eol - p) < n && *eol != ':')
			eol++;
		return (size_t)(eol - p) < n ? (size_t)(eol - p) + 1 : 0;
	}
	/* No marker line (some mail programs drop it): a line starting with ':' and a
	 * full line of BinHex's characters. */
	for (size_t i = 0; i + 66 < limit; i++) {
		if (p[i] != ':' || (i && p[i - 1] != '\n' && p[i - 1] != '\r'))
			continue;
		size_t k = i + 1;
		while (k < n && p[k] && strchr(HQX, p[k]))
			k++;
		if (k - i - 1 >= 63)
			return i + 1;
	}
	return 0;
}

/* Disk images: the volume's first byte, or -1. */
static int64_t disk_volume(const uint8_t *head, size_t n, uint64_t size);

static Kind kind_of(const uint8_t *p, size_t n, uint64_t size)
{
	if (is_sit(p, n))
		return K_SIT;
	if (is_sit5(p, n))
		return K_SIT5;
	if (is_sitx(p, n))
		return K_SITX;
	if (is_applesingle(p, n))
		return K_APPLESINGLE;
	if (disk_volume(p, n, size) >= 0)
		return K_DISK;
	if (is_cpt(p, n))
		return K_CPT;
	if (macbinary_version(p, n))
		return K_MACBINARY;
	if (binhex_start(p, n))
		return K_BINHEX;
	return K_NONE;
}

/* ---- Disk images: HFS ---- */

typedef struct {
	int fd;                     /* the image file, or -1 */
	const uint8_t *mem;         /* or the image in memory */
	uint64_t size;
	uint64_t vol;               /* where the HFS volume begins */
} Img;

static gboolean img_read(const Img *im, uint64_t off, void *buf, size_t n)
{
	if (off + n < off || off + n > im->size)
		return FALSE;
	if (im->mem) {
		memcpy(buf, im->mem + off, n);
		return TRUE;
	}
	uint8_t *b = buf;
	while (n) {
		ssize_t r = pread(im->fd, b, n, off);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			return FALSE;
		}
		b += r;
		off += r;
		n -= r;
	}
	return TRUE;
}

/* A believable HFS master directory block at VOL + 1024? */
static gboolean hfs_mdb_ok(const uint8_t *m, uint64_t vol, uint64_t size)
{
	if (be16(m) != 0x4244)                      /* "BD" */
		return FALSE;
	if (be16(m + 124) == 0x482B)                /* an HFS+ volume in an HFS wrapper */
		return FALSE;
	uint32_t blk = be32(m + 20);
	uint32_t nblocks = be16(m + 18);
	uint32_t start = be16(m + 28);
	if (!blk || blk % 512 || blk > (1u << 24) || !nblocks || start < 3)
		return FALSE;
	if (!be32(m + 146) || !be16(m + 152) || m[36] > 27)    /* a catalog, and a name */
		return FALSE;
	uint64_t end = vol + (uint64_t)start * 512 + (uint64_t)nblocks * blk;
	return end <= size + (uint64_t)blk * 2;     /* a little short is common */
}

/* DiskCopy 4.2, a bare HFS volume, or an Apple partition map with an HFS partition
 * (CD images: then sectors may be 2048 bytes). HEAD is the file's first bytes. */
static int64_t disk_volume(const uint8_t *head, size_t n, uint64_t size)
{
	/* DiskCopy 4.2: a name, the sizes, and 0x0100 at 82; the volume after 84 bytes. */
	if (n >= 84 + 1024 + 162 && head[0] <= 63 && be16(head + 82) == 0x0100 &&
	    (uint64_t)84 + be32(head + 64) + be32(head + 68) == size && be32(head + 64) % 512 == 0 &&
	    hfs_mdb_ok(head + 84 + 1024, 84, size))
		return 84;
	if (n >= 1024 + 162 && hfs_mdb_ok(head + 1024, 0, size))
		return 0;
	/* An Apple partition map: "ER" at 0, entries ("PM") from 512. */
	if (n >= 1024 && be16(head) == 0x4552 && be16(head + 512) == 0x504D) {
		uint32_t count = be32(head + 512 + 4);
		uint32_t bs = be16(head + 2);
		for (uint32_t i = 0; i < count && i < 64; i++) {
			size_t at = 512 * (i + 1);
			if (at + 512 > n)
				break;
			const uint8_t *e = head + at;
			if (be16(e) != 0x504D || strncmp((const char *)e + 48, "Apple_HFS", 32))
				continue;
			/* The start is in 512-byte blocks, or (on some CDs) in the map's own. */
			uint32_t units[2] = {512, bs >= 512 && bs <= 4096 ? bs : 512};
			for (int u = 0; u < 2; u++) {
				uint64_t vol = (uint64_t)be32(e + 8) * units[u];
				if (vol + 1024 + 162 <= n && hfs_mdb_ok(head + vol + 1024, vol, size))
					return vol;
			}
		}
	}
	return -1;
}

typedef struct {
	uint16_t start, count;
} Extent;

typedef struct {
	uint32_t id;
	uint8_t fork;               /* 0x00 data, 0xFF resource */
	uint16_t fabn;              /* the fork's first block this record covers */
	Extent ext[3];
} OverflowRec;

typedef struct {
	const Img *im;
	uint32_t blk;               /* allocation block size */
	uint64_t first;             /* where allocation block 0 is */
	GArray *overflow;           /* OverflowRec */
} Hfs;

typedef struct {
	uint32_t id, parent;
	char *name;
	uint32_t mtime;
	uint16_t flags;             /* the Finder's */
	char *path;                 /* once made */
} HfsDir;

typedef struct {
	uint32_t id, parent;
	char *name;
	Meta meta;
	uint32_t dlen, rlen;
	Extent dext[3], rext[3];
} HfsFile;

/* A fork's extents: the three it was given, then the overflow file's. */
static GArray *fork_extents(const Hfs *h, uint32_t id, uint8_t fork, const Extent first[3])
{
	GArray *a = g_array_new(FALSE, FALSE, sizeof(Extent));
	uint32_t blocks = 0;
	for (int i = 0; i < 3; i++)
		if (first[i].count) {
			g_array_append_val(a, first[i]);
			blocks += first[i].count;
		}
	for (gboolean more = TRUE; more && h->overflow;) {
		more = FALSE;
		for (guint i = 0; i < h->overflow->len; i++) {
			const OverflowRec *r = &g_array_index(h->overflow, OverflowRec, i);
			if (r->id != id || r->fork != fork || r->fabn != blocks)
				continue;
			for (int k = 0; k < 3; k++)
				if (r->ext[k].count) {
					g_array_append_val(a, r->ext[k]);
					blocks += r->ext[k].count;
				}
			more = TRUE;
			break;
		}
	}
	return a;
}

/* Read LEN bytes of a fork, at OFF within it, through its extents. */
static gboolean fork_read(const Hfs *h, GArray *ext, uint64_t off, uint8_t *buf, size_t len)
{
	uint64_t pos = 0;
	for (guint i = 0; i < ext->len && len; i++) {
		const Extent *e = &g_array_index(ext, Extent, i);
		uint64_t bytes = (uint64_t)e->count * h->blk;
		if (off < pos + bytes) {
			uint64_t within = off - pos;
			size_t n = MIN((uint64_t)len, bytes - within);
			uint64_t at = h->first + (uint64_t)e->start * h->blk + within;
			if (!img_read(h->im, at, buf, n))
				return FALSE;
			buf += n;
			len -= n;
			off += n;
		}
		pos += bytes;
	}
	return len == 0;
}

/* A B-tree (the catalog's or the extents overflow file's), read whole. */
typedef struct {
	uint8_t *data;
	size_t size;
} Tree;

static gboolean tree_load(const Hfs *h, uint32_t id, uint32_t size, const Extent ext[3], Tree *t)
{
	t->data = NULL;
	t->size = 0;
	if (!size || size > (64u << 20) || size % 512)
		return FALSE;
	GArray *a = fork_extents(h, id, 0, ext);
	t->data = g_malloc(size);
	t->size = size;
	gboolean ok = fork_read(h, a, 0, t->data, size);
	g_array_unref(a);
	return ok;
}

/* Each leaf record: the callback gets the record (key first) and its length. */
static gboolean tree_leaves(const Tree *t, void (*fn)(const uint8_t *rec, size_t len, gpointer data),
			    gpointer data)
{
	if (t->size < 512)
		return FALSE;
	uint32_t node = be32(t->data + 14 + 10);    /* the header's first leaf */
	size_t nodes = t->size / 512;
	for (size_t guard = 0; node && guard < nodes; guard++) {
		if (node >= nodes)
			return FALSE;
		const uint8_t *nd = t->data + (size_t)node * 512;
		if ((int8_t)nd[8] != -1)
			return FALSE;
		int recs = be16(nd + 10);
		if (recs > (512 - 14) / 2 - 1)
			return FALSE;
		for (int i = 0; i < recs; i++) {
			int off = be16(nd + 512 - 2 * (i + 1));
			int next = be16(nd + 512 - 2 * (i + 2));
			if (i == recs - 1 || next <= off || next > 512 - 2 * (recs + 1))
				next = 512 - 2 * (recs + 1);
			if (off < 14 || off >= next)
				continue;
			fn(nd + off, next - off, data);
		}
		node = be32(nd);
	}
	return TRUE;
}

static void overflow_rec(const uint8_t *r, size_t len, gpointer data)
{
	GArray *a = data;
	if (len < 8 + 12 || r[0] < 7)
		return;
	/* The key: its length (7), the fork, the file's ID, the fork's first block. */
	OverflowRec o = {be32(r + 2), r[1], be16(r + 6), {{0, 0}}};
	const uint8_t *d = r + 1 + r[0];
	if ((size_t)(d - r) & 1)
		d++;
	if ((size_t)(d - r) + 12 > len)
		return;
	for (int k = 0; k < 3; k++) {
		o.ext[k].start = be16(d + 4 * k);
		o.ext[k].count = be16(d + 4 * k + 2);
	}
	g_array_append_val(a, o);
}

typedef struct {
	GHashTable *dirs;           /* id -> HfsDir */
	GPtrArray *files;           /* HfsFile */
} Catalog;

static void catalog_rec(const uint8_t *r, size_t len, gpointer data)
{
	Catalog *cat = data;
	if (len < 8 || r[0] < 6 || (size_t)r[0] + 1 > len)
		return;
	uint32_t parent = be32(r + 2);
	size_t namelen = MIN((size_t)r[6], (size_t)r[0] - 6);
	const uint8_t *name = r + 7;
	size_t at = 1 + r[0];
	if (at & 1)
		at++;
	if (at + 2 > len)
		return;
	const uint8_t *d = r + at;
	size_t dl = len - at;
	if (d[0] == 1 && dl >= 70) {
		HfsDir *dir = g_new0(HfsDir, 1);
		dir->id = be32(d + 6);
		dir->parent = parent;
		dir->name = mac_name(name, namelen);
		dir->mtime = be32(d + 14);
		dir->flags = be16(d + 30);
		g_hash_table_replace(cat->dirs, GUINT_TO_POINTER(dir->id), dir);
	} else if (d[0] == 2 && dl >= 102) {
		HfsFile *f = g_new0(HfsFile, 1);
		f->id = be32(d + 20);
		f->parent = parent;
		f->name = mac_name(name, namelen);
		memcpy(f->meta.finfo, d + 4, 16);
		memcpy(f->meta.fxinfo, d + 56, 16);
		f->meta.mtime = be32(d + 48);
		f->dlen = be32(d + 26);
		f->rlen = be32(d + 36);
		for (int k = 0; k < 3; k++) {
			f->dext[k].start = be16(d + 74 + 4 * k);
			f->dext[k].count = be16(d + 76 + 4 * k);
			f->rext[k].start = be16(d + 86 + 4 * k);
			f->rext[k].count = be16(d + 88 + 4 * k);
		}
		g_ptr_array_add(cat->files, f);
	}
}

static void dir_free(gpointer p)
{
	HfsDir *d = p;
	g_free(d->name);
	g_free(d->path);
	g_free(d);
}

static void file_free(gpointer p)
{
	HfsFile *f = p;
	g_free(f->name);
	g_free(f);
}

/* The folder made for directory ID (making it and those above it). */
static const char *hfs_dir_path(Ctx *c, Catalog *cat, uint32_t id, const char *dest, int depth)
{
	HfsDir *d = g_hash_table_lookup(cat->dirs, GUINT_TO_POINTER(id));
	if (!d || depth > MAX_FOLDERS)
		return NULL;
	if (d->path)
		return d->path;
	const char *parent;
	if (id == 2)                                /* the root: the volume's own folder */
		parent = dest;
	else if (!(parent = hfs_dir_path(c, cat, d->parent, dest, depth + 1)))
		return NULL;
	d->path = put_dir(c, parent, d->name, d->mtime);
	return d->path;
}

static gboolean copy_fork(Ctx *c, const Hfs *h, uint32_t id, uint8_t fork, const Extent ext[3], uint32_t len,
			  int fd)
{
	GArray *a = fork_extents(h, id, fork, ext);
	uint8_t *buf = g_malloc(1 << 16);
	gboolean ok = TRUE;
	for (uint64_t off = 0; off < len && ok; off += 1 << 16) {
		size_t n = MIN((uint64_t)1 << 16, len - off);
		if (is_stopped(c)) {
			ok = FALSE;
			break;
		}
		if (!fork_read(h, a, off, buf, n)) {
			ok = FALSE;
			break;
		}
		if (fd >= 0 && !write_all(fd, buf, n)) {
			disk_failure(c, errno);
			ok = FALSE;
		}
		advance(c, n);
	}
	g_free(buf);
	g_array_unref(a);
	return ok;
}

static void expand_disk(Ctx *c, const Img *im, const char *dest)
{
	uint8_t mdb[162];
	if (!img_read(im, im->vol + 1024, mdb, sizeof mdb)) {
		c->reason = g_strdup("The disk image is damaged or incomplete.");
		return;
	}
	Hfs h = {im, be32(mdb + 20), im->vol + (uint64_t)be16(mdb + 28) * 512, NULL};
	Extent xt[3], ct[3];
	for (int k = 0; k < 3; k++) {
		xt[k] = (Extent){be16(mdb + 134 + 4 * k), be16(mdb + 136 + 4 * k)};
		ct[k] = (Extent){be16(mdb + 150 + 4 * k), be16(mdb + 152 + 4 * k)};
	}
	Tree xtree = {0}, ctree = {0};
	h.overflow = g_array_new(FALSE, FALSE, sizeof(OverflowRec));
	if (tree_load(&h, 3, be32(mdb + 130), xt, &xtree))
		tree_leaves(&xtree, overflow_rec, h.overflow);
	Catalog cat = {g_hash_table_new_full(NULL, NULL, NULL, dir_free), g_ptr_array_new_with_free_func(file_free)};
	if (!tree_load(&h, 4, be32(mdb + 146), ct, &ctree) || !tree_leaves(&ctree, catalog_rec, &cat) ||
	    !g_hash_table_lookup(cat.dirs, GUINT_TO_POINTER(2))) {
		c->reason = g_strdup("The disk image is damaged: its list of files can't be read.");
		goto done;
	}
	/* The root folder takes the volume's name. */
	HfsDir *root = g_hash_table_lookup(cat.dirs, GUINT_TO_POINTER(2));
	g_free(root->name);
	root->name = mac_name(mdb + 37, mdb[36]);
	for (guint i = 0; i < cat.files->len; i++)
		c->total += ((HfsFile *)cat.files->pdata[i])->dlen + (guint64)((HfsFile *)cat.files->pdata[i])->rlen;
	if (!hfs_dir_path(c, &cat, 2, dest, 0))
		goto done;
	/* Every folder, even the empty ones; but not what the Finder keeps invisible at
	 * a volume's top (its Desktop DB and DF, the Trash, settings folders). */
	GHashTableIter it;
	gpointer key, val;
	g_hash_table_iter_init(&it, cat.dirs);
	while (g_hash_table_iter_next(&it, &key, &val) && !c->reason) {
		HfsDir *d = val;
		if (d->parent == 2 && (d->flags & 0x4000))
			continue;
		int guard = 0;
		for (HfsDir *up = d; up && up->id != 2 && guard < MAX_FOLDERS;
		     up = g_hash_table_lookup(cat.dirs, GUINT_TO_POINTER(up->parent)), guard++)
			if (up->parent == 2 && (up->flags & 0x4000))
				goto hidden;
		if (!hfs_dir_path(c, &cat, GPOINTER_TO_UINT(key), dest, 0))
			fail(c, d->name);
hidden:;
	}
	for (guint i = 0; i < cat.files->len && !c->reason && !is_stopped(c); i++) {
		HfsFile *f = cat.files->pdata[i];
		if (f->parent == 2 && (be16(f->meta.finfo + 8) & 0x4000)) {
			advance(c, (guint64)f->dlen + f->rlen);
			continue;
		}
		HfsDir *pd = g_hash_table_lookup(cat.dirs, GUINT_TO_POINTER(f->parent));
		gboolean in_hidden = FALSE;
		for (int guard = 0; pd && pd->id != 2 && guard < MAX_FOLDERS;
		     pd = g_hash_table_lookup(cat.dirs, GUINT_TO_POINTER(pd->parent)), guard++)
			if (pd->parent == 2 && (pd->flags & 0x4000))
				in_hidden = TRUE;
		if (in_hidden) {
			advance(c, (guint64)f->dlen + f->rlen);
			continue;
		}
		note(c, f->name);
		const char *dir = hfs_dir_path(c, &cat, f->parent, dest, 0);
		if (!dir || f->rlen > (64u << 20)) {
			fail(c, f->name);
			continue;
		}
		uint8_t *rsrc = NULL;
		if (f->rlen) {
			GArray *a = fork_extents(&h, f->id, 0xFF, f->rext);
			rsrc = g_malloc(f->rlen);
			gboolean ok = fork_read(&h, a, 0, rsrc, f->rlen);
			g_array_unref(a);
			if (!ok) {
				g_free(rsrc);
				fail(c, f->name);
				continue;
			}
			advance(c, f->rlen);
		}
		g_autofree char *leaf = free_name(dir, f->name);
		g_autofree char *path = leaf ? g_build_filename(dir, leaf, NULL) : NULL;
		int fd = path ? open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666) : -1;
		if (fd < 0) {
			disk_failure(c, path ? errno : EEXIST);
			g_free(rsrc);
			break;
		}
		gboolean ok = copy_fork(c, &h, f->id, 0, f->dext, f->dlen, fd);
		if (close(fd) != 0 && ok) {
			disk_failure(c, errno);
			ok = FALSE;
		}
		if (ok && (f->rlen || meta_matters(&f->meta))) {
			g_autofree char *ad_name = g_strconcat("._", leaf, NULL);
			g_autofree char *ad = g_build_filename(dir, ad_name, NULL);
			if (!write_appledouble(ad, &f->meta, rsrc, f->rlen)) {
				disk_failure(c, errno);
				ok = FALSE;
			} else {
				set_mtime(ad, f->meta.mtime);
			}
		}
		g_free(rsrc);
		if (!ok) {
			if (c->reason || c->stop)
				break;
			unlink(path);
			fail(c, f->name);
			continue;
		}
		set_mtime(path, f->meta.mtime);
		c->written++;
	}
done:
	g_hash_table_unref(cat.dirs);
	g_ptr_array_unref(cat.files);
	g_array_unref(h.overflow);
	g_free(xtree.data);
	g_free(ctree.data);
}

/* ---- Archives and wrappers, in memory ---- */

static void expand_buffer(Ctx *c, const uint8_t *p, size_t n, const char *dir, Kind kind);

/* A file a wrapper held: what's inside, if it is an archive (a .sit in a .hqx, a
 * .sea's archive in its data fork), or else the file itself. */
static void put_unwrapped(Ctx *c, const char *dir, const char *name, const Meta *m, const uint8_t *data,
			  size_t dlen, const uint8_t *rsrc, size_t rlen)
{
	Kind k = kind_of(data, dlen, dlen);
	if (c->depth < MAX_DEPTH && k != K_NONE && k != K_SITX) {
		c->depth++;
		expand_buffer(c, data, dlen, dir, k);
		c->depth--;
		return;
	}
	if (k == K_SITX)
		c->sitx++;
	put_file(c, dir, name, m, data, dlen, rsrc, rlen);
}

static void expand_binhex(Ctx *c, const uint8_t *p, size_t n, const char *dir)
{
	size_t at = binhex_start(p, n);
	int8_t val[256];
	memset(val, -1, sizeof val);
	for (int i = 0; HQX[i]; i++)
		val[(uint8_t)HQX[i]] = i;
	GByteArray *out = g_byte_array_sized_new(MIN(n, (size_t)64 << 20) * 3 / 4 + 16);
	uint32_t acc = 0;
	int bits = 0, last = 0;
	gboolean marker = FALSE, closed = FALSE;
	for (; at < n; at++) {
		uint8_t ch = p[at];
		if (ch == ':') {
			closed = TRUE;
			break;
		}
		if (ch == '\r' || ch == '\n' || ch == ' ' || ch == '\t')
			continue;
		if (val[ch] < 0)
			break;
		acc = (acc << 6) | val[ch];
		bits += 6;
		if (bits < 8)
			continue;
		bits -= 8;
		uint8_t byte = acc >> bits;
		/* 0x90 is the run marker: 0x90 0 is a 0x90; 0x90 N, N copies in all. */
		if (marker) {
			marker = FALSE;
			if (byte == 0) {
				g_byte_array_append(out, (const guint8[]){0x90}, 1);
				last = 0x90;
			} else {
				for (int k = 1; k < byte; k++)
					g_byte_array_append(out, (const guint8[]){last}, 1);
			}
		} else if (byte == 0x90) {
			marker = TRUE;
		} else {
			g_byte_array_append(out, &byte, 1);
			last = byte;
		}
		if (out->len > MAX_FORK) {
			closed = FALSE;
			break;
		}
	}
	const uint8_t *d = out->data;
	size_t len = out->len;
	g_autofree char *name = NULL;
	if (len < 1 + 1 + 1 + 4 + 4 + 2 + 4 + 4 + 2 || d[0] < 1 || d[0] > 63 || len < (size_t)d[0] + 22) {
		c->reason = g_strdup("The BinHex file is damaged or incomplete.");
		goto done;
	}
	size_t h = 1 + d[0] + 1;                    /* past the name and the version */
	Meta m = {{0}, {0}, 0};
	memcpy(m.finfo, d + h, 10);                 /* type, creator, flags */
	uint32_t dlen = be32(d + h + 10), rlen = be32(d + h + 14);
	size_t hend = h + 18;
	if (crc16_xmodem(0, d, hend) != be16(d + hend)) {
		c->reason = g_strdup("The BinHex file is damaged (its header's checksum is wrong).");
		goto done;
	}
	name = mac_name(d + 1, d[0]);
	size_t dat = hend + 2;
	if (dlen > MAX_FORK || rlen > MAX_FORK || (uint64_t)dat + dlen + 2 + rlen + 2 > len || !closed) {
		c->reason = g_strdup("The BinHex file is incomplete.");
		goto done;
	}
	size_t rs = dat + dlen + 2;
	gboolean good = crc16_xmodem(0, d + dat, dlen) == be16(d + dat + dlen) &&
			crc16_xmodem(0, d + rs, rlen) == be16(d + rs + rlen);
	if (!good) {
		c->reason = g_strdup("The BinHex file is damaged (a checksum is wrong).");
		goto done;
	}
	advance(c, n);
	note(c, name);
	put_unwrapped(c, dir, name, &m, d + dat, dlen, d + rs, rlen);
done:
	g_byte_array_unref(out);
}

static void expand_macbinary(Ctx *c, const uint8_t *p, size_t n, const char *dir)
{
	int v = macbinary_version(p, n);
	Meta m = {{0}, {0}, 0};
	memcpy(m.finfo, p + 65, 8);                 /* type and creator */
	m.finfo[8] = p[73];                         /* the Finder flags: high byte ... */
	m.finfo[9] = v >= 2 ? p[101] : 0;           /* ... and (MacBinary II) the low */
	memcpy(m.finfo + 10, p + 75, 6);            /* location and folder */
	m.mtime = be32(p + 95);
	uint32_t dlen = be32(p + 83), rlen = be32(p + 87);
	size_t sec = v >= 2 ? be16(p + 120) : 0;
	size_t dat = 128 + ((sec + 127) & ~(size_t)127);
	size_t rs = dat + (((size_t)dlen + 127) & ~(size_t)127);
	g_autofree char *name = mac_name(p + 2, p[1]);
	if ((uint64_t)dat + dlen > n || (uint64_t)rs + rlen > n) {
		/* Only the very end may be missing (the resource fork's padding). */
		if (rlen && (uint64_t)rs + rlen > n) {
			c->reason = g_strdup("The MacBinary file is incomplete.");
			return;
		}
		if ((uint64_t)dat + dlen > n) {
			c->reason = g_strdup("The MacBinary file is incomplete.");
			return;
		}
	}
	advance(c, n);
	note(c, name);
	put_unwrapped(c, dir, name, &m, p + dat, dlen, rlen ? p + rs : NULL, rlen);
}

static void expand_applesingle(Ctx *c, const uint8_t *p, size_t n, const char *dir, const char *fallback)
{
	int count = be16(p + 24);
	const uint8_t *data = NULL, *rsrc = NULL;
	size_t dlen = 0, rlen = 0;
	Meta m = {{0}, {0}, 0};
	g_autofree char *name = NULL;
	if ((uint64_t)26 + 12 * count > n) {
		c->reason = g_strdup("The AppleSingle file is damaged.");
		return;
	}
	for (int i = 0; i < count; i++) {
		const uint8_t *e = p + 26 + 12 * i;
		uint32_t id = be32(e), off = be32(e + 4), len = be32(e + 8);
		if ((uint64_t)off + len > n)
			continue;
		if (id == 1) {
			data = p + off;
			dlen = len;
		} else if (id == 2) {
			rsrc = p + off;
			rlen = len;
		} else if (id == 3 && len && !name) {
			name = mac_name(p + off, len);
		} else if (id == 9 && len >= 16) {
			memcpy(m.finfo, p + off, 16);
			if (len >= 32)
				memcpy(m.fxinfo, p + off + 16, 16);
		}
	}
	if (!name)
		name = g_strdup(fallback);
	advance(c, n);
	note(c, name);
	put_unwrapped(c, dir, name, &m, data ? data : (const uint8_t *)"", dlen, rsrc, rlen);
}

/* One fork of a StuffIt item: decompressed and checked. NULL: it couldn't be. */
static uint8_t *sit_fork(int method, const uint8_t *in, size_t inlen, uint32_t outlen, uint16_t crc, gboolean crc16)
{
	if (outlen > MAX_FORK)
		return NULL;
	uint8_t *out = g_malloc(outlen ? outlen : 1);
	int checked = 0;
	if (sit_decompress(method, in, inlen, out, outlen, &checked) != 0 ||
	    (crc16 && !checked && crc16_arc(0, out, outlen) != crc)) {
		g_free(out);
		return NULL;
	}
	return out;
}

/* A StuffIt item's two forks, given their methods, places and sizes. */
static void sit_item(Ctx *c, const char *dir, const char *name, const Meta *m, const uint8_t *p, size_t n,
		     size_t at, int rmethod, uint32_t rlen, uint32_t rcomp, uint16_t rcrc, int dmethod,
		     uint32_t dlen, uint32_t dcomp, uint16_t dcrc, gboolean locked)
{
	note(c, name);
	if ((uint64_t)at + rcomp + dcomp > n) {
		fail(c, name);
		return;
	}
	advance(c, (guint64)rcomp + dcomp);
	if (locked) {
		c->locked++;
		return;
	}
	if ((rlen && !sit_method_supported(rmethod)) || (dlen && !sit_method_supported(dmethod))) {
		fail(c, name);
		return;
	}
	uint8_t *rsrc = rlen ? sit_fork(rmethod, p + at, rcomp, rlen, rcrc, TRUE) : NULL;
	uint8_t *data = dlen ? sit_fork(dmethod, p + at + rcomp, dcomp, dlen, dcrc, TRUE) : NULL;
	if ((rlen && !rsrc) || (dlen && !data))
		fail(c, name);
	else
		put_file(c, dir, name, m, data ? data : (const uint8_t *)"", dlen, rsrc, rlen);
	g_free(rsrc);
	g_free(data);
}

/* StuffIt 1.5 to 4: a 22-byte header, then 112-byte headers, each followed by its
 * forks (resource first); folders open and close with records of their own. */
static void expand_sit(Ctx *c, const uint8_t *p, size_t n, const char *top)
{
	size_t end = MIN((size_t)be32(p + 6), n);
	size_t at = 22;
	GPtrArray *dirs = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(dirs, g_strdup(top));
	c->total += n;
	while (at + 112 <= end && !c->reason && !is_stopped(c)) {
		const uint8_t *h = p + at;
		if (crc16_arc(0, h, 110) != be16(h + 110)) {
			if (!c->written)
				c->reason = g_strdup("The StuffIt archive is damaged.");
			else
				fail(c, "the rest of the archive");
			break;
		}
		int rmethod = h[0], dmethod = h[1];
		int namelen = MIN(h[2], 31);
		g_autofree char *name = mac_name(h + 3, namelen);
		const char *dir = dirs->pdata[dirs->len - 1];
		at += 112;
		int rf = rmethod & ~0x90, df = dmethod & ~0x90;
		if (rf == 0x20 || df == 0x20) {             /* a folder begins */
			char *path = dirs->len <= MAX_FOLDERS ? put_dir(c, dir, name, be32(h + 80)) : NULL;
			if (!path) {
				if (!c->reason)
					c->reason = g_strdup("The StuffIt archive is damaged (folders inside folders without end).");
				break;
			}
			g_ptr_array_add(dirs, path);
			continue;
		}
		if (rf == 0x21 || df == 0x21) {             /* a folder ends */
			if (dirs->len > 1)
				g_ptr_array_remove_index(dirs, dirs->len - 1);
			continue;
		}
		Meta m = {{0}, {0}, be32(h + 80)};
		memcpy(m.finfo, h + 66, 10);
		uint32_t rlen = be32(h + 84), dlen = be32(h + 88), rcomp = be32(h + 92), dcomp = be32(h + 96);
		gboolean locked = (rmethod & 0x80) || (dmethod & 0x80);
		sit_item(c, dir, name, &m, p, n, at, rmethod & 0x0f, rlen, rcomp, be16(h + 100), dmethod & 0x0f, dlen,
			 dcomp, be16(h + 102), locked);
		if ((uint64_t)at + rcomp + dcomp > n)
			break;
		at += (size_t)rcomp + dcomp;
	}
	g_ptr_array_unref(dirs);
}

/* Reading StuffIt 5's and Compact Pro's headers: a cursor that notices running out. */
typedef struct {
	const uint8_t *p;
	size_t n, at;
	gboolean bad;
} Cur;

static const uint8_t *take(Cur *k, size_t len)
{
	if (k->bad || k->at + len > k->n || k->at + len < k->at) {
		k->bad = TRUE;
		return NULL;
	}
	const uint8_t *r = k->p + k->at;
	k->at += len;
	return r;
}

static uint8_t u8(Cur *k)
{
	const uint8_t *r = take(k, 1);
	return r ? r[0] : 0;
}

static uint16_t u16(Cur *k)
{
	const uint8_t *r = take(k, 2);
	return r ? be16(r) : 0;
}

static uint32_t u32(Cur *k)
{
	const uint8_t *r = take(k, 4);
	return r ? be32(r) : 0;
}

/* StuffIt 5: an 80-byte notice, a header, then entries linked by offsets. */
static void expand_sit5(Ctx *c, const uint8_t *p, size_t n, const char *top)
{
	Cur k = {p, n, 82, FALSE};
	int version = u8(&k), flags = u8(&k);
	u32(&k);
	u32(&k);
	int numentries = u16(&k);
	uint32_t first = u32(&k);
	u16(&k);
	if (k.bad || version != 5) {
		c->reason = g_strdup("This kind of StuffIt archive isn't one Archive Utility knows.");
		return;
	}
	if (flags & 0x80) {
		c->reason = g_strdup("It is protected by a password, which Archive Utility can't open.");
		return;
	}
	c->total += n;
	GHashTable *dirs = g_hash_table_new_full(NULL, NULL, NULL, g_free);
	k.at = first;
	for (int i = 0; i < numentries && !c->reason && !is_stopped(c); i++) {
		if (i > 1000000) {
			k.bad = TRUE;
			break;
		}
		size_t offs = k.at;
		if (u32(&k) != 0xA5A5A5A5) {
			k.bad = TRUE;
			break;
		}
		int ver = u8(&k);
		u8(&k);
		size_t headersize = u16(&k);
		u8(&k);
		int eflags = u8(&k);
		u32(&k);                                    /* created */
		uint32_t mtime = u32(&k);
		u32(&k);
		u32(&k);
		uint32_t diroffs = u32(&k);
		int namelen = u16(&k);
		u16(&k);
		uint32_t dlen = u32(&k), dcomp = u32(&k);
		uint16_t dcrc = u16(&k);
		u16(&k);
		int dmethod = 0, numfiles = 0;
		gboolean locked = FALSE;
		if (eflags & 0x40) {                        /* a folder */
			numfiles = u16(&k);
			if (dlen == 0xffffffff) {           /* a marker after a folder: no entry */
				numentries++;
				continue;
			}
		} else {
			dmethod = u8(&k);
			int passlen = u8(&k);
			if ((eflags & 0x20) && dlen)
				locked = TRUE;
			take(&k, passlen);
		}
		const uint8_t *rawname = take(&k, namelen);
		if (k.at < offs + headersize) {             /* a comment */
			int clen = u16(&k);
			u16(&k);
			take(&k, clen);
		}
		int something = u16(&k);
		u16(&k);
		Meta m = {{0}, {0}, mtime};
		const uint8_t *fi = take(&k, 10);
		if (fi)
			memcpy(m.finfo, fi, 10);
		take(&k, ver == 1 ? 22 : 18);
		uint32_t rlen = 0, rcomp = 0;
		uint16_t rcrc = 0;
		int rmethod = 0;
		if (something & 0x01) {
			rlen = u32(&k);
			rcomp = u32(&k);
			rcrc = u16(&k);
			u16(&k);
			rmethod = u8(&k);
			int passlen = u8(&k);
			if ((eflags & 0x20) && rlen)
				locked = TRUE;
			take(&k, passlen);
		}
		if (k.bad)
			break;
		size_t datastart = k.at;
		const char *parent = g_hash_table_lookup(dirs, GUINT_TO_POINTER(diroffs));
		if (!parent)
			parent = top;
		g_autofree char *name = mac_name(rawname, namelen);
		if (eflags & 0x40) {
			char *path = put_dir(c, parent, name, mtime);
			if (!path)
				break;
			g_hash_table_replace(dirs, GUINT_TO_POINTER((guint)offs), path);
			k.at = datastart;
			numentries += numfiles;
			continue;
		}
		sit_item(c, parent, name, &m, p, n, datastart, rmethod & 0x0f, rlen, rcomp, rcrc, dmethod & 0x0f,
			 dlen, dcomp, dcrc, locked);
		k.at = datastart + (size_t)rcomp + dcomp;
		if (k.at > n)
			break;
	}
	if (k.bad && !c->reason && !c->written)
		c->reason = g_strdup("The StuffIt archive is damaged or incomplete.");
	else if (k.bad && !c->reason)
		fail(c, "the rest of the archive");
	g_hash_table_unref(dirs);
}

/* Compact Pro: the forks first, then a directory at the end. */
static gboolean cpt_dir(Ctx *c, Cur *k, const char *dir, int entries, int depth)
{
	while (entries > 0 && !c->reason && !is_stopped(c)) {
		int namelen = u8(k);
		const uint8_t *raw = take(k, namelen & 0x7f);
		if (k->bad)
			return FALSE;
		g_autofree char *name = mac_name(raw, namelen & 0x7f);
		if (namelen & 0x80) {
			int inner = u16(k);
			if (k->bad || depth > MAX_FOLDERS)
				return FALSE;
			g_autofree char *path = put_dir(c, dir, name, 0);
			if (!path || !cpt_dir(c, k, path, inner, depth + 1))
				return FALSE;
			entries -= inner + 1;
			continue;
		}
		u8(k);                                      /* volume */
		uint32_t at = u32(k);
		Meta m = {{0}, {0}, 0};
		const uint8_t *tc = take(k, 8);
		u32(k);                                     /* created */
		m.mtime = u32(k);
		uint16_t fflags = u16(k);
		uint32_t crc = u32(k);
		uint16_t flags = u16(k);
		uint32_t rlen = u32(k), dlen = u32(k), rcomp = u32(k), dcomp = u32(k);
		if (k->bad)
			return FALSE;
		memcpy(m.finfo, tc, 8);
		put16(m.finfo + 8, fflags);
		entries--;
		note(c, name);
		if ((uint64_t)at + rcomp + dcomp > k->n || rlen > MAX_FORK || dlen > MAX_FORK) {
			fail(c, name);
			continue;
		}
		advance(c, (guint64)rcomp + dcomp);
		if (flags & 1) {                            /* encrypted */
			c->locked++;
			continue;
		}
		uint8_t *rsrc = g_malloc(rlen ? rlen : 1), *data = g_malloc(dlen ? dlen : 1);
		gboolean ok = (!rlen || cpt_decompress(flags & 2, k->p + at, rcomp, rsrc, rlen) == 0) &&
			      (!dlen || cpt_decompress(flags & 4, k->p + at + rcomp, dcomp, data, dlen) == 0);
		/* One fork: its CRC-32 is there to check. */
		if (ok && !(rlen && dlen))
			ok = crc32_ieee(0, rlen ? rsrc : data, rlen ? rlen : dlen) == (uint32_t)~crc;
		if (ok)
			put_file(c, dir, name, &m, data, dlen, rsrc, rlen);
		else
			fail(c, name);
		g_free(rsrc);
		g_free(data);
	}
	return !k->bad;
}

static void expand_cpt(Ctx *c, const uint8_t *p, size_t n, const char *top)
{
	Cur k = {p, n, be32(p + 4) + 4, FALSE};
	int entries = u16(&k);
	take(&k, u8(&k));                               /* a comment */
	c->total += n;
	if (!cpt_dir(c, &k, top, entries, 0) && !c->reason && !c->stop) {
		if (!c->written)
			c->reason = g_strdup("The Compact Pro archive is damaged.");
		else
			fail(c, "the rest of the archive");
	}
}

static void expand_buffer(Ctx *c, const uint8_t *p, size_t n, const char *dir, Kind kind)
{
	switch (kind) {
	case K_SIT: expand_sit(c, p, n, dir); break;
	case K_SIT5: expand_sit5(c, p, n, dir); break;
	case K_CPT: expand_cpt(c, p, n, dir); break;
	case K_BINHEX: expand_binhex(c, p, n, dir); break;
	case K_MACBINARY: expand_macbinary(c, p, n, dir); break;
	case K_APPLESINGLE: expand_applesingle(c, p, n, dir, "Untitled"); break;
	case K_DISK: {
		int64_t vol = disk_volume(p, n, n);
		Img im = {-1, p, n, (uint64_t)vol};
		if (vol >= 0)
			expand_disk(c, &im, dir);
		break;
	}
	default: break;
	}
}

/* ---- The entry points ---- */

static gboolean head_of(const char *path, uint8_t *buf, size_t want, size_t *got, uint64_t *size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	struct stat st;
	if (fd < 0)
		return FALSE;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		return FALSE;
	}
	ssize_t r = pread(fd, buf, want, 0);
	close(fd);
	if (r < 0)
		return FALSE;
	*got = r;
	*size = st.st_size;
	return TRUE;
}

#define HEAD (64 * 1024)

gboolean macarc_recognise(const char *path)
{
	uint8_t *buf = g_malloc(HEAD);
	size_t n = 0;
	uint64_t size = 0;
	gboolean yes = FALSE;
	if (head_of(path, buf, HEAD, &n, &size)) {
		Kind k = kind_of(buf, n, size);
		/* A whole-file check needs the whole file: Compact Pro's directory is at its
		 * end, so a large one is taken on its name and first byte. */
		if (k == K_NONE && n == HEAD && buf[0] == 1 && size > HEAD) {
			g_autofree char *low = g_ascii_strdown(path, -1);
			yes = g_str_has_suffix(low, ".cpt");
		} else if (k == K_MACBINARY && macbinary_version(buf, n) == 1) {
			/* MacBinary I has no checksum: only on its name. */
			g_autofree char *low = g_ascii_strdown(path, -1);
			yes = g_str_has_suffix(low, ".bin");
		} else {
			yes = k != K_NONE && k != K_SITX;
		}
	}
	g_free(buf);
	return yes;
}

gboolean macarc_is_stuffit_x(const char *path)
{
	uint8_t buf[16];
	size_t n = 0;
	uint64_t size = 0;
	return head_of(path, buf, sizeof buf, &n, &size) && is_sitx(buf, n);
}

MacArcResult macarc_expand(const char *path, const char *dest, const MacArcHooks *hooks, char **reason,
			   char **warning)
{
	*reason = NULL;
	*warning = NULL;
	Ctx c = {.h = hooks, .failed = g_ptr_array_new_with_free_func(g_free),
		 .dirtimes = g_array_new(FALSE, FALSE, sizeof(DirTime))};
	MacArcResult res = MACARC_NOT_MINE;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		if (fd >= 0)
			close(fd);
		*reason = g_strdup_printf("It couldn't be read: %s.", g_strerror(errno));
		res = MACARC_FAILED;
		goto out;
	}
	uint8_t *head = g_malloc(HEAD);
	ssize_t hn = pread(fd, head, HEAD, 0);
	int64_t vol = hn > 0 ? disk_volume(head, hn, st.st_size) : -1;
	if (vol >= 0) {
		/* A disk image: read where needed, never whole (a CD is 650 MB). */
		Img im = {fd, NULL, (uint64_t)st.st_size, (uint64_t)vol};
		expand_disk(&c, &im, dest);
		res = MACARC_OK;
	} else if (st.st_size > 0 && (uint64_t)st.st_size < (1u << 30)) {
		void *map = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
		if (map != MAP_FAILED) {
			Kind k = kind_of(map, st.st_size, st.st_size);
			if (k != K_NONE && k != K_SITX) {
				g_autofree char *base = g_path_get_basename(path);
				if (k == K_APPLESINGLE) {
					g_autofree char *stem = g_strdup(base);
					expand_applesingle(&c, map, st.st_size, dest, stem);
				} else {
					expand_buffer(&c, map, st.st_size, dest, k);
				}
				res = MACARC_OK;
			}
			munmap(map, st.st_size);
		}
	}
	g_free(head);
	close(fd);
	if (res == MACARC_NOT_MINE)
		goto out;
	/* Folders' times, innermost first, now that nothing more goes into them. */
	for (guint i = c.dirtimes->len; i-- > 0;)
		set_mtime(g_array_index(c.dirtimes, DirTime, i).path, g_array_index(c.dirtimes, DirTime, i).mtime);
	if (c.stop) {
		res = MACARC_STOPPED;
	} else if (c.reason) {
		res = MACARC_FAILED;
		*reason = g_steal_pointer(&c.reason);
	} else if (!c.written && (c.failed->len || c.locked || c.sitx)) {
		res = MACARC_FAILED;
		*reason = g_strdup(c.locked ? "It is protected by a password, which Archive Utility can't open."
				   : c.sitx ? "It holds a StuffIt X archive, which needs The Unarchiver's unar."
				   : "Nothing in it could be expanded: it may be damaged, or compressed in an old way "
				     "Archive Utility doesn't know.");
	} else if (c.failed->len || c.locked || c.sitx) {
		GString *w = g_string_new(NULL);
		if (c.failed->len) {
			g_ptr_array_add(c.failed, NULL);
			g_autofree char *list = g_strjoinv(", ", (char **)c.failed->pdata);
			g_string_append_printf(w, "%u of the items in it couldn't be expanded: %s.", c.failed->len - 1, list);
		}
		if (c.locked)
			g_string_append_printf(w, "%s%d protected by a password %s left out.", w->len ? " " : "", c.locked,
					       c.locked == 1 ? "was" : "were");
		if (c.sitx)
			g_string_append_printf(w, "%sA StuffIt X archive inside was kept as it is.", w->len ? " " : "");
		*warning = g_string_free(w, FALSE);
	} else if (!c.written) {
		res = MACARC_FAILED;
		*reason = g_strdup("There was nothing in it.");
	}
out:
	for (guint i = 0; i < c.dirtimes->len; i++)
		g_free(g_array_index(c.dirtimes, DirTime, i).path);
	g_array_unref(c.dirtimes);
	g_ptr_array_unref(c.failed);
	g_free(c.reason);
	return res;
}
