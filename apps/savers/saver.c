/* SPDX-License-Identifier: GPL-2.0-or-later */
/* saver.c: the part every G4 Linux screen saver shares (saver.h says what's here).
 *
 * It does what apps/lock/SAVERS.md asks of a saver:
 *
 *   NAME --window 0xID        what the lock screen runs (G4_SAVER_WINDOW=0xID too);
 *                             it draws in a window of its own inside that one, with
 *                             OpenGL's visual, the same size, and follows its size
 *   NAME --test               a 1024x768 window of its own, to try it: any key or
 *                             closing the window ends it
 *   NAME ... --frames N       draws N frames, a thirtieth of a second apart, and ends
 *                             (--shot FILE.png keeps the last as a picture)
 *   NAME ... --debug          what each frame costs, every five seconds, on standard error
 *   NAME ... --profile        and what each part of a frame costs the chip (slower)
 *   NAME ... --soft           the gentle version, as on a Mac without 3D
 *   NAME ... --software-ok    run on a software renderer (llvmpipe) rather than
 *                             falling back: for tests and screenshots on a PC
 *
 * It ends at once on SIGTERM, when its window goes, or if the X server does; at most
 * thirty frames a second, in step with the screen's refresh where the driver allows,
 * sleeping in between. With no OpenGL, or only a software one (llvmpipe, softpipe:
 * far too slow on a G4), it says so and draws the saver's gentle version with cairo:
 * a picture made once and drifted slowly, a few times a second, as the drift saver
 * does. */
#define _GNU_SOURCE
#include "saver.h"

#include <GL/glx.h>
#include <GL/glxext.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <cairo-xlib.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct saver_state S;
const float AXIS_X[3] = {1, 0, 0}, AXIS_Y[3] = {0, 1, 0};

static const SaverInfo *I;
static Display *dpy;
static int scr;
static Window parent;           /* the window we were given (None: --test's own) */
static Window win;              /* the one we draw in */
static Atom wm_delete;
static GLXContext ctx;
static bool test, soft, software_ok, vsync;
static long frames;             /* --frames N (0: until stopped) */
static const char *shot;        /* --shot FILE.png */
static int test_w = 1024, test_h = 768;
static bool resized, exposed;
static PFNGLXCOPYSUBBUFFERMESAPROC copy_sub;
static PFNGLXWAITFORMSCOMLPROC wait_msc;
static PFNGLXGETSYNCVALUESOMLPROC sync_values;
static PFNGLXSWAPINTERVALMESAPROC interval_mesa;
static int64_t last_msc;

/* ---- Small things ---- */

void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "%s: ", I ? I->name : "saver");
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static double cpu_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static long memory_mb(void)
{
	long pages = 0, rss = 0;
	FILE *f = fopen("/proc/self/statm", "re");
	if (f) {
		if (fscanf(f, "%ld %ld", &pages, &rss) != 2)
			rss = 0;
		fclose(f);
	}
	return rss * sysconf(_SC_PAGESIZE) >> 20;
}

const char *setting_str(const char *key)
{
	char var[64];
	snprintf(var, sizeof var, "G4_SAVER_%s", key);
	const char *v = getenv(var);
	return v && *v ? v : NULL;
}

double setting_num(const char *key, double def, double lo, double hi)
{
	const char *v = setting_str(key);
	char *end;
	double x = v ? strtod(v, &end) : def;
	if (v && (end == v || !isfinite(x)))
		x = def;
	return x < lo ? lo : x > hi ? hi : x;
}

static uint32_t rnd_state = 2463534242u;

uint32_t rnd(void)
{
	uint32_t x = rnd_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return rnd_state = x;
}

float frand(void) { return (rnd() >> 8) * (1.0f / 16777216.0f); }
float srand1(void) { return frand() * 2 - 1; }

/* ---- Noise: values at whole numbers, smoothly joined ---- */

static inline uint32_t hash3(int x, int y, int z)
{
	uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + (uint32_t)z * 2246822519u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return h ^ (h >> 16);
}

static inline float lattice(int x, int y, int z) { return (hash3(x, y, z) & 0xffff) * (2.0f / 65535) - 1; }
static inline float fade(float t) { return t * t * (3 - 2 * t); }

float noise1(float x)
{
	int i = (int)floorf(x);
	float f = fade(x - i);
	return mixf(lattice(i, 7, 3), lattice(i + 1, 7, 3), f);
}

float noise2(float x, float y, int period)
{
	int i = (int)floorf(x), j = (int)floorf(y);
	float fx = fade(x - i), fy = fade(y - j);
	int i1 = i + 1, j1 = j + 1;
	if (period > 0) {
		i = ((i % period) + period) % period;
		j = ((j % period) + period) % period;
		i1 = (i + 1) % period;
		j1 = (j + 1) % period;
	}
	float a = mixf(lattice(i, j, 11), lattice(i1, j, 11), fx);
	float b = mixf(lattice(i, j1, 11), lattice(i1, j1, 11), fx);
	return mixf(a, b, fy);
}

float noise3(float x, float y, float z)
{
	int i = (int)floorf(x), j = (int)floorf(y), k = (int)floorf(z);
	float fx = fade(x - i), fy = fade(y - j), fz = fade(z - k);
	float a = mixf(lattice(i, j, k), lattice(i + 1, j, k), fx);
	float b = mixf(lattice(i, j + 1, k), lattice(i + 1, j + 1, k), fx);
	float c = mixf(lattice(i, j, k + 1), lattice(i + 1, j, k + 1), fx);
	float d = mixf(lattice(i, j + 1, k + 1), lattice(i + 1, j + 1, k + 1), fx);
	return mixf(mixf(a, b, fy), mixf(c, d, fy), fz);
}

float fbm2(float x, float y, int octaves, int period)
{
	float sum = 0, amp = 1, total = 0;
	for (int o = 0; o < octaves; o++) {
		sum += noise2(x, y, period) * amp;
		total += amp;
		x *= 2;
		y *= 2;
		if (period)
			period *= 2;
		amp *= .5f;
	}
	return sum / total;
}

void palette(const float (*stops)[3], int n, float t, float out[3])
{
	t -= floorf(t);
	float p = t * n;
	int i = (int)p % n, j = (i + 1) % n;
	float f = smooth(p - floorf(p));
	for (int c = 0; c < 3; c++)
		out[c] = mixf(stops[i][c], stops[j][c], f);
}

/* ---- Vertices ---- */

void batch_init(Batch *b, int cap)
{
	b->v = calloc(cap, sizeof(Vert));
	b->cap = b->v ? cap : 0;
	b->n = 0;
	b->vbo = 0;
	b->keep = false;
	if (S.vbo)
		glGenBuffersARB(1, &b->vbo);
}

void batch_send(Batch *b)
{
	if (!b->vbo || !b->n)
		return;
	/* A new buffer each frame (the last may still be drawing): the driver gives fresh
	 * memory, so nothing waits. */
	glBindBufferARB(GL_ARRAY_BUFFER_ARB, b->vbo);
	glBufferDataARB(GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)b->n * sizeof(Vert), b->v, GL_STREAM_DRAW_ARB);
	glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
}

void batch_send_static(Batch *b)
{
	b->keep = true;
	if (!b->vbo || !b->n)
		return;
	glBindBufferARB(GL_ARRAY_BUFFER_ARB, b->vbo);
	glBufferDataARB(GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)b->n * sizeof(Vert), b->v, GL_STATIC_DRAW_ARB);
	glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
}

void batch_bind(const Batch *b, int units)
{
	const char *base = NULL;
	if (b->vbo)
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, b->vbo);
	else
		base = (const char *)b->v;
	glVertexPointer(3, GL_FLOAT, sizeof(Vert), base + offsetof(Vert, x));
	glColorPointer(4, GL_FLOAT, sizeof(Vert), base + offsetof(Vert, r));
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	for (int i = 0; i < units && i < S.units; i++) {
		glClientActiveTextureARB(GL_TEXTURE0_ARB + i);
		glTexCoordPointer(2, GL_FLOAT, sizeof(Vert), base + offsetof(Vert, u));
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	}
	glClientActiveTextureARB(GL_TEXTURE0_ARB);
	if (b->vbo)
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
}

void batch_unbind(int units)
{
	for (int i = 0; i < units && i < S.units; i++) {
		glClientActiveTextureARB(GL_TEXTURE0_ARB + i);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	}
	glClientActiveTextureARB(GL_TEXTURE0_ARB);
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_VERTEX_ARRAY);
}

/* ---- Textures ---- */

static int channels(GLenum format)
{
	switch (format) {
	case GL_RGBA: return 4;
	case GL_RGB: return 3;
	case GL_LUMINANCE_ALPHA: return 2;
	default: return 1;
	}
}

unsigned tex_make(int w, int h, GLenum format, const unsigned char *px, int flags)
{
	GLuint t;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	GLint wrap = flags & TEX_REPEAT ? GL_REPEAT : GL_CLAMP_TO_EDGE;
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, flags & TEX_NEAREST ? GL_NEAREST : GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
			flags & TEX_MIPMAP ? GL_LINEAR_MIPMAP_LINEAR : flags & TEX_NEAREST ? GL_NEAREST : GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, format, w, h, 0, format, GL_UNSIGNED_BYTE, px);
	if (flags & TEX_MIPMAP) {
		/* The smaller sizes, each the average of four from the one before. */
		int n = channels(format);
		unsigned char *a = malloc((size_t)w * h * n), *b = malloc((size_t)w * h * n);
		if (!a || !b) {
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			free(a);
			free(b);
			return t;
		}
		memcpy(a, px, (size_t)w * h * n);
		for (int level = 1; w > 1 || h > 1; level++) {
			int w2 = w > 1 ? w / 2 : 1, h2 = h > 1 ? h / 2 : 1;
			for (int y = 0; y < h2; y++)
				for (int x = 0; x < w2; x++)
					for (int c = 0; c < n; c++) {
						int x0 = x * 2 % w, x1 = (x * 2 + 1) % w, y0 = y * 2 % h, y1 = (y * 2 + 1) % h;
						int s = a[(y0 * w + x0) * n + c] + a[(y0 * w + x1) * n + c] +
							a[(y1 * w + x0) * n + c] + a[(y1 * w + x1) * n + c];
						b[(y * w2 + x) * n + c] = (unsigned char)((s + 2) / 4);
					}
			glTexImage2D(GL_TEXTURE_2D, level, format, w2, h2, 0, format, GL_UNSIGNED_BYTE, b);
			unsigned char *swap = a;
			a = b;
			b = swap;
			w = w2;
			h = h2;
		}
		free(a);
		free(b);
	}
	return t;
}

unsigned tex_glow(int size, float sharp)
{
	unsigned char *px = malloc((size_t)size * size);
	if (!px)
		return 0;
	for (int y = 0; y < size; y++)
		for (int x = 0; x < size; x++) {
			float dx = (x + .5f) / size * 2 - 1, dy = (y + .5f) / size * 2 - 1;
			float r2 = dx * dx + dy * dy;
			float edge = r2 >= 1 ? 0 : (1 - r2) * (1 - r2);         /* nothing at the rim */
			float a = edge * (.3f + .7f * expf(-r2 * 5 * sharp));
			px[y * size + x] = (unsigned char)lrintf(clampf(a, 0, 1) * 255);
		}
	unsigned t = tex_make(size, size, GL_ALPHA, px, TEX_MIPMAP);
	free(px);
	return t;
}

void perspective(double fovy, double aspect, double znear, double zfar)
{
	double top = znear * tan(fovy * M_PI / 360);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glFrustum(-top * aspect, top * aspect, -top, top, znear, zfar);
	glMatrixMode(GL_MODELVIEW);
}

/* ---- X ---- */

static void on_term(int s)
{
	(void)s;
	/* Nothing to tidy: the X server and the kernel free all we have. */
	_exit(0);
}

static int glx_errors;          /* GLX's first error code */
/* GLX's errors about drawables (from its protocol, glxproto.h) */
enum { GLX_BAD_DRAWABLE = 2, GLX_BAD_CURRENT_WINDOW = 5, GLX_BAD_CURRENT_DRAWABLE = 11, GLX_BAD_WINDOW = 12 };

static int x_error(Display *d, XErrorEvent *e)
{
	char text[128];
	/* Its window gone: the lock screen has finished with it. (GLX says so with codes
	 * of its own.) */
	int glx = glx_errors ? e->error_code - glx_errors : -1;
	if (e->error_code == BadWindow || e->error_code == BadDrawable ||
	    glx == GLX_BAD_DRAWABLE || glx == GLX_BAD_CURRENT_WINDOW || glx == GLX_BAD_CURRENT_DRAWABLE ||
	    glx == GLX_BAD_WINDOW)
		_exit(0);
	XGetErrorText(d, e->error_code, text, sizeof text);
	say("X error: %s (request %d.%d)", text, e->request_code, e->minor_code);
	return 0;
}

static int x_io_error(Display *d)
{
	(void)d;
	_exit(0);
}

static void events(void)
{
	while (XPending(dpy)) {
		XEvent e;
		XNextEvent(dpy, &e);
		switch (e.type) {
		case ConfigureNotify:
			if ((e.xconfigure.window == parent || (!parent && e.xconfigure.window == win)) &&
			    (e.xconfigure.width != S.w || e.xconfigure.height != S.h)) {
				S.w = e.xconfigure.width;
				S.h = e.xconfigure.height;
				if (parent && win != parent)
					XResizeWindow(dpy, win, S.w, S.h);
				resized = true;
			}
			break;
		case DestroyNotify:
			if (e.xdestroywindow.window == parent || e.xdestroywindow.window == win)
				_exit(0);
			break;
		case Expose:
			if (e.xexpose.count == 0)
				exposed = true;
			break;
		case KeyPress:
			if (!parent)
				exit(0);
			break;
		case ClientMessage:
			if (!parent && (Atom)e.xclient.data.l[0] == wm_delete)
				exit(0);
			break;
		}
	}
}

/* Sleep until `until`, seeing to the X server meanwhile. */
static void wait_until(double until)
{
	for (;;) {
		events();
		double left = until - now();
		if (left <= 0)
			return;
		struct pollfd p = {.fd = ConnectionNumber(dpy), .events = POLLIN};
		poll(&p, 1, (int)ceil(left * 1000));
	}
}

static Window make_window(Visual *visual, int depth, Colormap cmap)
{
	XSetWindowAttributes a = {.background_pixel = BlackPixel(dpy, scr), .border_pixel = 0, .colormap = cmap};
	unsigned long mask = CWBackPixel | CWBorderPixel | (cmap ? CWColormap : 0);
	Window w;
	if (parent) {
		w = XCreateWindow(dpy, parent, 0, 0, S.w, S.h, 0, depth, InputOutput, visual, mask, &a);
	} else {
		a.event_mask = KeyPressMask | StructureNotifyMask | ExposureMask;
		w = XCreateWindow(dpy, RootWindow(dpy, scr), 0, 0, S.w, S.h, 0, depth, InputOutput, visual,
				  mask | CWEventMask, &a);
		XStoreName(dpy, w, I->title);
		if (S.w >= DisplayWidth(dpy, scr) && S.h >= DisplayHeight(dpy, scr)) {
			/* As big as the screen (the 12-inch's): full screen, as under the lock
			 * screen, so the compositor stands aside and the costs are the same. */
			Atom state = XInternAtom(dpy, "_NET_WM_STATE", False);
			Atom full = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
			XChangeProperty(dpy, w, state, XA_ATOM, 32, PropModeReplace, (unsigned char *)&full, 1);
		} else {
			XSizeHints hints = {.flags = PMinSize | PMaxSize, .min_width = S.w, .min_height = S.h,
					    .max_width = S.w, .max_height = S.h};
			XSetWMNormalHints(dpy, w, &hints);
		}
		XClassHint cls = {(char *)I->name, "G4Saver"};
		XSetClassHint(dpy, w, &cls);
		wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
		XSetWMProtocols(dpy, w, &wm_delete, 1);
	}
	XMapWindow(dpy, w);
	return w;
}

/* A picture of what's on the window, from the X server, as a PNG. */
static void shot_from_x(Window w)
{
	XSync(dpy, False);
	XImage *im = XGetImage(dpy, w, 0, 0, S.w, S.h, AllPlanes, ZPixmap);
	if (!im) {
		say("couldn't read the window for %s", shot);
		return;
	}
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, S.w, S.h);
	uint32_t *d = (uint32_t *)cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s) / 4;
	/* The server's own layout, whatever its byte order: XGetPixel and the masks. */
	unsigned long masks[3] = {im->red_mask, im->green_mask, im->blue_mask};
	int shift[3], bits[3];
	for (int c = 0; c < 3; c++) {
		unsigned long m = masks[c];
		shift[c] = 0;
		while (m && !(m & 1)) { m >>= 1; shift[c]++; }
		bits[c] = 0;
		while (m & 1) { m >>= 1; bits[c]++; }
	}
	for (int y = 0; y < S.h; y++)
		for (int x = 0; x < S.w; x++) {
			unsigned long p = XGetPixel(im, x, y);
			uint32_t out = 0;
			for (int c = 0; c < 3; c++) {
				unsigned v = bits[c] ? (unsigned)((p & masks[c]) >> shift[c]) * 255 / ((1u << bits[c]) - 1) : 0;
				out |= (uint32_t)v << (16 - 8 * c);
			}
			d[y * stride + x] = out;
		}
	cairo_surface_mark_dirty(s);
	if (cairo_surface_write_to_png(s, shot) != CAIRO_STATUS_SUCCESS)
		say("couldn't write %s", shot);
	cairo_surface_destroy(s);
	XDestroyImage(im);
}

/* ---- What each frame costs (--debug) ---- */

static struct {
	double since, cpu0;
	long frames, late;      /* late: frames more than 1.25 frames' time after the last */
	double draw, draw_max, swap, own;
} cost;
static struct {
	long frames;
	double draw, swap, own;
} total;
static double frame_began, marked, sampled;     /* sampled: a whole frame, start to finish */
static struct {
	const char *name;
	double sum;
	long n;
} parts[12];
static double part_since;

void cost_mark(void)
{
	marked = now();
	part_since = marked;
}

void cost_part(const char *name)
{
	if (!S.profile)
		return;
	glFinish();
	double t = now();
	for (int i = 0; i < 12; i++)
		if (!parts[i].name || parts[i].name == name || !strcmp(parts[i].name, name)) {
			parts[i].name = name;
			parts[i].sum += t - part_since;
			parts[i].n++;
			break;
		}
	part_since = t;
}

static void cost_start(void)
{
	cost.since = now();
	cost.cpu0 = cpu_now();
	cost.frames = cost.late = 0;
	cost.draw = cost.draw_max = cost.swap = cost.own = 0;
}

static void cost_frame(double draw, double swap)
{
	double own = marked > frame_began ? marked - frame_began : 0;
	cost.frames++;
	cost.draw += draw;
	cost.swap += swap;
	cost.own += own;
	if (draw > cost.draw_max)
		cost.draw_max = draw;
	total.frames++;
	total.draw += draw;
	total.swap += swap;
	total.own += own;
	if (!S.debug)
		return;
	double t = now();
	if (t - cost.since < 5 && !(frames && total.frames == frames))
		return;
	double wall = t - cost.since, cpu = cpu_now() - cost.cpu0;
	say("%.1f fps at level %d, %ld late; a frame: %.2f ms drawing (at most %.1f; the saver's own part %.2f), "
	    "%.2f ms showing; processor %.1f ms a frame (%.0f%% of one); memory %ld MB%s",
	    cost.frames / wall, S.level, cost.late, cost.draw / cost.frames * 1e3, cost.draw_max * 1e3,
	    cost.own / cost.frames * 1e3, cost.swap / cost.frames * 1e3, cpu / cost.frames * 1e3, cpu / wall * 100,
	    memory_mb(), S.profile ? " (profiling: slower)" : "");
	if (sampled)
		say("a whole frame, timed start to finish (now and then; not counted as late): %.1f ms of the 33",
		    sampled * 1e3);
	if (S.profile) {
		char line[600];
		int n = 0;
		for (int i = 0; i < 12 && parts[i].name; i++) {
			n += snprintf(line + n, sizeof line - n, "%s%s %.1f", i ? ", " : "", parts[i].name,
				      parts[i].sum / parts[i].n * 1e3);
			parts[i].sum = 0;
			parts[i].n = 0;
			if (n >= (int)sizeof line)
				break;
		}
		say("the chip's time for each part (ms): %s", line);
	}
	cost_start();
}

/* ---- With OpenGL ---- */

static bool has(const char *list, const char *name)
{
	if (!list)
		return false;
	size_t n = strlen(name);
	for (const char *p = list; (p = strstr(p, name)); p += n)
		if ((p == list || p[-1] == ' ') && (p[n] == ' ' || !p[n]))
			return true;
	return false;
}

static bool is_software(const char *r)
{
	static const char *soft_ones[] = {"llvmpipe", "softpipe", "Software Rasterizer", "swrast", "SWR", "lavapipe",
					  "Mesa X11", "GDI Generic"};
	for (unsigned i = 0; i < sizeof soft_ones / sizeof *soft_ones; i++)
		if (strstr(r, soft_ones[i]))
			return true;
	return false;
}

/* Where to start: what this chip draws at thirty frames a second. The GeForce FX and
 * the Radeon 9500 and later all of it; the Radeon 9200 (r200, slow in Mesa Amber) and
 * older, or a small chip on a big screen, a step or two less. */
static int choose_level(const char *r, const char *version)
{
	const char *d = setting_str("LEVEL");
	if (d)
		return (int)setting_num("LEVEL", 3, 0, 3);
	/* (Radeons before the 9500, and GeForces before the FX: "NV1x" and "NV2x".) */
	static const char *slow[] = {"R100", "RV100", "RV200", "R200", "RV250", "RV280", "Rage 128", "NV1", "NV2"};
	for (unsigned i = 0; i < sizeof slow / sizeof *slow; i++)
		if (strstr(r, slow[i]))
			return 1;
	if (version && (!strncmp(version, "1.0", 3) || !strncmp(version, "1.1", 3) || !strncmp(version, "1.2", 3)))
		return 0;
	/* The 12-inch's GeForce FX Go5200 at its 100 MHz: its own screen, not a big one too. */
	if ((strstr(r, "NV34") || strstr(r, "NV31") || strstr(r, "NV36")) && (long)S.w * S.h > 1400000)
		return 1;
	return 3;
}

static const char *why_not;     /* why there's no OpenGL, for the log */

static bool gl_setup(void)
{
	int ev;
	if (!glXQueryExtension(dpy, &glx_errors, &ev)) {
		glx_errors = 0;
		why_not = "this display has no OpenGL (GLX)";
		return false;
	}
	/* Double-buffered, with a depth buffer if it wants one, and (where there's a
	 * choice) the same depth as the window it's given and no alpha: what it draws
	 * is the picture itself, never something to see through. */
	int attrs[] = {GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT,
		       GLX_DOUBLEBUFFER, True, GLX_RED_SIZE, 5, GLX_GREEN_SIZE, 5, GLX_BLUE_SIZE, 5,
		       GLX_DEPTH_SIZE, I->depth ? 16 : 0, None};
	int want_depth = DefaultDepth(dpy, scr), count = 0;
	if (parent) {
		XWindowAttributes pa;
		if (XGetWindowAttributes(dpy, parent, &pa))
			want_depth = pa.depth;
	}
	GLXFBConfig *configs = glXChooseFBConfig(dpy, scr, attrs, &count);
	GLXFBConfig config = NULL;
	XVisualInfo *vi = NULL;
	for (int i = 0; i < count && !config; i++) {
		XVisualInfo *v = glXGetVisualFromFBConfig(dpy, configs[i]);
		int alpha = 0;
		glXGetFBConfigAttrib(dpy, configs[i], GLX_ALPHA_SIZE, &alpha);
		if (v && v->depth == want_depth && !alpha)
			config = configs[i], vi = v;
		else if (v)
			XFree(v);
	}
	if (!config && count) {
		config = configs[0];
		vi = glXGetVisualFromFBConfig(dpy, config);
	}
	if (configs)
		XFree(configs);
	if (!config || !vi) {
		why_not = "no double-buffered OpenGL visual";
		return false;
	}
	ctx = glXCreateNewContext(dpy, config, GLX_RGBA_TYPE, NULL, True);
	if (!ctx) {
		XFree(vi);
		why_not = "no OpenGL context";
		return false;
	}
	Colormap cmap = XCreateColormap(dpy, RootWindow(dpy, scr), vi->visual, AllocNone);
	win = make_window(vi->visual, vi->depth, cmap);
	XFree(vi);
	if (!glXMakeCurrent(dpy, win, ctx)) {
		why_not = "OpenGL wouldn't draw in the window";
		return false;
	}
	const char *r = (const char *)glGetString(GL_RENDERER);
	const char *version = (const char *)glGetString(GL_VERSION);
	const char *ext = (const char *)glGetString(GL_EXTENSIONS);
	S.renderer = r ? r : "?";
	if (is_software(S.renderer) && !software_ok) {
		static char why[160];
		snprintf(why, sizeof why, "OpenGL here is a software renderer (%s), too slow for this", S.renderer);
		why_not = why;
		return false;
	}
	if (!glXIsDirect(dpy, ctx) && !software_ok) {
		why_not = "OpenGL here is indirect (through the X server), too slow for this";
		return false;
	}
	double gl_version = version ? atof(version) : 1.0;
	S.vbo = has(ext, "GL_ARB_vertex_buffer_object") && !getenv("G4_SAVER_NO_VBO");
	S.rect = has(ext, "GL_ARB_texture_rectangle") || has(ext, "GL_NV_texture_rectangle") ||
		 has(ext, "GL_EXT_texture_rectangle");
	S.cube = has(ext, "GL_ARB_texture_cube_map") || gl_version >= 1.3;
	S.combine = has(ext, "GL_ARB_texture_env_combine") || gl_version >= 1.3;
	GLint n = 1;
	glGetIntegerv(GL_MAX_TEXTURE_UNITS_ARB, &n);
	S.units = n < 1 ? 1 : n;
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &n);
	S.max_tex = n;
	n = 0;
	if (S.rect)
		glGetIntegerv(GL_MAX_RECTANGLE_TEXTURE_SIZE_ARB, &n);
	S.max_rect = n;
	S.level = choose_level(S.renderer, version);
	const char *dd = setting_str("DETAIL");
	S.detail = dd ? (!strcmp(dd, "low") ? 0 : !strcmp(dd, "high") ? 2 : 1) : S.level >= 3 ? 1 : 0;

	/* In step with the screen: a frame every other refresh at 60 Hz, which is 30 a
	 * second; the refresh from the driver where it says (GLX_OML_sync_control). */
	const char *glx = glXQueryExtensionsString(dpy, scr);
	int interval = 2;
	double hz = 0;
	PFNGLXGETMSCRATEOMLPROC rate = (PFNGLXGETMSCRATEOMLPROC)glXGetProcAddress((const GLubyte *)"glXGetMscRateOML");
	int32_t num = 0, den = 0;
	if (has(glx, "GLX_OML_sync_control") && rate && rate(dpy, win, &num, &den) && den > 0 && num > 0) {
		hz = (double)num / den;
		if (hz > 20 && hz < 300)
			interval = (int)(hz / FPS + .5) < 1 ? 1 : (int)(hz / FPS + .5);
	}
	if (frames)
		interval = 0;           /* tests: as fast as it goes */
	PFNGLXSWAPINTERVALMESAPROC mesa = (PFNGLXSWAPINTERVALMESAPROC)glXGetProcAddress((const GLubyte *)"glXSwapIntervalMESA");
	if (has(glx, "GLX_MESA_swap_control"))
		interval_mesa = mesa;
	if (has(glx, "GLX_MESA_copy_sub_buffer"))
		copy_sub = (PFNGLXCOPYSUBBUFFERMESAPROC)glXGetProcAddress((const GLubyte *)"glXCopySubBufferMESA");
	if (has(glx, "GLX_OML_sync_control")) {
		wait_msc = (PFNGLXWAITFORMSCOMLPROC)glXGetProcAddress((const GLubyte *)"glXWaitForMscOML");
		sync_values = (PFNGLXGETSYNCVALUESOMLPROC)glXGetProcAddress((const GLubyte *)"glXGetSyncValuesOML");
	}
	PFNGLXSWAPINTERVALEXTPROC ext_iv = (PFNGLXSWAPINTERVALEXTPROC)glXGetProcAddress((const GLubyte *)"glXSwapIntervalEXT");
	PFNGLXSWAPINTERVALSGIPROC sgi = (PFNGLXSWAPINTERVALSGIPROC)glXGetProcAddress((const GLubyte *)"glXSwapIntervalSGI");
	if (has(glx, "GLX_MESA_swap_control") && mesa)
		vsync = mesa(interval) == 0 && interval;
	else if (has(glx, "GLX_EXT_swap_control") && ext_iv) {
		ext_iv(dpy, win, interval);
		vsync = interval > 0;
	} else if (has(glx, "GLX_SGI_swap_control") && sgi && interval)
		vsync = sgi(interval) == 0;
	if (S.debug) {
		say("OpenGL %s on %s (%s); starting at level %d of 3", version ? version : "?", S.renderer,
		    glXIsDirect(dpy, ctx) ? "direct" : "indirect", S.level);
		say("%s, %s rectangle textures, %s cube maps, %d texture units of up to %d; "
		    "in step with the screen: %s (every %d of %.0f Hz)",
		    S.vbo ? "vertex buffers" : "vertex arrays", S.rect ? "with" : "no", S.cube ? "with" : "no",
		    S.units, S.max_tex, vsync ? "yes" : "no", interval, hz ? hz : 60.0);
	}
	return true;
}

static void gl_shot(void)
{
	unsigned char *px = malloc((size_t)S.w * S.h * 3);
	if (!px)
		return;
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadBuffer(GL_BACK);
	glReadPixels(0, 0, S.w, S.h, GL_RGB, GL_UNSIGNED_BYTE, px);    /* bytes: R, G, B on any processor */
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, S.w, S.h);
	uint32_t *d = (uint32_t *)cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s) / 4;
	for (int y = 0; y < S.h; y++) {
		const unsigned char *row = px + (size_t)(S.h - 1 - y) * S.w * 3;
		for (int x = 0; x < S.w; x++)
			d[y * stride + x] = (uint32_t)row[x * 3] << 16 | row[x * 3 + 1] << 8 | row[x * 3 + 2];
	}
	cairo_surface_mark_dirty(s);
	if (cairo_surface_write_to_png(s, shot) != CAIRO_STATUS_SUCCESS)
		say("couldn't write %s", shot);
	cairo_surface_destroy(s);
	free(px);
}

/* Show the frame: a swap; or (copy_present) a copy of it onto the window, at the
 * refresh after next, which can never become a page flip. */
static void present(void)
{
	if (!S.copy_present || !copy_sub) {
		glXSwapBuffers(dpy, win);
		return;
	}
	if (wait_msc && !frames) {
		int64_t ust, msc, sbc;
		if (!last_msc && sync_values)
			sync_values(dpy, win, &ust, &last_msc, &sbc);
		if (wait_msc(dpy, win, last_msc + S.copy_present, 0, 0, &ust, &msc, &sbc))
			last_msc = msc;
	}
	copy_sub(dpy, win, 0, 0, S.w, S.h);
	glFlush();
}

void saver_swap_interval(int n)
{
	if (interval_mesa)
		interval_mesa(n);
}

void saver_fullscreen(bool on)
{
	if (parent || !win)
		return;
	XEvent e = {.xclient = {.type = ClientMessage, .window = win, .format = 32,
				.message_type = XInternAtom(dpy, "_NET_WM_STATE", False)}};
	e.xclient.data.l[0] = on ? 1 : 0;
	e.xclient.data.l[1] = (long)XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
	e.xclient.data.l[3] = 1;
	XSendEvent(dpy, RootWindow(dpy, scr), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
	XFlush(dpy);
}

static int run_gl(void)
{
	double started = now();
	if (!I->start()) {
		why_not = "this graphics chip lacks what it needs";
		return -1;
	}
	I->resize(S.w, S.h);
	if (S.debug)
		say("ready in %.2f s", now() - started);
	double t = 0, last = now(), next = last, cpu0 = cpu_now(), wall0 = last;
	/* (The first two seconds don't count: textures going to the chip, the compositor
	 * standing aside.) */
	double pace_since = last + 2, sample_at = last + 2, hold_until = 0;
	long pace_frames = 0;
	int good = 0;
	cost_start();
	for (long f = 0;; f++) {
		events();
		if (resized) {
			resized = false;
			I->resize(S.w, S.h);
			pace_since = sample_at = now() + 2;
			pace_frames = 0;
		}
		double n = now();
		double dt = frames ? 1.0 / FPS : fmin(n - last, .25);
		last = n;
		t += dt * S.speed;
		/* Every three seconds (below the top level, or for --debug) a frame timed
		 * from start to finish: the chip idle first, and waited for after. (Every
		 * frame for --profile.) */
		bool sample = !frames && (S.level < 3 || S.debug) && n >= sample_at;
		static double last_start;
		static bool last_sampled;
		if (!frames && last_start && !last_sampled && n - last_start > 1.25 / FPS && n >= pace_since)
			cost.late++;
		last_start = n;
		last_sampled = sample;
		if (sample || S.profile)
			glFinish();
		double a = frame_began = now();
		I->draw(t, dt * S.speed);
		if (sample || S.profile)
			glFinish();
		double b = now();
		if (sample) {
			/* (Every three seconds below the top level; every ten, only to report, at it.) */
			sample_at = b + (S.level < 3 ? 3 : 10);
			sampled = b - a;
			good = b - a < .020 && n >= hold_until && S.level < 3 ? good + 1 : 0;
			if (good >= 2) {
				S.level++;
				good = 0;
				hold_until = b + 6;
				if (S.debug)
					say("a frame takes %.0f ms of the 33 there are: drawing more (level %d)", (b - a) * 1e3,
					    S.level);
			}
		}
		if (shot && frames && f == frames - 1)
			gl_shot();
		present();
		double c = now();
		cost_frame(b - a, c - b);
		if (frames && f + 1 >= frames)
			break;
		/* Not keeping up (a slow chip, a big screen, a busy processor)? A step down,
		 * and none up again for twenty seconds. */
		if (c >= pace_since)
			pace_frames++;
		if (!frames && c - pace_since >= 3) {
			double fps = pace_frames / (c - pace_since);
			if (fps < 27 && S.level > 0) {
				S.level--;
				hold_until = c + 20;
				good = 0;
				if (S.debug)
					say("only %.0f frames a second: drawing less (level %d)", fps, S.level);
			}
			pace_since = c;
			pace_frames = 0;
		}
		if (!frames) {
			/* Thirty a second: when the swap waits for the screen that's already so,
			 * and this rarely sleeps; otherwise this keeps it there. */
			next += 1.0 / FPS;
			if (next < c - 1.0 / FPS)
				next = c;
			wait_until(next - (vsync ? .004 : 0));
		}
	}
	if (frames && total.frames) {
		double wall = now() - wall0, cpu = cpu_now() - cpu0;
		say("%ld frames in %.1f s: %.2f ms each drawing (the saver's own part %.2f), %.2f ms showing; "
		    "processor %.1f ms a frame; %ld MB", total.frames, wall, total.draw / total.frames * 1e3,
		    total.own / total.frames * 1e3, total.swap / total.frames * 1e3, cpu / total.frames * 1e3, memory_mb());
	}
	glXMakeCurrent(dpy, None, NULL);
	glXDestroyContext(dpy, ctx);
	return 0;
}

/* ---- Without OpenGL: the gentle version ---- */

static int run_soft(void)
{
	if (win && win != parent) {
		XDestroyWindow(dpy, win);
		win = None;
	}
	if (ctx) {
		glXMakeCurrent(dpy, None, NULL);
		glXDestroyContext(dpy, ctx);
		ctx = NULL;
	}
	if (!I->soft_paint && !I->soft_frame) {
		say("black instead");
		return 3;
	}
	Visual *visual = DefaultVisual(dpy, scr);
	int depth = DefaultDepth(dpy, scr);
	if (parent) {
		XWindowAttributes a;
		if (!XGetWindowAttributes(dpy, parent, &a))
			return 3;
		visual = a.visual;
		depth = a.depth;
		win = parent;
		XSelectInput(dpy, parent, StructureNotifyMask | ExposureMask);
	} else {
		win = make_window(visual, depth, None);
	}
	GC gc = XCreateGC(dpy, win, 0, NULL);
	Pixmap pic = None;
	int M = 0, pw = 0, ph = 0, ox = -1, oy = -1;
	cairo_surface_t *xs = NULL;
	double fps = I->soft_paint ? 8 : (I->soft_fps > 0 ? fmin(I->soft_fps, FPS) : 10);
	double t0 = now(), next = t0, phase = (double)(rnd() % 97), t = 0;
	cost_start();
	for (long f = 0;; f++) {
		events();
		if (!pic || resized) {
			resized = false;
			if (pic)
				XFreePixmap(dpy, pic);
			if (xs)
				cairo_surface_destroy(xs);
			/* The picture, on the X server: painted here once, then only copied. */
			M = I->soft_paint ? (int)(fmax(S.w, S.h) * .04 + .5) : 0;
			pw = S.w + 2 * M;
			ph = S.h + 2 * M;
			pic = XCreatePixmap(dpy, win, pw, ph, depth);
			xs = cairo_xlib_surface_create(dpy, pic, visual, pw, ph);
			cairo_t *cr = cairo_create(xs);
			cairo_set_source_rgb(cr, 0, 0, 0);
			cairo_paint(cr);
			if (I->soft_paint) {
				cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_RGB24, pw, ph);
				cairo_t *ic = cairo_create(img);
				I->soft_paint(ic, pw, ph);
				cairo_destroy(ic);
				cairo_set_source_surface(cr, img, 0, 0);
				cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
				cairo_paint(cr);
				cairo_surface_destroy(img);
			}
			cairo_destroy(cr);
			cairo_surface_flush(xs);
			ox = oy = -1;
		}
		double a = frame_began = now();
		t = frames ? t + S.speed / fps : (a - t0) * S.speed;
		bool changed = false;
		if (I->soft_paint) {
			/* A slow figure of eight, once round in about two minutes (drift's). */
			double s = t + phase;
			int x = (int)lround(M * (1 + sin(2 * M_PI * s / 127)));
			int y = (int)lround(M * (1 + sin(2 * M_PI * s / 89 + 1)));
			if (x != ox || y != oy || exposed) {
				exposed = false;
				ox = x;
				oy = y;
				XCopyArea(dpy, pic, win, gc, x, y, S.w, S.h, 0, 0);
				changed = true;
			}
		} else {
			cairo_t *cr = cairo_create(xs);
			if (I->soft_frame(cr, S.w, S.h, t) || exposed) {
				exposed = false;
				cairo_surface_flush(xs);
				XCopyArea(dpy, pic, win, gc, 0, 0, S.w, S.h, 0, 0);
				changed = true;
			}
			cairo_destroy(cr);
		}
		if (changed || f == 0)
			XFlush(dpy);
		double b = now();
		cost_frame(b - a, 0);
		if (frames && f + 1 >= frames)
			break;
		if (!frames) {
			next += 1 / fps;
			if (next < b)
				next = b;
			wait_until(next);
		}
	}
	if (shot)
		shot_from_x(win);
	if (xs)
		cairo_surface_destroy(xs);
	return 0;
}

/* ---- The start ---- */

static void usage(void)
{
	fprintf(stderr,
		"%s: %s, a screen saver for G4 Linux's lock screen.\n"
		"  %s --window 0xID     draw in that window (as the lock screen runs it)\n"
		"  %s --test            try it in a window of its own (any key ends it)\n"
		"     --frames N        draw N frames and end    --shot FILE.png   keep the last\n"
		"     --debug           what each frame costs    --soft            the gentle version\n"
		"     --profile         what each part costs the chip (slower)\n"
		"     --software-ok     run on a software OpenGL (for tests)\n"
		"     --size WxH        --test's window size     --seed N          the same each time\n",
		I->name, I->title, I->name, I->name);
}

int saver_main(const SaverInfo *info, int argc, char **argv)
{
	I = info;
	const char *id = getenv("G4_SAVER_WINDOW");
	bool seeded = false;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if ((!strcmp(a, "--window") || !strcmp(a, "--window-id") || !strcmp(a, "-window-id")) && i + 1 < argc)
			id = argv[++i];
		else if (!strcmp(a, "--test"))
			test = true;
		else if (!strcmp(a, "--frames") && i + 1 < argc)
			frames = atol(argv[++i]);
		else if (!strcmp(a, "--shot") && i + 1 < argc)
			shot = argv[++i];
		else if (!strcmp(a, "--debug"))
			S.debug = true;
		else if (!strcmp(a, "--profile"))
			S.debug = S.profile = true;
		else if (!strcmp(a, "--soft"))
			soft = true;
		else if (!strcmp(a, "--software-ok"))
			software_ok = true;
		else if (!strcmp(a, "--size") && i + 1 < argc) {
			if (sscanf(argv[++i], "%dx%d", &test_w, &test_h) != 2 || test_w < 16 || test_h < 16)
				test_w = 1024, test_h = 768;
		} else if (!strcmp(a, "--seed") && i + 1 < argc) {
			S.seed = (uint32_t)strtoul(argv[++i], NULL, 0);
			seeded = true;
		} else if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
			usage();
			return 0;
		} else {
			fprintf(stderr, "%s: I don't know %s\n", I->name, a);
			usage();
			return 2;
		}
	}
	if (getenv("G4_SAVER_DEBUG"))
		S.debug = true;
	if (frames < 0)
		frames = 0;
	S.frames_mode = frames > 0;
	if (!test && (!id || !strtoul(id, NULL, 0))) {
		usage();
		return 2;
	}
	if (!seeded)
		S.seed = (uint32_t)time(NULL) ^ (uint32_t)getpid() << 16;
	rnd_state = S.seed ? S.seed : 1;
	for (int i = 0; i < 8; i++)
		rnd();
	S.speed = setting_num("SPEED", 1, .25, 4);
	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);
	signal(SIGHUP, on_term);
	signal(SIGPIPE, SIG_IGN);

	dpy = XOpenDisplay(NULL);
	if (!dpy) {
		say("no X display");
		return 3;
	}
	XSetErrorHandler(x_error);
	XSetIOErrorHandler(x_io_error);
	scr = DefaultScreen(dpy);
	if (!test) {
		parent = (Window)strtoul(id, NULL, 0);
		XWindowAttributes a;
		if (!XGetWindowAttributes(dpy, parent, &a))
			return 3;
		S.w = a.width;
		S.h = a.height;
		XSelectInput(dpy, parent, StructureNotifyMask);
	} else {
		S.w = test_w;
		S.h = test_h;
	}

	int status = -1;
	if (!soft && gl_setup())
		status = run_gl();
	if (status < 0) {
		if (soft)
			say("the gentle version, as asked");
		else
			say("%s: the gentle version instead, drawn without OpenGL", why_not ? why_not : "no OpenGL");
		status = run_soft();
	}
	XCloseDisplay(dpy);
	return status;
}
