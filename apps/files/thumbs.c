/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Thumbnails: previews of pictures and PDFs, made one at a time in a low-priority
 * thread and kept in the freedesktop.org cache (~/.cache/thumbnails/normal for 128
 * pixels, large for 256), which other programs share. Only what is on screen is
 * asked for, and the newest requests go first, so scrolling a folder of thousands
 * of photos shows the ones in view soonest.
 */
#include "files.h"
#include <glib/gstdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

typedef struct {
	guint loader, seq;
	char *base, *uri, *path;
	const char *type;
	gint64 mtime;
	int px;
	gboolean big, plain;
	GdkPixbuf *result;
} TJob;

static GThreadPool *pool;
static GHashTable *pixbuf_types;
static GMutex live_lock;
static GHashTable *live;
static guint seq;
static char *cache_root;
static GQueue big_lru = G_QUEUE_INIT;
#define BIG_KEEP 40

void thumbs_alive(guint id, gboolean alive);
void thumbs_alive(guint id, gboolean alive)
{
	g_mutex_lock(&live_lock);
	if (!live)
		live = g_hash_table_new(NULL, NULL);
	if (alive)
		g_hash_table_add(live, GUINT_TO_POINTER(id));
	else
		g_hash_table_remove(live, GUINT_TO_POINTER(id));
	g_mutex_unlock(&live_lock);
}

static gboolean is_alive(guint id)
{
	g_mutex_lock(&live_lock);
	gboolean r = live && g_hash_table_contains(live, GUINT_TO_POINTER(id));
	g_mutex_unlock(&live_lock);
	return r;
}

gboolean thumbs_can(const char *type, GFile *file)
{
	if (!pixbuf_types || !type || !g_file_peek_path(file))
		return FALSE;
	if (cache_root && g_str_has_prefix(g_file_peek_path(file), cache_root))
		return FALSE;
	if (have_mutool && !strcmp(type, "application/pdf"))
		return TRUE;
	return g_hash_table_contains(pixbuf_types, type);
}

static void job_free(TJob *j)
{
	g_free(j->base);
	g_free(j->uri);
	g_free(j->path);
	g_clear_object(&j->result);
	g_free(j);
}

/* ---- In the thread ---- */

static GdkPixbuf *render_pdf(const char *path, guint n)
{
	char *out = g_strdup_printf("%s/thumb-%u.png", temp_dir(), n);
	const char *argv[] = {"mutool", "draw", "-o", out, "-r", "36", path, "1", NULL};
	int status = -1;
	GdkPixbuf *pb = NULL;
	if (g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
			 NULL, NULL, NULL, NULL, &status, NULL) &&
	    g_spawn_check_wait_status(status, NULL))
		pb = gdk_pixbuf_new_from_file(out, NULL);
	g_remove(out); /* this run's own scratch file */
	g_free(out);
	return pb;
}

static GdkPixbuf *render(TJob *j, int size)
{
	if (!strcmp(j->type, "application/pdf"))
		return render_pdf(j->path, j->seq);
	int w = 0, h = 0;
	GdkPixbufFormat *f = gdk_pixbuf_get_file_info(j->path, &w, &h);
	if (!f)
		return NULL;
	/* Very big pictures would need hundreds of megabytes; JPEG scales while reading. */
	gboolean jpeg = !strcmp(j->type, "image/jpeg");
	if (w > 0 && h > 0 && (gint64)w * h > (jpeg ? 80000000 : 24000000))
		return NULL;
	GdkPixbuf *pb = (w > size || h > size || w <= 0) ? gdk_pixbuf_new_from_file_at_scale(j->path, size, size, TRUE, NULL)
						       : gdk_pixbuf_new_from_file(j->path, NULL);
	if (pb) {
		GdkPixbuf *o = gdk_pixbuf_apply_embedded_orientation(pb);
		g_object_unref(pb);
		pb = o;
		int pw = gdk_pixbuf_get_width(pb), ph = gdk_pixbuf_get_height(pb);
		if (pw > size || ph > size) {
			double k = (double)size / MAX(pw, ph);
			GdkPixbuf *s = gdk_pixbuf_scale_simple(pb, MAX(1, (int)(pw * k + .5)), MAX(1, (int)(ph * k + .5)), GDK_INTERP_BILINEAR);
			g_object_unref(pb);
			pb = s;
		}
	}
	return pb;
}

static void save(GdkPixbuf *pb, const char *dir, const char *name, const char *uri, const char *mt)
{
	if (g_mkdir_with_parents(dir, 0700) < 0)
		return;
	char *dest = g_build_filename(dir, name, NULL);
	char *tmp = g_strdup_printf("%s.g4f%u.tmp", dest, (unsigned)getpid());
	if (gdk_pixbuf_save(pb, tmp, "png", NULL, "tEXt::Thumb::URI", uri, "tEXt::Thumb::MTime", mt,
			    "tEXt::Software", "G4 Linux Files", NULL)) {
		g_chmod(tmp, 0600);
		if (g_rename(tmp, dest) < 0)
			g_remove(tmp);
	} else
		g_remove(tmp);
	g_free(tmp);
	g_free(dest);
}

static GdkPixbuf *make(TJob *j)
{
	int size = j->big ? 256 : 128;
	char mt[32];
	snprintf(mt, sizeof mt, "%" G_GINT64_FORMAT, j->mtime);
	char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, j->uri, -1);
	char *name = g_strconcat(md5, ".png", NULL);
	char *dir = g_build_filename(cache_root, j->big ? "large" : "normal", NULL);
	char *path = g_build_filename(dir, name, NULL);
	GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, NULL);
	if (pb && g_strcmp0(gdk_pixbuf_get_option(pb, "tEXt::Thumb::MTime"), mt))
		g_clear_object(&pb);
	if (!pb) {
		char *fdir = g_build_filename(cache_root, "fail", "g4-files-1", NULL);
		char *fpath = g_build_filename(fdir, name, NULL);
		GdkPixbuf *fail = gdk_pixbuf_new_from_file(fpath, NULL);
		gboolean failed = fail && !g_strcmp0(gdk_pixbuf_get_option(fail, "tEXt::Thumb::MTime"), mt);
		g_clear_object(&fail);
		if (!failed) {
			pb = render(j, size);
			if (pb)
				save(pb, dir, name, j->uri, mt);
			else {
				GdkPixbuf *one = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, 1, 1);
				gdk_pixbuf_fill(one, 0);
				save(one, fdir, name, j->uri, mt);
				g_object_unref(one);
			}
		}
		g_free(fdir);
		g_free(fpath);
	}
	g_free(md5);
	g_free(name);
	g_free(dir);
	g_free(path);
	if (pb && !j->big) {
		int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
		int room = MAX(8, j->plain ? j->px : j->px - 6);
		if (w > room || h > room) {
			double k = (double)room / MAX(w, h);
			GdkPixbuf *s = gdk_pixbuf_scale_simple(pb, MAX(1, (int)(w * k + .5)), MAX(1, (int)(h * k + .5)), GDK_INTERP_BILINEAR);
			g_object_unref(pb);
			pb = s;
		}
	}
	return pb;
}

static gboolean deliver(gpointer p);

static void work(gpointer data, gpointer u)
{
	(void)u;
	static __thread gboolean niced;
	if (!niced) {
		/* Linux's nice is per thread: this one yields to the window. */
		setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 12);
		niced = TRUE;
	}
	TJob *j = data;
	if (is_alive(j->loader))
		j->result = make(j);
	g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, deliver, j, NULL);
}

static int newest_first(gconstpointer a, gconstpointer b, gpointer u)
{
	(void)u;
	guint x = ((const TJob *)a)->seq, y = ((const TJob *)b)->seq;
	return (x < y) - (x > y);
}

/* ---- Back in the window's thread ---- */

/* A picture in the grid: framed in white with a soft shadow, the way the Mac shows them. */
static cairo_surface_t *decorate(GdkPixbuf *pb, int px)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
	cairo_t *cr = cairo_create(s);
	int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
	double x = (px - w) / 2.0, y = px - h - 3;
	x = (int)x;
	y = (int)y;
	if (w >= 24 && h >= 24) {
		for (int i = 3; i >= 1; i--) {
			cairo_rectangle(cr, x - 1 - i * .5, y - 1 + i * .5, w + 2 + i, h + 2 + i * .5);
			cairo_set_source_rgba(cr, 0, 0, 0, .06);
			cairo_fill(cr);
		}
		cairo_rectangle(cr, x - 2, y - 2, w + 4, h + 4);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_fill(cr);
	}
	gdk_cairo_set_source_pixbuf(cr, pb, x, y);
	cairo_paint(cr);
	if (w >= 24 && h >= 24) {
		cairo_rectangle(cr, x - 2.5, y - 2.5, w + 5, h + 5);
		cairo_set_source_rgba(cr, 0, 0, 0, .18);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	}
	cairo_destroy(cr);
	return s;
}

static void notify_row(Entry *e)
{
	GtkTreeModel *m = GTK_TREE_MODEL(e->owner->store);
	GtkTreePath *p = gtk_tree_model_get_path(m, &e->iter);
	gtk_tree_model_row_changed(m, p, &e->iter);
	gtk_tree_path_free(p);
}

void thumbs_forget(Entry *e);
void thumbs_forget(Entry *e)
{
	if (e->lru) {
		g_queue_delete_link(&big_lru, e->lru);
		e->lru = NULL;
	}
	g_clear_object(&e->big);
}

static gboolean deliver(gpointer p)
{
	TJob *j = p;
	Loader *l = loader_by_id(j->loader);
	Entry *e = l ? g_hash_table_lookup(l->entries, j->base) : NULL;
	if (e && e->mtime == j->mtime && j->result) {
		if (j->big) {
			covers_entry_freed(e);
			thumbs_forget(e);
			e->big = g_object_ref(j->result);
			g_queue_push_tail(&big_lru, e);
			e->lru = big_lru.tail;
			/* Only the most recent few big previews stay in memory. */
			while (big_lru.length > BIG_KEEP) {
				Entry *old = g_queue_peek_head(&big_lru);
				covers_entry_freed(old);
				thumbs_forget(old);
				old->big_asked = 0;
			}
		} else if (j->px == e->thumb_px && j->plain == e->thumb_plain) {
			/* (A preview asked for at another size since is on its way: not this one.) */
			g_clear_pointer(&e->thumb, cairo_surface_destroy);
			e->thumb = j->plain ? surface_from_pixbuf(j->result) : decorate(j->result, j->px);
			e->thumb_size = j->px;
		}
		notify_row(e);
	}
	job_free(j);
	return G_SOURCE_REMOVE;
}

static void request(Entry *e, gboolean big, int px, gboolean plain)
{
	if (!e || !e->can_thumb || !e->owner || !pool)
		return;
	if (big)
		e->big_asked = 1;
	else {
		e->thumb_asked = 1;
		e->thumb_px = px;
		e->thumb_plain = plain;
	}
	TJob *j = g_new0(TJob, 1);
	j->loader = e->owner->id;
	j->seq = ++seq;
	j->base = g_strdup(e->base);
	j->uri = g_file_get_uri(e->file);
	j->path = g_file_get_path(e->file);
	j->type = e->type;
	j->mtime = e->mtime;
	j->px = px;
	j->big = big;
	j->plain = plain;
	g_thread_pool_push(pool, j, NULL);
}

void thumbs_request(Entry *e, gboolean big, int px)
{
	request(e, big, px, FALSE);
}

/* Gallery's strip: the picture alone, without the white frame and shadow. */
void thumbs_request_plain(Entry *e, int px)
{
	request(e, FALSE, px, TRUE);
}

/* A preview from the cache only, made now: for Quick View and Get Info. */
GdkPixbuf *thumbs_load_now(GFile *file, const char *type, gint64 mtime, int px)
{
	(void)type;
	char *uri = g_file_get_uri(file);
	char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);
	char *name = g_strconcat(md5, ".png", NULL);
	char mt[32];
	snprintf(mt, sizeof mt, "%" G_GINT64_FORMAT, mtime);
	GdkPixbuf *pb = NULL;
	const char *dirs[] = {px > 128 ? "large" : "normal", px > 128 ? "normal" : "large"};
	for (int i = 0; i < 2 && !pb; i++) {
		char *path = g_build_filename(cache_root, dirs[i], name, NULL);
		pb = gdk_pixbuf_new_from_file(path, NULL);
		if (pb && g_strcmp0(gdk_pixbuf_get_option(pb, "tEXt::Thumb::MTime"), mt))
			g_clear_object(&pb);
		g_free(path);
	}
	g_free(uri);
	g_free(md5);
	g_free(name);
	return pb;
}

void thumbs_init(void)
{
	cache_root = g_build_filename(g_get_user_cache_dir(), "thumbnails", NULL);
	pixbuf_types = g_hash_table_new(g_str_hash, g_str_equal);
	GSList *formats = gdk_pixbuf_get_formats();
	for (GSList *f = formats; f; f = f->next) {
		if (gdk_pixbuf_format_is_disabled(f->data))
			continue;
		char **mimes = gdk_pixbuf_format_get_mime_types(f->data);
		for (char **m = mimes; m && *m; m++)
			g_hash_table_add(pixbuf_types, (char *)g_intern_string(*m));
		g_strfreev(mimes);
	}
	g_slist_free(formats);
	/* Not worth a preview: icons are already small pictures, and SVG is slow on a G4. */
	g_hash_table_remove(pixbuf_types, "image/x-icon");
	g_hash_table_remove(pixbuf_types, "image/vnd.microsoft.icon");
	g_hash_table_remove(pixbuf_types, "image/x-win-bitmap");
	g_hash_table_remove(pixbuf_types, "image/x-xpixmap");
	temp_dir();
	pool = g_thread_pool_new(work, NULL, 1, FALSE, NULL);
	g_thread_pool_set_sort_function(pool, newest_first, NULL);
}
