/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Thumbnails, as Files makes them (apps/files/thumbs.c) and in the same place, so
 * neither makes one twice: the freedesktop.org cache, ~/.cache/thumbnails/normal (128
 * pixels) and large (256), named by the MD5 of the picture's file: URI, each PNG saying
 * that URI and the picture's time (Thumb::URI, Thumb::MTime), upright. Ones that can't be
 * made are noted in fail/g4-photos-1 so they aren't tried again.
 *
 * The grid asks for a tile (a photo at a size, cropped square or fitted) as it draws:
 * what's on screen, and a screen's worth either side. A thread makes them, newest asks
 * first, what's on screen before the rest, dropping any that have scrolled away. It
 * reads the cache's PNG, or else the picture itself (a JPEG decoded at an eighth, a
 * quarter... of its size by libjpeg, which is most of the saving on a G4), and hands
 * back the tile ready to draw; the window's thread only copies it to the X server once,
 * so drawing it again as the grid scrolls is cheap. Tiles not asked for in a frame are
 * let go: only what's in view (and its margin) is kept.
 *
 * A second thread, at idle priority (SCHED_IDLE: only when nothing else wants the
 * processor), makes the cache's thumbnails for the whole library, newest first, so the
 * next scroll finds them ready. With nothing to do, both wait: no processor at all.
 */
#include "photos.h"

#include <glib/gstdio.h>
#include <jpeglib.h>
#include <sched.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

void (*thumbs_ready)(void);

/* A tile's size, kept on it (a copy on the X server can't say its own). */
static cairo_user_data_key_t size_key;

void thumbs_surface_size(cairo_surface_t *s, int *w, int *h)
{
	guintptr v = (guintptr)cairo_surface_get_user_data(s, &size_key);
	*w = (int)(v >> 16);
	*h = (int)(v & 0xFFFF);
}

typedef struct {
	cairo_surface_t *s;
	guint frame;
	guint8 state;          /* ASKED, READY, FAILED */
} Tile;
enum { ASKED, READY, FAILED };

typedef struct {
	guint64 key;
	char *path;
	gint64 mtime;
	int orient, w, h;
	TMode mode;
	gboolean soon;
	cairo_surface_t *img;
	gboolean failed;
} Job;

static GHashTable *tiles;      /* key -> Tile (the window's thread only) */
static GHashTable *frame_keys; /* asked for since the last frame */
static GPtrArray *batch;       /* new jobs since the last frame */
static guint frame_no = 1;
static GdkWindow *window;

static GMutex lock;
static GCond cond, bg_cond;
static GQueue soon_q = G_QUEUE_INIT, later_q = G_QUEUE_INIT;
static GHashTable *wanted;     /* (under lock) keys still wanted */
static GAsyncQueue *results;
static gint delivering;
static char *cache_root;

typedef struct {
	char *path;
	gint64 mtime;
	int orient;
} BgItem;
static GPtrArray *bg;          /* (under lock) */
static guint bg_next;

static void job_free(Job *j)
{
	g_free(j->path);
	if (j->img)
		cairo_surface_destroy(j->img);
	g_free(j);
}

static void tile_free(Tile *t)
{
	if (t->s)
		cairo_surface_destroy(t->s);
	g_free(t);
}

static guint64 key_of(const Photo *p, int w, int h, TMode mode)
{
	guint32 base = p->id ? (guint32)p->id : (g_str_hash(p->path) | 0x80000000u);
	return (guint64)base << 32 | (guint64)(w & 0xFFF) << 20 | (guint64)(h & 0xFFF) << 8 | (guint64)mode;
}

/* ---- Pictures ---- */

struct jerr {
	struct jpeg_error_mgr pub;
	jmp_buf jump;
};

static void jpeg_fail(j_common_ptr ci)
{
	longjmp(((struct jerr *)ci->err)->jump, 1);
}

static void jpeg_quiet(j_common_ptr ci, int level)
{
	(void)ci; (void)level;
}

static gboolean is_jpeg(const char *path)
{
	guint8 h[3] = {0};
	FILE *f = fopen(path, "rb");
	if (!f)
		return FALSE;
	size_t n = fread(h, 1, 3, f);
	fclose(f);
	return n == 3 && h[0] == 0xFF && h[1] == 0xD8 && h[2] == 0xFF;
}

/* A JPEG at least big enough to fill w x h when fitted (0: its own size), decoded at
 * n/8 of its size: libjpeg-turbo then does an eighth of the work for an eighth. */
static GdkPixbuf *jpeg_load(const char *path, int w, int h, gboolean *other)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	struct jpeg_decompress_struct ci;
	struct jerr err;
	GdkPixbuf *volatile pb = NULL;
	ci.err = jpeg_std_error(&err.pub);
	err.pub.error_exit = jpeg_fail;
	err.pub.emit_message = jpeg_quiet;
	if (setjmp(err.jump)) {
		jpeg_destroy_decompress(&ci);
		fclose(f);
		if (pb)
			g_object_unref(pb);
		return NULL;
	}
	jpeg_create_decompress(&ci);
	jpeg_stdio_src(&ci, f);
	jpeg_read_header(&ci, TRUE);
	if (ci.jpeg_color_space == JCS_CMYK || ci.jpeg_color_space == JCS_YCCK) {
		/* (rare in photos: gdk-pixbuf knows Adobe's inverted CMYK) */
		jpeg_destroy_decompress(&ci);
		fclose(f);
		*other = TRUE;
		return NULL;
	}
	int num = 8;
	if (w > 0 && h > 0 && ci.image_width > 0 && ci.image_height > 0) {
		double k = MIN((double)w / ci.image_width, (double)h / ci.image_height);
		num = CLAMP((int)(k * 8 + 0.999), 1, 8);
	}
	ci.scale_num = (unsigned)num;
	ci.scale_denom = 8;
	ci.out_color_space = JCS_RGB;
	ci.dct_method = JDCT_IFAST;
	ci.do_fancy_upsampling = FALSE;
	ci.do_block_smoothing = FALSE;
	jpeg_start_decompress(&ci);
	if (ci.output_components != 3) {
		jpeg_destroy_decompress(&ci);
		fclose(f);
		*other = TRUE;
		return NULL;
	}
	pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, (int)ci.output_width, (int)ci.output_height);
	if (!pb) {
		jpeg_destroy_decompress(&ci);
		fclose(f);
		return NULL;
	}
	guchar *pix = gdk_pixbuf_get_pixels(pb);
	int stride = gdk_pixbuf_get_rowstride(pb);
	while (ci.output_scanline < ci.output_height) {
		JSAMPROW row = pix + (gsize)ci.output_scanline * stride;
		jpeg_read_scanlines(&ci, &row, 1);
	}
	jpeg_finish_decompress(&ci);
	jpeg_destroy_decompress(&ci);
	fclose(f);
	return pb;
}

static GdkPixbuf *upright(GdkPixbuf *pb, int orient)
{
	if (!pb || orient <= 1 || orient > 8)
		return pb;
	char o[2] = {(char)('0' + orient), 0};
	gdk_pixbuf_set_option(pb, "orientation", o);
	GdkPixbuf *r = gdk_pixbuf_apply_embedded_orientation(pb);
	g_object_unref(pb);
	return r;
}

GdkPixbuf *picture_load(const char *path, int orient, int w, int h)
{
	GdkPixbuf *pb = NULL;
	gboolean other = FALSE;
	/* The box the stored picture must fill: across, if it's shown turned a quarter. */
	int bw = orient >= 5 ? h : w, bh = orient >= 5 ? w : h;
	if (is_jpeg(path))
		pb = jpeg_load(path, bw, bh, &other);
	if (!pb && (!is_jpeg(path) || other)) {
		int fw = 0, fh = 0;
		if (!gdk_pixbuf_get_file_info(path, &fw, &fh))
			return NULL;
		if ((gint64)fw * fh > (other ? 80000000 : 40000000))
			return NULL;   /* (hundreds of megabytes) */
		pb = w > 0 && (fw > w || fh > h) ? gdk_pixbuf_new_from_file_at_scale(path, w, h, TRUE, NULL)
						 : gdk_pixbuf_new_from_file(path, NULL);
		if (pb) {
			GdkPixbuf *o = gdk_pixbuf_apply_embedded_orientation(pb);
			g_object_unref(pb);
			return o;
		}
		return NULL;
	}
	pb = upright(pb, orient);
	if (pb && w > 0 && h > 0) {
		int pw = gdk_pixbuf_get_width(pb), ph = gdk_pixbuf_get_height(pb);
		double k = MIN((double)w / pw, (double)h / ph);
		if (k < 1) {
			GdkPixbuf *s = gdk_pixbuf_scale_simple(pb, MAX(1, (int)(pw * k + .5)), MAX(1, (int)(ph * k + .5)), GDK_INTERP_BILINEAR);
			g_object_unref(pb);
			pb = s;
		}
	}
	return pb;
}

/* A picture for cairo: native-endian ARGB words, so right on a G4 as on a PC. */
cairo_surface_t *surface_from_pixbuf_rgb(GdkPixbuf *pb)
{
	int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb), n = gdk_pixbuf_get_n_channels(pb);
	gboolean alpha = gdk_pixbuf_get_has_alpha(pb);
	cairo_surface_t *s = cairo_image_surface_create(alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, w, h);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS)
		return s;
	cairo_surface_flush(s);
	guchar *dst = cairo_image_surface_get_data(s);
	int ds = cairo_image_surface_get_stride(s), ss = gdk_pixbuf_get_rowstride(pb);
	const guchar *src = gdk_pixbuf_read_pixels(pb);
	for (int y = 0; y < h; y++) {
		const guchar *p = src + (gsize)y * ss;
		guint32 *q = (guint32 *)(void *)(dst + (gsize)y * ds);
		for (int x = 0; x < w; x++, p += n) {
			if (alpha) {
				guint a = p[3];
				q[x] = a << 24 | (p[0] * a / 255) << 16 | (p[1] * a / 255) << 8 | (p[2] * a / 255);
			} else
				q[x] = 0xFF000000u | (guint32)p[0] << 16 | (guint32)p[1] << 8 | p[2];
		}
	}
	cairo_surface_mark_dirty(s);
	return s;
}

/* ---- The cache ---- */

char *thumbs_cache_file(const char *path, gboolean large)
{
	if (!cache_root)   /* (the self-test's: thumbs_init sets it before any thread) */
		cache_root = g_build_filename(g_get_user_cache_dir(), "thumbnails", NULL);
	g_autofree char *uri = g_filename_to_uri(path, NULL, NULL);
	if (!uri)
		return NULL;
	g_autofree char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);
	g_autofree char *name = g_strconcat(md5, ".png", NULL);
	return g_build_filename(cache_root, large ? "large" : "normal", name, NULL);
}

static GdkPixbuf *cached(const char *file, gint64 mtime)
{
	GdkPixbuf *pb = gdk_pixbuf_new_from_file(file, NULL);
	char mt[32];
	snprintf(mt, sizeof mt, "%" G_GINT64_FORMAT, mtime);
	if (pb && g_strcmp0(gdk_pixbuf_get_option(pb, "tEXt::Thumb::MTime"), mt))
		g_clear_object(&pb);
	return pb;
}

static void save(GdkPixbuf *pb, const char *file, const char *uri, gint64 mtime)
{
	g_autofree char *dir = g_path_get_dirname(file);
	if (g_mkdir_with_parents(dir, 0700) < 0)
		return;
	char mt[32];
	snprintf(mt, sizeof mt, "%" G_GINT64_FORMAT, mtime);
	g_autofree char *tmp = g_strdup_printf("%s.g4p%u.tmp", file, (unsigned)getpid());
	if (gdk_pixbuf_save(pb, tmp, "png", NULL, "tEXt::Thumb::URI", uri, "tEXt::Thumb::MTime", mt,
			    "tEXt::Software", "G4 Linux Photos", NULL)) {
		g_chmod(tmp, 0600);
		if (g_rename(tmp, file) < 0)
			g_remove(tmp);
	} else
		g_remove(tmp);
}

static char *fail_file(const char *path)
{
	g_autofree char *uri = g_filename_to_uri(path, NULL, NULL);
	g_autofree char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri ? uri : path, -1);
	g_autofree char *name = g_strconcat(md5, ".png", NULL);
	return g_build_filename(cache_root, "fail", "g4-photos-1", name, NULL);
}

/* The cache's thumbnail (large, or normal), made from the picture if it isn't there:
 * both sizes then, so Files' grid finds its own ready too. */
static GdkPixbuf *thumbnail(const char *path, gint64 mtime, int orient, gboolean large, gboolean *failed)
{
	g_autofree char *file = thumbs_cache_file(path, large);
	if (!file)
		return NULL;
	GdkPixbuf *pb = cached(file, mtime);
	if (pb)
		return pb;
	g_autofree char *ff = fail_file(path);
	GdkPixbuf *f = cached(ff, mtime);
	if (f) {
		g_object_unref(f);
		*failed = TRUE;
		return NULL;
	}
	g_autofree char *uri = g_filename_to_uri(path, NULL, NULL);
	GdkPixbuf *big = picture_load(path, orient, 256, 256);
	if (!big) {
		GdkPixbuf *one = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, 1, 1);
		gdk_pixbuf_fill(one, 0);
		save(one, ff, uri, mtime);
		g_object_unref(one);
		*failed = TRUE;
		return NULL;
	}
	int bw = gdk_pixbuf_get_width(big), bh = gdk_pixbuf_get_height(big);
	g_autofree char *lf = thumbs_cache_file(path, TRUE), *nf = thumbs_cache_file(path, FALSE);
	if (MAX(bw, bh) > 128)
		save(big, lf, uri, mtime);
	double k = 128.0 / MAX(bw, bh);
	GdkPixbuf *small = k < 1 ? gdk_pixbuf_scale_simple(big, MAX(1, (int)(bw * k + .5)), MAX(1, (int)(bh * k + .5)), GDK_INTERP_BILINEAR)
				 : g_object_ref(big);
	save(small, nf, uri, mtime);
	if (large) {
		g_object_unref(small);
		return big;
	}
	g_object_unref(big);
	return small;
}

/* A tile from a thumbnail: cropped to fill w x h, or fitted inside it. */
static GdkPixbuf *tile_of(GdkPixbuf *pb, int w, int h, TMode mode)
{
	int pw = gdk_pixbuf_get_width(pb), ph = gdk_pixbuf_get_height(pb);
	if (mode == T_FIT) {
		double k = MIN((double)w / pw, (double)h / ph);
		return gdk_pixbuf_scale_simple(pb, MAX(1, (int)(pw * k + .5)), MAX(1, (int)(ph * k + .5)), GDK_INTERP_BILINEAR);
	}
	double k = MAX((double)w / pw, (double)h / ph);
	GdkPixbuf *out = gdk_pixbuf_new(GDK_COLORSPACE_RGB, gdk_pixbuf_get_has_alpha(pb), 8, w, h);
	if (!out)
		return NULL;
	double ox = (w - pw * k) / 2, oy = (h - ph * k) / 2;
	gdk_pixbuf_scale(pb, out, 0, 0, w, h, ox, oy, k, k, GDK_INTERP_BILINEAR);
	return out;
}

/* ---- The threads ---- */

static gboolean deliver(gpointer u);

static void do_job(Job *j)
{
	/* A crop needs the thumbnail's short side; a fit, its long side. */
	gboolean large = j->mode == T_CROP ? MAX(j->w, j->h) > 90 : MAX(j->w, j->h) > 128;
	gboolean failed = FALSE;
	GdkPixbuf *pb = thumbnail(j->path, j->mtime, j->orient, large, &failed);
	if (pb) {
		GdkPixbuf *t = tile_of(pb, j->w, j->h, j->mode);
		if (t) {
			j->img = surface_from_pixbuf_rgb(t);
			g_object_unref(t);
		}
		g_object_unref(pb);
	}
	j->failed = !j->img;
}

static gpointer worker(gpointer u)
{
	(void)u;
	/* Linux's nice is per thread: this one gives way to the window. */
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 8);
	for (;;) {
		g_mutex_lock(&lock);
		Job *j = NULL;
		while (!j) {
			j = g_queue_pop_head(&soon_q);
			if (!j)
				j = g_queue_pop_head(&later_q);
			if (j && !g_hash_table_contains(wanted, &j->key)) {
				job_free(j);   /* scrolled away before its turn */
				j = NULL;
				continue;
			}
			if (!j)
				g_cond_wait(&cond, &lock);
		}
		g_mutex_unlock(&lock);
		do_job(j);
		g_async_queue_push(results, j);
		if (g_atomic_int_compare_and_exchange(&delivering, 0, 1))
			g_idle_add_full(G_PRIORITY_DEFAULT_IDLE - 10, deliver, NULL, NULL);
	}
	return NULL;
}

static gpointer background(gpointer u)
{
	(void)u;
	/* Only when nothing else wants the processor. */
	struct sched_param sp = {0};
	if (sched_setscheduler(0, SCHED_IDLE, &sp) < 0)
		setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 19);
	for (;;) {
		g_mutex_lock(&lock);
		while (!bg || bg_next >= bg->len)
			g_cond_wait(&bg_cond, &lock);
		BgItem *it = bg->pdata[bg_next++];
		char *path = g_strdup(it->path);
		gint64 mtime = it->mtime;
		int orient = it->orient;
		g_mutex_unlock(&lock);
		g_autofree char *lf = thumbs_cache_file(path, TRUE);
		GStatBuf st;
		/* (there, and no older than the picture: taken as right without reading it) */
		if (!lf || g_stat(lf, &st) < 0 || (gint64)st.st_mtime < mtime) {
			gboolean failed = FALSE;
			GdkPixbuf *pb = thumbnail(path, mtime, orient, TRUE, &failed);
			if (pb)
				g_object_unref(pb);
		}
		g_free(path);
	}
	return NULL;
}

static gboolean deliver(gpointer u)
{
	(void)u;
	g_atomic_int_set(&delivering, 0);
	Job *j;
	gboolean any = FALSE;
	while ((j = g_async_queue_try_pop(results))) {
		Tile *t = g_hash_table_lookup(tiles, &j->key);
		if (t && t->state == ASKED) {
			if (j->img) {
				int w = cairo_image_surface_get_width(j->img), h = cairo_image_surface_get_height(j->img);
				/* Once to the X server: drawn from there as often as the grid likes. */
				cairo_surface_t *s = window ? gdk_window_create_similar_surface(window, CAIRO_CONTENT_COLOR, w, h) : NULL;
				if (s) {
					cairo_t *cr = cairo_create(s);
					cairo_set_source_surface(cr, j->img, 0, 0);
					cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
					cairo_paint(cr);
					cairo_destroy(cr);
					t->s = s;
				} else
					t->s = cairo_surface_reference(j->img);
				cairo_surface_set_user_data(t->s, &size_key, (void *)(guintptr)((guint)w << 16 | (guint)h), NULL);
				t->state = READY;
			} else
				t->state = FAILED;
			any = TRUE;
		}
		job_free(j);
	}
	if (any && thumbs_ready)
		thumbs_ready();
	return G_SOURCE_REMOVE;
}

/* ---- The grid's side ---- */

cairo_surface_t *thumbs_get(const Photo *p, int w, int h, TMode mode, gboolean soon)
{
	if (w < 4 || h < 4 || w > 4000 || h > 4000)
		return NULL;
	guint64 key = key_of(p, w, h, mode);
	Tile *t = g_hash_table_lookup(tiles, &key);
	guint64 *k = g_new(guint64, 1);
	*k = key;
	g_hash_table_add(frame_keys, k);
	if (t) {
		t->frame = frame_no;
		return t->state == READY ? t->s : NULL;
	}
	t = g_new0(Tile, 1);
	t->frame = frame_no;
	guint64 *k2 = g_new(guint64, 1);
	*k2 = key;
	g_hash_table_insert(tiles, k2, t);
	Job *j = g_new0(Job, 1);
	j->key = key;
	j->path = g_strdup(p->path);
	j->mtime = p->mtime;
	j->orient = p->orient;
	j->w = w;
	j->h = h;
	j->mode = mode;
	j->soon = soon;
	g_ptr_array_add(batch, j);
	return NULL;
}

/* A frame drawn: what it didn't ask for goes; its new asks go to the thread, before
 * older ones (in the order asked: top to bottom). */
void thumbs_frame(void)
{
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, tiles);
	while (g_hash_table_iter_next(&it, &k, &v))
		if (((Tile *)v)->frame != frame_no)
			g_hash_table_iter_remove(&it);
	g_mutex_lock(&lock);
	GHashTable *old = wanted;
	wanted = frame_keys;
	frame_keys = old;
	for (guint i = batch->len; i > 0; i--) {
		Job *j = batch->pdata[i - 1];
		g_queue_push_head(j->soon ? &soon_q : &later_q, j);
	}
	gboolean any = batch->len > 0;
	g_ptr_array_set_size(batch, 0);
	if (any)
		g_cond_signal(&cond);
	g_mutex_unlock(&lock);
	g_hash_table_remove_all(frame_keys);
	frame_no++;
}

void thumbs_set_window(GdkWindow *w)
{
	window = w;
}

GdkPixbuf *thumbs_load_now(const Photo *p, int px)
{
	GdkPixbuf *pb = NULL;
	gboolean order[2] = {px > 128, px <= 128};
	for (int i = 0; i < 2 && !pb; i++) {
		g_autofree char *f = thumbs_cache_file(p->path, order[i]);
		if (f)
			pb = cached(f, p->mtime);
	}
	return pb;
}

void thumbs_forget_photo(const Photo *p)
{
	guint32 base = p->id ? (guint32)p->id : (g_str_hash(p->path) | 0x80000000u);
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, tiles);
	while (g_hash_table_iter_next(&it, &k, &v))
		if ((guint32)(*(guint64 *)k >> 32) == base)
			g_hash_table_iter_remove(&it);
}

static void bg_free(BgItem *b)
{
	g_free(b->path);
	g_free(b);
}

/* The cache's thumbnails for all these, newest first, at idle. */
void thumbs_background(GPtrArray *photos)
{
	if (g_getenv("G4_PHOTOS_NO_BACKGROUND"))
		return;
	GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)bg_free);
	for (guint i = photos->len; i > 0; i--) {
		const Photo *p = photos->pdata[i - 1];
		BgItem *b = g_new(BgItem, 1);
		b->path = g_strdup(p->path);
		b->mtime = p->mtime;
		b->orient = p->orient;
		g_ptr_array_add(a, b);
	}
	g_mutex_lock(&lock);
	if (bg)
		g_ptr_array_unref(bg);
	bg = a;
	bg_next = 0;
	g_cond_signal(&bg_cond);
	g_mutex_unlock(&lock);
}

int thumbs_pending(void)
{
	g_mutex_lock(&lock);
	int n = (int)(soon_q.length + later_q.length) + (bg ? (int)(bg->len - bg_next) : 0);
	g_mutex_unlock(&lock);
	return n;
}

/* --thumbs-bench: how long thumbnails take here, made from the photos (decoded by libjpeg
 * at a fraction) and then read back from the cache, into a scratch cache of its own. */
void thumbs_bench(GPtrArray *photos, int n)
{
	g_autofree char *dir = g_dir_make_tmp("g4-photos-bench-XXXXXX", NULL);
	char *saved = cache_root;
	cache_root = dir;
	gint64 make_us = 0, make_max = 0, read_us = 0, tile_us = 0;
	int done = 0;
	for (guint i = photos->len; i > 0 && done < n; i--) {
		const Photo *p = photos->pdata[i - 1];
		gboolean failed = FALSE;
		gint64 t0 = g_get_monotonic_time();
		GdkPixbuf *pb = thumbnail(p->path, p->mtime, p->orient, TRUE, &failed);
		gint64 t1 = g_get_monotonic_time();
		if (!pb)
			continue;
		g_object_unref(pb);
		pb = thumbnail(p->path, p->mtime, p->orient, FALSE, &failed);   /* (from the cache now) */
		gint64 t2 = g_get_monotonic_time();
		GdkPixbuf *t = pb ? tile_of(pb, 100, 100, T_CROP) : NULL;
		cairo_surface_t *s = t ? surface_from_pixbuf_rgb(t) : NULL;
		gint64 t3 = g_get_monotonic_time();
		if (s)
			cairo_surface_destroy(s);
		g_clear_object(&t);
		g_clear_object(&pb);
		make_us += t1 - t0;
		make_max = MAX(make_max, t1 - t0);
		read_us += t2 - t1;
		tile_us += t3 - t2;
		done++;
	}
	if (done)
		printf("%d photos: made from the photo %.1f ms each (the slowest %.1f), read back from the cache %.1f ms, "
		       "a tile from that %.1f ms\n", done, make_us / 1000.0 / done, make_max / 1000.0, read_us / 1000.0 / done,
		       tile_us / 1000.0 / done);
	/* (the scratch cache: only what this made) */
	const char *sub[] = {"normal", "large", "fail/g4-photos-1", "fail"};
	for (int k = 0; k < 4; k++) {
		g_autofree char *d = g_build_filename(dir, sub[k], NULL);
		GDir *gd = g_dir_open(d, 0, NULL);
		const char *f;
		while (gd && (f = g_dir_read_name(gd))) {
			g_autofree char *x = g_build_filename(d, f, NULL);
			g_remove(x);
		}
		if (gd)
			g_dir_close(gd);
		g_rmdir(d);
	}
	g_rmdir(dir);
	cache_root = saved;
}

void thumbs_init(void)
{
	if (!cache_root)
		cache_root = g_build_filename(g_get_user_cache_dir(), "thumbnails", NULL);
	tiles = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, (GDestroyNotify)tile_free);
	frame_keys = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
	wanted = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
	batch = g_ptr_array_new();
	results = g_async_queue_new();
	g_thread_unref(g_thread_new("photos-thumbs", worker, NULL));
	g_thread_unref(g_thread_new("photos-cache", background, NULL));
}
