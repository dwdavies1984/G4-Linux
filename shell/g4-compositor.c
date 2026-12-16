/*
 * g4-compositor: the desktop drawn the way Mac OS X's Quartz Extreme drew it on the
 * same graphics chips. Every window keeps its own picture (X's Composite), each
 * picture is copied, only where it changed, into a texture the compositor owns
 * (OpenGL 1.x, rectangle textures, so the GeForce FX and Radeons of the G4 laptops
 * can do it), and the screen is put together from those in step with its refresh.
 * Moving a window uncovers nothing that has to redraw: no trails, no tearing.
 *
 * And, because every window is a picture on the GPU, the effects come cheap:
 * soft shadows, windows that fade and grow in and out, the Genie into the Dock,
 * the desktop cube between workspaces, and (for fun) wobbly windows. Each can be
 * switched on or off in ~/.config/g4linux/effects (shadows=0 fade=1 genie=1 cube=1
 * wobbly=0, the defaults); SIGUSR1 reads it again. SIGUSR2 plays the cube by hand by itself (for films).
 *
 * (Not texture-from-pixmap: sharing X's own buffers with a second GPU channel
 * deadlocked nouveau on the 12-inch's 32 MB GeForce FX Go5200. Textures the
 * compositor owns are never waited on by X.) A watchdog ends it, and so gives
 * the desktop back to X, if the screen stops being drawn for a few seconds.
 *
 * g4-wm manages the windows; this only draws them. If anything it needs is missing it
 * exits at once, and the desktop is drawn as before.
 *
 *   g4-compositor [--debug]      (G4_EFFECTS_SLOW=5 plays the effects 5 times slower)
 */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <GL/glxext.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/shape.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/dpms.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/select.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef GL_TEXTURE_RECTANGLE_ARB
#define GL_TEXTURE_RECTANGLE_ARB 0x84F5
#endif
#ifndef GLX_BACK_BUFFER_AGE_EXT
#define GLX_BACK_BUFFER_AGE_EXT 0x20F4
#endif

enum { A_NONE, A_OPEN, A_CLOSE, A_MIN, A_RESTORE };
#define SHADOW 12                 /* how far a window's shadow reaches: a subtle one */
#define SHADOW_DROP 3             /* light from above: it falls this much lower than the window */
#define SHADOW_DARK 0.40          /* how dark it is at the window's edge */
#define MAX_CORNER 24             /* the largest rounded corner drawn smooth */
#define NODES 4                   /* a wobbly window is a 4 x 4 Bezier patch */
#define MOVE_SETTLE 0.15          /* seconds after a window stops moving before its picture is copied again */

typedef struct Win {
	Window id, client;
	int x, y, w, h, bw, depth, mapped, input_only, argb, override, managed;
	long desktop;              /* the client's _NET_WM_DESKTOP; -1 on all */
	Pixmap pixmap;
	GLXPixmap glxpm;           /* zero-copy: the pixmap as the GPU's texture */
	GLuint tex;
	int tw, th, full;          /* the texture's size; a whole copy wanted */
	XserverRegion pending;     /* damage not yet copied */
	Damage damage;
	int anim, gone, minimised, shown_once, dmg;
	double moved_at;           /* when it last moved: X calls a moved window all changed */
	XRectangle *shape;         /* its bounding shape, in its own coordinates (NULL: a plain rectangle) */
	int nshape;
	int round, round_tw, round_th, round_known; /* rounded corners: their radius (0: none), for this size */
	int top_only;              /* ...only the top two (g4-wm's frames, as its _G4_FRAME says) */
	double t0, dur;
	double hide_at;            /* > 0: unmapped, but not yet known why (closed, minimised, hidden) */
	double hold_until;         /* shown again: its last picture kept until then at most, while the program draws its new one */
	double drawn_at;           /* ...and when the program first drew into the new one (0: not yet) */
	Damage hold_damage;        /* while held: the program's own window's drawing, apart from its frame's */
	int snap;                  /* tex is a private copy, made as it went into the Dock (not its X pixmap) */
	double first_until;        /* new: not shown until its program has drawn (or until then at most) */
	int hold_cw, hold_ch;      /* ...and that window's size */
	long hold_drawn;           /* ...and how much of it it has drawn so far (pixels, summed) */
	int icon[4];               /* where the Genie goes: the Dock icon */
	int wob, grab;
	float px[NODES * NODES], py[NODES * NODES], vx[NODES * NODES], vy[NODES * NODES];
	struct Win *next;          /* bottom to top */
} Win;

static Display *dpy;
static Window root, overlay;
static int screen, sw, sh, damage_event, shape_event, debug, dirty = 1, full_damage = 1;
static Win *wins;
static GLXContext ctx;
static Pixmap root_pixmap;
static GLuint root_tex, shadow_tex[MAX_CORNER + 1], corner_tex[MAX_CORNER + 1];
static int multitex;              /* a second texture unit: rounded corners are drawn smooth */
static int root_full;
static Atom atom_g4_frame;
static Atom atom_rootpmap, atom_esetroot, atom_wm_state, atom_icon_geom, atom_desktop, atom_cur_desktop, atom_type, atom_type_dock, atom_type_desktop, atom_num_desktops;
static XShmSegmentInfo shm;
static XImage *shot24, *shot32; /* shared memory, a screen wide: copies come through it (24- and 32-bit windows) */
static int heartbeat = -1;  /* to the watchdog */
static int buffer_age;      /* GLX_EXT_buffer_age: redraw only what changed */
/* The screen as last drawn, kept in video memory (a framebuffer object): only what
 * changed is drawn into it, and it goes to the screen whole. (The driver's buffer
 * ages, the usual way, are wrong on the GeForce FX.) */
static GLuint scene_fbo, scene_tex;
static int scene_ok;
/* Region copies (GLX_MESA_copy_sub_buffer): the changed part of the back buffer onto
 * the screen, with no swap, so the back buffer keeps every frame and is the kept
 * screen itself. No second buffer, no full-screen copy each frame. */
static int subcopy;
static PFNGLXCOPYSUBBUFFERMESAPROC copy_sub;
static PFNGLXWAITFORMSCOMLPROC wait_msc;
static float tint = 1;      /* the cube's shading of a face, drawn into it */
static float face_alpha = 1; /* and how solid it is (the cube by hand is see-through) */
static long copied_px;
/* Zero copy (GLX_EXT_texture_from_pixmap): each window's own picture is the texture.
 * Else each change is copied out of video memory and in again, which on these Macs
 * costs more than drawing the frame. */
static int tfp;
static GLXFBConfig tfp_fb24, tfp_fb32;
static int tfp_yinv24 = 1, tfp_yinv32 = 1;
static PFNGLXBINDTEXIMAGEEXTPROC bind_tex;
static PFNGLXRELEASETEXIMAGEEXTPROC release_tex;
static double slow = 1;
static int asleep;          /* the screen is off (DPMS): nothing is drawn, nothing waits for it */
static volatile sig_atomic_t reread = 1;
static struct { int shadows, fade, genie, cube, wobbly; } fx;
static long cur_desktop = -1;
static struct { int on, dir; long from, to; double t0; } cube;
/* The cube turned by hand: Control and a drag on the desktop turns it any way. */
static struct {
	int on, held, settled, n, lx, ly, demo;    /* demo: turned by a script, not the pointer */
	long base, expect;          /* the workspace it started on; the one Window Maker was asked for */
	double yaw, pitch;          /* degrees: turned round, and tipped towards or away */
	double t0, let_go, yaw_at, pitch_at, yaw_to;  /* started; let go, and from where to where it settles */
} spin = {.expect = -1};
static int box[4], ring[3][4], ring_n;   /* this frame's damage, and the frames' before it: x0 y0 x1 y1 */

static void say(const char *f, ...)
{
	if (!debug) return;
	va_list a; va_start(a, f); fprintf(stderr, "g4-compositor: "); vfprintf(stderr, f, a); fputc('\n', stderr); va_end(a);
}

static void die(const char *why)
{
	fprintf(stderr, "g4-compositor: %s: the desktop is drawn without it\n", why);
	exit(1);
}

static int ignore_errors(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }
static void on_usr1(int s) { (void)s; reread = 1; }
static volatile sig_atomic_t demo_spin;     /* SIGUSR2: the cube by hand, played by itself (for films) */
static void on_usr2(int s) { (void)s; demo_spin = 1; }

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static double ease(double t) { t = clamp01(t); return t * t * (3 - 2 * t); }
static double ease_out(double t) { t = clamp01(t); return 1 - (1 - t) * (1 - t) * (1 - t); }

/* ---- Settings ---- */

static void read_effects(void)
{
	fx.fade = fx.genie = fx.cube = 1; fx.shadows = fx.wobbly = 0;   /* shadows off by default: cleaner, and less drawing */
	const char *home = getenv("HOME");
	char path[512], line[128];
	snprintf(path, sizeof path, "%s/.config/g4linux/effects", home ? home : "");
	FILE *f = fopen(path, "r");
	if (f) {
		while (fgets(line, sizeof line, f)) {
			char *eq = strchr(line, '=');
			if (!eq) continue;
			*eq = 0; int v = atoi(eq + 1);
			if (!strcmp(line, "shadows")) fx.shadows = v;
			else if (!strcmp(line, "fade")) fx.fade = v;
			else if (!strcmp(line, "genie")) fx.genie = v;
			else if (!strcmp(line, "cube")) fx.cube = v;
			else if (!strcmp(line, "wobbly")) fx.wobbly = v;
		}
		fclose(f);
	}
	/* The G4 menu's older switch for the Genie alone. */
	snprintf(path, sizeof path, "%s/.config/g4linux/no-genie", home ? home : "");
	if (access(path, F_OK) == 0) fx.genie = 0;
	full_damage = dirty = 1;
	say("effects: shadows %d fade %d genie %d cube %d wobbly %d", fx.shadows, fx.fade, fx.genie, fx.cube, fx.wobbly);
}

/* ---- What changed on screen this frame ---- */

static void damage_rect(int x, int y, int w, int h)
{
	int x1 = x + w, y1 = y + h;
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	if (x1 > sw) x1 = sw;
	if (y1 > sh) y1 = sh;
	if (x1 <= x || y1 <= y) return;
	if (box[2] <= box[0]) { box[0] = x; box[1] = y; box[2] = x1; box[3] = y1; }
	else {
		if (x < box[0]) box[0] = x;
		if (y < box[1]) box[1] = y;
		if (x1 > box[2]) box[2] = x1;
		if (y1 > box[3]) box[3] = y1;
	}
	dirty = 1;
}

static void damage_win(Win *w)
{
	int m = w->managed && fx.shadows ? SHADOW : 0;
	damage_rect(w->x - m, w->y - m, w->w + 2 * w->bw + 2 * m, w->h + 2 * w->bw + 2 * m + m / 2);
}

/* ---- X properties ---- */

static long prop_card(Window w, Atom a, long fallback)
{
	Atom type; int fmt; unsigned long n, after; unsigned char *data = NULL;
	long v = fallback;
	if (XGetWindowProperty(dpy, w, a, 0, 1, False, AnyPropertyType, &type, &fmt, &n, &after, &data) == Success && data && n)
		v = fmt == 32 ? *(long *)data : fallback;
	if (data) XFree(data);
	return v;
}

static int has_prop(Window w, Atom a)
{
	Atom type = None; int fmt; unsigned long n, after; unsigned char *data = NULL;
	XGetWindowProperty(dpy, w, a, 0, 0, False, AnyPropertyType, &type, &fmt, &n, &after, &data);
	if (data) XFree(data);
	return type != None;
}

/* The program's window inside a Window Maker frame: the one with WM_STATE. */
static Window find_client(Window w, int depth)
{
	if (has_prop(w, atom_wm_state)) return w;
	if (depth <= 0) return None;
	Window r, parent, *kids = NULL, found = None;
	unsigned int n = 0;
	if (!XQueryTree(dpy, w, &r, &parent, &kids, &n)) return None;
	for (unsigned int i = n; i-- > 0 && !found;) found = find_client(kids[i], depth - 1);
	if (kids) XFree(kids);
	return found;
}

static void learn_client(Win *w)
{
	/* (Window Maker's frames are override-redirect themselves: what marks a program's
	 * window is the WM_STATE inside.) */
	if (w->input_only) return;
	if (!w->client) {
		w->client = find_client(w->id, 3);
		w->managed = w->client && w->client != w->id;
		if (w->client) XSelectInput(dpy, w->client, PropertyChangeMask | StructureNotifyMask);
		/* The menu bar and the Dock are framed too, but stay put: no effects for them. */
		long type = w->client ? prop_card(w->client, atom_type, None) : None;
		if (type == (long)atom_type_dock || type == (long)atom_type_desktop) w->managed = 0;
	}
	if (w->client) w->desktop = prop_card(w->client, atom_desktop, -1);
	if ((unsigned long)w->desktop == 0xFFFFFFFFUL) w->desktop = -1;   /* on every workspace */
}

/* ---- Windows ---- */

static Win *find(Window id)
{
	for (Win *w = wins; w; w = w->next)
		if (w->id == id) return w;
	return NULL;
}

static Win *find_by_client(Window c)
{
	for (Win *w = wins; w; w = w->next)
		if (w->client == c) return w;
	return NULL;
}

/* A shaped window (the Dock, rounded menus) shows only within its shape: outside it,
 * its picture holds whatever was there before. */
static void learn_shape(Win *w)
{
	if (w->shape) { XFree(w->shape); w->shape = NULL; }
	w->nshape = 0; w->round_known = 0;
	if (w->input_only) return;
	int n = 0, order;
	Bool bounding, clip; int bx, by, cx, cy; unsigned int bw, bh, cw, ch;
	if (!XShapeQueryExtents(dpy, w->id, &bounding, &bx, &by, &bw, &bh, &clip, &cx, &cy, &cw, &ch) || !bounding)
		return;
	XRectangle *r = XShapeGetRectangles(dpy, w->id, ShapeBounding, &n, &order);
	if (!r) return;
	/* (Relative to the inside of its border; the picture starts at the border.) */
	for (int i = 0; i < n; i++) { r[i].x += w->bw; r[i].y += w->bw; }
	w->shape = r; w->nshape = n;
}

static void free_pixmap(Win *w)
{
	if (w->glxpm) { glXDestroyPixmap(dpy, w->glxpm); w->glxpm = 0; }
	if (w->pixmap) { XFreePixmap(dpy, w->pixmap); w->pixmap = 0; }
	w->snap = 0;
	w->full = 1;
}

static void free_picture(Win *w)
{
	if (w->tex) { glDeleteTextures(1, &w->tex); w->tex = 0; }
	free_pixmap(w);
}

static void start_anim(Win *w, int kind, double dur);

static void unlink_win(Win *w)
{
	for (Win **p = &wins; *p; p = &(*p)->next)
		if (*p == w) { *p = w->next; return; }
}

#define TOP ((Window)-1)       /* insert_above: at the top of the stack */
static void insert_above(Win *w, Window above)
{
	Win **p = &wins;
	if (above == TOP) {
		while (*p) p = &(*p)->next;
		w->next = NULL; *p = w;
		return;
	}
	if (above) {
		for (Win **q = &wins; *q; q = &(*q)->next)
			if ((*q)->id == above) { p = &(*q)->next; break; }
	}
	w->next = *p; *p = w;
}

static void add(Window id, Window above)
{
	if (find(id) || id == overlay) return;
	XWindowAttributes a;
	if (!XGetWindowAttributes(dpy, id, &a)) return;
	Win *w = calloc(1, sizeof *w);
	w->id = id; w->x = a.x; w->y = a.y; w->w = a.width; w->h = a.height; w->bw = a.border_width;
	w->depth = a.depth; w->mapped = a.map_state == IsViewable; w->input_only = a.class == InputOnly;
	w->argb = a.depth == 32; w->override = a.override_redirect; w->desktop = -1;
	w->full = 1; w->shown_once = w->mapped;
	if (!w->input_only) {
		w->damage = XDamageCreate(dpy, id, XDamageReportNonEmpty);
		w->pending = XFixesCreateRegion(dpy, NULL, 0);
	}
	XSelectInput(dpy, id, PropertyChangeMask);
	if (!w->input_only) { XShapeSelectInput(dpy, id, ShapeNotifyMask); learn_shape(w); }
	if (w->mapped) learn_client(w);
	insert_above(w, above);
	damage_win(w);
}

static void forget(Win *w)
{
	unlink_win(w);
	free_picture(w);
	if (w->hold_damage) XDamageDestroy(dpy, w->hold_damage);
	if (w->damage) XDamageDestroy(dpy, w->damage);
	if (w->pending) XFixesDestroyRegion(dpy, w->pending);
	if (w->shape) XFree(w->shape);
	free(w);
}

static void destroy(Window id)
{
	Win *w = find(id);
	if (!w) return;
	damage_win(w);
	if (w->hide_at > 0 && fx.fade && !cube.on) {       /* closed: fade it out */
		w->hide_at = 0;
		start_anim(w, A_CLOSE, 0.18);
	}
	if (w->anim == A_CLOSE || w->anim == A_MIN) {      /* the effect ends first */
		w->gone = 1;
		if (w->damage) XDamageDestroy(dpy, w->damage);
		if (w->pending) XFixesDestroyRegion(dpy, w->pending);
		w->damage = 0; w->pending = 0;
		return;
	}
	forget(w);
}

/* ---- Pictures ---- */

/* Copy a rectangle of a drawable into a texture, through the shared-memory image.
 * X's 32-bit pixels are 0xAARRGGBB words, which GL reads as BGRA 8_8_8_8_REV on
 * either byte order. */
static void copy_rect(Drawable from, int depth, GLuint tex, int x, int y, int w, int h)
{
	XImage *shot = depth == 32 && shot32 ? shot32 : shot24;
	if (w <= 0 || h <= 0) return;
	copied_px += (long)w * h;
	if (w > shot->width) w = shot->width;
	for (int top = 0; top < h; top += shot->height) {
		int rows = h - top < shot->height ? h - top : shot->height;
		int ow = shot->width, oh = shot->height;
		shot->width = w; shot->height = rows;     /* a smaller window into the same memory */
		Bool ok = XShmGetImage(dpy, from, shot, x, y + top, AllPlanes);
		shot->width = ow; shot->height = oh;
		if (!ok) return;
		glBindTexture(GL_TEXTURE_RECTANGLE_ARB, tex);
		/* X packs the rows it returns to the width asked for, not the image's. */
		glPixelStorei(GL_UNPACK_ROW_LENGTH, w);
		glTexSubImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, x, y + top, w, rows, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, shot->data);
	}
}

static GLuint new_texture(int w, int h, int alpha)
{
	GLuint t;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, t);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, alpha ? GL_RGBA8 : GL_RGB8, w, h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
	return t;
}

/* The window's picture, brought up to date: all of it when new or resized, else
 * just what was damaged since. While it's unmapped (an effect playing it out) the
 * last picture stays. */
static int picture(Win *w)
{
	int tw = w->w + 2 * w->bw, th = w->h + 2 * w->bw;
	/* Held until the program has drawn its new picture (a moment after it first drew,
	 * for the rest of the frame), or two and a half seconds at most. */
	if (w->hold_until > 0 && (now() >= w->hold_until || (w->drawn_at > 0 && now() - w->drawn_at > 0.08))) {
		/* Held long enough: the program has drawn its new picture. */
		w->hold_until = 0;
		if (w->hold_damage) { XDamageDestroy(dpy, w->hold_damage); w->hold_damage = 0; }
		free_pixmap(w);
		damage_win(w);
	}
	if (tfp) {
		/* Zero copy: the window's pixmap, named while mapped and kept while an
		 * effect plays it out after (and while it's minimised, for coming back). */
		if (!w->tex) glGenTextures(1, &w->tex);
		if (w->glxpm) return 1;
		if (!w->mapped || w->hide_at > 0) return 0;
		if (!w->pixmap && !(w->pixmap = XCompositeNameWindowPixmap(dpy, w->id))) return 0;
		int attrs[] = {GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_RECTANGLE_EXT,
			       GLX_TEXTURE_FORMAT_EXT, w->argb ? GLX_TEXTURE_FORMAT_RGBA_EXT : GLX_TEXTURE_FORMAT_RGB_EXT, None};
		w->glxpm = glXCreatePixmap(dpy, w->argb ? tfp_fb32 : tfp_fb24, w->pixmap, attrs);
		w->tw = tw; w->th = th;
		return w->glxpm != 0;
	}
	if (!w->mapped || w->hide_at > 0 || w->hold_until > 0) return w->tex != 0;
	if (!w->pixmap && !(w->pixmap = XCompositeNameWindowPixmap(dpy, w->id))) return w->tex != 0;
	if (!w->tex || w->tw != tw || w->th != th) {
		if (w->tex) glDeleteTextures(1, &w->tex);
		w->tex = new_texture(tw, th, w->argb); w->tw = tw; w->th = th; w->full = 1;
	}
	if (w->full) {
		copy_rect(w->pixmap, w->depth, w->tex, 0, 0, tw, th);
		w->full = 0;
		XFixesSetRegion(dpy, w->pending, NULL, 0);
		return 1;
	}
	if (!w->dmg) return 1;      /* nothing new: no trip to X */
	/* While it moves, X reports all of a window changed on every step: its picture
	 * is copied once it stops (MOVE_SETTLE later), not on every frame of the move. */
	if (now() - w->moved_at < MOVE_SETTLE) return 1;
	w->dmg = 0;
	int n = 0;
	XRectangle *r = XFixesFetchRegion(dpy, w->pending, &n);
	for (int i = 0; i < n; i++)
		copy_rect(w->pixmap, w->depth, w->tex, r[i].x, r[i].y, r[i].width, r[i].height);
	if (r) XFree(r);
	XFixesSetRegion(dpy, w->pending, NULL, 0);
	return 1;
}

/* ---- The wallpaper (Esetroot's convention: _XROOTPMAP_ID) ---- */

static void wallpaper(void)
{
	root_pixmap = 0;
	Atom type; int fmt; unsigned long n, after; unsigned char *data = NULL;
	if (XGetWindowProperty(dpy, root, atom_rootpmap, 0, 1, False, XA_PIXMAP, &type, &fmt, &n, &after, &data) == Success
	    && data && n) {
		root_pixmap = *(Pixmap *)data;
		root_full = 1;
	}
	if (data) XFree(data);
	full_damage = dirty = 1;
}

/* A soft shadow, made once for each size of corner: the alpha of a blurred rounded
 * square, its corners of radius r at (SHADOW, SHADOW), 2 * (SHADOW + r) + 1 wide, and
 * stretched around each window in nine pieces. */
static GLuint shadow_of(int r)
{
	if (shadow_tex[r]) return shadow_tex[r];
	int n = 2 * (SHADOW + r) + 1;
	double c = n / 2.0;
	unsigned char *a = calloc(n * n, 1);
	for (int y = 0; y < n; y++)
		for (int x = 0; x < n; x++) {
			/* How far outside the rounded square this texel's middle is: the distance from
			 * its straight middle (half a texel either side of c), less the corners' radius. */
			double qx = fabs(x + 0.5 - c) - 0.5, qy = fabs(y + 0.5 - c) - 0.5;
			double d = sqrt(fmax(qx, 0) * fmax(qx, 0) + fmax(qy, 0) * fmax(qy, 0)) + fmin(fmax(qx, qy), 0) - r;
			double v = d <= 0 ? 1 : 1 - clamp01(d / SHADOW);
			a[y * n + x] = (unsigned char)(255 * SHADOW_DARK * v * v);
		}
	glGenTextures(1, &shadow_tex[r]);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, shadow_tex[r]);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_ALPHA8, n, n, 0, GL_ALPHA, GL_UNSIGNED_BYTE, a);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	free(a);
	return shadow_tex[r];
}

/* ---- Rounded corners ----
 * Window Maker rounds a window's corners with its shape, which X keeps a pixel at a
 * time: a staircase. Here each corner is drawn instead through a mask of how much of
 * every pixel the corner's circle covers. */

/* How far in Window Maker cuts row i of a corner of radius r (framewin.c's macRound). */
static int wm_inset(int r, int i)
{
	return (int) (r - sqrtf(r * r - (r - i - 0.5f) * (r - i - 0.5f)) + 0.5f);
}

/* Where row y of a window's shape starts and ends (start -1: not in it). */
static void shape_row(Win *w, int y, int *start, int *end)
{
	*start = -1; *end = -1;
	for (int i = 0; i < w->nshape; i++) {
		XRectangle *r = &w->shape[i];
		if (y < r->y || y >= r->y + r->height) continue;
		if (*start < 0 || r->x < *start) *start = r->x;
		if (r->x + r->width > *end) *end = r->x + r->width;
	}
}

static int row_cut(Win *w, int y, int in)
{
	int a, b;
	shape_row(w, y, &a, &b);
	return a == in && b == w->tw - in;
}

/* The radius of a window's corners, or 0. g4-wm says on each frame (_G4_FRAME: the top
 * corners' radius, where the program's window sits in it, and whether it drew the frame);
 * failing that (another window manager), its shape is checked row by row against the
 * way Window Maker cuts all four. */
static int corner_radius(Win *w)
{
	if (w->round_known && w->round_tw == w->tw && w->round_th == w->th) return w->round;
	w->round_known = 1; w->round_tw = w->tw; w->round_th = w->th; w->round = 0; w->top_only = 0;
	{
		Atom type = None; int fmt; unsigned long n = 0, after; unsigned char *data = NULL;
		if (XGetWindowProperty(dpy, w->id, atom_g4_frame, 0, 4, False, XA_CARDINAL, &type, &fmt, &n, &after, &data) == Success
		    && data && fmt == 32 && n == 4) {
			long *v = (long *)data;
			int r = v[3] ? (int)v[0] : 0;
			XFree(data);
			w->top_only = 1;
			if (r > 0 && r <= MAX_CORNER && multitex && 2 * r < w->tw && r < w->th) w->round = r;
			return w->round;
		}
		if (data) XFree(data);
	}
	if (!w->shape || !multitex) {
		if (debug && w->managed) say("not rounded: 0x%lx %dx%d bw %d: %s", w->id, w->w, w->h, w->bw, w->shape ? "no multitexture" : "no shape");
		return 0;
	}
	int first, last;
	shape_row(w, 0, &first, &last);
	if (first <= 0) return 0;
	for (int r = 2; r <= MAX_CORNER && 2 * r < w->tw && 2 * r < w->th; r++) {
		if (wm_inset(r, 0) != first) continue;
		int ok = row_cut(w, r, 0) && row_cut(w, w->th - 1 - r, 0);
		for (int i = 0; i < r && ok; i++)
			ok = row_cut(w, i, wm_inset(r, i)) && row_cut(w, w->th - 1 - i, wm_inset(r, i));
		if (ok) { w->round = r; break; }
	}
	if (debug && w->round) say("rounded: 0x%lx %dx%d, radius %d", w->id, w->tw, w->th, w->round);
	if (debug && !w->round && w->managed) {
		char b[400]; int o = 0;
		for (int i = 0; i < w->nshape && i < 12 && o < 330; i++)
			o += snprintf(b + o, sizeof b - o, " %d,%d %dx%d", w->shape[i].x, w->shape[i].y, w->shape[i].width, w->shape[i].height);
		say("not rounded: 0x%lx %dx%d bw %d tex %dx%d, %d rects:%s", w->id, w->w, w->h, w->bw, w->tw, w->th, w->nshape, b);
	}
	return w->round;
}

/* The mask of a corner of radius r (the top left one; flipped for the others): how much
 * of each pixel its circle covers. The circle is half a pixel smaller than the one Window
 * Maker cut by, so the soft edge stays on pixels its shape keeps (beyond them the
 * window's picture holds anything). */
static GLuint corner_mask(int r)
{
	if (corner_tex[r]) return corner_tex[r];
	unsigned char *m = calloc(r * r, 1);
	double rho = r - 0.5;
	for (int y = 0; y < r; y++)
		for (int x = wm_inset(r, y); x < r; x++) {
			int in = 0;
			for (int j = 0; j < 8; j++)
				for (int i = 0; i < 8; i++) {
					double px = x + (i + 0.5) / 8 - r, py = y + (j + 0.5) / 8 - r;
					in += px * px + py * py <= rho * rho;
				}
			m[y * r + x] = (unsigned char)(255 * in / 64);
		}
	glGenTextures(1, &corner_tex[r]);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, corner_tex[r]);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_INTENSITY8, r, r, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, m);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	free(m);
	return corner_tex[r];
}

/* ---- Drawing ---- */

static void textured(GLuint tex)
{
	glEnable(GL_TEXTURE_RECTANGLE_ARB);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, tex);
}

static void quad(float x, float y, float w, float h, float u0, float v0, float u1, float v1)
{
	glTexCoord2f(u0, v0); glVertex2f(x, y);
	glTexCoord2f(u1, v0); glVertex2f(x + w, y);
	glTexCoord2f(u1, v1); glVertex2f(x + w, y + h);
	glTexCoord2f(u0, v1); glVertex2f(x, y + h);
}

/* A window's shadow, around corners of radius r at the top and rb at the bottom: its
 * corner pieces reach the radius under the window, so its rounded corners have the
 * shadow behind them too. (The top row of pieces from one shadow, the rest from the
 * other: their straight edges are alike.) */
static void draw_shadow(float x, float y, float w, float h, float alpha, int r, int rb)
{
	if (!fx.shadows || alpha <= 0.01f) return;
	float s = SHADOW, bottom = y + h;   /* the window's own bottom edge */
	y += SHADOW_DROP;
	glEnable(GL_BLEND);
	glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(1, 1, 1, alpha);
	float yt = y + fminf(r, h / 2), yb = y + h - fminf(rb, h / 2);
	for (int part = 0; part < 2; part++) {
		int pr = part ? rb : r;
		float k = SHADOW + pr, cx = fminf(pr, w / 2);
		float xs[4] = {x - s, x + cx, x + w - cx, x + w + s}, ys[4] = {y - s, yt, yb, y + h + s};
		float us[4] = {0, k, k + 1, 2 * k + 1}, vs[4] = {0, k, k + 1, 2 * k + 1};
		textured(shadow_of(pr));
		glBegin(GL_QUADS);
		for (int j = part ? 1 : 0; j < (part ? 3 : 1); j++)
			for (int i = 0; i < 3; i++) {
				if (i == 1 && j == 1) continue;     /* under the window: hidden by it */
				quad(xs[i], ys[j], xs[i + 1] - xs[i], ys[j + 1] - ys[j], us[i], vs[j], us[i + 1], vs[j + 1]);
			}
		/* The shadow sits SHADOW_DROP lower than the window, so the part skipped as
		   "under the window" reaches below its bottom edge: fill that strip with the
		   shadow's full darkness, or a bar of bare wallpaper shows under every window. */
		if (part && yb > bottom)
			quad(xs[1], bottom, xs[2] - xs[1], yb - bottom, k, k, k + 1, k + 1);
		glEnd();
	}
	glColor4f(1, 1, 1, 1);
	glDisable(GL_BLEND);
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

/* One corner, r square in the window's picture at (u, v), drawn s square at (x, y)
 * through the corner mask, flipped (fx, fy) to face the way this corner does. */
static void corner_quad(float x, float y, float s, float u, float v, int r, int fx, int fy)
{
	float m0 = fx ? r : 0, m1 = fx ? 0 : r, n0 = fy ? r : 0, n1 = fy ? 0 : r;
	glMultiTexCoord2f(GL_TEXTURE1, m0, n0); glTexCoord2f(u, v); glVertex2f(x, y);
	glMultiTexCoord2f(GL_TEXTURE1, m1, n0); glTexCoord2f(u + r, v); glVertex2f(x + s, y);
	glMultiTexCoord2f(GL_TEXTURE1, m1, n1); glTexCoord2f(u + r, v + r); glVertex2f(x + s, y + s);
	glMultiTexCoord2f(GL_TEXTURE1, m0, n1); glTexCoord2f(u, v + r); glVertex2f(x, y + s);
}

/* The four rounded corners, smooth: the picture times the mask (premultiplied, as the
 * window's colour already is), over what's behind. */
static void draw_corners(Win *w, float x, float y, float ww, float hh, float scale, int r)
{
	float R = r * scale;
	glActiveTexture(GL_TEXTURE1);
	glEnable(GL_TEXTURE_RECTANGLE_ARB);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, corner_mask(r));
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glActiveTexture(GL_TEXTURE0);
	glEnable(GL_BLEND);
	glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	glBegin(GL_QUADS);
	corner_quad(x, y, R, 0, 0, r, 0, 0);
	corner_quad(x + ww - R, y, R, w->tw - r, 0, r, 1, 0);
	if (!w->top_only) {
		corner_quad(x, y + hh - R, R, 0, w->th - r, r, 0, 1);
		corner_quad(x + ww - R, y + hh - R, R, w->tw - r, w->th - r, r, 1, 1);
	}
	glEnd();
	glActiveTexture(GL_TEXTURE1);
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
	glActiveTexture(GL_TEXTURE0);
}

/* The window drawn plainly, faded by alpha and grown or shrunk by scale about its middle. */
/* A window drawn at (x, y), scaled, faded by alpha: plainly, or anywhere an effect wants it. */
static void draw_at(Win *w, float x, float y, float scale, float alpha)
{
	float ww = w->tw * scale, hh = w->th * scale;
	int r = corner_radius(w);
	if (w->managed) draw_shadow(x, y, ww, hh, alpha, w->argb ? 0 : r, w->argb || w->top_only ? 0 : r);
	textured(w->tex);
	int blend = w->argb || alpha < 0.999f;
	if (blend) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
	glColor4f(alpha * tint, alpha * tint, alpha * tint, alpha);
	glBegin(GL_QUADS);
	if (r && w->top_only) {
		/* g4-wm's frame: all but the top corners, then those, smooth. */
		float R = r * scale;
		quad(x, y + R, ww, hh - R, 0, r, w->tw, w->th);
		quad(x + R, y, ww - 2 * R, R, r, 0, w->tw - r, r);
	} else if (r) {
		/* Rounded by Window Maker: all but the corners, then the corners, smooth. */
		float R = r * scale;
		quad(x, y + R, ww, hh - 2 * R, 0, r, w->tw, w->th - r);
		quad(x + R, y, ww - 2 * R, R, r, 0, w->tw - r, r);
		quad(x + R, y + hh - R, ww - 2 * R, R, r, w->th - r, w->tw - r, w->th);
	} else if (w->shape) {
		/* Only within its shape: each of its rectangles, scaled with the window. */
		for (int i = 0; i < w->nshape; i++) {
			XRectangle *r = &w->shape[i];
			quad(x + r->x * scale, y + r->y * scale, r->width * scale, r->height * scale,
			     r->x, r->y, r->x + r->width, r->y + r->height);
		}
	} else {
		quad(x, y, ww, hh, 0, 0, w->tw, w->th);
	}
	glEnd();
	if (r) draw_corners(w, x, y, ww, hh, scale, r);
	glColor4f(1, 1, 1, 1);
	if (blend || r) glDisable(GL_BLEND);
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

/* The window drawn plainly, faded by alpha and grown or shrunk by scale about its middle. */
static void draw_plain(Win *w, float alpha, float scale)
{
	float cx = w->x + w->tw / 2.0f, cy = w->y + w->th / 2.0f;
	draw_at(w, cx - w->tw * scale / 2, cy - w->th * scale / 2, scale, alpha);
}

/* The Genie, as Mac OS X drew it: p = 0 is the window, p = 1 is inside its Dock
 * icon. First the sides draw in towards a funnel ending at the icon; then the
 * window pours down through it, its lowest rows first. */
static void draw_genie(Win *w, double p)
{
	const int rows = 40;
	double x0 = w->x, y0 = w->y, W = w->tw, H = w->th;
	double tx = w->icon[0], ty = w->icon[1], tw = w->icon[2], th = w->icon[3];
	double a = ease(p / 0.4), b = ease((p - 0.4) / 0.6);
	double reach = ty + th - y0;
	if (reach < H * 0.4) { draw_plain(w, 1 - p, 1 - 0.8 * p); return; }  /* not below it: shrink instead */
	textured(w->tex);
	if (w->argb) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
	glBegin(GL_QUAD_STRIP);
	for (int i = 0; i <= rows; i++) {
		double v = (double)i / rows;
		/* How far this row has poured: the lowest go first. */
		double q = ease(b * 1.6 - (1 - v) * 0.6);
		double y = y0 + v * H + q * ((ty + v * th) - (y0 + v * H));
		/* The funnel at this height: the window's width at its top, the icon's at the bottom. */
		double f = ease((y - y0) / (ty - y0 > 1 ? ty - y0 : 1));
		double fl = x0 + f * (tx - x0), fr = x0 + W + f * (tx + tw - x0 - W);
		double l = x0 + a * (fl - x0), r = x0 + W + a * (fr - x0 - W);
		glTexCoord2f(0, v * H); glVertex2f(l, y);
		glTexCoord2f(W, v * H); glVertex2f(r, y);
	}
	glEnd();
	if (w->argb) glDisable(GL_BLEND);
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

/* ---- Wobbly windows: a jelly of 4 x 4 points, held where you hold it ---- */

static void wobble_rest(Win *w, float *tx, float *ty)
{
	for (int j = 0; j < NODES; j++)
		for (int i = 0; i < NODES; i++) {
			tx[j * NODES + i] = w->x + w->tw * i / (float)(NODES - 1);
			ty[j * NODES + i] = w->y + w->th * j / (float)(NODES - 1);
		}
}

static void wobble_start(Win *w, int px, int py)
{
	float tx[NODES * NODES], ty[NODES * NODES];
	wobble_rest(w, tx, ty);
	if (!w->wob) {
		memcpy(w->px, tx, sizeof tx); memcpy(w->py, ty, sizeof ty);
		memset(w->vx, 0, sizeof w->vx); memset(w->vy, 0, sizeof w->vy);
	}
	/* Held by the point nearest the pointer. */
	int best = 0; float bd = 1e30f;
	for (int k = 0; k < NODES * NODES; k++) {
		float d = (tx[k] - px) * (tx[k] - px) + (ty[k] - py) * (ty[k] - py);
		if (d < bd) bd = d, best = k;
	}
	w->grab = best; w->wob = 1;
}

/* One step of the springs; returns whether it is still moving. */
static int wobble_step(Win *w, float dt, int held)
{
	float tx[NODES * NODES], ty[NODES * NODES], energy = 0;
	wobble_rest(w, tx, ty);
	int gi = w->grab % NODES, gj = w->grab / NODES;
	for (int k = 0; k < NODES * NODES; k++) {
		if (held && k == w->grab) { w->px[k] = tx[k]; w->py[k] = ty[k]; w->vx[k] = w->vy[k] = 0; continue; }
		int i = k % NODES, j = k / NODES;
		float far = sqrtf((float)((i - gi) * (i - gi) + (j - gj) * (j - gj)));
		float stiff = held ? 260.0f / (1 + 1.4f * far) : 320.0f, damp = held ? 9 : 11;
		float ax = stiff * (tx[k] - w->px[k]) - damp * w->vx[k];
		float ay = stiff * (ty[k] - w->py[k]) - damp * w->vy[k];
		w->vx[k] += ax * dt; w->vy[k] += ay * dt;
		w->px[k] += w->vx[k] * dt; w->py[k] += w->vy[k] * dt;
		energy += fabsf(tx[k] - w->px[k]) + fabsf(ty[k] - w->py[k]) + 0.02f * (fabsf(w->vx[k]) + fabsf(w->vy[k]));
	}
	return held || energy > 0.6f;
}

static void draw_wobbly(Win *w)
{
	GLfloat ctl[NODES * NODES * 3], tc[NODES * NODES * 2];
	for (int k = 0; k < NODES * NODES; k++) {
		ctl[k * 3] = w->px[k]; ctl[k * 3 + 1] = w->py[k]; ctl[k * 3 + 2] = 0;
		tc[k * 2] = w->tw * (k % NODES) / (float)(NODES - 1);
		tc[k * 2 + 1] = w->th * (k / NODES) / (float)(NODES - 1);
	}
	textured(w->tex);
	if (w->argb) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
	glMap2f(GL_MAP2_VERTEX_3, 0, 1, 3, NODES, 0, 1, NODES * 3, NODES, ctl);
	glMap2f(GL_MAP2_TEXTURE_COORD_2, 0, 1, 2, NODES, 0, 1, NODES * 2, NODES, tc);
	glEnable(GL_MAP2_VERTEX_3); glEnable(GL_MAP2_TEXTURE_COORD_2);
	glMapGrid2f(14, 0, 1, 14, 0, 1);
	glEvalMesh2(GL_FILL, 0, 14, 0, 14);
	glDisable(GL_MAP2_VERTEX_3); glDisable(GL_MAP2_TEXTURE_COORD_2);
	if (w->argb) glDisable(GL_BLEND);
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

static void draw_win(Win *w, double t)
{
	double p = w->anim ? clamp01((t - w->t0) / w->dur) : 1;
	switch (w->anim) {
	case A_OPEN: draw_plain(w, (float)ease_out(p), (float)(0.92 + 0.08 * ease_out(p))); return;
	case A_CLOSE: draw_plain(w, (float)(1 - ease(p)), (float)(1 - 0.06 * ease(p))); return;
	case A_MIN: draw_genie(w, p); return;
	case A_RESTORE: draw_genie(w, 1 - p); return;
	}
	if (w->wob) draw_wobbly(w);
	else draw_plain(w, 1, 1);
}

/* On the workspace shown, or on all of them. Window Maker maps the next workspace's
 * windows a moment before it says the workspace has changed: until then (and the cube
 * that turns to them) they aren't drawn over this one. */
static int here(Win *w)
{
	return !w->managed || w->desktop < 0 || cur_desktop < 0 || w->desktop == cur_desktop;
}

/* A private copy of a window's picture, made as it goes into the Dock while its
 * picture is still current. The zero-copy picture of a hidden window can end up
 * showing another window's (the Genie down, and the moment it comes back, showed
 * what was behind it), so its contents are copied by the X server into a pixmap of
 * the compositor's own, which nothing else can draw into or reuse, and that is what
 * the Genie and the way back draw until its program has drawn again. */
static void snapshot(Win *w)
{
	if (!tfp || !w->glxpm || !w->pixmap || w->snap) return;
	int tw = w->tw, th = w->th;
	if (tw <= 0 || th <= 0) return;
	Pixmap own = XCreatePixmap(dpy, root, tw, th, w->depth);
	GC gc = XCreateGC(dpy, own, 0, NULL);
	XCopyArea(dpy, w->pixmap, own, gc, 0, 0, tw, th, 0, 0);
	XFreeGC(dpy, gc);
	int attrs[] = {GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_RECTANGLE_EXT,
		       GLX_TEXTURE_FORMAT_EXT, w->argb ? GLX_TEXTURE_FORMAT_RGBA_EXT : GLX_TEXTURE_FORMAT_RGB_EXT, None};
	GLXPixmap g = glXCreatePixmap(dpy, w->argb ? tfp_fb32 : tfp_fb24, own, attrs);
	if (!g) { XFreePixmap(dpy, own); return; }
	free_pixmap(w);
	w->pixmap = own;
	w->glxpm = g;
	w->snap = 1;
	say("0x%lx: a copy of its picture as it goes into the Dock", w->id);
}

/* Bound as its texture this frame (zero copy): not while it sits minimised in the Dock. */
static int bound(Win *w)
{
	return w->glxpm && !(w->minimised && !w->anim);
}

/* Which windows show: the mapped ones, and those still playing out an effect. */
static int showing(Win *w)
{
	if (w->first_until > 0) return 0;
	if (w->input_only || !w->tex || (tfp && !w->glxpm && !w->snap)) return 0;
	return (w->mapped || w->hide_at > 0 || w->anim == A_CLOSE || w->anim == A_MIN);
}

static void draw_wallpaper(void)
{
	if (!root_pixmap) return;
	if (!root_tex) root_tex = new_texture(sw, sh, 0);
	if (root_full) { copy_rect(root_pixmap, 24, root_tex, 0, 0, sw, sh); root_full = 0; }
	textured(root_tex);
	if (face_alpha < 0.999f) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
	glColor4f(tint * face_alpha, tint * face_alpha, tint * face_alpha, face_alpha);
	glBegin(GL_QUADS); quad(0, 0, sw, sh, 0, 0, sw, sh); glEnd();
	glColor4f(1, 1, 1, 1);
	glDisable(GL_BLEND);
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

/* A workspace as it looked: its wallpaper and its windows (desktop d), drawn in
 * the current transform, for a face of the cube. */
static void draw_workspace(long d)
{
	draw_wallpaper();
	for (Win *w = wins; w; w = w->next)
		if (w->managed && w->tex && (!tfp || w->glxpm || w->snap) && (w->desktop == d || w->desktop == -1) && !w->minimised && w->anim != A_CLOSE && w->anim != A_MIN)
			draw_plain(w, face_alpha, 1);
}

/* The desktop cube: the old workspace on the front, the new on the side it turns to. */
static void draw_cube(double t)
{
	double p = clamp01((t - cube.t0) / (0.75 * slow)), e = ease(p);
	glClearColor(0.05f, 0.06f, 0.08f, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glClearColor(0.12f, 0.14f, 0.2f, 1);
	glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity();
	double nearz = sw * 1.2, half = sw / 2.0;
	glFrustum(-half / 2, half / 2, sh / 4.0, -sh / 4.0, nearz / 2, nearz * 6);
	glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadIdentity();
	/* Back from the screen as it turns, so its edges show; then forward again. */
	double back = sin(M_PI * e) * sw * 0.45;
	glTranslated(0, 0, -nearz - back - half);
	glRotated(-cube.dir * 90 * e, 0, 1, 0);
	/* Draw the face turned further away first. */
	int order[2] = {e < 0.5 ? 1 : 0, e < 0.5 ? 0 : 1};
	for (int k = 0; k < 2; k++) {
		int f = order[k];
		glPushMatrix();
		if (f == 1) glRotated(cube.dir * 90, 0, 1, 0);
		glTranslated(-half, -sh / 2.0, half);   /* the face: screen coordinates on the cube's side */
		/* Shaded as it turns from the light: drawn darker, not darkened after (a
		 * full-screen blend fewer for each face). */
		tint = 1 - (f == 0 ? (float)(0.55 * e) : (float)(0.55 * (1 - e)));
		draw_workspace(f ? cube.to : cube.from);
		tint = 1;
		glPopMatrix();
	}
	glPopMatrix();
	glMatrixMode(GL_PROJECTION); glPopMatrix(); glMatrixMode(GL_MODELVIEW);
	if (p >= 1) { cube.on = 0; full_damage = 1; }
}

static void start_cube(long from, long to)
{
	if (!fx.cube || from < 0 || to < 0 || from == to) return;
	cube.on = 1; cube.from = from; cube.to = to; cube.t0 = now();
	/* Round the ring, as a cube turns: from the last workspace on to the first is
	 * one more turn the same way, not three back. */
	long n = prop_card(root, atom_num_desktops, 0), step = n > 2 ? ((to - from) % n + n) % n : 0;
	cube.dir = step == 1 ? 1 : n > 2 && step == n - 1 ? -1 : to > from ? 1 : -1;
	say("cube %ld -> %ld", from, to);
}

/* ---- The cube by hand ----
 * Control and a click on the desktop takes hold of the cube: dragging turns it round
 * and tips it towards or away, every workspace on a side of it (as each last looked;
 * the one it started on, and windows on every workspace, keep playing). Let go and
 * it settles on the nearest side, and Window Maker goes to that workspace. */

#define SPIN_SPEED 0.39            /* degrees the cube turns for each pixel the pointer moves */

/* One end of the cube, a plain lid: lit as it faces the eye, solid as the sides are. */
static void draw_lid(int n, double rim, int top, double p, float alpha)
{
	double a = 360.0 / n, y = top ? -sh / 2.0 : sh / 2.0, lit = 0.10 + 0.12 * fabs(sin(p));
	if (alpha < 0.999f) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
	glColor4f((float)lit * alpha, (float)(lit * 1.06) * alpha, (float)(lit * 1.25) * alpha, alpha);
	glBegin(GL_POLYGON);
	for (int k = 0; k < n; k++) {
		double th = (k * a + a / 2) * M_PI / 180;
		glVertex3d(rim * sin(th), y, rim * cos(th));
	}
	glEnd();
	glColor4f(1, 1, 1, 1);
	glDisable(GL_BLEND);
}

static void spin_start(int x, int y)
{
	long n = prop_card(root, atom_num_desktops, 0);
	if (!fx.cube || n < 3 || n > 16 || cur_desktop < 0 || cube.on) return;
	spin.on = spin.held = 1; spin.settled = 0; spin.n = (int)n; spin.base = cur_desktop;
	spin.yaw = spin.pitch = 0; spin.lx = x; spin.ly = y; spin.t0 = now(); spin.demo = 0;
	say("cube by hand, from workspace %ld of %ld", cur_desktop, n);
	full_damage = dirty = 1;
}

static void spin_move(int x, int y)
{
	if (!spin.held) return;
	/* As if the side under the pointer were dragged: left brings the next workspace in. */
	spin.yaw -= (x - spin.lx) * SPIN_SPEED;
	spin.pitch -= (y - spin.ly) * SPIN_SPEED;
	if (spin.pitch > 80) spin.pitch = 80;
	if (spin.pitch < -80) spin.pitch = -80;
	spin.lx = x; spin.ly = y;
	full_damage = dirty = 1;
}

static void spin_release(void)
{
	if (!spin.held) return;
	double a = 360.0 / spin.n;
	spin.held = 0; spin.let_go = now();
	spin.yaw_at = spin.yaw; spin.pitch_at = spin.pitch;
	spin.yaw_to = round(spin.yaw / a) * a;
	full_damage = dirty = 1;
}

/* Settled on a side: that workspace, from Window Maker. Until it has changed, the
 * cube stays drawn as it settled (the side filling the screen), so nothing jumps. */
static void spin_settled(double t)
{
	double a = 360.0 / spin.n;
	long k = ((long)lround(spin.yaw_to / a) % spin.n + spin.n) % spin.n;
	long to = (spin.base + k) % spin.n;
	if (!spin.settled) {
		spin.settled = 1; spin.let_go = t;
		if (to == cur_desktop) { spin.on = 0; full_damage = dirty = 1; return; }
		spin.expect = to;
		XEvent ev; memset(&ev, 0, sizeof ev);
		ev.xclient.type = ClientMessage; ev.xclient.window = root;
		ev.xclient.message_type = atom_cur_desktop; ev.xclient.format = 32;
		ev.xclient.data.l[0] = to; ev.xclient.data.l[1] = CurrentTime;
		XSendEvent(dpy, root, False, SubstructureNotifyMask | SubstructureRedirectMask, &ev);
		XFlush(dpy);
		say("cube by hand: to workspace %ld", to);
	} else if (t - spin.let_go > 1.0) {      /* Window Maker didn't change it */
		spin.on = 0; spin.expect = -1; full_damage = dirty = 1;
	}
}

static void draw_spin(double t)
{
	int n = spin.n;
	double a = 360.0 / n, settle = 1;
	if (spin.demo && spin.held) {
		/* The film's move: a turn and a quarter, tipping up to show the lid and back,
		 * over 7 seconds (times slow), then let go. */
		double d = (t - spin.t0) / slow, u = clamp01(d / 7);
		spin.yaw = 450 * ease(u);
		spin.pitch = -28 * sin(M_PI * clamp01(d / 6.5));
		if (u >= 1) spin_release();
	}
	if (!spin.held && !spin.settled) {
		settle = clamp01((t - spin.let_go) / (0.45 * slow));
		double e = ease(settle);
		spin.yaw = spin.yaw_at + (spin.yaw_to - spin.yaw_at) * e;
		spin.pitch = spin.pitch_at * (1 - e);
	}
	/* Back from the screen while it's held, so all of it shows; forward as it settles.
	 * And see-through while it's held (as Compiz's was), solid again as it settles. */
	double grip = ease(clamp01((t - spin.t0) / (0.3 * slow)));
	double hold = grip * (spin.held ? 1 : spin.settled ? 0 : 1 - ease(settle));
	double back = hold * sw * 0.55;
	float alpha = (float)(1 - 0.4 * hold);
	int see = alpha < 0.999f;
	glClearColor(0.05f, 0.06f, 0.08f, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glClearColor(0.12f, 0.14f, 0.2f, 1);
	glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity();
	double nearz = sw * 1.2, half = sw / 2.0, ap = half / tan(M_PI / n), rim = half / sin(M_PI / n);
	glFrustum(-half / 2, half / 2, sh / 4.0, -sh / 4.0, nearz / 2, nearz * 8);
	glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadIdentity();
	glTranslated(0, 0, -nearz - back - ap);
	glRotated(spin.pitch, 1, 0, 0);
	glRotated(-spin.yaw, 0, 1, 0);
	double p = spin.pitch * M_PI / 180;
	/* Its ends, plain lids: the one facing the eye (the top when tipped towards it),
	 * drawn first when solid (the sides don't cover it); when see-through, the far one
	 * first and the near one last, over the sides. */
	int near_top = -sin(p) > 0, tipped = fabs(spin.pitch) > 0.5;
	if (see) draw_lid(n, rim, !near_top, p, alpha);
	else if (tipped) draw_lid(n, rim, near_top, p, 1);
	/* The sides, the furthest first: those facing the eye, or all of them when it's
	 * see-through (the far ones seen through the near, from behind). */
	int order[16], m = 0;
	double facing[16];
	for (int k = 0; k < n; k++) {
		facing[k] = cos((k * a - spin.yaw) * M_PI / 180);
		if (see || facing[k] > -0.02) order[m++] = k;
	}
	for (int i = 1; i < m; i++)
		for (int j = i; j > 0 && facing[order[j]] < facing[order[j - 1]]; j--) {
			int x = order[j]; order[j] = order[j - 1]; order[j - 1] = x;
		}
	face_alpha = alpha;
	for (int i = 0; i < m; i++) {
		int k = order[i];
		glPushMatrix();
		glRotated(k * a, 0, 1, 0);
		glTranslated(-half, -sh / 2.0, ap);
		/* Lit from the front: darker as it turns away (drawn darker, as the cube's are). */
		tint = (float)(0.35 + 0.65 * fmax(0, facing[k] * cos(p)));
		draw_workspace((spin.base + k) % n);
		tint = 1;
		glPopMatrix();
	}
	face_alpha = 1;
	if (see && tipped) draw_lid(n, rim, near_top, p, alpha);
	glPopMatrix();
	glMatrixMode(GL_PROJECTION); glPopMatrix(); glMatrixMode(GL_MODELVIEW);
	if (!spin.held && (spin.settled || settle >= 1)) spin_settled(t);
}

/* ---- All Windows, the front program's windows, the desktop (F9, F10, F11) ----
 * As Mac OS X 10.3 drew it on the same graphics chips: every window of the workspace
 * flies out of the way into a grid, smaller, so all can be seen at once, over a dimmed
 * desktop; the one under the pointer is lit, and a click brings them all back with that
 * one in front (F9 or Escape: as they were). F10: only the front program's windows, the
 * others fading away. F11: the windows slide off to the screen's edges, showing the
 * desktop, and back. Shift with the key plays it slowly, as Mac OS X did. */
#define EXPO_MAX 48
enum { EX_ALL = 1, EX_APP, EX_DESKTOP };
static struct {
	int on, mode, closing, hover, n;
	double t0, slow;
	Win *w[EXPO_MAX], *pick;
	float tx[EXPO_MAX], ty[EXPO_MAX], ts[EXPO_MAX], ta[EXPO_MAX];   /* where each goes, how big, how solid */
} expo = {.hover = -1};
static Atom atom_active;

static int same_program(Window a, Window b)
{
	XClassHint ha = {0}, hb = {0};
	int same = XGetClassHint(dpy, a, &ha) && XGetClassHint(dpy, b, &hb) && ha.res_class && hb.res_class &&
		   !strcmp(ha.res_class, hb.res_class);
	if (ha.res_name) XFree(ha.res_name);
	if (ha.res_class) XFree(ha.res_class);
	if (hb.res_name) XFree(hb.res_name);
	if (hb.res_class) XFree(hb.res_class);
	return same;
}

/* A sticky note (Stickies): it belongs on the desktop, so showing the desktop (F11)
   leaves it where it is rather than sliding it away with the windows. */
static int desktop_note(Window c)
{
	XClassHint h = {0};
	int yes = XGetClassHint(dpy, c, &h) && h.res_name && !strcmp(h.res_name, "g4-stickies");
	if (h.res_name) XFree(h.res_name);
	if (h.res_class) XFree(h.res_class);
	return yes;
}

static double expo_dur(void) { return 0.35 * expo.slow * slow; }

/* 0: where they are; 1: laid out. */
static double expo_p(double t)
{
	double p = ease(clamp01((t - expo.t0) / expo_dur()));
	return expo.closing ? 1 - p : p;
}

static void expo_layout(void)
{
	int in[EXPO_MAX], m = 0;
	for (int i = 0; i < expo.n; i++) {
		Win *w = expo.w[i];
		expo.tx[i] = w->x; expo.ty[i] = w->y; expo.ts[i] = 1; expo.ta[i] = 0;
		if (expo.mode == EX_DESKTOP) {
			/* Off to the nearest edge, a sliver still showing. */
			float cx = w->x + w->tw / 2.0f - sw / 2.0f, cy = w->y + w->th / 2.0f - sh / 2.0f;
			if (fabsf(cx) / sw > fabsf(cy) / sh) expo.tx[i] = cx < 0 ? 24 - w->tw : sw - 24;
			else expo.ty[i] = cy < 0 ? 24 - w->th : sh - 24;
			expo.ta[i] = 1;
		} else {
			in[m++] = i;
		}
	}
	if (expo.mode == EX_DESKTOP || !m) return;
	/* In reading order of where they are now, so each moves the least. */
	for (int a = 1; a < m; a++)
		for (int b = a; b > 0; b--) {
			Win *p = expo.w[in[b - 1]], *q = expo.w[in[b]];
			float py = p->y + p->th / 2.0f, qy = q->y + q->th / 2.0f;
			if (qy < py - sh / 6.0f || (fabsf(qy - py) <= sh / 6.0f && q->x + q->tw / 2 < p->x + p->tw / 2)) {
				int t = in[b]; in[b] = in[b - 1]; in[b - 1] = t;
			} else break;
		}
	/* The number of columns that keeps the smallest window largest. */
	float ax = 40, ay = 24 + 36, aw = sw - 80, ah = sh - ay - 104;
	int cols = 1; float best = -1;
	for (int c = 1; c <= m; c++) {
		int r = (m + c - 1) / c;
		float cw = aw / c, ch = ah / r, worst = 1;
		for (int k = 0; k < m; k++) {
			Win *w = expo.w[in[k]];
			worst = fminf(worst, fminf(cw * .88f / w->tw, ch * .82f / w->th));
		}
		if (worst > best) { best = worst; cols = c; }
	}
	int rows = (m + cols - 1) / cols;
	float cw = aw / cols, ch = ah / rows;
	for (int k = 0; k < m; k++) {
		int i = in[k], row = k / cols, col = k % cols, inrow = row == rows - 1 ? m - row * cols : cols;
		Win *w = expo.w[i];
		float sc = fminf(1, fminf(cw * .88f / w->tw, ch * .82f / w->th));
		float cx = ax + (cols - inrow) * cw / 2 + (col + .5f) * cw, cy = ay + (row + .5f) * ch;
		expo.tx[i] = cx - w->tw * sc / 2; expo.ty[i] = cy - w->th * sc / 2; expo.ts[i] = sc; expo.ta[i] = 1;
	}
}

static void expo_start(int mode, int shift)
{
	if (expo.on || cube.on || spin.on) return;
	Win *front = NULL;
	if (mode == EX_APP) {
		Window a = (Window)prop_card(root, atom_active, 0);
		for (Win *w = wins; w && a; w = w->next) if (w->client == a) front = w;
		if (!front) mode = EX_ALL;
	}
	expo.n = 0;
	for (Win *w = wins; w && expo.n < EXPO_MAX; w = w->next) {
		if (!w->managed || !w->mapped || w->minimised || !here(w) || !w->tex || (tfp && !w->glxpm && !w->snap) || !w->client) continue;
		expo.w[expo.n++] = w;
	}
	if (!expo.n) return;
	expo.on = 1; expo.mode = mode; expo.closing = 0; expo.hover = -1; expo.pick = NULL;
	expo.slow = shift ? 5 : 1; expo.t0 = now();
	expo_layout();
	if (mode == EX_DESKTOP)   /* sticky notes stay on the desktop being shown */
		for (int i = 0; i < expo.n; i++)
			if (desktop_note(expo.w[i]->client)) {
				expo.tx[i] = expo.w[i]->x; expo.ty[i] = expo.w[i]->y; expo.ts[i] = 1; expo.ta[i] = 1;
			}
	if (mode == EX_APP)    /* only the front program's: the others fade where they are */
		for (int i = 0; i < expo.n; i++)
			if (expo.w[i] != front && !same_program(expo.w[i]->client, front->client)) {
				expo.tx[i] = expo.w[i]->x; expo.ty[i] = expo.w[i]->y; expo.ts[i] = 1; expo.ta[i] = 0;
			}
	if (mode == EX_APP) {   /* and the grid for just those */
		Win *keep[EXPO_MAX]; float a[EXPO_MAX]; int n = expo.n;
		for (int i = 0; i < n; i++) { keep[i] = expo.w[i]; a[i] = expo.ta[i]; }
		int m = 0;
		for (int i = 0; i < n; i++) if (a[i] > 0) expo.w[m++] = keep[i];
		int laid = m;
		for (int i = 0; i < n; i++) if (a[i] == 0) expo.w[m++] = keep[i];
		expo.n = laid; expo.mode = EX_ALL; expo_layout(); expo.mode = EX_APP;
		for (int i = laid; i < m; i++) { Win *w = expo.w[i]; expo.tx[i] = w->x; expo.ty[i] = w->y; expo.ts[i] = 1; expo.ta[i] = 0; }
		expo.n = m;
	}
	XGrabPointer(dpy, root, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync, GrabModeAsync,
		     None, None, CurrentTime);
	XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync, CurrentTime);
	say("overview %d: %d windows", mode, expo.n);
	full_damage = dirty = 1;
}

static void expo_close(void)
{
	if (!expo.on || expo.closing) return;
	double u = clamp01((now() - expo.t0) / expo_dur());
	expo.closing = 1;
	expo.t0 = now() - (1 - u) * expo_dur();     /* back from wherever it got to */
	full_damage = dirty = 1;
}

static void expo_end(void)
{
	expo.on = 0;
	XUngrabPointer(dpy, CurrentTime);
	XUngrabKeyboard(dpy, CurrentTime);
	if (expo.pick && expo.pick->client) {        /* the one chosen: to the front */
		XEvent ev; memset(&ev, 0, sizeof ev);
		ev.xclient.type = ClientMessage; ev.xclient.window = expo.pick->client;
		ev.xclient.message_type = atom_active; ev.xclient.format = 32;
		ev.xclient.data.l[0] = 2; ev.xclient.data.l[1] = CurrentTime;
		XSendEvent(dpy, root, False, SubstructureNotifyMask | SubstructureRedirectMask, &ev);
	}
	expo.pick = NULL;
	full_damage = dirty = 1;
}

/* A window going away while they're laid out: the overview ends there. */
static void expo_forget(Win *w)
{
	for (int i = 0; expo.on && i < expo.n; i++)
		if (expo.w[i] == w) { expo.pick = NULL; expo_end(); }
}

static void expo_motion(int x, int y)
{
	if (!expo.on || expo.closing || expo.mode == EX_DESKTOP) return;
	int h = -1;
	for (int i = expo.n - 1; i >= 0 && h < 0; i--) {
		Win *w = expo.w[i];
		if (expo.ta[i] > 0 && x >= expo.tx[i] && y >= expo.ty[i] &&
		    x < expo.tx[i] + w->tw * expo.ts[i] && y < expo.ty[i] + w->th * expo.ts[i])
			h = i;
	}
	if (h != expo.hover) { expo.hover = h; full_damage = dirty = 1; }
}

static void expo_click(int x, int y)
{
	if (!expo.on || expo.closing) return;
	expo_motion(x, y);
	expo.pick = expo.hover >= 0 ? expo.w[expo.hover] : NULL;
	expo_close();
}

static void fill_rounded(float x, float y, float w, float h, float r)
{
	glBegin(GL_POLYGON);
	for (int c = 0; c < 4; c++) {
		float cx = c == 0 || c == 3 ? x + r : x + w - r, cy = c < 2 ? y + r : y + h - r;
		for (int k = 0; k <= 6; k++) {
			double a = M_PI + c * M_PI / 2 + k * M_PI / 12;
			glVertex2f(cx + r * (float)cos(a), cy + r * (float)sin(a));
		}
	}
	glEnd();
}

static void draw_expo(double t)
{
	double p = expo_p(t);
	tint = expo.mode == EX_DESKTOP ? 1 : (float)(1 - 0.45 * p);   /* the desktop dimmed behind */
	draw_wallpaper();
	tint = 1;
	for (int pass = 0; pass < 2; pass++)          /* the chosen one last: in front as it returns */
		for (int i = 0; i < expo.n; i++) {
			Win *w = expo.w[i];
			if ((w == expo.pick) != (pass == 1)) continue;
			float x = w->x + (expo.tx[i] - w->x) * (float)p, y = w->y + (expo.ty[i] - w->y) * (float)p;
			float sc = 1 + (expo.ts[i] - 1) * (float)p, a = 1 + (expo.ta[i] - 1) * (float)p;
			if (a < 0.01f) continue;
			if (i == expo.hover && !expo.closing) {  /* lit under the pointer */
				float lit = (float)p, r = 10 * sc + 5;
				glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
				glColor4f(0.25f * lit * .8f, 0.55f * lit * .8f, 1.0f * lit * .8f, lit * .8f);
				fill_rounded(x - 5, y - 5, w->tw * sc + 10, w->th * sc + 10, r);
				glColor4f(1, 1, 1, 1); glDisable(GL_BLEND);
			}
			draw_at(w, x, y, sc, a);
		}
	if (expo.closing && t - expo.t0 >= expo_dur()) expo_end();
}

/* Whether the screen is lit. While it's off, a frame would wait for a refresh
 * that never comes: so nothing is drawn, and all of it is when it wakes. */
static int screen_lit(void)
{
	CARD16 level = DPMSModeOn;
	BOOL on = False;
	int ev, er;
	static int has = -1;
	if (has < 0) has = DPMSQueryExtension(dpy, &ev, &er) && DPMSCapable(dpy);
	if (!has || !DPMSInfo(dpy, &level, &on)) return 1;
	return !on || level == DPMSModeOn;
}

static void check_screen(void)
{
	static double last;
	double t = now();
	if (t - last < 0.5) return;      /* twice a second is enough */
	last = t;
	int lit = screen_lit();
	if (lit && asleep) { say("the screen woke: drawing all of it"); full_damage = dirty = 1; ring_n = 0; }
	if (!lit && !asleep) say("the screen is off: waiting");
	asleep = !lit;
}

static double last_shown_at;   /* when the last frame went to the screen */

/* For --debug: each run of frames (an effect, or a burst of redraws such as the Dock's
 * as the pointer moves along it), how it went: frames a second, the longest gap, and
 * how many came late (over 42 ms, a third more than a thirtieth of a second). */
static struct {
	double first, last, longest, draw;
	int frames, late;
	const char *what;
} run;

static void run_end(void)
{
	if (debug && run.frames >= 4)
		say("%s: %d frames in %.2f s, %.1f a second; the longest gap %.0f ms, %d late; drawing %.1f ms a frame",
		    run.what, run.frames, run.last - run.first, (run.frames - 1) / (run.last - run.first + 1e-9),
		    run.longest * 1e3, run.late, run.draw / run.frames * 1e3);
	run.frames = 0;
}

static void run_said(double t)
{
	if (run.frames && t - run.last > 0.15)
		run_end();
}

static int animating(double t)
{
	if (cube.on || spin.on || expo.on) return 1;
	for (Win *w = wins; w; w = w->next)
		if (w->anim || w->wob || w->hold_until > 0 || w->first_until > 0) return 1;
	(void)t;
	return 0;
}

/* Where a window's effect draws: its frame and shadow, and for the Genie, the way
 * down to its Dock icon (the damage is one box, so it takes in the funnel). */
static void damage_anim(Win *w)
{
	damage_win(w);
	if (w->anim == A_MIN || w->anim == A_RESTORE)
		damage_rect((int)w->icon[0] - 2, (int)w->icon[1] - 2, (int)w->icon[2] + 4, (int)w->icon[3] + 4);
}

/* Whether this frame's effects need the whole screen: the cube, and wobbly windows
 * (their jelly can reach anywhere). The others need only their own part. */
static int effects_whole(void)
{
	if (cube.on || spin.on || expo.on) return 1;
	for (Win *w = wins; w; w = w->next)
		if (w->wob) return 1;
	return 0;
}

static void paint(void)
{
	double t = now();
	int age = 0;
	if (buffer_age) {
		unsigned int a = 0;
		glXQueryDrawable(dpy, overlay, GLX_BACK_BUFFER_AGE_EXT, &a);
		age = (int)a;
	}
	/* Bring every picture up to date first. */
	double tu = now();
	for (Win *w = wins; w; w = w->next)
		if (!w->input_only && (w->mapped || w->tex)) picture(w);
	static double up_s, draw_s, swap_s;
	double td = now();
	up_s += td - tu;

	/* Zero copy: every picture bound as its texture for the frame. */
	if (tfp)
		for (Win *w = wins; w; w = w->next)
			if (bound(w)) {
				glBindTexture(GL_TEXTURE_RECTANGLE_ARB, w->tex);
				bind_tex(dpy, w->glxpm, GLX_FRONT_LEFT_EXT, NULL);
				glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
				glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			}

	int all = full_damage || animating(t) || age <= 0 || age > ring_n + 1 || age > 3;
	if (subcopy) {
		/* The back buffer still holds the last frame: just what changed, and where
		 * effects are playing. */
		int whole = effects_whole();
		if (!whole)
			for (Win *w = wins; w; w = w->next)
				if (w->anim) damage_anim(w);
		all = full_damage || whole || (getenv("G4_SCENE_FULL") != NULL);
		age = 1;
	} else if (scene_ok) {
		/* Into the kept screen: just what changed, unless everything did. */
		if (getenv("G4_FINISH")) glFinish();
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, scene_fbo);
		all = full_damage || animating(t) || (getenv("G4_SCENE_FULL") != NULL);
		age = 1;
		if (debug && getenv("G4_FRAMELOG")) { static int logged; if (logged++ < 400) say("frame %d: %s%s%s %d,%d-%d,%d", logged, all ? "whole" : "part", full_damage ? " (full damage)" : "", animating(t) ? " (animating)" : "", box[0], box[1], box[2], box[3]); }
	}
	int sc[4] = {box[0], box[1], box[2], box[3]};
	if (!all) {
		for (int i = 0; i < age - 1; i++) {
			int *r = ring[i];
			if (r[2] <= r[0]) continue;
			if (sc[2] <= sc[0]) { memcpy(sc, r, sizeof sc); continue; }
			if (r[0] < sc[0]) sc[0] = r[0];
			if (r[1] < sc[1]) sc[1] = r[1];
			if (r[2] > sc[2]) sc[2] = r[2];
			if (r[3] > sc[3]) sc[3] = r[3];
		}
		if (sc[2] <= sc[0]) {       /* nothing to draw */
			if (scene_ok) glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
			dirty = 0;
			return;
		}
		glEnable(GL_SCISSOR_TEST);
		glScissor(sc[0], sh - sc[3], sc[2] - sc[0], sc[3] - sc[1]);
	}

	if (cube.on || spin.on || expo.on) {
		if (expo.on) draw_expo(t); else if (spin.on) draw_spin(t); else draw_cube(t);
		/* The Dock and menu bar stay where they are while the desktop turns. */
		for (Win *w = wins; w; w = w->next)
			if (showing(w) && !w->managed) draw_win(w, t);
	} else {
		/* No glClear: on the GeForce FX a scissored clear of the kept screen clears
		 * all of it. The wallpaper (or a plain quad) covers everything anyway. */
		if (!root_pixmap) {
			glColor4f(0.12f, 0.14f, 0.2f, 1);
			glBegin(GL_QUADS); glVertex2f(0, 0); glVertex2f(sw, 0); glVertex2f(sw, sh); glVertex2f(0, sh); glEnd();
			glColor4f(1, 1, 1, 1);
		}
		draw_wallpaper();
		if (debug && getenv("G4_PROBE")) {
			static int probes;
			if (probes++ < 8) {
				unsigned char c[4] = {0};
				GLenum e1 = glGetError();
				glReadPixels(500, 300, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
				GLint fbo = 0; glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &fbo);
				say("probe %d: fbo %d, wallpaper pixel %d,%d,%d, gl error %x/%x, root_tex %u scene_tex %u", probes, fbo, c[0], c[1], c[2], e1, glGetError(), root_tex, scene_tex);
				for (Win *v = wins; v; v = v->next)
					if (showing(v)) say("   draws %lx %dx%d+%d+%d depth %d override %d managed %d mapped %d shape %d", v->id, v->tw, v->th, v->x, v->y, v->depth, v->override, v->managed, v->mapped, v->nshape);
			}
		}
		for (Win *w = wins; w; w = w->next)
			if (showing(w) && here(w) && (w->anim || !(w->x >= sw || w->y >= sh || w->x + w->tw <= 0 || w->y + w->th <= 0)))
				draw_win(w, t);
	}
	glDisable(GL_SCISSOR_TEST);
	if (scene_ok && getenv("G4_PROBE2")) {
		/* A pixel far from anything moving, after each frame is drawn into the kept screen. */
		static unsigned char last[4]; static int n;
		unsigned char c[4];
		glReadPixels(60, 400, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
		if (memcmp(c, last, 3) || n < 3)
			say("frame %d %s box %d,%d-%d,%d: pixel %d,%d,%d", n, all ? "whole" : "part", box[0], box[1], box[2], box[3], c[0], c[1], c[2]);
		memcpy(last, c, 4); n++;
	}
	if (scene_ok) {
		/* The kept screen onto the screen, whole: one quad, no blending. */
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
		textured(scene_tex);
		glBegin(GL_QUADS); quad(0, 0, sw, sh, 0, sh, sw, 0); glEnd();
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
		if (getenv("G4_PROBE2")) {
			static unsigned char last[4]; static int n;
			unsigned char c[4];
			glReadPixels(60, 400, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
			if (memcmp(c, last, 3) || n < 3) say("   shown %d: pixel %d,%d,%d", n, c[0], c[1], c[2]);
			memcpy(last, c, 4); n++;
		}
	}
	if (tfp)
		for (Win *w = wins; w; w = w->next)
			if (bound(w)) {
				glBindTexture(GL_TEXTURE_RECTANGLE_ARB, w->tex);
				release_tex(dpy, w->glxpm, GLX_FRONT_LEFT_EXT);
			}
	if (debug) glFinish();
	double ts = now();
	draw_s += ts - td;
	if (subcopy) {
		int x0 = all ? 0 : sc[0], y0 = all ? 0 : sc[1], x1 = all ? sw : sc[2], y1 = all ? sh : sc[3];
		if (x0 < 0) x0 = 0;
		if (y0 < 0) y0 = 0;
		if (x1 > sw) x1 = sw;
		if (y1 > sh) y1 = sh;
		/* At the refresh, so it doesn't tear. While frames come one after another (an
		 * effect, the Dock), every other refresh: thirty a second, steady. The GeForce
		 * FX can't hold sixty, and a frame that misses a refresh makes the motion
		 * uneven; after a pause, at the next refresh at once. */
		if (wait_msc) {
			static int64_t shown;
			int64_t ust, msc, sbc;
			int busy = shown && t - last_shown_at < 0.1;
			if (busy) wait_msc(dpy, overlay, shown + 2, 0, 0, &ust, &msc, &sbc);
			else wait_msc(dpy, overlay, 0, 1, 0, &ust, &msc, &sbc);
			shown = msc;
			last_shown_at = now();
		}
		if (x1 > x0 && y1 > y0) copy_sub(dpy, overlay, x0, sh - y1, x1 - x0, y1 - y0);
		if (!wait_msc) glFinish();    /* (no refresh to wait for: don't run ahead of the GPU) */
	} else {
		glXSwapBuffers(dpy, overlay);
	}
	swap_s += now() - ts;
	if (debug) {
		/* What's playing, for the run's name. */
		const char *what = expo.on ? "All Windows" : cube.on || spin.on ? "the cube" : NULL;
		for (Win *w = wins; w && !what; w = w->next)
			what = w->anim == A_OPEN ? "opening" : w->anim == A_CLOSE ? "closing" : w->anim == A_MIN ? "Genie, minimising"
			     : w->anim == A_RESTORE ? "Genie, restoring" : NULL;
		run_said(t);
		/* (An effect beginning starts a run of its own: not counted with the redraws
		 * before it.) */
		if (run.frames && what && !strncmp(run.what, "redraws", 7))
			run_end();
		if (!run.frames) {
			run.first = t; run.longest = 0; run.late = 0; run.draw = 0;
			run.what = "redraws (the Dock, menus, windows)";
		} else {
			double gap = t - run.last;
			if (gap > run.longest) run.longest = gap;
			if (gap > 1.25 / 30) run.late++;
		}
		if (what && !strncmp(run.what, "redraws", 7)) run.what = what;
		run.frames++;
		run.draw += ts - td;
		run.last = t;
	}
	if (debug) {          /* frames a second, while it's drawing, and where the time goes */
		static int frames, fx_frames; static double since, last, fx_time;
		frames++;
		/* While an effect plays: its own rate, not diluted by the quiet between. */
		if (animating(t) && last > 0 && t - last < 0.25) { fx_frames++; fx_time += t - last; }
		last = t;
		if (t - since >= 2) {
			if (since > 0) say("%.1f frames a second: copying %.0f ms (%ld kpixels), drawing %.0f ms, swapping %.0f ms a frame",
					   frames / (t - since), 1000 * up_s / frames, copied_px / frames / 1000, 1000 * draw_s / frames, 1000 * swap_s / frames);
			if (since > 0 && fx_frames > 2) say("   effects played at %.1f frames a second", fx_frames / fx_time);
			frames = 0; since = t; up_s = draw_s = swap_s = 0; copied_px = 0; fx_frames = 0; fx_time = 0;
		}
	}
	if (heartbeat >= 0 && write(heartbeat, "", 1) < 0) heartbeat = -1;

	/* Remember this frame's damage, for buffer age. */
	memmove(ring[1], ring[0], sizeof ring[0] * 2);
	if (all) { ring[0][0] = 0; ring[0][1] = 0; ring[0][2] = sw; ring[0][3] = sh; }
	else memcpy(ring[0], box, sizeof box);
	if (ring_n < 3) ring_n++;
	box[0] = box[1] = box[2] = box[3] = 0;
	full_damage = 0;

	/* Effects that have run their course. */
	for (Win *w = wins, *next; w; w = next) {
		next = w->next;
		if (w->anim && t - w->t0 >= w->dur) {
			int was = w->anim;
			/* Its last frame, drawn over (before it can be forgotten): where it played,
			 * with region copies, or all of the screen. */
			if (subcopy) damage_anim(w);
			else full_damage = 1;
			w->anim = A_NONE;
			if (w->gone) { forget(w); continue; }
			if (was == A_MIN && !w->mapped) w->minimised = 1;
			if (was == A_CLOSE || was == A_MIN) {
				/* (Minimised, a zero-copy picture is kept: it's what comes back out.) */
				if (!w->mapped && !(was == A_MIN && tfp && w->minimised)) free_pixmap(w);
			}
		}
	}
	dirty = animating(t);
}

/* ---- What happened to a window ---- */

static void start_anim(Win *w, int kind, double dur)
{
	w->anim = kind; w->t0 = now(); w->dur = dur * slow;
	/* (Where it plays, the Genie's way to the Dock too: a whole-screen first frame
	 * cost the GeForce FX a dropped frame as each effect began.) */
	damage_anim(w);
}

static void on_map(Win *w)
{
	w->mapped = 1;
	/* Shown again (back from the Dock, or its workspace come round): X gives it a new,
	 * empty picture, which the program fills a moment later. Until then its last
	 * picture, if it has one of this size, is the one drawn: no blank window. */
	int tw = w->w + 2 * w->bw, th = w->h + 2 * w->bw;
	if (w->shown_once && (tfp ? (w->glxpm != 0 || w->snap) : w->tex != 0) && w->tw == tw && w->th == th) {
		w->hold_until = now() + 2.5;
		w->drawn_at = 0;
		w->hold_drawn = 0;
		/* What counts is the program drawing its own window: a window manager's frame
		 * (g4-wm draws its title bar at once) says nothing about the rest. */
		if (w->client && w->client != w->id && !w->hold_damage) {
			Window r; int x, y; unsigned int cw, ch, b, depth;
			if (XGetGeometry(dpy, w->client, &r, &x, &y, &cw, &ch, &b, &depth)) {
				w->hold_damage = XDamageCreate(dpy, w->client, XDamageReportBoundingBox);
				w->hold_cw = cw; w->hold_ch = ch;
			}
		}
		if (!tfp) { if (w->pixmap) { XFreePixmap(dpy, w->pixmap); w->pixmap = 0; } w->full = 1; }
	} else {
		w->hold_until = 0;
		free_pixmap(w);
	}
	learn_client(w);
	int was_hidden = w->hide_at > 0;
	w->hide_at = 0;
	if (w->anim == A_MIN) {
		/* Restored while still pouring in: pour back out from where it got to. */
		double p = clamp01((now() - w->t0) / w->dur), dur = 0.42 * slow;
		w->anim = A_RESTORE; w->dur = dur; w->t0 = now() - (1 - p) * dur;
		w->minimised = 0; w->shown_once = 1;
		damage_win(w);
		return;
	}
	if (w->anim == A_CLOSE) w->anim = A_NONE;
	if (w->managed && w->minimised && fx.genie) {
		/* Back out of the Dock. */
		w->minimised = 0;
		long g[4];
		Atom type; int fmt; unsigned long n, after; unsigned char *data = NULL;
		if (w->client && XGetWindowProperty(dpy, w->client, atom_icon_geom, 0, 4, False, XA_CARDINAL, &type, &fmt, &n, &after, &data) == Success && data && n == 4) {
			memcpy(g, data, sizeof g);
			for (int i = 0; i < 4; i++) w->icon[i] = (int)g[i];
			start_anim(w, A_RESTORE, 0.42);
		}
		if (data) XFree(data);
	} else if (w->managed && !w->shown_once && !was_hidden && w->client && w->client != w->id) {
		/* New: shown (and faded in) once its program has drawn into it, not before: a
		 * frame around an empty, see-through window would show what's behind. */
		Window r; int x, y; unsigned int cw, ch, b, depth;
		if (!w->hold_damage && XGetGeometry(dpy, w->client, &r, &x, &y, &cw, &ch, &b, &depth)) {
			w->hold_damage = XDamageCreate(dpy, w->client, XDamageReportBoundingBox);
			w->hold_cw = cw; w->hold_ch = ch;
		}
		w->hold_drawn = 0;
		w->drawn_at = 0;
		w->first_until = now() + 1.0;
	} else if (w->managed && !w->shown_once && fx.fade && !cube.on && !was_hidden && here(w)) {
		start_anim(w, A_OPEN, 0.22);
	}
	w->minimised = 0;
	w->shown_once = 1;
	damage_win(w);
}

/* Unmapped: closed, minimised into the Dock, or hidden on another workspace? Window
 * Maker says which a moment later, so the window stays on screen until then. */
static void on_unmap(Win *w)
{
	expo_forget(w);
	w->mapped = 0;
	w->first_until = 0;
	if (w->hold_damage) { XDamageDestroy(dpy, w->hold_damage); w->hold_damage = 0; }
	damage_win(w);
	if (!w->managed || !w->tex) { free_pixmap(w); return; }
	/* (Its pixmap stays until it's known why it went: an effect may play it out.) */
	w->hide_at = now() + 0.05;
}

/* New windows whose programs have drawn (or that have waited long enough): shown now,
 * fading in. */
static void settle_first(double t)
{
	for (Win *w = wins; w; w = w->next) {
		if (w->first_until <= 0) continue;
		if (t < w->first_until && !(w->drawn_at > 0 && t - w->drawn_at > 0.05)) continue;
		w->first_until = 0;
		if (w->hold_damage) { XDamageDestroy(dpy, w->hold_damage); w->hold_damage = 0; }
		if (w->mapped && fx.fade && !cube.on && here(w)) start_anim(w, A_OPEN, 0.22);
		damage_win(w);
	}
}

static void settle_hidden(double t)
{
	for (Win *w = wins; w; w = w->next) {
		if (w->hide_at <= 0 || t < w->hide_at) continue;
		w->hide_at = 0;
		XWindowAttributes a;
		int alive = w->client && XGetWindowAttributes(dpy, w->client, &a);
		long state = alive ? prop_card(w->client, atom_wm_state, WithdrawnState) : WithdrawnState;
		if (!alive || state == WithdrawnState) {            /* closed */
			if (fx.fade && !cube.on) start_anim(w, A_CLOSE, 0.18);
			w->shown_once = 0;
			if (!tfp || !w->anim) free_pixmap(w);
			continue;
		}
		w->desktop = prop_card(w->client, atom_desktop, w->desktop);
		long iconic = state;
		if (iconic == IconicState && (cur_desktop < 0 || w->desktop == cur_desktop || w->desktop == -1 || w->desktop == 0xFFFFFFFFL)) {
			long g[4];
			Atom type; int fmt; unsigned long n, after; unsigned char *data = NULL;
			int have = XGetWindowProperty(dpy, w->client, atom_icon_geom, 0, 4, False, XA_CARDINAL, &type, &fmt, &n, &after, &data) == Success && data && n == 4;
			if (have) { memcpy(g, data, sizeof g); for (int i = 0; i < 4; i++) w->icon[i] = (int)g[i]; }
			else { w->icon[0] = sw / 2 - 24; w->icon[1] = sh - 56; w->icon[2] = 48; w->icon[3] = 48; }
			if (data) XFree(data);
			if (fx.genie) start_anim(w, A_MIN, 0.48);
			else w->minimised = 1;
		}
		/* (Minimised without the Genie, a zero-copy picture is kept too, for coming back.) */
		if ((!tfp || !w->anim) && !(tfp && w->minimised)) free_pixmap(w);
		damage_anim(w);
	}
}

static void desktop_changed(void)
{
	long d = prop_card(root, atom_cur_desktop, -1);
	if (d == cur_desktop) return;
	long from = cur_desktop;
	cur_desktop = d;
	/* Windows waiting to be explained were hidden by the change. */
	for (Win *w = wins; w; w = w->next)
		if (w->hide_at > 0) { w->hide_at = 0; if (!tfp) free_pixmap(w); }
	for (Win *w = wins; w; w = w->next)
		if (w->managed && w->client) w->desktop = prop_card(w->client, atom_desktop, w->desktop);
	if (d == spin.expect) { spin.expect = -1; spin.on = 0; }   /* turned there by hand: already shown */
	else start_cube(from, d);
	full_damage = dirty = 1;
}

/* A managed window moving with the button down is being dragged: it wobbles. */
static void moved(Win *w)
{
	if (!fx.wobbly || !w->managed) return;
	Window r, c; int rx, ry, wx, wy; unsigned int mask;
	if (XQueryPointer(dpy, root, &r, &c, &rx, &ry, &wx, &wy, &mask) && (mask & Button1Mask)) {
		if (!w->wob) wobble_start(w, rx, ry);
		w->wob = 2;      /* held */
	}
}

/* ---- A window that fills the screen ---- */

/* A game or film that fills the screen draws straight to it, as Mac OS X let a
 * full-screen game do: nothing is composited behind it, so the GPU's time and its
 * 32 MB are the game's alone. That needs the top window to fill the screen and be
 * opaque, nothing above it with see-through pixels (X can't blend those by itself),
 * and no effect playing. The effects come back as soon as that ends. */
static int bypass;

static Win *fills_screen(void)
{
	if (cube.on || spin.on || expo.on) return NULL;
	Win *top = NULL;
	for (Win *w = wins; w; w = w->next) {
		if (w->anim || w->wob) return NULL;
		if (w->input_only || !w->mapped) continue;
		if (w->x <= 0 && w->y <= 0 && w->x + w->w + 2 * w->bw >= sw && w->y + w->h + 2 * w->bw >= sh &&
		    !w->argb && !w->nshape && (w->managed || (w->override && !w->client)))
			top = w;          /* a program's window, or a game's own full-screen one */
		else if (top && w->argb)
			top = NULL;       /* see-through, above it */
	}
	return top;
}

static void check_fills_screen(double t)
{
	static double since;
	static Window which;
	Win *f = fills_screen();
	if (!bypass) {
		/* Half a second first, so a window passing through full size changes nothing. */
		if (!f) { since = 0; return; }
		if (f->id != which || since == 0) { which = f->id; since = t; return; }
		if (t - since < 0.5) return;
		say("%lx fills the screen: it draws straight to it", f->id);
		for (Win *w = wins; w; w = w->next) free_pixmap(w);
		XCompositeUnredirectSubwindows(dpy, root, CompositeRedirectManual);
		XUnmapWindow(dpy, overlay);
		XFlush(dpy);
		bypass = 1;
	} else if (!f) {
		say("compositing again");
		XMapWindow(dpy, overlay);
		XCompositeRedirectSubwindows(dpy, root, CompositeRedirectManual);
		for (Win *w = wins; w; w = w->next) free_pixmap(w);
		bypass = 0; since = 0;
		full_damage = dirty = 1; ring_n = 0;
	}
}

/* ---- Setting up ---- */

static void claim_screen(void)
{
	char name[32];
	snprintf(name, sizeof name, "_NET_WM_CM_S%d", screen);
	Atom sel = XInternAtom(dpy, name, False);
	if (XGetSelectionOwner(dpy, sel) != None) die("another compositor is running");
	Window w = XCreateSimpleWindow(dpy, root, 0, 0, 1, 1, 0, 0, 0);
	Xutf8SetWMProperties(dpy, w, "g4-compositor", "g4-compositor", NULL, 0, NULL, NULL, NULL);
	XSetSelectionOwner(dpy, sel, w, CurrentTime);
}

/* The watchdog: the compositor runs as a child, telling the parent it's alive at
 * each frame and each second. Silent for five seconds (the GPU stopped), it is
 * killed, and X draws the desktop again by itself. */
static void watchdog(void)
{
	int p[2];
	if (pipe(p)) return;
	pid_t child = fork();
	if (child == 0) { close(p[0]); heartbeat = p[1]; return; }
	close(p[1]);
	/* (The signals are the compositor's: the watchdog, also called g4-compositor, is
	 * signalled too by pkill and must outlive them.) */
	signal(SIGUSR1, SIG_IGN);
	signal(SIGUSR2, SIG_IGN);
	for (;;) {
		fd_set r; FD_ZERO(&r); FD_SET(p[0], &r);
		struct timeval t = {5, 0};
		int n = select(p[0] + 1, &r, NULL, NULL, &t);
		char buf[64];
		if (n > 0) { if (read(p[0], buf, sizeof buf) <= 0) break; continue; }
		if (n < 0) continue;
		fprintf(stderr, "g4-compositor: the screen stopped being drawn: ending, X draws it again\n");
		kill(child, SIGKILL);
		break;
	}
	int status;
	waitpid(child, &status, 0);
	exit(WIFEXITED(status) ? WEXITSTATUS(status) : 2);
}

int main(int argc, char **argv)
{
	debug = argc > 1 && !strcmp(argv[1], "--debug");
	const char *s = getenv("G4_EFFECTS_SLOW");
	if (s && atof(s) > 0) slow = atof(s);
	watchdog();
	signal(SIGUSR1, on_usr1);
	signal(SIGUSR2, on_usr2);
	if (!(dpy = XOpenDisplay(NULL))) die("no display");
	screen = DefaultScreen(dpy); root = RootWindow(dpy, screen);
	sw = DisplayWidth(dpy, screen); sh = DisplayHeight(dpy, screen);
	int ev, er, maj = 0, min = 0;
	if (!XCompositeQueryExtension(dpy, &ev, &er) || !XCompositeQueryVersion(dpy, &maj, &min) || (maj == 0 && min < 2))
		die("no Composite extension");
	if (!XDamageQueryExtension(dpy, &damage_event, &er)) die("no Damage extension");
	if (!XFixesQueryExtension(dpy, &ev, &er)) die("no XFixes extension");
	if (!XShapeQueryExtension(dpy, &shape_event, &er)) die("no Shape extension");
	if (!XShmQueryExtension(dpy)) die("no MIT-SHM");
	shot24 = XShmCreateImage(dpy, DefaultVisual(dpy, screen), 24, ZPixmap, NULL, &shm, sw, 256);
	if (!shot24) die("no shared-memory image");
	/* Windows with see-through pixels (32-bit, like the Dock) need an image of their own depth. */
	XVisualInfo argb;
	if (XMatchVisualInfo(dpy, screen, 32, TrueColor, &argb))
		shot32 = XShmCreateImage(dpy, argb.visual, 32, ZPixmap, NULL, &shm, sw, 256);
	shm.shmid = shmget(IPC_PRIVATE, shot24->bytes_per_line * shot24->height, IPC_CREAT | 0600);
	shm.shmaddr = shot24->data = shmat(shm.shmid, NULL, 0);
	if (shot32) shot32->data = shm.shmaddr;
	shm.readOnly = False;
	if (shm.shmid < 0 || shm.shmaddr == (char *)-1 || !XShmAttach(dpy, &shm)) die("no shared memory");
	XSync(dpy, False);
	shmctl(shm.shmid, IPC_RMID, NULL);

	claim_screen();
	XSetErrorHandler(ignore_errors);
	XGrabServer(dpy);
	XCompositeRedirectSubwindows(dpy, root, CompositeRedirectManual);
	overlay = XCompositeGetOverlayWindow(dpy, root);
	/* Clicks go through the overlay to the windows beneath it. */
	XserverRegion none = XFixesCreateRegion(dpy, NULL, 0);
	XFixesSetWindowShapeRegion(dpy, overlay, ShapeInput, 0, 0, none);
	XFixesDestroyRegion(dpy, none);

	/* OpenGL on the overlay, double-buffered, in step with the screen's refresh. */
	int fattr[] = {GLX_DOUBLEBUFFER, True, GLX_RED_SIZE, 1, GLX_GREEN_SIZE, 1, GLX_BLUE_SIZE, 1,
		       GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, None};
	int n = 0;
	GLXFBConfig *fc = glXChooseFBConfig(dpy, screen, fattr, &n);
	if (!fc || !n) { XUngrabServer(dpy); die("no double-buffered OpenGL"); }
	ctx = glXCreateNewContext(dpy, fc[0], GLX_RGBA_TYPE, NULL, True);
	XFree(fc);
	if (!ctx || !glXMakeCurrent(dpy, overlay, ctx)) { XUngrabServer(dpy); die("no OpenGL context"); }
	const char *glx = glXQueryExtensionsString(dpy, screen);
	/* Redrawing only what changed needs the driver's buffer ages to be right; on the
	 * GeForce FX they aren't (streaks of old frames where windows had been), so the
	 * whole screen is drawn each frame unless G4_BUFFER_AGE=1 says otherwise. */
	buffer_age = glx && strstr(glx, "GLX_EXT_buffer_age") && getenv("G4_BUFFER_AGE") && atoi(getenv("G4_BUFFER_AGE"));
	{
		const char *no = getenv("G4_TFP");
		bind_tex = (PFNGLXBINDTEXIMAGEEXTPROC)glXGetProcAddress((const GLubyte *)"glXBindTexImageEXT");
		release_tex = (PFNGLXRELEASETEXIMAGEEXTPROC)glXGetProcAddress((const GLubyte *)"glXReleaseTexImageEXT");
		/* Zero copy: windows drawn straight from X's pixmaps, nothing copied. On the
		 * GeForce FX it needs G4 Linux's kernel, X driver and Mesa fixes, all in place
		 * since 2026.12.2 update 1. (G4_TFP=0 copies instead.) */
		tfp = glx && strstr(glx, "GLX_EXT_texture_from_pixmap") && bind_tex && release_tex && !(no && !atoi(no));
		/* Configurations that can be bound as rectangle textures, of each depth. */
		int nc = 0;
		GLXFBConfig *c = tfp ? glXGetFBConfigs(dpy, screen, &nc) : NULL;
		for (int i = 0; i < nc; i++) {
			XVisualInfo *vi = glXGetVisualFromFBConfig(dpy, c[i]);
			if (!vi) continue;
			int depth = vi->depth, v = 0, targets = 0, yinv = 1;
			XFree(vi);
			if (depth != 24 && depth != 32) continue;
			glXGetFBConfigAttrib(dpy, c[i], depth == 32 ? GLX_BIND_TO_TEXTURE_RGBA_EXT : GLX_BIND_TO_TEXTURE_RGB_EXT, &v);
			glXGetFBConfigAttrib(dpy, c[i], GLX_BIND_TO_TEXTURE_TARGETS_EXT, &targets);
			if (!v || !(targets & GLX_TEXTURE_RECTANGLE_BIT_EXT)) continue;
			glXGetFBConfigAttrib(dpy, c[i], GLX_Y_INVERTED_EXT, &yinv);
			if (depth == 24 && !tfp_fb24) { tfp_fb24 = c[i]; tfp_yinv24 = yinv; }
			if (depth == 32 && !tfp_fb32) { tfp_fb32 = c[i]; tfp_yinv32 = yinv; }
		}
		if (c) XFree(c);
		if (!tfp_fb24 || !tfp_fb32) tfp = 0;
		/* (Upside-down pictures aren't handled: then it copies instead.) */
		if (!tfp_yinv24 || !tfp_yinv32) tfp = 0;
	}
	PFNGLXSWAPINTERVALMESAPROC interval = (PFNGLXSWAPINTERVALMESAPROC)glXGetProcAddress((const GLubyte *)"glXSwapIntervalMESA");
	if (interval) interval(1);
	const char *gl = (const char *)glGetString(GL_EXTENSIONS);
	if (!strstr(gl, "GL_ARB_texture_rectangle") && !strstr(gl, "GL_NV_texture_rectangle")) { XUngrabServer(dpy); die("no rectangle textures"); }
	const char *renderer = (const char *)glGetString(GL_RENDERER);
	if (strstr(renderer, "softpipe") || strstr(renderer, "llvmpipe")) { XUngrabServer(dpy); die("no OpenGL hardware (software only)"); }
	glViewport(0, 0, sw, sh);
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, sw, sh, 0, -1, 1);
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glClearColor(0.12f, 0.14f, 0.2f, 1);
	{
		/* (G4_SMOOTH_CORNERS=0 draws Window Maker's corners as its shape has them.) */
		GLint units = 1; const char *no = getenv("G4_SMOOTH_CORNERS");
		glGetIntegerv(GL_MAX_TEXTURE_UNITS, &units);
		multitex = units >= 2 && !(no && !atoi(no));
		say("rounded corners: %s (%d texture units)", multitex ? "smooth" : "as shaped", units);
	}
	{
		const char *no = getenv("G4_SUBCOPY");   /* (G4_SUBCOPY=0 turns region copies off) */
		copy_sub = (PFNGLXCOPYSUBBUFFERMESAPROC)glXGetProcAddress((const GLubyte *)"glXCopySubBufferMESA");
		if (glx && strstr(glx, "GLX_OML_sync_control"))
			wait_msc = (PFNGLXWAITFORMSCOMLPROC)glXGetProcAddress((const GLubyte *)"glXWaitForMscOML");
		subcopy = glx && strstr(glx, "GLX_MESA_copy_sub_buffer") && copy_sub && !(no && !atoi(no));
	}
	{
		const char *ext = (const char *)glGetString(GL_EXTENSIONS), *no = getenv("G4_SCENE");
		/* (G4_SCENE=0 turns it off; region copies need no kept screen of their own.) */
		if (!subcopy && strstr(ext, "GL_EXT_framebuffer_object") && !(no && !atoi(no))) {
			scene_tex = new_texture(sw, sh, 0);
			glGenFramebuffersEXT(1, &scene_fbo);
			glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, scene_fbo);
			glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, scene_tex, 0);
			scene_ok = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
			glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
		}
	}
	say("renderer %s, OpenGL %s, buffer age %s, zero copy %s, kept screen %s", renderer, glGetString(GL_VERSION), buffer_age ? "yes" : "no", tfp ? "yes" : "no",
	    subcopy ? (wait_msc ? "yes (the back buffer, region copies at the refresh)" : "yes (the back buffer, region copies)") : scene_ok ? "yes (a texture)" : "no");

	atom_rootpmap = XInternAtom(dpy, "_XROOTPMAP_ID", False);
	atom_esetroot = XInternAtom(dpy, "ESETROOT_PMAP_ID", False);
	atom_wm_state = XInternAtom(dpy, "WM_STATE", False);
	atom_g4_frame = XInternAtom(dpy, "_G4_FRAME", False);
	atom_icon_geom = XInternAtom(dpy, "_NET_WM_ICON_GEOMETRY", False);
	atom_desktop = XInternAtom(dpy, "_NET_WM_DESKTOP", False);
	atom_cur_desktop = XInternAtom(dpy, "_NET_CURRENT_DESKTOP", False);
	atom_type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
	atom_type_dock = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DOCK", False);
	atom_type_desktop = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DESKTOP", False);
	atom_num_desktops = XInternAtom(dpy, "_NET_NUMBER_OF_DESKTOPS", False);
	atom_active = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
	/* F9, F10, F11: the windows laid out (with Shift: slowly). With Caps and Num Lock too. */
	{
		KeySym keys[] = {XK_F9, XK_F10, XK_F11};
		unsigned int mods[] = {0, LockMask, Mod2Mask, LockMask | Mod2Mask,
				       ShiftMask, ShiftMask | LockMask, ShiftMask | Mod2Mask, ShiftMask | LockMask | Mod2Mask};
		for (unsigned int k = 0; k < 3; k++)
			for (unsigned int m = 0; m < sizeof mods / sizeof *mods; m++)
				XGrabKey(dpy, XKeysymToKeycode(dpy, keys[k]), mods[m], root, False, GrabModeAsync, GrabModeAsync);
	}
	XSelectInput(dpy, root, SubstructureNotifyMask | ExposureMask | StructureNotifyMask | PropertyChangeMask);
	/* Control and a click: the cube by hand, if it's on the desktop. Taken on the root
	 * (with Caps Lock and Num Lock too) and held until it's seen where: a click on a
	 * window is passed on to it as it was (ReplayPointer). */
	{
		unsigned int mods[] = {ControlMask, ControlMask | LockMask, ControlMask | Mod2Mask, ControlMask | LockMask | Mod2Mask};
		for (unsigned int i = 0; i < sizeof mods / sizeof *mods; i++)
			XGrabButton(dpy, Button1, mods[i], root, False, ButtonPressMask | ButtonReleaseMask | Button1MotionMask,
				    GrabModeSync, GrabModeAsync, None, None);
	}
	Window r, parent, *kids = NULL;
	unsigned int nk = 0;
	if (XQueryTree(dpy, root, &r, &parent, &kids, &nk)) {
		for (unsigned int i = 0; i < nk; i++) add(kids[i], i ? kids[i - 1] : None);
		if (kids) XFree(kids);
	}
	XUngrabServer(dpy);
	wallpaper();
	cur_desktop = prop_card(root, atom_cur_desktop, -1);

	int fd = ConnectionNumber(dpy);
	double last = now();
	for (;;) {
		if (reread) { reread = 0; read_effects(); }
		if (demo_spin) {
			demo_spin = 0;
			if (!spin.on) { spin_start(sw / 2, sh / 2); spin.demo = spin.on; }
		}
		while (XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			Win *w;
			switch (e.type) {
			/* A new window, or one given to the root, goes on top (menus are made as they open). */
			case CreateNotify: add(e.xcreatewindow.window, TOP); break;
			case DestroyNotify: destroy(e.xdestroywindow.window); break;
			case MapNotify: if ((w = find(e.xmap.window))) on_map(w); break;
			case UnmapNotify: if ((w = find(e.xunmap.window))) on_unmap(w); break;
			case ReparentNotify:
				if (e.xreparent.parent == root) add(e.xreparent.window, TOP); else destroy(e.xreparent.window);
				break;
			case ConfigureNotify:
				if (e.xconfigure.window == root) { sw = e.xconfigure.width; sh = e.xconfigure.height;
					glViewport(0, 0, sw, sh); glMatrixMode(GL_PROJECTION); glLoadIdentity();
					glOrtho(0, sw, sh, 0, -1, 1); glMatrixMode(GL_MODELVIEW);
					if (root_tex) { glDeleteTextures(1, &root_tex); root_tex = 0; root_full = 1; }
					scene_ok = 0;      /* (the kept screen was the old size: whole frames now) */
					full_damage = dirty = 1; break; }
				if ((w = find(e.xconfigure.window))) {
					damage_win(w);
					int resized = w->w != e.xconfigure.width || w->h != e.xconfigure.height || w->bw != e.xconfigure.border_width;
					int moved_ = w->x != e.xconfigure.x || w->y != e.xconfigure.y;
					if (resized) free_pixmap(w);
					w->x = e.xconfigure.x; w->y = e.xconfigure.y; w->w = e.xconfigure.width;
					w->h = e.xconfigure.height; w->bw = e.xconfigure.border_width;
					unlink_win(w); insert_above(w, e.xconfigure.above);
					if (moved_ && !resized && w->mapped) { moved(w); w->moved_at = now(); }
					if (resized) w->wob = 0;
					damage_win(w);
				}
				break;
			case CirculateNotify:
				if ((w = find(e.xcirculate.window))) {
					unlink_win(w);
					if (e.xcirculate.place == PlaceOnTop) { Win **p = &wins; while (*p) p = &(*p)->next; w->next = NULL; *p = w; }
					else { w->next = wins; wins = w; }
					damage_win(w);
				}
				break;
			case PropertyNotify:
				if (e.xproperty.window == root) {
					if (e.xproperty.atom == atom_rootpmap || e.xproperty.atom == atom_esetroot) wallpaper();
					else if (e.xproperty.atom == atom_cur_desktop) desktop_changed();
				} else if (e.xproperty.atom == atom_wm_state && (w = find_by_client(e.xproperty.window)) && w->mapped &&
					   prop_card(w->client, atom_wm_state, WithdrawnState) == IconicState) {
					snapshot(w);     /* going into the Dock: keep its picture while we can */
				} else if (e.xproperty.atom == atom_desktop && (w = find_by_client(e.xproperty.window))) {
					w->desktop = prop_card(w->client, atom_desktop, -1);
				} else if (e.xproperty.atom == atom_g4_frame && (w = find(e.xproperty.window))) {
					w->round_known = 0;      /* (full screen, or a frame given or taken away) */
					damage_win(w);
				}
				break;
			case Expose:
				/* (Just what was uncovered: windows mapping and going uncover
				 * parts of the root, and a whole-screen frame each time was a
				 * dropped frame on the GeForce FX.) */
				damage_rect(e.xexpose.x, e.xexpose.y, e.xexpose.width, e.xexpose.height);
				break;
			case KeyPress: {
				KeySym k = XLookupKeysym(&e.xkey, 0);
				if (k == XK_F9 || k == XK_F10 || k == XK_F11) {
					if (expo.on) expo_close();
					else expo_start(k == XK_F9 ? EX_ALL : k == XK_F10 ? EX_APP : EX_DESKTOP, e.xkey.state & ShiftMask);
				} else if (expo.on && k == XK_Escape) {
					expo.pick = NULL; expo_close();
				} else if (expo.on && (k == XK_Return || k == XK_KP_Enter)) {
					expo.pick = expo.hover >= 0 ? expo.w[expo.hover] : NULL; expo_close();
				}
				break;
			}
			case ButtonPress:
				if (expo.on) { expo_click(e.xbutton.x_root, e.xbutton.y_root); break; }
				/* Over the desktop itself (no window): hold on, and turn the cube. */
				if (e.xbutton.subwindow == None && e.xbutton.button == Button1 && !spin.on) {
					XAllowEvents(dpy, AsyncPointer, e.xbutton.time);
					spin_start(e.xbutton.x_root, e.xbutton.y_root);
				} else {
					XAllowEvents(dpy, ReplayPointer, e.xbutton.time);
				}
				break;
			case MotionNotify:
				while (XCheckTypedEvent(dpy, MotionNotify, &e)) {}
				if (expo.on) expo_motion(e.xmotion.x_root, e.xmotion.y_root);
				spin_move(e.xmotion.x_root, e.xmotion.y_root);
				break;
			case ButtonRelease:
				spin_release();
				break;
			default:
				if (e.type == shape_event + ShapeNotify) {
					XShapeEvent *se = (XShapeEvent *)&e;
					if ((w = find(se->window)) && se->kind == ShapeBounding) {
						/* Where it was and where it is now: not the whole screen,
						 * which cost the GeForce FX a dropped frame for each menu,
						 * and each name over the Dock. */
						damage_win(w);
						learn_shape(w);
						damage_win(w);
					}
				} else if (e.type == damage_event + XDamageNotify) {
					XDamageNotifyEvent *d = (XDamageNotifyEvent *)&e;
					Win *dw = find(d->drawable);
					/* A held window's program drawing its own window (most of it): its new
					 * picture is ready a moment later. */
					Win *held = NULL;
					for (Win *w = wins; w && !held; w = w->next)
						if (w->hold_damage && w->hold_damage == d->damage) held = w;
					if (held) {
						/* (A program draws in pieces, the sidebar, the toolbar, the rest: counted together.) */
						held->hold_drawn += (long)d->area.width * d->area.height;
						if ((held->hold_until > 0 || held->first_until > 0) && !held->drawn_at &&
						    2 * held->hold_drawn >= (long)held->hold_cw * held->hold_ch)
							held->drawn_at = now();
						XDamageSubtract(dpy, d->damage, None, None);
						continue;
					}
					/* (Without a frame to tell apart: most of the window.) */
					if (dw && dw->hold_until > 0 && !dw->drawn_at && !dw->hold_damage &&
					    2 * d->area.width * d->area.height >= dw->tw * dw->th)
						dw->drawn_at = now();
					if (dw && dw->pending) {
						/* (Subtract sets its region to the parts: merge them into what's pending.) */
						static XserverRegion parts;
						if (!parts) parts = XFixesCreateRegion(dpy, NULL, 0);
						XDamageSubtract(dpy, d->damage, None, parts);
						XFixesUnionRegion(dpy, dw->pending, dw->pending, parts);
						dw->dmg = 1;
						damage_rect(dw->x + d->area.x, dw->y + d->area.y, d->area.width, d->area.height);
					} else {
						XDamageSubtract(dpy, d->damage, None, None);
					}
					dirty = 1;
				}
			}
		}
		double t = now();
		settle_hidden(t);
		settle_first(t);

		/* The jelly: springs stepped in small steps, whatever the frame rate. */
		float dt = (float)(t - last);
		last = t;
		if (dt > 0.05f) dt = 0.05f;
		int held = 0;
		for (Win *w = wins; w; w = w->next) if (w->wob == 2) held = 1;
		if (held) {
			Window r2, c2; int rx, ry, wx, wy; unsigned int mask = 0;
			XQueryPointer(dpy, root, &r2, &c2, &rx, &ry, &wx, &wy, &mask);
			if (!(mask & Button1Mask)) for (Win *w = wins; w; w = w->next) if (w->wob == 2) w->wob = 1;
		}
		for (Win *w = wins; w; w = w->next)
			if (w->wob) {
				int still = 0;
				for (float left = dt; left > 0; left -= 1 / 240.0f)
					still = wobble_step(w, fminf(left, 1 / 240.0f) / (float)slow, w->wob == 2);
				if (!still) w->wob = 0;
				full_damage = dirty = 1;
			}

		check_screen();
		check_fills_screen(t);
		/* Alive, at least twice a second, however busy (or asleep) it is. */
		{
			static double beat;
			if (heartbeat >= 0 && t - beat > 0.5) { beat = t; if (write(heartbeat, "", 1) < 0) heartbeat = -1; }
		}
		if (dirty && !asleep && !bypass) {
			paint();
			continue;
		}
		fd_set rd;
		FD_ZERO(&rd); FD_SET(fd, &rd);
		int waiting = 0;
		for (Win *w = wins; w; w = w->next) {
			if (w->hide_at > 0) waiting = 1;
			/* A window that just stopped moving: its picture is due once it settles. */
			if (w->dmg && w->moved_at > 0) {
				if (now() - w->moved_at >= MOVE_SETTLE) { w->moved_at = 0; damage_win(w); }
				else waiting = 1;
			}
		}
		if (debug) {
			run_said(now());
			if (run.frames) waiting = 1;    /* (back soon, to say how the run went) */
		}
		struct timeval tick = {waiting ? 0 : 1, waiting ? 10000 : 0};
		if (select(fd + 1, &rd, NULL, NULL, &tick) == 0 && heartbeat >= 0 && write(heartbeat, "", 1) < 0) heartbeat = -1;
		last = now();
	}
}
