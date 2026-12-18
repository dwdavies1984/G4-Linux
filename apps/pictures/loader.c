/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Decoding pictures and making thumbnails, in one background thread.
 *
 * The G4 has one processor, so one thread decodes, taking the most wanted job first:
 * the picture someone is waiting to see, then the pictures either side of it, then
 * thumbnails (the newest asked for first, as those are the ones on screen). The last
 * few pictures decoded at screen size are kept, so going back and forth is instant.
 */
#include "pictures.h"

#include <glib/gstdio.h>
#include <libexif/exif-data.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#define CACHE_KEEP 5         /* the one on show, two either side, the one just left */

enum { JOB_THUMB, JOB_PRELOAD, JOB_SHOW };

typedef struct {
	PicReady ready;
	gpointer data;
} Waiter;

typedef struct {
	int kind;                   /* may be raised while it waits (under qlock) */
	guint seq;
	char *path;
	int box;
	int fit_w, fit_h;           /* may be changed while it waits (under qlock) */
	guint owner;                /* a thumbnail's window */
	Pic *refit;                 /* a picture decoded already, only to be scaled again */
	GSList *waiters;            /* Waiter *: main thread only */
	Pic *pic;
	GdkPixbuf *thumb;
	char *error;
} Job;

static GMutex qlock;
static GCond qcond;
static GList *queue;            /* Job *, waiting */
static guint seq;
static GThread *worker;
static GHashTable *pending;     /* path -> Job: pictures asked for and not yet delivered */
static GQueue cache = G_QUEUE_INIT;     /* Pic *, the newest first */
static ThumbReady thumb_ready;
static char *thumb_root;

static GMutex live_lock;
static GHashTable *live;

/* ---- Pictures ---- */

Pic *pic_ref(Pic *p)
{
	g_atomic_int_inc(&p->refs);
	return p;
}

void pic_unref(Pic *p)
{
	if (!p || !g_atomic_int_dec_and_test(&p->refs))
		return;
	g_clear_object(&p->pixbuf);
	g_clear_object(&p->anim);
	g_clear_pointer(&p->surface, cairo_surface_destroy);
	g_clear_pointer(&p->fit, cairo_surface_destroy);
	g_free(p->path);
	g_free(p);
}

static gint64 file_mtime(const char *path)
{
	GStatBuf st;
	return g_stat(path, &st) == 0 ? (gint64)st.st_mtime : -1;
}

/* Decode PATH to fit a BOX x BOX square (0: in full). Animations stay whole: they are
 * small, and drawn scaled frame by frame. */
static Pic *decode(const char *path, int box, GCancellable *c, GError **error)
{
	int w = 0, h = 0;
	GdkPixbufFormat *fmt = gdk_pixbuf_get_file_info(path, &w, &h);
	if (!fmt) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Pictures can't open this kind of file.");
		return NULL;
	}
	g_autofree char *name = gdk_pixbuf_format_get_name(fmt);
	g_autoptr(GFile) file = g_file_new_for_path(path);
	g_autoptr(GFileInputStream) in = g_file_read(file, c, error);
	if (!in)
		return NULL;
	GdkPixbuf *pb = NULL;
	GdkPixbufAnimation *anim = NULL;
	if (!strcmp(name, "gif") || !strcmp(name, "webp") || !strcmp(name, "ani")) {
		/* GdkPixbuf 2.44 calls its animations old-fashioned, but they are still how a
		 * moving GIF is read without another library. */
		G_GNUC_BEGIN_IGNORE_DEPRECATIONS
		anim = gdk_pixbuf_animation_new_from_stream(G_INPUT_STREAM(in), c, error);
		if (!anim)
			return NULL;
		pb = g_object_ref(gdk_pixbuf_animation_get_static_image(anim));
		if (gdk_pixbuf_animation_is_static_image(anim))
			g_clear_object(&anim);
		G_GNUC_END_IGNORE_DEPRECATIONS
	} else if (box > 0 && !strcmp(name, "jpeg") && w > 0 && h > 0 && MAX(w, h) > box) {
		/* libjpeg decodes at a half, a quarter or an eighth of the size far faster
		 * than in full, and scaling its result again would cost as much as decoding:
		 * take the smallest of those sizes near enough the screen's, as it comes. */
		int d = 8;
		while (d > 1 && MAX(w, h) / d < box * 4 / 5)
			d /= 2;
		pb = gdk_pixbuf_new_from_stream_at_scale(G_INPUT_STREAM(in), (w + d - 1) / d, (h + d - 1) / d, FALSE, c, error);
	} else if (box > 0 && (w > box || h > box || w <= 0)) {
		pb = gdk_pixbuf_new_from_stream_at_scale(G_INPUT_STREAM(in), box, box, TRUE, c, error);
	} else {
		pb = gdk_pixbuf_new_from_stream(G_INPUT_STREAM(in), c, error);
	}
	if (!pb) {
		g_clear_object(&anim);
		return NULL;
	}
	const char *o = gdk_pixbuf_get_option(pb, "orientation");
	gboolean sideways = o && atoi(o) >= 5 && atoi(o) <= 8;
	GdkPixbuf *up = anim ? g_object_ref(pb) : gdk_pixbuf_apply_embedded_orientation(pb);
	g_object_unref(pb);
	if (w <= 0 || h <= 0) {
		w = gdk_pixbuf_get_width(up);
		h = gdk_pixbuf_get_height(up);
		sideways = FALSE;
	}
	Pic *p = g_new0(Pic, 1);
	p->refs = 1;
	p->path = g_strdup(path);
	p->mtime = file_mtime(path);
	p->box = box;
	p->pixbuf = up;
	p->anim = anim;
	p->width = sideways ? h : w;
	p->height = sideways ? w : h;
	p->reduced = gdk_pixbuf_get_width(up) < p->width;
	return p;
}

/* Make a still picture ready to draw (in the background thread): a cairo surface in
 * place of the pixbuf, and a copy scaled to fit FIT_W x FIT_H as the view would. */
/* Does P need a copy scaled to fit FIT_W x FIT_H (that it hasn't got)? */
static gboolean needs_fit(Pic *p, int fit_w, int fit_h)
{
	if (!p->surface || fit_w < 50 || fit_h < 50 || (p->fit && p->fit_w == fit_w && p->fit_h == fit_h))
		return FALSE;
	double s = MIN(1.0, MIN((double)fit_w / p->width, (double)fit_h / p->height));
	return s * p->width / p->sw < 1;        /* not when shown as it is, or scaled up */
}

static void make_fit(Pic *p, int fit_w, int fit_h)
{
	if (!needs_fit(p, fit_w, fit_h))
		return;
	double s = MIN(1.0, MIN((double)fit_w / p->width, (double)fit_h / p->height));
	int w = MAX(1, (int)round(p->width * s)), h = MAX(1, (int)round(p->height * s));
	cairo_format_t fmt = cairo_surface_get_content(p->surface) == CAIRO_CONTENT_COLOR ? CAIRO_FORMAT_RGB24 : CAIRO_FORMAT_ARGB32;
	p->fit = cairo_image_surface_create(fmt, w, h);
	cairo_t *cr = cairo_create(p->fit);
	cairo_scale(cr, (double)w / p->sw, (double)h / p->sh);
	cairo_set_source_surface(cr, p->surface, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	cairo_paint(cr);
	cairo_destroy(cr);
	p->fit_w = fit_w;
	p->fit_h = fit_h;
}

static void prepare(Pic *p, int fit_w, int fit_h)
{
	if (p->anim || !p->pixbuf)
		return;
	p->surface = gdk_cairo_surface_create_from_pixbuf(p->pixbuf, 1, NULL);
	p->sw = gdk_pixbuf_get_width(p->pixbuf);
	p->sh = gdk_pixbuf_get_height(p->pixbuf);
	g_clear_object(&p->pixbuf);
	make_fit(p, fit_w, fit_h);
}

/* A copy of P (sharing its picture) scaled to fit FIT_W x FIT_H. */
static Pic *refitted(Pic *p, int fit_w, int fit_h)
{
	Pic *n = g_new0(Pic, 1);
	n->refs = 1;
	n->path = g_strdup(p->path);
	n->mtime = p->mtime;
	n->box = p->box;
	n->surface = cairo_surface_reference(p->surface);
	n->sw = p->sw;
	n->sh = p->sh;
	n->width = p->width;
	n->height = p->height;
	n->reduced = p->reduced;
	make_fit(n, fit_w, fit_h);
	return n;
}

GdkPixbuf *pic_decode_now(const char *path, int quarters, GError **error)
{
	Pic *p = decode(path, 0, NULL, error);
	if (!p)
		return NULL;
	GdkPixbuf *pb = g_object_ref(p->pixbuf);
	pic_unref(p);
	static const GdkPixbufRotation turn[] = {GDK_PIXBUF_ROTATE_NONE, GDK_PIXBUF_ROTATE_CLOCKWISE,
						  GDK_PIXBUF_ROTATE_UPSIDEDOWN, GDK_PIXBUF_ROTATE_COUNTERCLOCKWISE};
	if (quarters & 3) {
		GdkPixbuf *t = gdk_pixbuf_rotate_simple(pb, turn[quarters & 3]);
		g_object_unref(pb);
		pb = t;
	}
	return pb;
}

static void full_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	GError *err = NULL;
	gint64 t0 = g_get_monotonic_time();
	Pic *p = decode(data, 0, c, &err);
	if (p)
		prepare(p, 0, 0);
	if (g_getenv("G4_PICTURES_TIMING"))
		g_printerr("g4-pictures: in full %s: %.0f ms%s\n", (char *)data, (g_get_monotonic_time() - t0) / 1000.0, p ? "" : " (stopped)");
	if (p)
		g_task_return_pointer(task, p, (GDestroyNotify)pic_unref);
	else
		g_task_return_error(task, err);
}

void pic_load_full(const char *path, GCancellable *c, GAsyncReadyCallback cb, gpointer data)
{
	GTask *t = g_task_new(NULL, c, cb, data);
	g_task_set_task_data(t, g_strdup(path), g_free);
	g_task_run_in_thread(t, full_thread);
	g_object_unref(t);
}

Pic *pic_load_full_finish(GAsyncResult *r, GError **error)
{
	return g_task_propagate_pointer(G_TASK(r), error);
}

/* ---- The cache (main thread) ---- */

Pic *pic_cached(const char *path, int box)
{
	for (GList *l = cache.head; l; l = l->next) {
		Pic *p = l->data;
		if (p->box == box && !strcmp(p->path, path)) {
			if (p->mtime != file_mtime(path)) {   /* changed since: decode it again */
				g_queue_delete_link(&cache, l);
				pic_unref(p);
				return NULL;
			}
			g_queue_unlink(&cache, l);
			g_queue_push_head_link(&cache, l);
			return pic_ref(p);
		}
	}
	return NULL;
}

static void cache_put(Pic *p)
{
	for (GList *l = cache.head, *next; l; l = next) {
		next = l->next;
		Pic *o = l->data;
		if (o->box == p->box && !strcmp(o->path, p->path)) {
			pic_unref(o);
			g_queue_delete_link(&cache, l);
		}
	}
	g_queue_push_head(&cache, pic_ref(p));
	while (cache.length > CACHE_KEEP)
		pic_unref(g_queue_pop_tail(&cache));
}

void pic_forget(const char *path)
{
	for (GList *l = cache.head, *next; l; l = next) {
		next = l->next;
		if (!strcmp(((Pic *)l->data)->path, path)) {
			pic_unref(l->data);
			g_queue_delete_link(&cache, l);
		}
	}
}

/* ---- Thumbnails ---- */

static void save_thumb(GdkPixbuf *pb, const char *file, const char *uri, gint64 mtime)
{
	g_autofree char *dir = g_path_get_dirname(file);
	if (g_mkdir_with_parents(dir, 0700) != 0)
		return;
	g_autofree char *tmp = g_strdup_printf("%s.%d.tmp", file, (int)getpid());
	g_autofree char *mt = g_strdup_printf("%" G_GINT64_FORMAT, mtime);
	if (gdk_pixbuf_save(pb, tmp, "png", NULL, "tEXt::Thumb::URI", uri, "tEXt::Thumb::MTime", mt,
			    "tEXt::Software", "G4 Linux Pictures", NULL)) {
		g_chmod(tmp, 0600);
		if (g_rename(tmp, file) != 0)
			g_unlink(tmp);
	} else {
		g_unlink(tmp);
	}
}

/* The freedesktop.org thumbnail (128 pixels), made if there isn't a fresh one, then
 * made small enough for the sidebar. */
static GdkPixbuf *make_thumb(const char *path)
{
	g_autofree char *uri = g_filename_to_uri(path, NULL, NULL);
	if (!uri)
		return NULL;
	g_autofree char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);
	g_autofree char *name = g_strconcat(md5, ".png", NULL);
	g_autofree char *file = g_build_filename(thumb_root, "normal", name, NULL);
	gint64 mtime = file_mtime(path);
	g_autofree char *mt = g_strdup_printf("%" G_GINT64_FORMAT, mtime);
	GdkPixbuf *pb = gdk_pixbuf_new_from_file(file, NULL);
	if (pb && g_strcmp0(gdk_pixbuf_get_option(pb, "tEXt::Thumb::MTime"), mt))
		g_clear_object(&pb);
	if (!pb) {
		int w = 0, h = 0;
		if (!gdk_pixbuf_get_file_info(path, &w, &h))
			return NULL;
		GdkPixbuf *raw = (w > 128 || h > 128 || w <= 0) ? gdk_pixbuf_new_from_file_at_scale(path, 128, 128, TRUE, NULL)
								: gdk_pixbuf_new_from_file(path, NULL);
		if (!raw)
			return NULL;
		pb = gdk_pixbuf_apply_embedded_orientation(raw);
		g_object_unref(raw);
		/* Not for pictures in the cache itself, as the standard says. */
		if (!g_str_has_prefix(path, thumb_root))
			save_thumb(pb, file, uri, mtime);
	}
	int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
	double k = MIN((double)THUMB_W / w, (double)THUMB_H / h);
	if (k < 1) {
		GdkPixbuf *s = gdk_pixbuf_scale_simple(pb, MAX(1, (int)(w * k + .5)), MAX(1, (int)(h * k + .5)), GDK_INTERP_BILINEAR);
		g_object_unref(pb);
		pb = s;
	}
	return pb;
}

void owner_alive(guint owner, gboolean alive)
{
	g_mutex_lock(&live_lock);
	if (!live)
		live = g_hash_table_new(NULL, NULL);
	if (alive)
		g_hash_table_add(live, GUINT_TO_POINTER(owner));
	else
		g_hash_table_remove(live, GUINT_TO_POINTER(owner));
	g_mutex_unlock(&live_lock);
}

static gboolean is_alive(guint owner)
{
	g_mutex_lock(&live_lock);
	gboolean r = live && g_hash_table_contains(live, GUINT_TO_POINTER(owner));
	g_mutex_unlock(&live_lock);
	return r;
}

/* ---- The background thread ---- */

static void job_free(Job *j)
{
	g_slist_free_full(j->waiters, g_free);
	g_free(j->path);
	g_free(j->error);
	pic_unref(j->pic);
	pic_unref(j->refit);
	g_clear_object(&j->thumb);
	g_free(j);
}

/* In the main loop: hand a finished job's result to those waiting for it. */
static gboolean deliver(gpointer data)
{
	Job *j = data;
	if (j->kind == JOB_THUMB) {
		if (thumb_ready && is_alive(j->owner))
			thumb_ready(j->owner, j->path, j->thumb);
	} else {
		if (g_hash_table_lookup(pending, j->path) == j)
			g_hash_table_remove(pending, j->path);
		if (j->pic)
			cache_put(j->pic);
		j->waiters = g_slist_reverse(j->waiters);
		for (GSList *l = j->waiters; l; l = l->next) {
			Waiter *wt = l->data;
			wt->ready(j->path, j->pic, j->error, wt->data);
		}
	}
	job_free(j);
	return G_SOURCE_REMOVE;
}

static gpointer work(gpointer data)
{
	(void)data;
	gboolean timing = g_getenv("G4_PICTURES_TIMING") != NULL;
	/* A little below the window's own thread, so drawing keeps up while it decodes. */
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 4);
	for (;;) {
		g_mutex_lock(&qlock);
		while (!queue)
			g_cond_wait(&qcond, &qlock);
		/* The most wanted kind; of thumbnails the newest asked for (those on
		 * screen), of the pictures either side the first asked for (the next one). */
		GList *best = queue;
		for (GList *l = queue->next; l; l = l->next) {
			Job *a = l->data, *b = best->data;
			if (a->kind > b->kind || (a->kind == b->kind && (a->kind == JOB_PRELOAD ? a->seq < b->seq : a->seq > b->seq)))
				best = l;
		}
		Job *j = best->data;
		queue = g_list_delete_link(queue, best);
		g_mutex_unlock(&qlock);

		gint64 t0 = g_get_monotonic_time();
		if (j->kind == JOB_THUMB) {
			if (!is_alive(j->owner)) {
				job_free(j);
				continue;
			}
			j->thumb = make_thumb(j->path);
		} else {
			g_mutex_lock(&qlock);
			int fw = j->fit_w, fh = j->fit_h;
			g_mutex_unlock(&qlock);
			if (j->refit) {
				j->pic = refitted(j->refit, fw, fh);
			} else {
				GError *err = NULL;
				j->pic = decode(j->path, j->box, NULL, &err);
				if (!j->pic)
					j->error = g_strdup(err ? err->message : "Pictures can't open this picture.");
				g_clear_error(&err);
				g_mutex_lock(&qlock);
				fw = j->fit_w;
				fh = j->fit_h;
				g_mutex_unlock(&qlock);
				if (j->pic)
					prepare(j->pic, fw, fh);
			}
		}
		if (timing)
			g_printerr("g4-pictures: %s %s: %.0f ms\n", j->kind == JOB_THUMB ? "thumbnail" : j->kind == JOB_SHOW ? "decoded" : "preloaded",
				   j->path, (g_get_monotonic_time() - t0) / 1000.0);
		g_idle_add_full(G_PRIORITY_DEFAULT, deliver, j, NULL);
	}
	return NULL;
}

static void push(Job *j)
{
	if (!worker)
		worker = g_thread_new("pictures-decode", work, NULL);
	g_mutex_lock(&qlock);
	j->seq = ++seq;
	queue = g_list_prepend(queue, j);
	g_cond_signal(&qcond);
	g_mutex_unlock(&qlock);
}

void pic_request(const char *path, int box, int fit_w, int fit_h, PicReady ready, gpointer data)
{
	if (!pending)
		pending = g_hash_table_new(g_str_hash, g_str_equal);
	Job *j = g_hash_table_lookup(pending, path);
	if (j && j->box != box)
		j = NULL;
	if (j) {
		/* Already on its way: wanted now, so first in the queue (if it is still in it). */
		g_mutex_lock(&qlock);
		if (ready) {
			j->kind = JOB_SHOW;
			j->seq = ++seq;
		}
		j->fit_w = fit_w;
		j->fit_h = fit_h;
		g_mutex_unlock(&qlock);
	} else {
		j = g_new0(Job, 1);
		j->kind = ready ? JOB_SHOW : JOB_PRELOAD;
		j->path = g_strdup(path);
		j->box = box;
		j->fit_w = fit_w;
		j->fit_h = fit_h;
		g_hash_table_insert(pending, j->path, j);
		push(j);
	}
	if (ready) {
		Waiter *wt = g_new(Waiter, 1);
		wt->ready = ready;
		wt->data = data;
		j->waiters = g_slist_prepend(j->waiters, wt);
	}
}

/* The window has its size now: scale the picture on its way to fit it. */
void pic_hint_fit(const char *path, int box, int fit_w, int fit_h)
{
	Job *j = pending ? g_hash_table_lookup(pending, path) : NULL;
	if (!j || j->box != box || fit_w < 50 || fit_h < 50)
		return;
	g_mutex_lock(&qlock);
	j->fit_w = fit_w;
	j->fit_h = fit_h;
	g_mutex_unlock(&qlock);
}

void pic_preload(const char *path, int box, int fit_w, int fit_h)
{
	if (pending && g_hash_table_contains(pending, path))
		return;
	Pic *p = pic_cached(path, box);
	if (p && !needs_fit(p, fit_w, fit_h)) {
		pic_unref(p);
		return;
	}
	/* Only the newest few: older ones are for pictures already gone past. */
	g_mutex_lock(&qlock);
	int n = 0;
	for (GList *l = queue, *next; l; l = next) {
		next = l->next;
		Job *j = l->data;
		if (j->kind == JOB_PRELOAD && !j->waiters && ++n >= 3) {
			queue = g_list_delete_link(queue, l);
			g_hash_table_remove(pending, j->path);
			job_free(j);
		}
	}
	g_mutex_unlock(&qlock);
	if (!pending)
		pending = g_hash_table_new(g_str_hash, g_str_equal);
	Job *j = g_new0(Job, 1);
	j->kind = JOB_PRELOAD;
	j->path = g_strdup(path);
	j->box = box;
	j->fit_w = fit_w;
	j->fit_h = fit_h;
	j->refit = p;           /* decoded already, for another size of window: only scale it again */
	g_hash_table_insert(pending, j->path, j);
	push(j);
}

void thumbs_init(ThumbReady ready)
{
	thumb_ready = ready;
	thumb_root = g_build_filename(g_get_user_cache_dir(), "thumbnails", NULL);
}

void thumb_request(guint owner, const char *path)
{
	Job *j = g_new0(Job, 1);
	j->kind = JOB_THUMB;
	j->owner = owner;
	j->path = g_strdup(path);
	push(j);
}

/* ---- Kinds of file ---- */

static GHashTable *types;       /* the MIME types GdkPixbuf's loaders read */

static void load_types(void)
{
	if (types)
		return;
	types = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GSList *formats = gdk_pixbuf_get_formats();
	for (GSList *l = formats; l; l = l->next) {
		char **mimes = gdk_pixbuf_format_get_mime_types(l->data);
		for (int i = 0; mimes && mimes[i]; i++)
			g_hash_table_add(types, g_strdup(mimes[i]));
		g_strfreev(mimes);
	}
	g_slist_free(formats);
}

gboolean is_picture_type(const char *mime)
{
	load_types();
	return mime && g_hash_table_contains(types, mime);
}

gboolean is_picture_name(const char *name)
{
	g_autofree char *mime = g_content_type_guess(name, NULL, 0, NULL);
	g_autofree char *m = g_content_type_get_mime_type(mime);
	return is_picture_type(m);
}

/* ---- Camera details ---- */

static char *entry_text(ExifData *ed, ExifIfd ifd, ExifTag tag)
{
	ExifEntry *e = exif_content_get_entry(ed->ifd[ifd], tag);
	if (!e)
		return NULL;
	char buf[256];
	exif_entry_get_value(e, buf, sizeof buf);
	g_strstrip(buf);
	return buf[0] ? g_strdup(buf) : NULL;
}

static void add(GPtrArray *a, const char *label, char *value)
{
	if (!value)
		return;
	g_ptr_array_add(a, g_strdup(label));
	g_ptr_array_add(a, value);
}

/* "2024:05:01 14:22:10" as "1 May 2024, 2:22 pm". */
static char *nice_date(char *s)
{
	int y, mo, d, h, mi, sec;
	if (!s || sscanf(s, "%d:%d:%d %d:%d:%d", &y, &mo, &d, &h, &mi, &sec) != 6)
		return s;
	g_autoptr(GDateTime) dt = g_date_time_new_local(y, mo, d, h, mi, sec);
	if (!dt)
		return s;
	g_free(s);
	g_autofree char *day = g_date_time_format(dt, "%-d %B %Y");
	return g_strdup_printf("%s, %d:%02d %s", day, h % 12 ? h % 12 : 12, mi, h < 12 ? "am" : "pm");
}

GPtrArray *exif_read(const char *path)
{
	ExifData *ed = exif_data_new_from_file(path);
	if (!ed)
		return NULL;
	GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
	char *make = entry_text(ed, EXIF_IFD_0, EXIF_TAG_MAKE), *model = entry_text(ed, EXIF_IFD_0, EXIF_TAG_MODEL);
	if (make && model) {
		/* "Canon" and "Canon EOS 5D": just the model. */
		g_autofree char *first = g_strdup(make);
		char *sp = strchr(first, ' ');
		if (sp)
			*sp = 0;
		if (g_ascii_strncasecmp(model, first, strlen(first)) == 0)
			add(a, "Camera", g_strdup(model));
		else
			add(a, "Camera", g_strdup_printf("%s %s", make, model));
	} else if (model || make) {
		add(a, "Camera", g_strdup(model ? model : make));
	}
	g_free(make);
	g_free(model);
	add(a, "Lens", entry_text(ed, EXIF_IFD_EXIF, (ExifTag)0xa434));
	char *taken = entry_text(ed, EXIF_IFD_EXIF, EXIF_TAG_DATE_TIME_ORIGINAL);
	add(a, "Taken", nice_date(taken));
	add(a, "Exposure", entry_text(ed, EXIF_IFD_EXIF, EXIF_TAG_EXPOSURE_TIME));
	add(a, "Aperture", entry_text(ed, EXIF_IFD_EXIF, EXIF_TAG_FNUMBER));
	add(a, "ISO", entry_text(ed, EXIF_IFD_EXIF, EXIF_TAG_ISO_SPEED_RATINGS));
	add(a, "Focal length", entry_text(ed, EXIF_IFD_EXIF, EXIF_TAG_FOCAL_LENGTH));
	add(a, "Flash", entry_text(ed, EXIF_IFD_EXIF, EXIF_TAG_FLASH));
	exif_data_unref(ed);
	if (!a->len) {
		g_ptr_array_unref(a);
		return NULL;
	}
	return a;
}
