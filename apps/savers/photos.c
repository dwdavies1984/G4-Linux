/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Photos: the pictures in your Pictures folder, one after another, each slowly
 * panning and zooming (as documentary film-makers move across a still photograph),
 * crossfading from one to the next. With no pictures there, G4 Linux's wallpapers.
 *
 * Nothing ever waits for a picture, and the processor is never run hard: a thread of
 * its own, at the lowest priority there is, reads each one slowly (a JPEG at a half,
 * quarter or eighth of its size, by libjpeg itself), keeps a copy at the screen's size
 * in ~/.cache/g4linux/saver-photos so it's read from the original only once, turns it
 * into the graphics chip's own pixels, and hands it over; it then goes to the chip a
 * slice a frame, while the one on screen keeps moving. On screen, each frame is one picture drawn
 * (two while they crossfade): nothing the GeForce FX finds hard.
 *
 *   photos --window 0xID   (the lock screen)       photos --test   (to try it)
 *
 * Its settings, in ~/.config/g4linux/lock:
 *   photos.folder=~/Pictures   where the pictures are (and the folders inside it)
 *   photos.seconds=8           how long each is shown: 3 to 60
 *   photos.speed=1             how fast they move: 0.25 to 4
 *
 * Without 3D it still works: the pictures crossfade, still, drawn by the X server. */
#define _GNU_SOURCE
#include "saver.h"

#include <cairo-xlib.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define FADE 2.0                /* seconds of crossfade */
#define MAX_FILES 5000
#define MAX_BYTES (64 << 20)    /* a picture file bigger than this is skipped */
#define WALLPAPERS "/usr/share/g4linux/wallpapers"

/* ---- Finding the pictures ---- */

static GPtrArray *files;

static bool is_picture_name(const char *name)
{
	static const char *ext[] = {".jpg", ".jpeg", ".png", ".tif", ".tiff", ".webp", ".bmp", ".gif", ".jpe"};
	const char *dot = strrchr(name, '.');
	if (!dot)
		return false;
	for (unsigned i = 0; i < G_N_ELEMENTS(ext); i++)
		if (!g_ascii_strcasecmp(dot, ext[i]))
			return true;
	return false;
}

static void find_in(const char *dir, int depth)
{
	if (depth > 5 || files->len >= MAX_FILES)
		return;
	GDir *d = g_dir_open(dir, 0, NULL);
	if (!d)
		return;
	const char *name;
	while ((name = g_dir_read_name(d)) && files->len < MAX_FILES) {
		if (name[0] == '.')
			continue;
		char *path = g_build_filename(dir, name, NULL);
		struct stat st;
		if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
			find_in(path, depth + 1);
		else if (S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= MAX_BYTES && is_picture_name(name)) {
			g_ptr_array_add(files, path);
			path = NULL;
		}
		g_free(path);
	}
	g_dir_close(d);
}

static void find_pictures(void)
{
	files = g_ptr_array_new_with_free_func(g_free);
	const char *folder = setting_str("FOLDER");
	char *chosen = NULL;
	if (folder && folder[0] == '~')
		chosen = g_build_filename(g_get_home_dir(), folder + 1, NULL);
	else if (folder)
		chosen = g_strdup(folder);
	else {
		/* (Never the whole home folder, as an unset XDG_PICTURES_DIR can say.) */
		const char *xdg = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
		if (xdg && strcmp(xdg, g_get_home_dir()))
			chosen = g_strdup(xdg);
		else
			chosen = g_build_filename(g_get_home_dir(), "Pictures", NULL);
	}
	find_in(chosen, 0);
	if (!files->len) {
		/* G4 Linux's wallpapers: the large copies on bigger screens. */
		if (S.w > 1024 || S.h > 768)
			find_in(WALLPAPERS "/large", 5);
		if (!files->len)
			find_in(WALLPAPERS, 5);
		if (S.debug)
			say("no pictures in %s: the wallpapers instead (%u)", chosen, files->len);
	} else if (S.debug)
		say("%u pictures in %s", files->len, chosen);
	g_free(chosen);
	/* In a shuffled order, a different one each time. */
	GRand *r = g_rand_new_with_seed(S.seed);
	for (guint i = files->len; i > 1; i--) {
		guint j = g_rand_int_range(r, 0, (gint32)i);
		gpointer a = files->pdata[i - 1];
		files->pdata[i - 1] = files->pdata[j];
		files->pdata[j] = a;
	}
	g_rand_free(r);
}

/* ---- Reading them, on a thread of its own ---- */

/* A picture read and ready: its pixels as 32-bit words, 0xffRRGGBB in the
 * processor's own order (what OpenGL calls BGRA, UNSIGNED_INT_8_8_8_8_REV, and
 * cairo RGB24: the same on a big-endian G4 as on a PC). */
typedef struct {
	int tw, th;             /* its pixels' size */
	int pw, ph;             /* its proportions (the same, unless squeezed) */
	uint32_t *px;
	char *name;
} Picture;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static Picture *ready;          /* read, waiting to be taken */
static bool wanted;             /* the main thread would like another */
static bool none_left;          /* none of the files could be read */
static bool want_pot;           /* sides a power of two (no rectangle textures) */
static int max_side;

/* ---- Reading one gently ----
 *
 * A big photo is a second or two of a G4's processor, so it's read once and kept at
 * the screen's size (~/.cache/g4linux/saver-photos); a JPEG is read at a half, a
 * quarter or an eighth of its size by libjpeg itself, which costs a fraction; and the
 * reading goes slowly, a piece at a time with rests between, on a thread that has only
 * the time nothing else wants. The next picture is asked for as soon as one is shown,
 * so there are some ten seconds to do it in. */

static char *cache_dir;
static int cover_w, cover_h;    /* the size a picture is kept at: covering the screen */

/* Rest for three times as long as the work since the last rest took (a quarter of
 * the processor, at most); not in tests, which want their pictures now. */
static double worked_since;

static void rest(void)
{
	double t = now();
	if (!S.frames_mode && worked_since) {
		double d = (t - worked_since) * 3;
		if (d > .5)
			d = .5;
		if (d > .0005)
			g_usleep((gulong)(d * 1e6));
	}
	worked_since = now();
}

typedef struct {
	bool jpeg, too_big;
} Size;

static void on_size(GdkPixbufLoader *l, int w, int h, gpointer data)
{
	Size *s = data;
	if (w <= 0 || h <= 0 || (gint64)w * h > (s->jpeg ? 60000000 : 24000000)) {
		s->too_big = true;
		gdk_pixbuf_loader_set_size(l, 1, 1);
		return;
	}
	if (!s->jpeg)
		return;         /* (read whole, then made smaller here, in pieces) */
	/* libjpeg reads at 1/1, 1/2, 1/4 or 1/8: the smallest that still covers nine
	 * tenths of the screen. Asking for exactly that size means nothing is scaled
	 * after. */
	double k = fmax((double)cover_w / w, (double)cover_h / h) * .9;
	int d = 8;
	while (d > 1 && 1.0 / d < k)
		d /= 2;
	if (d > 1)
		gdk_pixbuf_loader_set_size(l, (w + d - 1) / d, (h + d - 1) / d);
}

static GdkPixbuf *read_file(const char *path)
{
	FILE *f = fopen(path, "rbe");
	if (!f)
		return NULL;
	GdkPixbufLoader *l = gdk_pixbuf_loader_new();
	const char *dot = strrchr(path, '.');
	Size size = {dot && (!g_ascii_strcasecmp(dot, ".jpg") || !g_ascii_strcasecmp(dot, ".jpeg") ||
			     !g_ascii_strcasecmp(dot, ".jpe")), false};
	g_signal_connect(l, "size-prepared", G_CALLBACK(on_size), &size);
	static guchar buf[16384];
	size_t n;
	bool ok = true;
	worked_since = now();
	while (ok && !size.too_big && (n = fread(buf, 1, sizeof buf, f)) > 0) {
		ok = gdk_pixbuf_loader_write(l, buf, n, NULL);
		rest();
	}
	fclose(f);
	ok = gdk_pixbuf_loader_close(l, NULL) && ok;
	GdkPixbuf *p = ok && !size.too_big ? gdk_pixbuf_loader_get_pixbuf(l) : NULL;
	if (p)
		g_object_ref(p);
	g_object_unref(l);
	if (p) {
		GdkPixbuf *turned = gdk_pixbuf_apply_embedded_orientation(p);
		g_object_unref(p);
		p = turned;
	}
	return p;
}

/* p made w x h, a band of rows at a time, resting between. */
static GdkPixbuf *scale_gently(GdkPixbuf *p, int w, int h)
{
	int pw = gdk_pixbuf_get_width(p), ph = gdk_pixbuf_get_height(p);
	GdkPixbuf *out = gdk_pixbuf_new(GDK_COLORSPACE_RGB, gdk_pixbuf_get_has_alpha(p), 8, w, h);
	if (!out)
		return NULL;
	double sx = (double)w / pw, sy = (double)h / ph;
	worked_since = now();
	for (int y = 0; y < h; y += 32) {
		int rows = MIN(32, h - y);
		gdk_pixbuf_scale(p, out, 0, y, w, rows, 0, 0, sx, sy, GDK_INTERP_BILINEAR);
		rest();
	}
	return out;
}

/* Where its screen-sized copy is kept: named for where it is, its size and age, and
 * the screen's. */
static char *cache_file(const char *path)
{
	struct stat st;
	if (!cache_dir || stat(path, &st))
		return NULL;
	g_autofree char *key = g_strdup_printf("%s\n%lld\n%lld\n%dx%d", path, (long long)st.st_size,
					       (long long)st.st_mtime, cover_w, cover_h);
	g_autofree char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, key, -1);
	return g_strdup_printf("%s/%s.jpg", cache_dir, sum);
}

/* The cache: at most 400 pictures (some 100 MB); the oldest go. */
static void tidy_cache(void)
{
	GDir *d = cache_dir ? g_dir_open(cache_dir, 0, NULL) : NULL;
	if (!d)
		return;
	GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
	const char *n;
	while ((n = g_dir_read_name(d)))
		if (g_str_has_suffix(n, ".jpg"))
			g_ptr_array_add(names, g_build_filename(cache_dir, n, NULL));
	g_dir_close(d);
	while (names->len > 400) {
		guint oldest = 0;
		time_t when = 0;
		for (guint i = 0; i < names->len; i++) {
			struct stat st;
			if (!stat(names->pdata[i], &st) && (!when || st.st_mtime < when))
				when = st.st_mtime, oldest = i;
		}
		unlink(names->pdata[oldest]);
		g_ptr_array_remove_index_fast(names, oldest);
	}
	g_ptr_array_free(names, TRUE);
}

static int pot(int n, int most)
{
	int p = 1;
	while (p < n && p < most)
		p *= 2;
	return p;
}

static Picture *make_picture(const char *path)
{
	/* Kept from before? Then that, which is quick. Otherwise the original, made to
	 * cover the screen, and kept for next time. */
	g_autofree char *kept = cache_file(path);
	GdkPixbuf *p = kept ? read_file(kept) : NULL;
	bool from_cache = p != NULL;
	if (!p)
		p = read_file(path);
	if (!p || gdk_pixbuf_get_bits_per_sample(p) != 8 || gdk_pixbuf_get_n_channels(p) < 3) {
		if (p)
			g_object_unref(p);
		return NULL;
	}
	int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p);
	if (!from_cache) {
		/* No bigger than covering the screen with a little room to zoom (its pan and
		 * zoom shows at most four fifths of it). */
		double k = fmax((double)cover_w / w, (double)cover_h / h) * 1.1;
		if (k < .77) {
			GdkPixbuf *sc = scale_gently(p, MAX(1, (int)lround(w * k)), MAX(1, (int)lround(h * k)));
			g_object_unref(p);
			if (!sc)
				return NULL;
			p = sc;
			w = gdk_pixbuf_get_width(p);
			h = gdk_pixbuf_get_height(p);
		}
		if (kept) {
			/* (Written whole under another name first: never half a picture.) */
			g_autofree char *part = g_strconcat(kept, ".part", NULL);
			if (gdk_pixbuf_save(p, part, "jpeg", NULL, "quality", "90", NULL))
				rename(part, kept);
			else
				unlink(part);
		}
		rest();
	}
	/* Its texture's size: no bigger than the chip takes; squeezed to powers of two
	 * where it must be (drawn unsqueezed). */
	int tw = w, th = h;
	if (tw > max_side || th > max_side) {
		double s = fmin((double)max_side / tw, (double)max_side / th);
		tw = MAX(1, (int)(tw * s));
		th = MAX(1, (int)(th * s));
	}
	if (want_pot) {
		tw = pot(tw, max_side);
		th = pot(th, max_side);
	}
	if (tw != w || th != h) {
		GdkPixbuf *sc = scale_gently(p, tw, th);
		g_object_unref(p);
		if (!sc)
			return NULL;
		p = sc;
	}
	int n = gdk_pixbuf_get_n_channels(p), rs = gdk_pixbuf_get_rowstride(p);
	bool alpha = gdk_pixbuf_get_has_alpha(p) && n == 4;
	const guchar *src = gdk_pixbuf_read_pixels(p);
	uint32_t *px = g_try_malloc((size_t)tw * th * 4);
	if (!px) {
		g_object_unref(p);
		return NULL;
	}
	/* Whole words, so the byte order takes care of itself; see-through parts on
	 * black. */
	worked_since = now();
	for (int y = 0; y < th; y++) {
		const guchar *a = src + (size_t)y * rs;
		uint32_t *d = px + (size_t)y * tw;
		for (int x = 0; x < tw; x++, a += n) {
			uint32_t al = alpha ? a[3] : 255;
			d[x] = 0xff000000u | (a[0] * al / 255) << 16 | (a[1] * al / 255) << 8 | (a[2] * al / 255);
		}
		if (y % 64 == 63)
			rest();
	}
	g_object_unref(p);
	Picture *pic = g_new0(Picture, 1);
	*pic = (Picture){tw, th, w, h, px, g_path_get_basename(path)};
	return pic;
}

static void free_picture(Picture *p)
{
	if (!p)
		return;
	g_free(p->px);
	g_free(p->name);
	g_free(p);
}

static void *reader(void *arg)
{
	(void)arg;
	/* Only the time nothing else wants (as the whole saver has, under the lock
	 * screen; this thread, always). */
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 19);
	struct sched_param sp = {0};
	pthread_setschedparam(pthread_self(), SCHED_IDLE, &sp);
	const char *xdg = g_getenv("XDG_CACHE_HOME");
	char *base = xdg && *xdg == '/' ? g_strdup(xdg) : g_build_filename(g_get_home_dir(), ".cache", NULL);
	cache_dir = g_build_filename(base, "g4linux", "saver-photos", NULL);
	g_free(base);
	if (g_mkdir_with_parents(cache_dir, 0700)) {
		g_free(cache_dir);
		cache_dir = NULL;
	}
	tidy_cache();
	find_pictures();
	guint next = 0, failed = 0;
	for (;;) {
		pthread_mutex_lock(&lock);
		while (!(wanted && !ready))
			pthread_cond_wait(&wake, &lock);
		wanted = false;
		pthread_mutex_unlock(&lock);
		Picture *p = NULL;
		while (!p && files->len && failed < files->len) {
			const char *path = files->pdata[next++ % files->len];
			p = make_picture(path);
			if (!p) {
				failed++;
				if (S.debug)
					say("couldn't read %s", path);
			}
		}
		pthread_mutex_lock(&lock);
		if (p) {
			failed = 0;
			ready = p;
		} else
			none_left = true;
		pthread_cond_broadcast(&wake);
		pthread_mutex_unlock(&lock);
		if (!p)
			return NULL;
	}
}

static void start_reader(bool pot_only, int most)
{
	cover_w = S.w;
	cover_h = S.h;
	want_pot = pot_only;
	max_side = most;
	pthread_t t;
	pthread_attr_t a;
	pthread_attr_init(&a);
	pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
	pthread_create(&t, &a, reader, NULL);
	pthread_attr_destroy(&a);
}

static void ask_for_one(void)
{
	pthread_mutex_lock(&lock);
	wanted = true;
	pthread_cond_broadcast(&wake);
	pthread_mutex_unlock(&lock);
}

/* The picture read, if there is one yet (wait: until there is, for tests). */
static Picture *take(bool wait)
{
	pthread_mutex_lock(&lock);
	while (wait && !ready && !none_left)
		pthread_cond_wait(&wake, &lock);
	Picture *p = ready;
	ready = NULL;
	pthread_mutex_unlock(&lock);
	return p;
}

/* ---- Showing them, with OpenGL ---- */

typedef struct {
	unsigned tex;
	int tw, th;             /* the texture's size */
	int pw, ph;             /* the picture's (proportions) */
	Picture *loading;       /* still going to the chip */
	int rows_done;
	bool ok;
	double began;           /* when it began to fade in */
	float from[3], to[3];   /* its pan and zoom: x, y (0 to 1) and zoom, start and end */
} Slide;

static Slide slides[3];
static int shown = -1, coming = -1;     /* which slide is on screen; which is on its way */
static GLenum target;
static double show_for;
static float aspect = 4.0f / 3;

static void plan_motion(Slide *s)
{
	/* From one place and zoom to another: one end nearer, the other further. */
	bool in = rnd() & 1;
	float z0 = 1 + frand() * .06f, z1 = 1.14f + frand() * .12f;
	s->from[2] = in ? z0 : z1;
	s->to[2] = in ? z1 : z0;
	for (int k = 0; k < 2; k++) {
		s->from[k] = .5f + srand1() * .5f;
		s->to[k] = .5f + srand1() * .5f;
	}
}

static void begin_upload(Slide *s, Picture *p)
{
	s->loading = p;
	s->rows_done = 0;
	s->ok = false;
	s->tw = p->tw;
	s->th = p->th;
	glBindTexture(target, s->tex);
	glTexImage2D(target, 0, GL_RGB8, s->tw, s->th, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
}

/* Some more rows to the chip: about 128 KB a frame (a couple of milliseconds on a
 * G4), or all of it for tests. */
static void continue_upload(Slide *s, bool all)
{
	Picture *p = s->loading;
	if (!p)
		return;
	int rows = all ? s->th : MAX(8, (128 << 10) / (s->tw * 4));
	if (rows > s->th - s->rows_done)
		rows = s->th - s->rows_done;
	glBindTexture(target, s->tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexSubImage2D(target, 0, 0, s->rows_done, s->tw, rows, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV,
			p->px + (size_t)s->rows_done * s->tw);
	s->rows_done += rows;
	if (s->rows_done >= s->th) {
		s->pw = p->pw;
		s->ph = p->ph;
		free_picture(p);
		s->loading = NULL;
		s->ok = true;
		plan_motion(s);
	}
}

static void draw_slide(const Slide *s, double t, float alpha)
{
	/* How far through its time on screen: its pan and zoom go on as long as it shows. */
	double life = show_for + 2 * FADE;
	float k = (float)clampf((float)((t - s->began) / life), 0, 1.2f);
	float zoom = mixf(s->from[2], s->to[2], k), cx = mixf(s->from[0], s->to[0], k), cy = mixf(s->from[1], s->to[1], k);
	/* The largest part of it with the screen's proportions, then zoomed in. */
	float pa = (float)s->pw / s->ph;
	float cw = 1, ch = 1;               /* (as fractions of the picture) */
	if (pa > aspect)
		cw = aspect / pa;
	else
		ch = pa / aspect;
	cw /= zoom;
	ch /= zoom;
	float x0 = (1 - cw) * cx, y0 = (1 - ch) * cy;
	float sx = target == GL_TEXTURE_RECTANGLE_ARB ? s->tw : 1, sy = target == GL_TEXTURE_RECTANGLE_ARB ? s->th : 1;
	float u0 = x0 * sx, u1 = (x0 + cw) * sx, v0 = y0 * sy, v1 = (y0 + ch) * sy;
	glBindTexture(target, s->tex);
	glColor4f(1, 1, 1, alpha);
	glBegin(GL_QUADS);
	/* (rows run top to bottom: v0 is the top) */
	glTexCoord2f(u0, v1), glVertex2f(-1, -1);
	glTexCoord2f(u1, v1), glVertex2f(1, -1);
	glTexCoord2f(u1, v0), glVertex2f(1, 1);
	glTexCoord2f(u0, v0), glVertex2f(-1, 1);
	glEnd();
}

static bool start(void)
{
	target = S.rect ? GL_TEXTURE_RECTANGLE_ARB : GL_TEXTURE_2D;
	int most = S.rect ? S.max_rect : S.max_tex;
	if (most <= 0)
		most = 1024;
	if (most > 4096)
		most = 4096;
	show_for = setting_num("SECONDS", 8, 3, 60);
	for (int i = 0; i < 3; i++) {
		glGenTextures(1, &slides[i].tex);
		glBindTexture(target, slides[i].tex);
		glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	/* Read at the screen's size (a little more, to zoom into). */
	start_reader(!S.rect, most);
	ask_for_one();
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_LIGHTING);
	glClearColor(0, 0, 0, 1);
	return true;
}

static void resize(int w, int h)
{
	glViewport(0, 0, w, h);
	aspect = (float)w / (h ? h : 1);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
}

/* A slide not on screen, not fading out, not on its way. */
static int free_slide(void)
{
	for (int i = 0; i < 3; i++)
		if (i != shown && i != coming && !slides[i].ok)
			return i;
	return -1;
}

static void draw(double t, double dt)
{
	(void)dt;
	/* A picture read? On its way to the chip, if there's room. */
	if (coming < 0 && free_slide() >= 0) {
		Picture *p = take(S.frames_mode);
		if (p) {
			coming = free_slide();
			begin_upload(&slides[coming], p);
			ask_for_one();          /* (the next, meanwhile) */
		}
	}
	if (coming >= 0 && slides[coming].loading)
		continue_upload(&slides[coming], S.frames_mode);
	/* Time for the next? It begins to fade in once it's all there. */
	bool due = shown < 0 || t - slides[shown].began >= show_for + FADE;
	if (due && coming >= 0 && slides[coming].ok) {
		slides[coming].began = t;
		shown = coming;
		coming = -1;
	}
	cost_mark();

	glEnable(target);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	/* The one before, under the one fading in (a slide is never reused while it
	 * might still be showing: there are three). */
	int before = -1;
	if (shown >= 0 && t - slides[shown].began < FADE)
		for (int i = 0; i < 3; i++)
			if (i != shown && i != coming && slides[i].ok && slides[i].began < slides[shown].began &&
			    (before < 0 || slides[i].began > slides[before].began))
				before = i;
	if (shown < 0 || (before < 0 && t - slides[shown].began < FADE))
		glClear(GL_COLOR_BUFFER_BIT);   /* (the first, fading in from black) */
	if (before >= 0) {
		glDisable(GL_BLEND);
		draw_slide(&slides[before], t, 1);
	}
	if (shown >= 0) {
		float a = (float)clampf((float)((t - slides[shown].began) / FADE), 0, 1);
		a = smooth(a);
		if (a < 1) {
			glEnable(GL_BLEND);
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		} else
			glDisable(GL_BLEND);
		draw_slide(&slides[shown], t, a);
	}
	/* The one before is done with once the new one is all there: free it for the
	 * next. */
	if (shown >= 0 && t - slides[shown].began >= FADE)
		for (int i = 0; i < 3; i++)
			if (i != shown && i != coming && slides[i].ok)
				slides[i].ok = false;
	glDisable(GL_BLEND);
	glDisable(target);
}

/* ---- Without OpenGL: still pictures, crossfading, drawn by the X server ---- */

static cairo_surface_t *soft_now, *soft_next, *soft_target;
static int now_w, now_h, next_w, next_h;
static double soft_since = -1, soft_fade_at = -1;
static bool soft_started;

static cairo_surface_t *soft_surface(cairo_t *cr, Picture *p, int w, int h)
{
	cairo_surface_t *img = cairo_image_surface_create_for_data((unsigned char *)p->px, CAIRO_FORMAT_RGB24,
								   p->tw, p->th, p->tw * 4);
	/* On the X server, at the screen's size, filling it. */
	cairo_surface_t *s = cairo_surface_create_similar(cairo_get_target(cr), CAIRO_CONTENT_COLOR, w, h);
	cairo_t *c = cairo_create(s);
	cairo_set_source_rgb(c, 0, 0, 0);
	cairo_paint(c);
	double k = fmax((double)w / p->tw, (double)h / p->th);
	cairo_translate(c, (w - p->tw * k) / 2, (h - p->th * k) / 2);
	cairo_scale(c, k, k);
	cairo_set_source_surface(c, img, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(c), CAIRO_FILTER_GOOD);
	cairo_paint(c);
	cairo_destroy(c);
	cairo_surface_destroy(img);
	return s;
}

/* A picture made for a screen of sw x sh, on this one (w x h). */
static void paint_scaled(cairo_t *cr, cairo_surface_t *s, int sw, int sh, int w, int h, double alpha)
{
	cairo_save(cr);
	cairo_scale(cr, (double)w / sw, (double)h / sh);
	cairo_set_source_surface(cr, s, 0, 0);
	if (alpha >= 1)
		cairo_paint(cr);
	else
		cairo_paint_with_alpha(cr, alpha);
	cairo_restore(cr);
}

static bool soft_frame(cairo_t *cr, int w, int h, double t)
{
	if (!soft_started) {
		soft_started = true;
		show_for = setting_num("SECONDS", 8, 3, 60);
		start_reader(false, 4096);
		ask_for_one();
	}
	/* A new picture to draw on (the start, or the screen's size changed): all of it
	 * again. */
	static int last_w, last_h;
	bool all = cairo_get_target(cr) != soft_target || w != last_w || h != last_h;
	soft_target = cairo_get_target(cr);
	last_w = w;
	last_h = h;
	if (!soft_next) {
		Picture *p = take(S.frames_mode);
		if (p) {
			soft_next = soft_surface(cr, p, w, h);
			next_w = w;
			next_h = h;
			free_picture(p);
			ask_for_one();
		}
	}
	if (soft_fade_at < 0 && soft_next && (!soft_now || t - soft_since >= show_for))
		soft_fade_at = t;
	if (soft_fade_at < 0) {
		if (all && soft_now)
			paint_scaled(cr, soft_now, now_w, now_h, w, h, 1);
		return all && soft_now;
	}
	double a = fmin(1, (t - soft_fade_at) / (FADE * .75));
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgb(cr, 0, 0, 0);
	cairo_paint(cr);
	if (soft_now)
		paint_scaled(cr, soft_now, now_w, now_h, w, h, 1);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	paint_scaled(cr, soft_next, next_w, next_h, w, h, a);
	if (a >= 1) {
		if (soft_now)
			cairo_surface_destroy(soft_now);
		soft_now = soft_next;
		now_w = next_w;
		now_h = next_h;
		soft_next = NULL;
		soft_since = t;
		soft_fade_at = -1;
	}
	return true;
}

int main(int argc, char **argv)
{
	static const SaverInfo info = {
		.name = "photos",
		.title = "Photos",
		.start = start,
		.resize = resize,
		.draw = draw,
		.soft_frame = soft_frame,
		.soft_fps = 12,
	};
	int status = saver_main(&info, argc, argv);
	/* (Not exit(): the reader may be half way through a picture.) */
	fflush(stdout);
	_exit(status);
}
