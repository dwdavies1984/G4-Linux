/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The engine: mpv, showing the video in our own window, with our own controls over it.
 *
 * Three ways, chosen once (the library's menu: Show Video With; or G4_VIDEOS_RENDER=
 * xv|sw|gl):
 *   XVideo     mpv's own video output (vo=xv) inside our window: the graphics chip turns
 *              the decoded YUV picture to RGB and scales it, as it comes from the decoder
 *              (planar 4:2:0, which a GeForce FX's or Radeon's XVideo takes as it is), so
 *              the processor only decodes. Where the X server has no XVideo, mpv's plain X11
 *              output instead (vo=x11). The controls are then opaque: X can't blend a
 *              window over another's video without a compositor.
 *   software   libmpv's render API, mpv's software renderer: libswscale (AltiVec on a G4)
 *              turns it to RGB at the size it's shown, into a picture the window paints.
 *              The controls are translucent over it.
 *   OpenGL     libmpv's render API into a GtkGLArea, at mpv's cheapest settings, where
 *              there's real 3D (OpenGL 2.1 or later). GTK 3 copies the picture back from the
 *              chip to draw it, so on a G4 this is rarely the cheapest.
 * Automatic is XVideo where the X server has the extension, else software.
 *
 * mpv's options, chosen for a G4 (one processor, no help decoding):
 *   hwdec=no                 nothing to decode on but the processor
 *   vd-lavc-threads=1        one: frame threads only add delay and memory on one core
 *   vd-lavc-fast, vd-lavc-skiploopfilter=nonref
 *                            H.264's corners cut where it barely shows (the deblocking
 *                            of frames nothing else refers to): much the costliest part
 *   framedrop=vo             a late frame is skipped, not shown late, keeping the sound
 *   scale/dscale/cscale=bilinear, no dithering, no linear or sigmoid scaling (OpenGL);
 *   sw-fast, sws-fast, sws-scaler=fast-bilinear, sws-allow-zimg=no (software: libswscale,
 *                            which has AltiVec, rather than zimg, which hasn't)
 *   video-timing-offset=0    frames handed over when they're due: the window's thread
 *                            never waits in mpv
 *   demuxer-max-bytes=32MiB  (150 by default: a quarter of a 12-inch's memory)
 *   keep-open                at the end, the last frame stays (and the controls)
 *
 * mpv runs in its own threads; it says it has news (an event, a frame) from them, and
 * that's handed to the window's thread with an idle call; between frames nothing runs
 * here, and paused, nothing at all.
 */
#include "videos.h"

#include <dlfcn.h>
#include <gdk/gdkx.h>
#include <math.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <mpv/render_gl.h>
#include <stdlib.h>
#include <string.h>

/* (the little of OpenGL used here, found at run time: GDK loads the library) */
#define GL_VERSION 0x1F02
#define GL_RENDERER 0x1F01
#define GL_FRAMEBUFFER_BINDING 0x8CA6
typedef const unsigned char *(*GetString)(unsigned);
typedef void (*GetIntegerv)(unsigned, int *);

struct Engine {
	int ref;
	gboolean dead;
	mpv_handle *mpv;
	mpv_render_context *rc;
	GtkWidget *widget;
	gboolean gl, embed;
	EngineCalls calls;
	gpointer u;
	char *path, *title;
	double start;
	gboolean paused, ended, audio_only, muted, loaded;
	double duration, volume;
	int vw, vh;
	gint wake_pending, update_pending;
	/* software */
	guint8 *buf;
	int bw, bh;
	size_t stride;
	cairo_surface_t *surf;
	gboolean frame_new, have_frame;
	/* counts */
	gint64 frames, render_us, render_max;
};

static Engine *eref(Engine *e)
{
	g_atomic_int_inc(&e->ref);
	return e;
}

static void eunref(Engine *e)
{
	if (!g_atomic_int_dec_and_test(&e->ref))
		return;
	g_free(e->path);
	g_free(e->title);
	g_free(e);
}

/* ---- Which renderer ---- */

static int gl_usable = -1;   /* -1 not yet known */

static void *proc(void *ctx, const char *name)
{
	(void)ctx;
	static void *(*glx)(const unsigned char *);
	if (!glx)
		glx = (void *(*)(const unsigned char *))dlsym(RTLD_DEFAULT, "glXGetProcAddressARB");
	void *p = glx ? glx((const unsigned char *)name) : NULL;
	return p ? p : dlsym(RTLD_DEFAULT, name);
}

/* OpenGL 2.1 or later, and drawn by the chip, not in software (llvmpipe and its kind are
 * slower at this than mpv's own software renderer). */
static gboolean judge_gl(void)
{
	GetString gs = (GetString)proc(NULL, "glGetString");
	if (!gs)
		return FALSE;
	const char *v = (const char *)gs(GL_VERSION), *r = (const char *)gs(GL_RENDERER);
	int major = 0, minor = 0;
	if (v)
		sscanf(v, "%d.%d", &major, &minor);
	gboolean soft = !r || strstr(r, "llvmpipe") || strstr(r, "softpipe") || strstr(r, "swrast") || strstr(r, "Software");
	gboolean forced = g_getenv("G4_VIDEOS_RENDER") && !strcmp(g_getenv("G4_VIDEOS_RENDER"), "gl");
	gboolean ok = (major > 2 || (major == 2 && minor >= 1)) && (!soft || forced);
	if (g_getenv("G4_VIDEOS_TIMING"))
		g_printerr("g4-videos: OpenGL %s on %s: %s\n", v ? v : "?", r ? r : "?", ok ? "used" : "not used");
	return ok;
}

/* (Asked for or not, never on OpenGL older than 2.1: GTK's GL area itself needs 2.0, and
 * stops the program without it, as on a PowerBook's GeForce FX 5200, whose Mesa gives
 * 1.5.) G4_VIDEOS_RENDER=gl allows a software OpenGL (llvmpipe), for the tests. */
static gboolean want_gl(void)
{
	if (gl_usable >= 0)
		return gl_usable;
	/* Once: a context on the screen, to ask what it is. */
	gl_usable = 0;
	GdkWindow *root = gdk_screen_get_root_window(gdk_screen_get_default());
	GError *err = NULL;
	GdkGLContext *c = gdk_window_create_gl_context(root, &err);
	if (c && gdk_gl_context_realize(c, &err)) {
		gdk_gl_context_make_current(c);
		gl_usable = judge_gl();
		gdk_gl_context_clear_current();
	}
	g_clear_error(&err);
	g_clear_object(&c);
	return gl_usable;
}

static gboolean has_xvideo(void)
{
	GdkDisplay *d = gdk_display_get_default();
	if (!GDK_IS_X11_DISPLAY(d))
		return FALSE;
	int op, ev, er;
	return XQueryExtension(GDK_DISPLAY_XDISPLAY(d), "XVideo", &op, &ev, &er);
}

/* XVideo (in our window, mpv's own output), OpenGL or software. */
static int choose(void)
{
	const char *force = g_getenv("G4_VIDEOS_RENDER");
	int out = vset.output;
	if (force)
		out = !strcmp(force, "gl") ? OUT_GL : !strcmp(force, "xv") ? OUT_XV : OUT_SW;
	if (out == OUT_AUTO)
		out = has_xvideo() ? OUT_XV : OUT_SW;
	if (out == OUT_GL && !want_gl())
		out = OUT_SW;
	return out;
}

/* ---- News from mpv ---- */

static void read_state(Engine *e)
{
	int flag = 0;
	double d = 0;
	if (mpv_get_property(e->mpv, "pause", MPV_FORMAT_FLAG, &flag) >= 0)
		e->paused = flag;
	if (mpv_get_property(e->mpv, "eof-reached", MPV_FORMAT_FLAG, &flag) >= 0)
		e->ended = flag;
	if (mpv_get_property(e->mpv, "duration", MPV_FORMAT_DOUBLE, &d) >= 0)
		e->duration = d;
	if (mpv_get_property(e->mpv, "volume", MPV_FORMAT_DOUBLE, &d) >= 0)
		e->volume = d;
	if (mpv_get_property(e->mpv, "mute", MPV_FORMAT_FLAG, &flag) >= 0)
		e->muted = flag;
	/* (a stream's title changes: a radio station's song) */
	char *t = mpv_get_property_string(e->mpv, "media-title");
	if (t && g_strcmp0(t, e->title)) {
		g_free(e->title);
		e->title = g_strdup(t);
	}
	mpv_free(t);
}

static void read_size(Engine *e)
{
	gint64 w = 0, h = 0;
	mpv_get_property(e->mpv, "dwidth", MPV_FORMAT_INT64, &w);
	mpv_get_property(e->mpv, "dheight", MPV_FORMAT_INT64, &h);
	e->vw = (int)w;
	e->vh = (int)h;
	char *vid = mpv_get_property_string(e->mpv, "vid");
	/* (no video track: sound alone; a video's size may only come with its first frame) */
	e->audio_only = !vid || !strcmp(vid, "no");
	mpv_free(vid);
}

static gboolean on_wake(gpointer p)
{
	Engine *e = p;
	g_atomic_int_set(&e->wake_pending, 0);
	while (!e->dead) {
		mpv_event *ev = mpv_wait_event(e->mpv, 0);
		if (ev->event_id == MPV_EVENT_NONE)
			break;
		switch (ev->event_id) {
		case MPV_EVENT_FILE_LOADED: {
			e->loaded = TRUE;
			char *t = mpv_get_property_string(e->mpv, "media-title");
			g_free(e->title);
			e->title = g_strdup(t);
			mpv_free(t);
			read_state(e);
			read_size(e);
			if (g_getenv("G4_VIDEOS_TEST")) {
				g_autoptr(GPtrArray) a = engine_tracks(e, "audio"), s = engine_tracks(e, "sub"), c = engine_chapters(e),
						     t = engine_titles(e), l = engine_playlist(e);
				g_printerr("g4-videos: to choose from: %u sound, %u subtitles, %u chapters, %u titles, %u in the playlist\n",
					   a->len, s->len, c->len, t->len, l->len);
				for (guint i = 0; i < a->len; i++)
					g_printerr("g4-videos:   sound: %s%s\n", ((Choice *)a->pdata[i])->label, ((Choice *)a->pdata[i])->selected ? " (chosen)" : "");
				for (guint i = 0; i < s->len; i++)
					g_printerr("g4-videos:   subtitles: %s%s\n", ((Choice *)s->pdata[i])->label, ((Choice *)s->pdata[i])->selected ? " (chosen)" : "");
			}
			if (e->calls.ready)
				e->calls.ready(e->u, e->vw, e->vh, e->audio_only);
			break;
		}
		case MPV_EVENT_VIDEO_RECONFIG:
			if (e->loaded) {
				int ow = e->vw, oh = e->vh;
				read_size(e);
				if ((ow != e->vw || oh != e->vh) && e->calls.ready)
					e->calls.ready(e->u, e->vw, e->vh, e->audio_only);
			}
			break;
		case MPV_EVENT_PROPERTY_CHANGE:
			read_state(e);
			if (e->calls.state)
				e->calls.state(e->u);
			break;
		case MPV_EVENT_END_FILE: {
			mpv_event_end_file *f = ev->data;
			if (f->reason == MPV_END_FILE_REASON_ERROR && e->calls.failed)
				e->calls.failed(e->u, mpv_error_string(f->error));
			break;
		}
		default:
			break;
		}
	}
	eunref(e);
	return G_SOURCE_REMOVE;
}

static void wakeup(void *p)
{
	Engine *e = p;
	if (g_atomic_int_compare_and_exchange(&e->wake_pending, 0, 1))
		g_idle_add_full(G_PRIORITY_DEFAULT, on_wake, eref(e), NULL);
}

static gboolean on_update(gpointer p)
{
	Engine *e = p;
	g_atomic_int_set(&e->update_pending, 0);
	if (!e->dead && e->rc) {
		guint64 flags = mpv_render_context_update(e->rc);
		if (flags & MPV_RENDER_UPDATE_FRAME) {
			e->frame_new = TRUE;
			if (e->gl)
				gtk_gl_area_queue_render(GTK_GL_AREA(e->widget));
			else
				gtk_widget_queue_draw(e->widget);
		}
	}
	eunref(e);
	return G_SOURCE_REMOVE;
}

static void update(void *p)
{
	Engine *e = p;
	if (g_atomic_int_compare_and_exchange(&e->update_pending, 0, 1))
		g_idle_add_full(G_PRIORITY_HIGH_IDLE, on_update, eref(e), NULL);
}

/* A DVD: its disc (a block device) or a folder with VIDEO_TS (a mounted disc, or a copy
 * of one): mpv's own DVD reader (libdvdnav), the longest title. */
gboolean is_dvd(const char *path)
{
	if (g_str_has_prefix(path, "/dev/"))
		return TRUE;
	/* (a disc's image) */
	if (g_str_has_suffix(path, ".iso") || g_str_has_suffix(path, ".ISO"))
		return TRUE;
	g_autofree char *base = g_path_get_basename(path);
	if (!g_ascii_strcasecmp(base, "VIDEO_TS") && g_file_test(path, G_FILE_TEST_IS_DIR))
		return TRUE;
	g_autofree char *ts = g_build_filename(path, "VIDEO_TS", NULL);
	return g_file_test(ts, G_FILE_TEST_IS_DIR);
}

/* (names sorted as people do: "Episode 2" before "Episode 10") */
static int by_name(gconstpointer a, gconstpointer b)
{
	g_autofree char *x = g_utf8_collate_key_for_filename(*(char *const *)a, -1);
	g_autofree char *y = g_utf8_collate_key_for_filename(*(char *const *)b, -1);
	return strcmp(x, y);
}

/* What it is decides how mpv's asked for it:
 *   cdda://DEVICE   an audio CD: its tracks are the chapters
 *   a DVD           its longest title (mpv's DVD reader, libdvdnav; libdvdcss for
 *                   scrambled ones). mpv shows no DVD menus: the titles and chapters are
 *                   offered instead.
 *   a folder        every video in it, by name, as a playlist
 *   an address      streamed (http, https, rtsp...: a radio station, say)
 *   a file          (an .m3u or .pls is a playlist: mpv reads it) */
static void load(Engine *e)
{
	const char *path = e->path;
	if (g_str_has_prefix(path, "cdda://")) {
		if (path[7])
			mpv_set_option_string(e->mpv, "cdrom-device", path + 7);
		const char *cmd[] = {"loadfile", "cdda://", NULL};
		mpv_command_async(e->mpv, 0, cmd);
		return;
	}
	if (!is_url(path) && is_dvd(path)) {
		mpv_set_option_string(e->mpv, "dvd-device", path);
		const char *cmd[] = {"loadfile", "dvd://", NULL};
		mpv_command_async(e->mpv, 0, cmd);
		return;
	}
	if (!is_url(path) && g_file_test(path, G_FILE_TEST_IS_DIR)) {
		GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
		GDir *d = g_dir_open(path, 0, NULL);
		const char *n;
		while (d && (n = g_dir_read_name(d)))
			if (n[0] != '.' && (is_video_name(n) || is_audio_name(n)))
				g_ptr_array_add(files, g_build_filename(path, n, NULL));
		if (d)
			g_dir_close(d);
		g_ptr_array_sort(files, by_name);
		for (guint i = 0; i < files->len; i++) {
			const char *cmd[] = {"loadfile", files->pdata[i], i ? "append" : "replace", NULL};
			mpv_command_async(e->mpv, 0, cmd);
		}
		if (!files->len && e->calls.failed)
			e->calls.failed(e->u, "There are no videos in this folder.");
		g_ptr_array_unref(files);
		return;
	}
	const char *cmd[] = {"loadfile", path, NULL};
	mpv_command_async(e->mpv, 0, cmd);
}

/* ---- XVideo: mpv's own output, in our window ---- */

static void embed_realize(GtkWidget *w, Engine *e)
{
	GdkWindow *win = gtk_widget_get_window(w);
	/* A window of its own on the X server, for mpv to put its video window in (GDK then
	 * makes the controls' windows, above it, real ones too, so they stay on top). */
	gdk_window_ensure_native(win);
	gint64 xid = (gint64)gdk_x11_window_get_xid(win);
	mpv_set_option(e->mpv, "wid", MPV_FORMAT_INT64, &xid);
	load(e);
}

static gboolean embed_draw(GtkWidget *w, cairo_t *cr, Engine *e)
{
	(void)w; (void)e;
	cairo_set_source_rgb(cr, 0, 0, 0);
	cairo_paint(cr);
	return TRUE;
}

/* ---- Drawing: OpenGL ---- */

static void gl_realize(GtkGLArea *a, Engine *e)
{
	gtk_gl_area_make_current(a);
	if (gtk_gl_area_get_error(a)) {
		/* (no context to be had: the software renderer instead) */
		if (e->calls.failed)
			e->calls.failed(e->u, "gl");
		return;
	}
	mpv_opengl_init_params init = {.get_proc_address = proc};
	mpv_render_param params[] = {
		{MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_OPENGL},
		{MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &init},
		{0, NULL},
	};
	if (mpv_render_context_create(&e->rc, e->mpv, params) < 0) {
		e->rc = NULL;
		if (e->calls.failed)
			e->calls.failed(e->u, "gl");
		return;
	}
	mpv_render_context_set_update_callback(e->rc, update, e);
	/* (the file once there's somewhere to draw it: mpv sets up its video output as it
	 * starts, and finds none without this) */
	load(e);
}

static void gl_unrealize(GtkGLArea *a, Engine *e)
{
	if (!e->rc)
		return;
	gtk_gl_area_make_current(a);
	mpv_render_context_set_update_callback(e->rc, NULL, NULL);
	mpv_render_context_free(e->rc);
	e->rc = NULL;
}

static gboolean gl_render(GtkGLArea *a, GdkGLContext *c, Engine *e)
{
	(void)c;
	if (!e->rc)
		return FALSE;
	gint64 t0 = g_get_monotonic_time();
	static GetIntegerv gi;
	if (!gi)
		gi = (GetIntegerv)proc(NULL, "glGetIntegerv");
	int fbo = 0;
	if (gi)
		gi(GL_FRAMEBUFFER_BINDING, &fbo);
	int sc = gtk_widget_get_scale_factor(GTK_WIDGET(a));
	mpv_opengl_fbo f = {fbo, gtk_widget_get_allocated_width(GTK_WIDGET(a)) * sc, gtk_widget_get_allocated_height(GTK_WIDGET(a)) * sc, 0};
	int flip = 1;
	mpv_render_param p[] = {{MPV_RENDER_PARAM_OPENGL_FBO, &f}, {MPV_RENDER_PARAM_FLIP_Y, &flip}, {0, NULL}};
	mpv_render_context_render(e->rc, p);
	if (e->frame_new) {
		e->frames++;
		e->frame_new = FALSE;
	}
	gint64 dt = g_get_monotonic_time() - t0;
	e->render_us += dt;
	e->render_max = MAX(e->render_max, dt);
	return TRUE;
}

/* ---- Drawing: software ---- */

static gboolean sw_start(Engine *e)
{
	mpv_render_param params[] = {
		{MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_SW},
		{0, NULL},
	};
	if (mpv_render_context_create(&e->rc, e->mpv, params) < 0) {
		e->rc = NULL;
		return FALSE;
	}
	mpv_render_context_set_update_callback(e->rc, update, e);
	return TRUE;
}

/* The video's place in w x h: fitted, centred. */
static void fit(Engine *e, int W, int H, int *x, int *y, int *w, int *h)
{
	double k = e->vw > 0 && e->vh > 0 ? MIN((double)W / e->vw, (double)H / e->vh) : 0;
	*w = MAX(2, (int)(e->vw * k) & ~1);
	*h = MAX(2, (int)(e->vh * k) & ~1);
	*x = (W - *w) / 2;
	*y = (H - *h) / 2;
}

static gboolean sw_draw(GtkWidget *wd, cairo_t *cr, Engine *e)
{
	int W = gtk_widget_get_allocated_width(wd), H = gtk_widget_get_allocated_height(wd);
	cairo_set_source_rgb(cr, 0, 0, 0);
	if (!e->rc || e->audio_only || e->vw <= 0) {
		cairo_paint(cr);
		return FALSE;
	}
	int x, y, w, h;
	fit(e, W, H, &x, &y, &w, &h);
	/* Black only beside the picture. */
	cairo_rectangle(cr, 0, 0, W, H);
	cairo_rectangle(cr, x, y, w, h);
	cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
	cairo_fill(cr);
	if (w != e->bw || h != e->bh) {
		if (e->surf)
			cairo_surface_destroy(e->surf);
		free(e->buf);
		e->stride = ((size_t)w * 4 + 63) & ~(size_t)63;
		e->buf = NULL;
		if (posix_memalign((void **)&e->buf, 64, e->stride * h) != 0)
			e->buf = NULL;
		e->surf = e->buf ? cairo_image_surface_create_for_data(e->buf, CAIRO_FORMAT_RGB24, w, h, (int)e->stride) : NULL;
		e->bw = w;
		e->bh = h;
		e->have_frame = FALSE;
	}
	if (!e->surf)
		return FALSE;
	if (e->frame_new || !e->have_frame) {
		gint64 t0 = g_get_monotonic_time();
		int size[2] = {w, h};
		/* cairo's pixels are words: blue first in memory on a PC, last on a G4. */
		const char *format = G_BYTE_ORDER == G_LITTLE_ENDIAN ? "bgr0" : "0rgb";
		mpv_render_param p[] = {
			{MPV_RENDER_PARAM_SW_SIZE, size},
			{MPV_RENDER_PARAM_SW_FORMAT, (void *)format},
			{MPV_RENDER_PARAM_SW_STRIDE, &e->stride},
			{MPV_RENDER_PARAM_SW_POINTER, e->buf},
			{0, NULL},
		};
		cairo_surface_flush(e->surf);
		mpv_render_context_render(e->rc, p);
		cairo_surface_mark_dirty(e->surf);
		if (e->frame_new)
			e->frames++;
		e->frame_new = FALSE;
		e->have_frame = TRUE;
		gint64 dt = g_get_monotonic_time() - t0;
		e->render_us += dt;
		e->render_max = MAX(e->render_max, dt);
	}
	cairo_set_source_surface(cr, e->surf, x, y);
	cairo_paint(cr);
	return FALSE;
}

/* ---- Its outside ---- */

static void opt(mpv_handle *m, const char *k, const char *v)
{
	if (mpv_set_option_string(m, k, v) < 0 && g_getenv("G4_VIDEOS_TIMING"))
		g_printerr("g4-videos: mpv has no option %s=%s\n", k, v);
}

Engine *engine_new(const char *path, double start, const EngineCalls *calls, gpointer u)
{
	Engine *e = g_new0(Engine, 1);
	e->ref = 1;
	e->path = g_strdup(path);
	e->calls = *calls;
	e->u = u;
	e->volume = vset.volume;
	e->paused = FALSE;
	e->mpv = mpv_create();
	if (!e->mpv) {
		g_free(e->path);
		g_free(e);
		return NULL;
	}
	mpv_handle *m = e->mpv;
	opt(m, "config", "no");
	opt(m, "load-scripts", "no");
	opt(m, "ytdl", "no");
	opt(m, "terminal", "no");
	opt(m, "osc", "no");
	opt(m, "osd-level", "0");
	opt(m, "input-default-bindings", "no");
	opt(m, "input-vo-keyboard", "no");
	opt(m, "vo", "libmpv");
	opt(m, "hwdec", "no");
	opt(m, "vd-lavc-threads", "1");
	opt(m, "vd-lavc-fast", "yes");
	opt(m, "vd-lavc-skiploopfilter", "nonref");
	opt(m, "framedrop", "vo");
	opt(m, "keep-open", "yes");
	/* Frames handed over at their time, so drawing one never waits in the window's
	 * thread (mpv's default holds the render call up to 50 ms for it). */
	opt(m, "video-timing-offset", "0");
	opt(m, "demuxer-max-bytes", "32MiB");
	opt(m, "demuxer-max-back-bytes", "8MiB");
	opt(m, "audio-client-name", "Videos");
	opt(m, "audio-display", "no");
	/* The cheapest of mpv's OpenGL renderer... */
	opt(m, "scale", "bilinear");
	opt(m, "dscale", "bilinear");
	opt(m, "cscale", "bilinear");
	opt(m, "dither-depth", "no");
	opt(m, "correct-downscaling", "no");
	opt(m, "linear-downscaling", "no");
	opt(m, "sigmoid-upscaling", "no");
	opt(m, "deband", "no");
	opt(m, "hdr-compute-peak", "no");
	/* ...and of its software one. */
	opt(m, "sw-fast", "yes");   /* (mpv 0.41 and later) */
	opt(m, "sws-fast", "yes");
	/* libswscale, not zimg, for the colours and size: zimg runs a thread a processor and
	 * has no AltiVec; swscale has (and here cost a third: 12% of a PC's core for a DVD's
	 * picture, against 32%). */
	opt(m, "sws-allow-zimg", "no");
	opt(m, "sws-scaler", "fast-bilinear");
	int out = choose();
	e->gl = out == OUT_GL;
	e->embed = out == OUT_XV;
	if (e->embed) {
		/* XVideo, else plain X11, in our window; the pointer and keys are ours. */
		opt(m, "vo", "xv,x11");
		opt(m, "input-cursor", "no");
		opt(m, "cursor-autohide", "no");
	}
	const char *ao = g_getenv("G4_VIDEOS_AO");   /* (the tests': null) */
	if (ao)
		opt(m, "ao", ao);
	/* (for measuring: more of mpv's options, "name=value,name=value") */
	const char *more = g_getenv("G4_VIDEOS_MPV");
	g_auto(GStrv) extra = more ? g_strsplit(more, ",", -1) : NULL;
	for (int i = 0; extra && extra[i]; i++) {
		char *eq = strchr(extra[i], '=');
		if (eq) {
			*eq = 0;
			opt(m, extra[i], eq + 1);
		}
	}
	g_autofree char *vol = g_strdup_printf("%d", (int)vset.volume);
	opt(m, "volume", vol);
	if (start > 0) {
		char s[G_ASCII_DTOSTR_BUF_SIZE];
		g_ascii_formatd(s, sizeof s, "%.3f", start);
		opt(m, "start", s);
	}
	if (mpv_initialize(m) < 0) {
		mpv_terminate_destroy(m);
		g_free(e->path);
		g_free(e);
		return NULL;
	}
	mpv_observe_property(m, 0, "pause", MPV_FORMAT_FLAG);
	mpv_observe_property(m, 0, "eof-reached", MPV_FORMAT_FLAG);
	mpv_observe_property(m, 0, "duration", MPV_FORMAT_DOUBLE);
	mpv_observe_property(m, 0, "volume", MPV_FORMAT_DOUBLE);
	mpv_observe_property(m, 0, "mute", MPV_FORMAT_FLAG);
	mpv_observe_property(m, 0, "media-title", MPV_FORMAT_STRING);
	mpv_observe_property(m, 0, "playlist-pos", MPV_FORMAT_INT64);
	mpv_observe_property(m, 0, "playlist-count", MPV_FORMAT_INT64);
	mpv_observe_property(m, 0, "chapter", MPV_FORMAT_INT64);
	mpv_observe_property(m, 0, "aid", MPV_FORMAT_STRING);
	mpv_observe_property(m, 0, "sid", MPV_FORMAT_STRING);
	mpv_set_wakeup_callback(m, wakeup, e);
	if (e->embed) {
		e->widget = gtk_drawing_area_new();
		g_signal_connect(e->widget, "realize", G_CALLBACK(embed_realize), e);
		g_signal_connect(e->widget, "draw", G_CALLBACK(embed_draw), e);
	} else if (e->gl) {
		e->widget = gtk_gl_area_new();
		gtk_gl_area_set_auto_render(GTK_GL_AREA(e->widget), FALSE);
		g_signal_connect(e->widget, "realize", G_CALLBACK(gl_realize), e);
		g_signal_connect(e->widget, "unrealize", G_CALLBACK(gl_unrealize), e);
		g_signal_connect(e->widget, "render", G_CALLBACK(gl_render), e);
	} else {
		e->widget = gtk_drawing_area_new();
		g_signal_connect(e->widget, "draw", G_CALLBACK(sw_draw), e);
	}
	g_object_ref_sink(e->widget);
	if (!e->gl && !e->embed) {
		if (!sw_start(e)) {
			engine_free(e);
			return NULL;
		}
		load(e);
	}
	return e;
}

GtkWidget *engine_widget(Engine *e)
{
	return e->widget;
}

void engine_free(Engine *e)
{
	if (!e)
		return;
	e->dead = TRUE;
	mpv_set_wakeup_callback(e->mpv, NULL, NULL);
	if (e->rc) {
		if (e->gl && gtk_widget_get_realized(e->widget))
			gtk_gl_area_make_current(GTK_GL_AREA(e->widget));
		mpv_render_context_set_update_callback(e->rc, NULL, NULL);
		mpv_render_context_free(e->rc);
		e->rc = NULL;
	}
	mpv_terminate_destroy(e->mpv);
	e->mpv = NULL;
	g_signal_handlers_disconnect_by_data(e->widget, e);
	g_object_unref(e->widget);
	if (e->surf)
		cairo_surface_destroy(e->surf);
	free(e->buf);
	e->surf = NULL;
	e->buf = NULL;
	eunref(e);
}

void engine_toggle(Engine *e)
{
	if (e->ended) {
		/* At the end: from the start again. */
		engine_seek(e, 0, FALSE);
		engine_set_paused(e, FALSE);
		return;
	}
	const char *cmd[] = {"cycle", "pause", NULL};
	mpv_command_async(e->mpv, 0, cmd);
}

void engine_set_paused(Engine *e, gboolean paused)
{
	int f = paused;
	mpv_set_property_async(e->mpv, 0, "pause", MPV_FORMAT_FLAG, &f);
}

gboolean engine_paused(Engine *e)
{
	return e->paused;
}

gboolean engine_ended(Engine *e)
{
	return e->ended;
}

void engine_seek(Engine *e, double to, gboolean relative)
{
	char s[G_ASCII_DTOSTR_BUF_SIZE];
	g_ascii_formatd(s, sizeof s, "%.3f", to);
	const char *cmd[] = {"seek", s, relative ? "relative" : "absolute", NULL};
	mpv_command_async(e->mpv, 0, cmd);
}

double engine_position(Engine *e)
{
	double d = 0;
	if (e->mpv)
		mpv_get_property(e->mpv, "time-pos", MPV_FORMAT_DOUBLE, &d);
	return d;
}

double engine_duration(Engine *e)
{
	return e->duration;
}

void engine_set_volume(Engine *e, double v)
{
	v = CLAMP(v, 0, 100);
	mpv_set_property_async(e->mpv, 0, "volume", MPV_FORMAT_DOUBLE, &v);
	e->volume = v;
}

double engine_volume(Engine *e)
{
	return e->volume;
}

void engine_set_mute(Engine *e, gboolean m)
{
	int f = m;
	mpv_set_property_async(e->mpv, 0, "mute", MPV_FORMAT_FLAG, &f);
}

gboolean engine_muted(Engine *e)
{
	return e->muted;
}

const char *engine_renderer(Engine *e)
{
	if (!e->embed)
		return e->gl ? "OpenGL" : "software";
	/* (which of the two mpv found it could use) */
	static char vo[16];
	char *cur = e->mpv ? mpv_get_property_string(e->mpv, "current-vo") : NULL;
	g_strlcpy(vo, !g_strcmp0(cur, "xv") ? "XVideo" : !g_strcmp0(cur, "x11") ? "X11" : "XVideo or X11", sizeof vo);
	mpv_free(cur);
	return vo;
}

const char *engine_title(Engine *e)
{
	return e->title;
}

char *engine_stats(Engine *e)
{
	gint64 vo_drop = 0, dec_drop = 0;
	double fps = 0;
	mpv_get_property(e->mpv, "frame-drop-count", MPV_FORMAT_INT64, &vo_drop);
	mpv_get_property(e->mpv, "decoder-frame-drop-count", MPV_FORMAT_INT64, &dec_drop);
	mpv_get_property(e->mpv, "container-fps", MPV_FORMAT_DOUBLE, &fps);
	char *codec = mpv_get_property_string(e->mpv, "video-codec");
	char *s;
	if (e->embed) {
		/* (mpv draws these itself: how far it got is what there is to say) */
		gint64 n = 0;
		mpv_get_property(e->mpv, "estimated-frame-number", MPV_FORMAT_INT64, &n);
		s = g_strdup_printf("%s, %s %dx%d at %.2f fps: %" G_GINT64_FORMAT " frames played, %" G_GINT64_FORMAT
				    " dropped late, %" G_GINT64_FORMAT " dropped by the decoder",
				    engine_renderer(e), codec ? codec : "no video", e->vw, e->vh, fps, n, vo_drop, dec_drop);
	} else
		s = g_strdup_printf("%s, %s %dx%d at %.2f fps: %" G_GINT64_FORMAT " frames drawn (%.1f ms each on average, the slowest %.1f), "
				    "%" G_GINT64_FORMAT " dropped late, %" G_GINT64_FORMAT " dropped by the decoder",
				    engine_renderer(e), codec ? codec : "no video", e->vw, e->vh, fps, e->frames,
				    e->frames ? e->render_us / 1000.0 / e->frames : 0, e->render_max / 1000.0, vo_drop, dec_drop);
	mpv_free(codec);
	return s;
}

/* ---- Choices: tracks, chapters, titles, the playlist ---- */

void choice_free(Choice *c)
{
	if (c) {
		g_free(c->label);
		g_free(c);
	}
}

static const char *node_str(mpv_node *map, const char *key)
{
	for (int i = 0; map->format == MPV_FORMAT_NODE_MAP && i < map->u.list->num; i++)
		if (!strcmp(map->u.list->keys[i], key) && map->u.list->values[i].format == MPV_FORMAT_STRING)
			return map->u.list->values[i].u.string;
	return NULL;
}

static gint64 node_int(mpv_node *map, const char *key, gint64 none)
{
	for (int i = 0; map->format == MPV_FORMAT_NODE_MAP && i < map->u.list->num; i++)
		if (!strcmp(map->u.list->keys[i], key)) {
			mpv_node *v = &map->u.list->values[i];
			if (v->format == MPV_FORMAT_INT64)
				return v->u.int64;
			if (v->format == MPV_FORMAT_FLAG)
				return v->u.flag;
			if (v->format == MPV_FORMAT_DOUBLE)
				return (gint64)v->u.double_;
		}
	return none;
}

static double node_double(mpv_node *map, const char *key)
{
	for (int i = 0; map->format == MPV_FORMAT_NODE_MAP && i < map->u.list->num; i++)
		if (!strcmp(map->u.list->keys[i], key)) {
			mpv_node *v = &map->u.list->values[i];
			return v->format == MPV_FORMAT_DOUBLE ? v->u.double_ : v->format == MPV_FORMAT_INT64 ? (double)v->u.int64 : 0;
		}
	return 0;
}

static Choice *choice(gint64 id, char *label, gboolean selected)
{
	Choice *c = g_new0(Choice, 1);
	c->id = id;
	c->label = label;
	c->selected = selected;
	return c;
}

/* Languages as people say them (DVDs and files give ISO 639 codes). */
static const char *language(const char *code)
{
	static const char *const names[][2] = {
		{"en", "English"}, {"eng", "English"}, {"mi", "Māori"}, {"mri", "Māori"}, {"mao", "Māori"}, {"fr", "French"},
		{"fre", "French"}, {"fra", "French"}, {"de", "German"}, {"ger", "German"}, {"deu", "German"}, {"es", "Spanish"},
		{"spa", "Spanish"}, {"it", "Italian"}, {"ita", "Italian"}, {"nl", "Dutch"}, {"dut", "Dutch"}, {"nld", "Dutch"},
		{"pt", "Portuguese"}, {"por", "Portuguese"}, {"sv", "Swedish"}, {"swe", "Swedish"}, {"da", "Danish"},
		{"dan", "Danish"}, {"no", "Norwegian"}, {"nor", "Norwegian"}, {"fi", "Finnish"}, {"fin", "Finnish"},
		{"pl", "Polish"}, {"pol", "Polish"}, {"ru", "Russian"}, {"rus", "Russian"}, {"ja", "Japanese"},
		{"jpn", "Japanese"}, {"zh", "Chinese"}, {"chi", "Chinese"}, {"zho", "Chinese"}, {"ko", "Korean"},
		{"kor", "Korean"}, {"el", "Greek"}, {"gre", "Greek"}, {"he", "Hebrew"}, {"heb", "Hebrew"}, {"ar", "Arabic"},
		{"ara", "Arabic"}, {"hi", "Hindi"}, {"hin", "Hindi"}, {"tr", "Turkish"}, {"tur", "Turkish"}, {"cs", "Czech"},
		{"cze", "Czech"}, {"hu", "Hungarian"}, {"hun", "Hungarian"}, {"is", "Icelandic"}, {"ice", "Icelandic"},
	};
	for (guint i = 0; code && i < G_N_ELEMENTS(names); i++)
		if (!g_ascii_strcasecmp(code, names[i][0]))
			return names[i][1];
	return code;
}

GPtrArray *engine_tracks(Engine *e, const char *type)
{
	GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)choice_free);
	mpv_node n;
	if (!e->mpv || mpv_get_property(e->mpv, "track-list", MPV_FORMAT_NODE, &n) < 0)
		return a;
	int number = 0;
	for (int i = 0; n.format == MPV_FORMAT_NODE_ARRAY && i < n.u.list->num; i++) {
		mpv_node *t = &n.u.list->values[i];
		if (g_strcmp0(node_str(t, "type"), type))
			continue;
		number++;
		const char *title = node_str(t, "title"), *lang = language(node_str(t, "lang")), *codec = node_str(t, "codec");
		gint64 ch = node_int(t, "demux-channel-count", 0);
		GString *l = g_string_new(title && *title ? title : lang ? lang : "");
		if (!l->len)
			g_string_printf(l, "%s %d", !strcmp(type, "sub") ? "Subtitles" : "Track", number);
		if (lang && title && *title && !strstr(title, lang))
			g_string_append_printf(l, " (%s)", lang);
		if (!strcmp(type, "audio") && codec) {
			g_autofree char *up = g_ascii_strup(codec, -1);
			g_string_append_printf(l, " — %s%s", !strcmp(up, "AC3") ? "Dolby Digital" : !strcmp(up, "DTS") ? "DTS" : up,
					       ch == 6 ? " 5.1" : ch == 2 ? " stereo" : ch == 1 ? " mono" : "");
		}
		if (node_int(t, "external", 0))
			g_string_append(l, " (file)");
		g_ptr_array_add(a, choice(node_int(t, "id", 0), g_string_free(l, FALSE), node_int(t, "selected", 0)));
	}
	mpv_free_node_contents(&n);
	return a;
}

void engine_set_track(Engine *e, const char *type, gint64 id)
{
	const char *prop = !strcmp(type, "audio") ? "aid" : !strcmp(type, "sub") ? "sid" : "vid";
	if (id > 0)
		mpv_set_property_async(e->mpv, 0, prop, MPV_FORMAT_INT64, &id);
	else {
		const char *no = "no";
		mpv_set_property_async(e->mpv, 0, prop, MPV_FORMAT_STRING, &no);
	}
}

void engine_add_subtitle(Engine *e, const char *file)
{
	const char *cmd[] = {"sub-add", file, "select", NULL};
	mpv_command_async(e->mpv, 0, cmd);
}

GPtrArray *engine_chapters(Engine *e)
{
	GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)choice_free);
	mpv_node n;
	gint64 cur = -1;
	if (!e->mpv || mpv_get_property(e->mpv, "chapter-list", MPV_FORMAT_NODE, &n) < 0)
		return a;
	mpv_get_property(e->mpv, "chapter", MPV_FORMAT_INT64, &cur);
	gboolean cd = g_str_has_prefix(e->path, "cdda://");
	for (int i = 0; n.format == MPV_FORMAT_NODE_ARRAY && i < n.u.list->num; i++) {
		mpv_node *c = &n.u.list->values[i];
		const char *t = node_str(c, "title");
		g_autofree char *at = time_words(node_double(c, "time"), FALSE);
		/* (an audio CD's tracks; a DVD's chapters are "Chapter 1"...) */
		char *label = t && *t && !g_str_has_prefix(t, "Chapter ") && !g_str_has_prefix(t, "Track ")
				      ? g_strdup_printf("%s   %s", t, at)
				      : g_strdup_printf("%s %d   %s", cd ? "Track" : "Chapter", i + 1, at);
		g_ptr_array_add(a, choice(i, label, i == cur));
	}
	mpv_free_node_contents(&n);
	return a;
}

void engine_set_chapter(Engine *e, int i)
{
	gint64 c = i;
	mpv_set_property_async(e->mpv, 0, "chapter", MPV_FORMAT_INT64, &c);
}

void engine_step_chapter(Engine *e, int d)
{
	g_autofree char *s = g_strdup_printf("%d", d);
	const char *cmd[] = {"add", "chapter", s, NULL};
	mpv_command_async(e->mpv, 0, cmd);
}

/* A DVD's titles: mpv gives them as its "editions" ("title: 3 (00:59:05.600)"). */
GPtrArray *engine_titles(Engine *e)
{
	GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)choice_free);
	mpv_node n;
	gint64 cur = -1;
	if (!e->mpv || mpv_get_property(e->mpv, "edition-list", MPV_FORMAT_NODE, &n) < 0)
		return a;
	mpv_get_property(e->mpv, "current-edition", MPV_FORMAT_INT64, &cur);
	for (int i = 0; n.format == MPV_FORMAT_NODE_ARRAY && i < n.u.list->num; i++) {
		mpv_node *t = &n.u.list->values[i];
		gint64 id = node_int(t, "id", i);
		const char *title = node_str(t, "title");
		int num = 0, h = 0, m = 0, sec = 0;
		char *label;
		if (title && sscanf(title, "title: %d (%d:%d:%d", &num, &h, &m, &sec) == 4)
			label = h ? g_strdup_printf("Title %d   %d:%02d:%02d", num, h, m, sec) : g_strdup_printf("Title %d   %d:%02d", num, m, sec);
		else
			label = title && *title ? g_strdup(title) : g_strdup_printf("Title %d", (int)id + 1);
		g_ptr_array_add(a, choice(id, label, id == cur || node_int(t, "selected", 0)));
	}
	mpv_free_node_contents(&n);
	return a;
}

void engine_set_title(Engine *e, int i)
{
	gint64 t = i;
	mpv_set_property_async(e->mpv, 0, "edition", MPV_FORMAT_INT64, &t);
}

GPtrArray *engine_playlist(Engine *e)
{
	GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)choice_free);
	mpv_node n;
	if (!e->mpv || mpv_get_property(e->mpv, "playlist", MPV_FORMAT_NODE, &n) < 0)
		return a;
	for (int i = 0; n.format == MPV_FORMAT_NODE_ARRAY && i < n.u.list->num; i++) {
		mpv_node *it = &n.u.list->values[i];
		const char *t = node_str(it, "title"), *f = node_str(it, "filename");
		char *label;
		if (t && *t)
			label = g_strdup(t);
		else {
			g_autofree char *base = f ? g_path_get_basename(f) : g_strdup("?");
			const char *dot = strrchr(base, '.');
			label = dot && dot != base && !is_url(f) ? g_strndup(base, (gsize)(dot - base)) : g_strdup(f && is_url(f) ? f : base);
		}
		g_ptr_array_add(a, choice(i, label, node_int(it, "current", 0)));
	}
	mpv_free_node_contents(&n);
	return a;
}

int engine_playlist_count(Engine *e)
{
	gint64 n = 0;
	if (e->mpv)
		mpv_get_property(e->mpv, "playlist-count", MPV_FORMAT_INT64, &n);
	return (int)n;
}

void engine_playlist_go(Engine *e, int i)
{
	gint64 p = i;
	mpv_set_property_async(e->mpv, 0, "playlist-pos", MPV_FORMAT_INT64, &p);
}

void engine_playlist_step(Engine *e, int d)
{
	const char *cmd[] = {d < 0 ? "playlist-prev" : "playlist-next", NULL};
	mpv_command_async(e->mpv, 0, cmd);
}

/* (for the tests: what's chosen now, in words) */
char *engine_chosen_words(Engine *e)
{
	char *a = mpv_get_property_string(e->mpv, "aid"), *sb = mpv_get_property_string(e->mpv, "sid");
	gint64 ch = -1, pos = -1;
	mpv_get_property(e->mpv, "chapter", MPV_FORMAT_INT64, &ch);
	mpv_get_property(e->mpv, "playlist-pos", MPV_FORMAT_INT64, &pos);
	char *w = g_strdup_printf("sound %s, subtitles %s, chapter %d, playlist item %d, \"%s\"", a ? a : "-", sb ? sb : "-",
				  (int)ch + 1, (int)pos + 1, e->title ? e->title : "");
	mpv_free(a);
	mpv_free(sb);
	return w;
}

const char *engine_playing_path(Engine *e)
{
	static char *last;
	char *p = e->mpv ? mpv_get_property_string(e->mpv, "path") : NULL;
	g_free(last);
	last = g_strdup(p);
	mpv_free(p);
	return last;
}
