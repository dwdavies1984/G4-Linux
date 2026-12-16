/* The engine: mpv, through libmpv's render API, so the video is drawn in our own window
 * with our own controls over it.
 *
 * Drawn with OpenGL (a GtkGLArea; mpv's renderer at its cheapest settings) where the
 * machine has real 3D of OpenGL 2.1 or later, as a PowerBook's GeForce FX or Radeon 9600
 * has; else with mpv's software renderer, straight into a picture the window paints, at
 * the size it's shown (not a pixel more: no black bars converted). Settings: "Use 3D"
 * in the library window's menu, or G4_VIDEOS_RENDER=gl|sw.
 *
 * mpv's options, chosen for a G4 (one processor, no help decoding):
 *   hwdec=no                 nothing to decode on but the processor
 *   vd-lavc-threads=1        one: frame threads only add delay and memory on one core
 *   vd-lavc-fast, vd-lavc-skiploopfilter=nonref
 *                            H.264's corners cut where it barely shows (the deblocking
 *                            of frames nothing else refers to): much the costliest part
 *   framedrop=vo             a late frame is skipped, not shown late, keeping the sound
 *   scale/dscale/cscale=bilinear, no dithering, no linear or sigmoid scaling (OpenGL);
 *   sw-fast, sws-scaler=fast-bilinear (software)
 *   demuxer-max-bytes=32MiB  (150 by default: a quarter of a 12-inch's memory)
 *   keep-open                at the end, the last frame stays (and the controls)
 *
 * mpv runs in its own threads; it says it has news (an event, a frame) from them, and
 * that's handed to the window's thread with an idle call; between frames nothing runs
 * here, and paused, nothing at all.
 */
#include "videos.h"

#include <dlfcn.h>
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
	gboolean gl;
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
	gboolean ok = (major > 2 || (major == 2 && minor >= 1)) && !soft;
	if (g_getenv("G4_VIDEOS_TIMING"))
		g_printerr("g4-videos: OpenGL %s on %s: %s\n", v ? v : "?", r ? r : "?", ok ? "used" : "not used");
	return ok;
}

static gboolean want_gl(void)
{
	const char *force = g_getenv("G4_VIDEOS_RENDER");
	if (force)
		return !strcmp(force, "gl");
	if (!vset.use_gl)
		return FALSE;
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
}

static void read_size(Engine *e)
{
	gint64 w = 0, h = 0;
	mpv_get_property(e->mpv, "dwidth", MPV_FORMAT_INT64, &w);
	mpv_get_property(e->mpv, "dheight", MPV_FORMAT_INT64, &h);
	e->vw = (int)w;
	e->vh = (int)h;
	char *vid = mpv_get_property_string(e->mpv, "vid");
	e->audio_only = !vid || !strcmp(vid, "no") || w <= 0;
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

static void load(Engine *e)
{
	const char *cmd[] = {"loadfile", e->path, NULL};
	mpv_command_async(e->mpv, 0, cmd);
}

/* ---- Drawing: OpenGL ---- */

static void gl_realize(GtkGLArea *a, Engine *e)
{
	gtk_gl_area_make_current(a);
	if (gtk_gl_area_get_error(a))
		return;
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
	opt(m, "sw-fast", "yes");
	opt(m, "sws-scaler", "fast-bilinear");
	const char *ao = g_getenv("G4_VIDEOS_AO");   /* (the tests': null) */
	if (ao)
		opt(m, "ao", ao);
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
	mpv_set_wakeup_callback(m, wakeup, e);
	e->gl = want_gl();
	if (e->gl) {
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
	if (!e->gl) {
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
	return e->gl ? "OpenGL" : "software";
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
	char *s = g_strdup_printf("%s, %s %dx%d at %.2f fps: %" G_GINT64_FORMAT " frames drawn (%.1f ms each on average, the slowest %.1f), "
				  "%" G_GINT64_FORMAT " dropped late, %" G_GINT64_FORMAT " dropped by the decoder",
				  engine_renderer(e), codec ? codec : "no video", e->vw, e->vh, fps, e->frames,
				  e->frames ? e->render_us / 1000.0 / e->frames : 0, e->render_max / 1000.0, vo_drop, dec_drop);
	mpv_free(codec);
	return s;
}
