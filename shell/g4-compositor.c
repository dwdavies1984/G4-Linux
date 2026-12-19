/* SPDX-License-Identifier: GPL-2.0-or-later */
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
 * wobbly=0, the defaults); SIGUSR1 reads it again. And glass: a program's sidebar or menu
 * that asks for it (_G4_GLASS_REGION) has the desktop under it, frosted (glass=0 turns it off). SIGUSR2 plays the cube by hand by itself (for films).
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
#include <X11/extensions/sync.h>
#include <cairo.h>
#include <stdint.h>
#include <dirent.h>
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

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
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
	int is_desk;               /* the desktop's own window (Files' icons): part of the wallpaper */
	int lock_cover;            /* g4-lock's cover: while it's up, nothing is drawn (see locked_over) */
	int direct;                /* drawn by X straight to the screen, through a hole in the overlay (direct_begin) */
	int is_dock;               /* a dock (g4-shell's Dock): covers others only where it takes clicks */
	float opacity, zoom;       /* as its program asks (_NET_WM_WINDOW_OPACITY, _G4_WINDOW_ZOOM): learn_look */
	int moving, real_x, real_y; /* drawn where g4-wm says it's going (_G4_MOVE_TO), not where X has it yet */
	int no_bypass;             /* ...and never to be drawn straight to the screen (_NET_WM_BYPASS_COMPOSITOR 2) */
	long *icons;               /* the desktop's: where Files' icons are (_G4_DESKTOP_ICONS), x y w h each */
	int nicons, icons_known;
	long desktop;              /* the client's _NET_WM_DESKTOP; -1 on all */
	Pixmap pixmap;
	GLXPixmap glxpm;           /* zero-copy: the pixmap as the GPU's texture */
	GLuint tex;
	int tw, th, full;          /* the texture's size; a whole copy wanted */
	XserverRegion pending;     /* damage not yet copied */
	Damage damage;
	int anim, gone, minimised, shown_once, dmg;
	int rebind, attached;   /* (zero copy) its picture changed since attached as its texture; attached now */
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
	double first_since;        /* ...since it was mapped */
	XSyncCounter first_frames; /* ...a GTK program's frames, counted (frame_counter): its first drawn when even */
	int unpainted;             /* shown, its program's first frame not yet drawn: its colour drawn there (backing) */
	double unpainted_since;
	int ux, uy, uw, uh;        /* its program's window, in its own picture */
	float urgb;                /* ...and the window's colour (Light or Dark), grey */
	int hold_cw, hold_ch;      /* ...and that window's size */
	long hold_drawn;           /* ...and how much of it it has drawn so far (pixels, summed) */
	int icon[4];               /* where the Genie goes: the Dock icon */
	int wob, grab;
	float px[NODES * NODES], py[NODES * NODES], vx[NODES * NODES], vy[NODES * NODES];
	int glass[8][5], nglass;   /* its glass (_G4_GLASS_REGION): x y w h radius, in its picture */
	int glass_said;            /* ...said at all (even as none): a framed program's window that's opaque but for its glass */
	struct Win *next;          /* bottom to top */
} Win;

static Display *dpy;
static Window root, overlay;
static int screen, sw, sh, damage_event, shape_event, debug, dirty = 1, full_damage = 1;
static Win *wins;
static GLXContext ctx;
static Pixmap root_pixmap;
static int root_pw, root_ph;             /* its own size (not the screen's, as the screen changes) */
static GLXPixmap root_glxpm;             /* (zero copy) the wallpaper's pixmap as root_tex */
static Pixmap root_bound;                /* the pixmap root_glxpm is of */
static int effects_light;                /* too little video memory for the kept pictures: see the budget */
static unsigned int video_mb;             /* the card's video memory, as GL says (0: not said) */
static GLint max_rect, max_vp[2];         /* the largest picture and drawing area the chip takes */
static GLuint root_tex, shadow_tex[MAX_CORNER + 1], corner_tex[MAX_CORNER + 1];
static int multitex;              /* a second texture unit: rounded corners are drawn smooth */
static int root_full;
static Atom atom_g4_frame;
static Atom atom_sync_counter;
static Atom atom_opacity, atom_zoom, atom_desk_icons, atom_bypass, atom_move_to;
static void learn_icons(struct Win *w);
static Atom atom_rootpmap, atom_esetroot, atom_wm_state, atom_icon_geom, atom_desktop, atom_cur_desktop, atom_type, atom_type_dock, atom_type_desktop, atom_num_desktops;
static XShmSegmentInfo shm;
static XImage *shot24, *shot32; /* shared memory, a screen wide: copies come through it (24- and 32-bit windows) */
static int heartbeat = -1;  /* to the watchdog */

/* To the watchdog: 'B' as a frame (or anything else that waits on the graphics chip)
 * begins, 'E' as it ends. It counts only the time between: at rest there's nothing to
 * say, and nothing here wakes to say it. */
static void beat(char c)
{
	if (heartbeat >= 0 && write(heartbeat, &c, 1) < 0) heartbeat = -1;
}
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
static PFNGLXGETSYNCVALUESOMLPROC get_sync;

/* The screen's refresh stopping. After a game switched the 12-inch PowerBook's screen to
 * 800x600 and back, the graphics chip raised no more refresh interrupts: each wait for a
 * refresh ran out at 2 seconds, and everything on the screen moved at half a frame a
 * second. A wait of a quarter of a second, or two of a tenth, and the refresh is taken
 * as gone: frames are paced by the clock instead (thirty a second), and the refresh's
 * count is looked at now and then, without waiting, until it moves again.
 * (G4_FAKE_DEAD_VBLANK=1 makes every wait one that never comes, for the tests.) */
static int refresh_dead, refresh_slow;
static int64_t refresh_seen_msc;
static double refresh_seen_at, refresh_paced_at;

static Bool fake_wait_msc(Display *d, GLXDrawable w, int64_t target, int64_t div, int64_t rem, int64_t *ust, int64_t *msc, int64_t *sbc)
{
	(void)d; (void)w; (void)target; (void)div; (void)rem;
	struct timespec ts = {2, 0};
	nanosleep(&ts, NULL);
	*ust = 0; *msc = 1000; *sbc = 0;
	return True;
}

static Bool fake_get_sync(Display *d, GLXDrawable w, int64_t *ust, int64_t *msc, int64_t *sbc)
{
	(void)d; (void)w;
	*ust = 0; *msc = 1000; *sbc = 0;
	return True;
}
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
static struct { int shadows, fade, genie, cube, wobbly, glass; } fx;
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
static struct Win *direct_win;           /* drawing straight to the screen (see direct_begin) */
/* The overview's still backdrop, kept (see draw_expo): the desktop (the wallpaper, Files'
 * icons) and the Spaces bar, each drawn once into a texture and good until they change. */
static GLuint bd_desk, bd_bar;
static int bd_desk_ok, bd_bar_ok, bd_w, bd_h, bd_bh, bd_bw;
/* This frame's damage as up to four boxes too, for region copies: a window opening and
 * its new icon in the Dock far below needn't be one box the size of the screen (such
 * frames took the GeForce FX 30-60 ms). Boxes close together are merged. */
#define NBOX 4
static int boxes[NBOX][4], nbox;
static int use_boxes = 1;       /* separate boxes (G4_BOXES=0: one, as before) */
static int clip[4];             /* the box being drawn now (all of the screen: 0 0 sw sh) */

static void say(const char *f, ...)
{
	if (!debug) return;
	va_list a; va_start(a, f); fprintf(stderr, "g4-compositor: "); vfprintf(stderr, f, a); fputc('\n', stderr); va_end(a);
}

/* ---- A trace, for finding stalls: with --debug, while /var/tmp/dock-test/trace is
 * there, each frame and each window's comings and goings, with the time the X server,
 * g4-wm, g4-shell and this took since the frame before (from /proc/PID/schedstat, or
 * stat), the processor's busy time all told, and its time waiting for the disk; and
 * anything here that took a while: naming and binding windows' pictures. ---- */
static int tracing;
static int x_pid, wm_pid, sh_pid;
static unsigned long long last_x, last_wm, last_me, last_sh, last_all, last_io;
static double bind_s;           /* this frame's binding of pictures */
static double trace_checked;

static unsigned long long run_ns(int pid)
{
	char path[64], buf[1024];
	unsigned long long ns = 0;
	if (pid) snprintf(path, sizeof path, "/proc/%d/schedstat", pid);
	else snprintf(path, sizeof path, "/proc/self/schedstat");
	FILE *f = fopen(path, "r");
	if (f) { int ok = fscanf(f, "%llu", &ns) == 1; fclose(f); if (ok) return ns; }
	/* (No schedstat in this kernel: stat's user and system ticks.) */
	if (pid) snprintf(path, sizeof path, "/proc/%d/stat", pid);
	else snprintf(path, sizeof path, "/proc/self/stat");
	if (!(f = fopen(path, "r"))) return 0;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	char *p = strrchr(buf, ')');
	unsigned long long ut = 0, st = 0;
	if (p && sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) == 2)
		ns = (ut + st) * (1000000000ull / sysconf(_SC_CLK_TCK));
	return ns;
}

static int pid_named(const char *a, const char *b)
{
	DIR *d = opendir("/proc");
	struct dirent *e;
	int found = 0;
	while (d && !found && (e = readdir(d))) {
		char path[300], comm[64] = "";
		if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
		snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
		FILE *f = fopen(path, "r");
		if (!f) continue;
		if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0;
		fclose(f);
		if (!strcmp(comm, a) || (b && !strcmp(comm, b))) found = atoi(e->d_name);
	}
	if (d) closedir(d);
	return found;
}

/* The processor's busy time (every process), or its idle time waiting for the disk, in ns. */
static unsigned long long system_ns(int io)
{
	unsigned long long v[8] = {0};
	FILE *f = fopen("/proc/stat", "r");
	if (!f) return 0;
	int got = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7);
	fclose(f);
	if (got < 7) return 0;
	return (io ? v[4] : v[0] + v[1] + v[2] + v[5] + v[6] + v[7]) * (1000000000ull / sysconf(_SC_CLK_TCK));
}

static void trace(const char *f, ...)
{
	if (!tracing) return;
	struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
	va_list a; va_start(a, f);
	fprintf(stderr, "g4-compositor: trace %.3f ", ts.tv_sec % 1000 + ts.tv_nsec / 1e9);
	vfprintf(stderr, f, a); fputc('\n', stderr); va_end(a);
}

static void trace_check(double t)
{
	if (!debug || t - trace_checked < 0.5) return;
	trace_checked = t;
	int was = tracing;
	tracing = !access("/var/tmp/dock-test/trace", F_OK);
	if (tracing && !was) {
		x_pid = pid_named("X", "Xorg");
		wm_pid = pid_named("g4-wm", NULL);
		sh_pid = pid_named("g4-shell", NULL);
		last_x = run_ns(x_pid); last_wm = run_ns(wm_pid); last_me = run_ns(0); last_sh = run_ns(sh_pid);
		last_all = system_ns(0); last_io = system_ns(1);
		say("tracing: X is %d, g4-wm %d, g4-shell %d", x_pid, wm_pid, sh_pid);
	}
}

/* Processor time since the last call, in ms: X, g4-wm, g4-shell, this; all of it
 * (every process), and idle waiting for the disk. */
static void trace_cpu(double *xm, double *wmm, double *shm, double *mem, double *allm, double *iom)
{
	unsigned long long x = run_ns(x_pid), w = run_ns(wm_pid), h = run_ns(sh_pid), m = run_ns(0);
	unsigned long long a = system_ns(0), io = system_ns(1);
	*xm = x_pid ? (x - last_x) / 1e6 : 0; *wmm = wm_pid ? (w - last_wm) / 1e6 : 0;
	*shm = sh_pid ? (h - last_sh) / 1e6 : 0; *mem = (m - last_me) / 1e6;
	*allm = (a - last_all) / 1e6; *iom = (io - last_io) / 1e6;
	last_x = x; last_wm = w; last_sh = h; last_me = m; last_all = a; last_io = io;
}

static Atom atom_glass;

static void die(const char *why)
{
	if (dpy && atom_glass) { XDeleteProperty(dpy, root, atom_glass); XSync(dpy, False); }   /* (programs draw their glass solid again) */
	fprintf(stderr, "g4-compositor: %s: the desktop is drawn without it\n", why);
	exit(1);
}

/* What this screen allows, at its size now: 2 all the effects, 1 light ones, 0 none (X
 * draws the desktop), and why. The whole screen, every display of it side by side, is one
 * picture and one drawing area, so it must fit the chip's largest (2048 on the Radeon
 * 7000 to 9200 and the GeForce2 to 4, the dual-display Power Macs' cards: two displays
 * side by side are wider), and its buffers its video memory. The screen's size in bytes,
 * S: the screen itself, the back buffer and the wallpaper, 3S; the windows on show, 2S
 * more; the overview's kept pictures and the Spaces bar's, S more. Under 85% of the
 * memory: all of it. Without the kept pictures: light (the overview drawn as it goes, the
 * Spaces bar's desktops as plain tiles). Not even that: nothing is composited. (The Mac
 * mini's Radeon 9200 has 32 MB: at 1920x1080, 3S alone is 24 MB; the 12-inch
 * PowerBook's 32 MB at 1024x768 needs 18.) G4_EFFECTS_MEMORY=full, light or none says
 * which, for tests. */
static int screen_allows(const char **why)
{
	static char msg[160];
	if ((max_rect && (sw > max_rect || sh > max_rect)) || (max_vp[0] && (sw > max_vp[0] || sh > max_vp[1]))) {
		snprintf(msg, sizeof msg, "the screen, %dx%d, is larger than this chip can composite (%dx%d)",
			 sw, sh, max_rect ? max_rect : max_vp[0], max_rect ? max_rect : max_vp[1]);
		*why = msg;
		return 0;
	}
	double S = (double)sw * sh * 4 / (1024 * 1024), full_mb = 6 * S, light_mb = 5 * S;
	const char *want = getenv("G4_EFFECTS_MEMORY");
	int mode = want ? (!strcmp(want, "none") ? 0 : !strcmp(want, "light") ? 1 : 2)
		   : !video_mb || full_mb <= 0.85 * video_mb ? 2 : light_mb <= 0.85 * video_mb ? 1 : 0;
	snprintf(msg, sizeof msg, "video memory: %u MB%s; the effects need %.0f MB (%.0f light): %s", video_mb,
		 video_mb ? "" : " (not said)", full_mb, light_mb,
		 mode == 2 ? "all of them" : mode == 1 ? "light: no kept pictures" : "too little to composite");
	*why = msg;
	return mode;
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

static void glass_announce(void);

static void read_effects(void)
{
	fx.fade = fx.genie = fx.cube = fx.glass = 1; fx.shadows = fx.wobbly = 0;   /* shadows off by default: cleaner, and less drawing */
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
			else if (!strcmp(line, "glass")) fx.glass = v;
		}
		fclose(f);
	}
	/* The G4 menu's older switch for the Genie alone. */
	snprintf(path, sizeof path, "%s/.config/g4linux/no-genie", home ? home : "");
	if (access(path, F_OK) == 0) fx.genie = 0;
	full_damage = dirty = 1;
	say("effects: shadows %d fade %d genie %d cube %d wobbly %d glass %d", fx.shadows, fx.fade, fx.genie, fx.cube, fx.wobbly, fx.glass);
	glass_announce();
	if (!use_boxes || getenv("G4_PACE")) say("damage: %s%s%s", use_boxes ? "separate boxes" : "one box (G4_BOXES=0)",
						getenv("G4_PACE") ? ", frames paced at ms " : "", getenv("G4_PACE") ? getenv("G4_PACE") : "");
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
	/* (On since g4-compositor-8, checked on the 12-inch PowerBook with screentruth:
	 * the black Activity Monitor once blamed on them was its old GTK theme.
	 * G4_BOXES=0: one box, as before.) */
	if (!use_boxes) return;
	/* Into the boxes: merged with one that it overlaps or lies close to (little drawn
	 * for nothing), or with the nearest if there are four already. */
	int r[4] = {x, y, x1, y1};
	for (;;) {
		int best = -1;
		long best_waste = 0;
		for (int i = 0; i < nbox; i++) {
			int *b = boxes[i];
			long u = (long)(MAX(r[2], b[2]) - MIN(r[0], b[0])) * (MAX(r[3], b[3]) - MIN(r[1], b[1]));
			long waste = u - (long)(r[2] - r[0]) * (r[3] - r[1]) - (long)(b[2] - b[0]) * (b[3] - b[1]);
			if (best < 0 || waste < best_waste) { best = i; best_waste = waste; }
		}
		if (best < 0 || (best_waste > 128 * 128 && nbox < NBOX)) break;
		int *b = boxes[best];
		r[0] = MIN(r[0], b[0]); r[1] = MIN(r[1], b[1]); r[2] = MAX(r[2], b[2]); r[3] = MAX(r[3], b[3]);
		boxes[best][0] = boxes[--nbox][0]; boxes[best][1] = boxes[nbox][1];
		boxes[best][2] = boxes[nbox][2]; boxes[best][3] = boxes[nbox][3];
	}
	memcpy(boxes[nbox++], r, sizeof r);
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
		w->is_desk = type == (long)atom_type_desktop;
		w->is_dock = type == (long)atom_type_dock;
		if (w->is_desk) learn_icons(w);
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
	if (w->glxpm && w->attached) release_tex(dpy, w->glxpm, GLX_FRONT_LEFT_EXT);
	w->attached = 0;
	if (w->glxpm) { glXDestroyPixmap(dpy, w->glxpm); w->glxpm = 0; }
	if (w->pixmap) { XFreePixmap(dpy, w->pixmap); w->pixmap = 0; }
	w->snap = 0;
	w->full = 1;
}

static void free_picture(Win *w)
{
	free_pixmap(w);
	if (w->tex) { glDeleteTextures(1, &w->tex); w->tex = 0; }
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

static void learn_lock_cover(Win *w);

/* How its program asks it to be drawn: its opacity (_NET_WM_WINDOW_OPACITY, the usual
 * property: 0 to 0xffffffff), its size about its middle (_G4_WINDOW_ZOOM, 65536 for as it
 * is), and whether it may ever be drawn straight to the screen (_NET_WM_BYPASS_COMPOSITOR:
 * 2, never). Launchpad fades and zooms in and out this way: drawn once by g4-shell, each
 * frame of the motion here, at no cost to it or to X. Read from the program's own window
 * (inside g4-wm's frame), or the window itself when it has no frame. */
static void learn_look(Win *w)
{
	Window c = w->client ? w->client : w->id;
	unsigned long o = (unsigned long)prop_card(c, atom_opacity, (long)0xffffffffUL);
	long z = prop_card(c, atom_zoom, 65536);
	w->opacity = (float)((double)(o & 0xffffffffUL) / 4294967295.0);
	w->zoom = z > 0 && z < 65536 * 8 ? z / 65536.0f : 1;
	w->no_bypass = prop_card(c, atom_bypass, 0) == 2;
}

/* Where the desktop's icons are (Files' _G4_DESKTOP_ICONS), so that the desktop's window,
 * all but its icons see-through, is drawn as just its icons on the cube's sides. */
static void learn_icons(Win *w)
{
	free(w->icons); w->icons = NULL; w->nicons = 0; w->icons_known = 0;
	Window c = w->client ? w->client : w->id;
	Atom type = None; int fmt = 0; unsigned long n = 0, after; unsigned char *data = NULL;
	if (XGetWindowProperty(dpy, c, atom_desk_icons, 0, 4 * 4096, False, XA_CARDINAL, &type, &fmt, &n, &after, &data) == Success &&
	    type == XA_CARDINAL && fmt == 32) {
		w->icons = malloc(sizeof(long) * (n ? n : 1));
		if (w->icons) { memcpy(w->icons, data, sizeof(long) * n); w->nicons = (int)(n / 4); w->icons_known = 1; }
	}
	if (data) XFree(data);
}

/* Where it's drawn: its place, grown about its middle when it's asked to be. */
static void damage_look(Win *w)
{
	if (w->zoom <= 1.0f) { damage_win(w); return; }
	float cw = (w->w + 2 * w->bw) * w->zoom, ch = (w->h + 2 * w->bw) * w->zoom;
	float cx = w->x + (w->w + 2 * w->bw) / 2.0f, cy = w->y + (w->h + 2 * w->bw) / 2.0f;
	damage_rect((int)floorf(cx - cw / 2) - 1, (int)floorf(cy - ch / 2) - 1, (int)ceilf(cw) + 2, (int)ceilf(ch) + 2);
}

/* While the windows already there are taken in, at the start: those are on the screen
 * already, the rest new. */
static int taking_in;

/* A window being dragged, drawn where it's going. g4-wm moves the real window only a few
 * times a second while it's dragged (each move costs X a ConfigureWindow, a ConfigureNotify
 * sent to the program, and the clip lists of every window: X took 38 ms a frame on the
 * 12-inch PowerBook for a wobbly drag), and says where the pointer has taken it each time
 * the pointer moves: _G4_MOVE_TO (x, y, CARDINAL, on its frame). It's drawn there, the
 * jelly held there; when the drag ends g4-wm makes the last move and deletes it. */
static void under_changed(Win *w);
static void moved(Win *w);

static void learn_move(Win *w)
{
	Atom type = None; int fmt = 0; unsigned long n = 0, after; unsigned char *data = NULL;
	int have = XGetWindowProperty(dpy, w->id, atom_move_to, 0, 2, False, XA_CARDINAL, &type, &fmt, &n, &after, &data) == Success &&
		   data && fmt == 32 && n == 2;
	int x = have ? (int)(int32_t)((long *)data)[0] : 0, y = have ? (int)(int32_t)((long *)data)[1] : 0;
	if (data) XFree(data);
	if (!have && !w->moving) return;
	under_changed(w);
	damage_win(w);
	if (have) {
		if (!w->moving) { w->real_x = w->x; w->real_y = w->y; w->moving = 1; }
		w->x = x; w->y = y;
		if (w->mapped) moved(w);       /* (the jelly: held, as for a real move) */
	} else {
		w->moving = 0;
		w->x = w->real_x; w->y = w->real_y;
	}
	damage_win(w);
	dirty = 1;
}

static void add(Window id, Window above)
{
	if (find(id) || id == overlay) return;
	trace("created %lx", id);
	XWindowAttributes a;
	if (!XGetWindowAttributes(dpy, id, &a)) return;
	Win *w = calloc(1, sizeof *w);
	w->id = id; w->x = a.x; w->y = a.y; w->w = a.width; w->h = a.height; w->bw = a.border_width;
	w->depth = a.depth; w->mapped = a.map_state == IsViewable; w->input_only = a.class == InputOnly;
	w->argb = a.depth == 32; w->override = a.override_redirect; w->desktop = -1;
	w->opacity = w->zoom = 1;
	learn_lock_cover(w);
	/* (Shown before only if it was there before this: a window manager's new frame is
	 * often mapped by the time its creation is read here, and counted as shown it never
	 * faded in, nor waited for its program to draw: its MapNotify is still to come.) */
	w->full = 1; w->shown_once = taking_in && w->mapped;
	if (!w->input_only) {
		/* (The bounding box of what was drawn since it was last subtracted, which each
		 * event does: at the non-empty level, X gives every event the whole window, and a
		 * caret's blink redrew all of it and every layer under it.) */
		w->damage = XDamageCreate(dpy, id, XDamageReportBoundingBox);
		w->pending = XFixesCreateRegion(dpy, NULL, 0);
	}
	XSelectInput(dpy, id, PropertyChangeMask);
	if (!w->input_only) { XShapeSelectInput(dpy, id, ShapeNotifyMask); learn_shape(w); }
	if (w->mapped) learn_client(w);
	if (!w->input_only) learn_look(w);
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
	free(w->icons);
	free(w);
}

/* g4-lock's cover, by its class: read as the window is made, and again as it's mapped
 * and if its class changes (g4-lock names it just after making it: read only at the
 * making, that was a race, and lost, the cover wasn't known as the lock's). */
static void learn_lock_cover(Win *w)
{
	if (!w->override || w->input_only) { w->lock_cover = 0; return; }
	XClassHint h = {0};
	w->lock_cover = XGetClassHint(dpy, w->id, &h) && h.res_name && !strcmp(h.res_name, "g4-lock");
	if (h.res_name) XFree(h.res_name);
	if (h.res_class) XFree(h.res_class);
}

static void destroy(Window id)
{
	Win *w = find(id);
	if (!w) return;
	if (w == direct_win) { direct_win = NULL; w->direct = 0; XFixesSetWindowShapeRegion(dpy, overlay, ShapeBounding, 0, 0, None); full_damage = dirty = 1; }
	trace("destroyed %lx%s", id, w->hide_at > 0 ? " (hidden: closing now)" : "");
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
	if (w->direct) return 0;            /* (X draws it straight to the screen) */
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
		double n0 = tracing ? now() : 0;
		if (!w->pixmap && !(w->pixmap = XCompositeNameWindowPixmap(dpy, w->id))) return 0;
		int attrs[] = {GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_RECTANGLE_EXT,
			       GLX_TEXTURE_FORMAT_EXT, w->argb ? GLX_TEXTURE_FORMAT_RGBA_EXT : GLX_TEXTURE_FORMAT_RGB_EXT, None};
		w->glxpm = glXCreatePixmap(dpy, w->argb ? tfp_fb32 : tfp_fb24, w->pixmap, attrs);
		w->tw = tw; w->th = th;
		w->rebind = 1;
		trace("named %lx %dx%d: %.1f ms", w->id, tw, th, (now() - n0) * 1e3);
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

static int frost_stale = 1;     /* the glass's frosted wallpaper is to be made again (glass_frost) */

/* ---- The wallpaper (Esetroot's convention: _XROOTPMAP_ID) ---- */

static void wallpaper(void)
{
	root_pixmap = 0;
	Atom type; int fmt; unsigned long n, after; unsigned char *data = NULL;
	if (XGetWindowProperty(dpy, root, atom_rootpmap, 0, 1, False, XA_PIXMAP, &type, &fmt, &n, &after, &data) == Success
	    && data && n) {
		root_pixmap = *(Pixmap *)data;
		Window r; int x, y; unsigned int w, h, b, d;
		if (XGetGeometry(dpy, root_pixmap, &r, &x, &y, &w, &h, &b, &d)) { root_pw = (int)w; root_ph = (int)h; }
		else root_pixmap = 0;
		root_full = 1;
	}
	if (data) XFree(data);
	bd_desk_ok = bd_bar_ok = 0;
	frost_stale = 1;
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

/* ---- Glass ----
 * A program's sidebar, or a menu, can be glass: it draws itself there see-through (a 32-bit
 * window, the theme's tint), says where (_G4_GLASS_REGION on its own window: x y w h and a
 * corner radius for each part, in its coordinates), and the desktop shows under it, frosted.
 * The frost is the wallpaper, blurred, its colours a little stronger: made once for each
 * wallpaper, at a quarter of the screen's size (it's blurred anyway: 192 KB of video memory
 * at 1024x768), and drawn under the glass from where it is on the screen. So a glass window
 * costs nothing more to move than any other. (Only the desktop shows through, not the
 * windows behind: blurring them as they change is more than a G4 can do each frame.)
 * Programs know there's glass from _G4_GLASS on the root window, set while it's on. */
#define FROST_K 4          /* the frost's pixels, each FROST_K screen pixels square */
#define FROST_R 6          /* its blur: three box blurs this wide each side (about 26 screen pixels) */
#define FROST_SAT 1.4f     /* and its colours' strength, as the Mac's glass has them */
/* Its brightness, kept within the look's own range: Light's glass stays light over a dark
 * wallpaper (only its colour comes through), Dark's stays dark over a light one. So a menu
 * never goes a dirty grey. (Brightness 0-255 becomes LO + K x it.) */
#define FROST_LIGHT_LO 196
#define FROST_LIGHT_K 0.23f
#define FROST_DARK_LO 24
#define FROST_DARK_K 0.30f
static Atom atom_appearance;
static Atom atom_glass_region;
static GLuint frost_tex;
static int frost_w, frost_h;
static int x_servers_own(Window id);

/* Dark (_G4_APPEARANCE "dark ..."), or Light. */
static int glass_dark(void)
{
	Atom type; int fmt, dark = 0; unsigned long n = 0, after; unsigned char *data = NULL;
	if (XGetWindowProperty(dpy, root, atom_appearance, 0, 4, False, AnyPropertyType, &type, &fmt, &n, &after, &data) == Success &&
	    data && fmt == 8 && n >= 4)
		dark = !strncmp((char *)data, "dark", 4);
	if (data) XFree(data);
	return dark;
}

static Window cm_owner;         /* the window that holds _NET_WM_CM_Sn for us (claim_screen) */

/* Glass on or off for the programs (as the effects say): _G4_GLASS, 1, on the window that holds
 * the compositor's selection, which goes with the compositor however it ends (killed, crashed:
 * a property left on the root window would outlive it, and programs would paint see-through
 * over a desktop nothing frosts); and on the root window, 2 ("ask the selection's owner"), so
 * programs hear of it as it changes. (1 on the root window: an older compositor's way.) */
static void glass_announce(void)
{
	static int said = -1;
	if (!atom_glass || said == fx.glass) return;
	said = fx.glass;
	if (fx.glass) {
		long one = 1, two = cm_owner ? 2 : 1;
		if (cm_owner) XChangeProperty(dpy, cm_owner, atom_glass, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&one, 1);
		XChangeProperty(dpy, root, atom_glass, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&two, 1);
	} else {
		if (cm_owner) XDeleteProperty(dpy, cm_owner, atom_glass);
		XDeleteProperty(dpy, root, atom_glass);
	}
	say("glass: %s", fx.glass ? "on (_G4_GLASS)" : "off");
}

/* Where a window's glass is, in its picture: from its own window, or (in g4-wm's frame) its
 * program's, moved to where that sits in the frame. Never the lock screen's, nor X's own. */
static void learn_glass(Win *w)
{
	int had = w->nglass, said = w->glass_said;
	w->nglass = 0; w->glass_said = 0;
	if (!w->input_only && !w->lock_cover && !x_servers_own(w->id)) {
		Window c = w->client ? w->client : w->id;
		Atom type = None; int fmt = 0; unsigned long n = 0, after; unsigned char *data = NULL;
		if (XGetWindowProperty(dpy, c, atom_glass_region, 0, 5 * 8, False, XA_CARDINAL, &type, &fmt, &n, &after, &data) == Success &&
		    data && type == XA_CARDINAL && fmt == 32) {
			w->glass_said = 1;
			int ox = w->bw, oy = w->bw, tw = w->w + 2 * w->bw, th = w->h + 2 * w->bw, ok = 1;
			if (c != w->id) {
				Window child; int cx = 0, cy = 0;
				ok = XTranslateCoordinates(dpy, c, w->id, 0, 0, &cx, &cy, &child);
				ox += cx; oy += cy;
			}
			long *v = (long *)data;
			for (unsigned long i = 0; ok && i + 5 <= n && w->nglass < 8; i += 5) {
				/* (A part at the very top of a framed program's window goes on up to the frame's
				 * top: a sidebar the full height of the window, g4-wm's lights over it. Where the
				 * frame has a title bar instead, that's opaque and drawn over the frost again.) */
				int up = c != w->id && v[i + 1] == 0;
				int x0 = MAX((int)v[i] + ox, 0), y0 = up ? 0 : MAX((int)v[i + 1] + oy, 0);
				int x1 = MIN((int)(v[i] + v[i + 2]) + ox, tw), y1 = MIN((int)(v[i + 1] + v[i + 3]) + oy, th);
				if (x1 <= x0 || y1 <= y0) continue;
				int *g = w->glass[w->nglass++];
				g[0] = x0; g[1] = y0; g[2] = x1 - x0; g[3] = y1 - y0;
				g[4] = MAX(0, MIN((int)v[i + 4], MIN(x1 - x0, y1 - y0) / 2));
			}
		}
		if (data) XFree(data);
	}
	if (had || w->nglass || said != w->glass_said) { damage_win(w); dirty = 1; }
}

/* Its glass is drawn: glass is on, the frost made, and it's drawn plainly (not the Genie's
 * or the jelly's mesh: those show what's behind, for the moment they last). */
static int glass_here(Win *w)
{
	return fx.glass && frost_tex && w->nglass && !w->wob;
}

/* The frost made again, from the wallpaper (read once, a quarter at a time through the shared
 * memory image, averaged into FROST_K-square cells as it comes). */
static void glass_frost(void)
{
	double t0 = now();
	frost_stale = 0;
	int W = (sw + FROST_K - 1) / FROST_K, H = (sh + FROST_K - 1) / FROST_K;
	unsigned int *sum = calloc((size_t)W * H * 4, sizeof *sum);
	unsigned char *c = malloc((size_t)W * H * 3);
	unsigned int *px = malloc((size_t)W * H * 4);
	unsigned char *tmp = malloc((size_t)MAX(W, H));
	if (!sum || !c || !px || !tmp) { free(sum); free(c); free(px); free(tmp); return; }
	int pw = root_pixmap ? MIN(sw, root_pw) : 0, ph = root_pixmap ? MIN(sh, root_ph) : 0;
	for (int top = 0; top < ph; top += shot24->height) {
		int rows = MIN(shot24->height, ph - top), ow = shot24->width, oh = shot24->height;
		shot24->width = pw; shot24->height = rows;
		Bool ok = XShmGetImage(dpy, root_pixmap, shot24, 0, top, AllPlanes);
		shot24->width = ow; shot24->height = oh;
		if (!ok) break;
		for (int y = 0; y < rows; y++) {
			const uint32_t *row = (const uint32_t *)(void *)(shot24->data + (size_t)y * pw * 4);   /* (packed to the width asked for) */
			unsigned int *cell = sum + (size_t)((top + y) / FROST_K) * W * 4;
			for (int x = 0; x < pw; x++) {
				uint32_t v = row[x];
				unsigned int *s = cell + (x / FROST_K) * 4;
				s[0] += v >> 16 & 255; s[1] += v >> 8 & 255; s[2] += v & 255; s[3]++;
			}
		}
	}
	for (int i = 0; i < W * H; i++) {
		unsigned int *s = sum + 4 * i;
		if (s[3]) { c[3 * i] = s[0] / s[3]; c[3 * i + 1] = s[1] / s[3]; c[3 * i + 2] = s[2] / s[3]; }
		else { c[3 * i] = 31; c[3 * i + 1] = 36; c[3 * i + 2] = 51; }   /* (no wallpaper there: the plain desktop's colour) */
	}
	/* Three box blurs across and down: near enough a Gaussian. */
	for (int pass = 0; pass < 3; pass++)
		for (int ch = 0; ch < 3; ch++) {
			for (int dir = 0; dir < 2; dir++) {
				int n = dir ? H : W, lines = dir ? W : H, step = dir ? W * 3 : 3, along = dir ? 3 : W * 3;
				for (int l = 0; l < lines; l++) {
					unsigned char *p = c + (size_t)l * along + ch;
					int acc = 0, r = FROST_R;
					for (int i = -r; i <= r; i++) acc += p[MAX(0, MIN(i, n - 1)) * step];
					for (int i = 0; i < n; i++) {
						tmp[i] = (unsigned char)(acc / (2 * r + 1));
						acc += p[MIN(i + r + 1, n - 1) * step] - p[MAX(i - r, 0) * step];
					}
					for (int i = 0; i < n; i++) p[i * step] = tmp[i];
				}
			}
		}
	int dark = glass_dark();
	float lo = dark ? FROST_DARK_LO : FROST_LIGHT_LO, k = dark ? FROST_DARK_K : FROST_LIGHT_K;
	for (int i = 0; i < W * H; i++) {
		float r = c[3 * i], g = c[3 * i + 1], b = c[3 * i + 2], y = 0.299f * r + 0.587f * g + 0.114f * b, Y = lo + k * y;
		int R = (int)(Y + (r - y) * FROST_SAT + 0.5f), G = (int)(Y + (g - y) * FROST_SAT + 0.5f), B = (int)(Y + (b - y) * FROST_SAT + 0.5f);
		px[i] = 0xff000000u | (unsigned)MAX(0, MIN(R, 255)) << 16 | (unsigned)MAX(0, MIN(G, 255)) << 8 | (unsigned)MAX(0, MIN(B, 255));
	}
	if (frost_tex && (frost_w != W || frost_h != H)) { glDeleteTextures(1, &frost_tex); frost_tex = 0; }
	if (!frost_tex) frost_tex = new_texture(W, H, 0);
	frost_w = W; frost_h = H;
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, frost_tex);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, W);
	glTexSubImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, 0, 0, W, H, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, px);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	free(sum); free(c); free(px); free(tmp);
	say("glass: the frost made from the wallpaper, %dx%d, %s, in %.0f ms", W, H, dark ? "Dark" : "Light", (now() - t0) * 1e3);
}

/* A part of the frost, where it is on the screen: a rectangle, or rounded (a menu). */
static void frost_part(float x, float y, float w, float h, float r)
{
	const float k = 1.0f / FROST_K;
	if (r < 1) {
		glBegin(GL_QUADS); quad(x, y, w, h, x * k, y * k, (x + w) * k, (y + h) * k); glEnd();
		return;
	}
	glBegin(GL_POLYGON);
	for (int c = 0; c < 4; c++) {
		float cx = c == 0 || c == 3 ? x + r : x + w - r, cy = c < 2 ? y + r : y + h - r;
		for (int s = 0; s <= 6; s++) {
			double a = M_PI + c * M_PI / 2 + s * M_PI / 12;
			float vx = cx + r * (float)cos(a), vy = cy + r * (float)sin(a);
			glTexCoord2f(vx * k, vy * k); glVertex2f(vx, vy);
		}
	}
	glEnd();
}

/* A glass part less a window's rounded top corners (the squares R wide at its top left and
 * right, in its picture's pixels): up to five rectangles, x y w h. Those corners are drawn
 * through their masks instead (draw_frost_corners, draw_corners). */
static int glass_pieces(const int *g, int R, int tw, float out[5][4])
{
	float in[4] = {g[0], g[1], g[2], g[3]}, cut[2][4] = {{0, 0, R, R}, {tw - R, 0, R, R}};
	float a[5][4], b[5][4];
	int na = 1;
	memcpy(a[0], in, sizeof in);
	for (int c = 0; c < 2 && R > 0; c++) {
		int nb = 0;
		const float *s = cut[c];
		for (int i = 0; i < na; i++) {
			const float *p = a[i];
			float px1 = p[0] + p[2], py1 = p[1] + p[3], sx1 = s[0] + s[2], sy1 = s[1] + s[3];
			if (px1 <= s[0] || sx1 <= p[0] || py1 <= s[1] || sy1 <= p[1]) { if (nb < 5) memcpy(b[nb++], p, sizeof b[0]); continue; }
			/* (The square sits at the top: what's below it, and either side of it beside it.) */
			if (py1 > sy1 && nb < 5) { b[nb][0] = p[0]; b[nb][1] = sy1; b[nb][2] = p[2]; b[nb][3] = py1 - sy1; nb++; }
			float ty0 = MAX(p[1], s[1]), ty1 = MIN(py1, sy1);
			if (p[0] < s[0] && nb < 5) { b[nb][0] = p[0]; b[nb][1] = ty0; b[nb][2] = s[0] - p[0]; b[nb][3] = ty1 - ty0; nb++; }
			if (px1 > sx1 && nb < 5) { b[nb][0] = sx1; b[nb][1] = ty0; b[nb][2] = px1 - sx1; b[nb][3] = ty1 - ty0; nb++; }
		}
		memcpy(a, b, sizeof b);
		na = nb;
	}
	memcpy(out, a, sizeof(float) * 4 * na);
	return na;
}

/* The window's top corners (of radius R, in its picture) that are glass: a part that covers
 * the corner's square, or all but a pixel or two of it (a frame's border beside the program). */
static int glass_corner(Win *w, int R, int right)
{
	int cx = right ? w->tw - R : 0;
	for (int i = 0; i < w->nglass; i++) {
		int *g = w->glass[i];
		if (g[0] <= cx + 2 && g[0] + g[2] >= cx + R - 2 && g[1] <= 0 && g[1] + g[3] >= R) return 1;
	}
	return 0;
}

/* The frost under a window's glass, drawn at (x, y), scaled, faded by alpha; R: its rounded
 * top corners' radius (0: none), where the frost goes through the corner's mask. */
static void draw_frost(Win *w, float x, float y, float scale, float alpha, int R)
{
	textured(frost_tex);
	if (alpha < 0.999f) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
	glColor4f(alpha * tint, alpha * tint, alpha * tint, alpha);
	for (int i = 0; i < w->nglass; i++) {
		int *g = w->glass[i];
		float p[5][4];
		int n = R ? glass_pieces(g, R, w->tw, p) : 0;
		if (!R) frost_part(x + g[0] * scale, y + g[1] * scale, g[2] * scale, g[3] * scale, g[4] * scale);
		for (int k = 0; k < n; k++) frost_part(x + p[k][0] * scale, y + p[k][1] * scale, p[k][2] * scale, p[k][3] * scale, 0);
	}
	if (R && (glass_corner(w, R, 0) || glass_corner(w, R, 1))) {
		/* The frost times the corner's mask, over what's behind: none outside the curve. */
		const float k = 1.0f / FROST_K, S = R * scale;
		glActiveTexture(GL_TEXTURE1);
		glEnable(GL_TEXTURE_RECTANGLE_ARB);
		glBindTexture(GL_TEXTURE_RECTANGLE_ARB, corner_mask(R));
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		glActiveTexture(GL_TEXTURE0);
		glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		glBegin(GL_QUADS);
		for (int right = 0; right < 2; right++) {
			if (!glass_corner(w, R, right)) continue;
			float cx = right ? x + w->tw * scale - S : x, m0 = right ? R : 0, m1 = right ? 0 : R;
			glMultiTexCoord2f(GL_TEXTURE1, m0, 0); glTexCoord2f(cx * k, y * k); glVertex2f(cx, y);
			glMultiTexCoord2f(GL_TEXTURE1, m1, 0); glTexCoord2f((cx + S) * k, y * k); glVertex2f(cx + S, y);
			glMultiTexCoord2f(GL_TEXTURE1, m1, R); glTexCoord2f((cx + S) * k, (y + S) * k); glVertex2f(cx + S, y + S);
			glMultiTexCoord2f(GL_TEXTURE1, m0, R); glTexCoord2f(cx * k, (y + S) * k); glVertex2f(cx, y + S);
		}
		glEnd();
		glActiveTexture(GL_TEXTURE1);
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
		glActiveTexture(GL_TEXTURE0);
	}
	glColor4f(1, 1, 1, 1);
	glDisable(GL_BLEND);
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

/* A glass window's own picture again, just over its glass, see-through over the frost (less
 * its rounded top corners: draw_corners draws those after). */
static void draw_over_frost(Win *w, float x, float y, float scale, int R)
{
	textured(w->tex);
	glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(tint, tint, tint, 1);
	glBegin(GL_QUADS);
	for (int i = 0; i < w->nglass; i++) {
		float p[5][4];
		int n = glass_pieces(w->glass[i], R, w->tw, p);
		for (int k = 0; k < n; k++)
			quad(x + p[k][0] * scale, y + p[k][1] * scale, p[k][2] * scale, p[k][3] * scale, p[k][0], p[k][1], p[k][0] + p[k][2], p[k][1] + p[k][3]);
	}
	glEnd();
	glColor4f(1, 1, 1, 1);
	glDisable(GL_BLEND);
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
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
	/* Glass: a framed program's window is opaque but for its glass, so it's drawn as an
	 * opaque one (no blending: half the cost on the GeForce FX), then the frost over its
	 * glass and its picture again there, see-through. Anything else with glass (a menu),
	 * or a window fading: the frost first, then the window over it as ever. */
	/* (A framed program's window that says where its glass is, even that it has none just now,
	 * is opaque everywhere else: a window behind others, its sidebar solid, costs no blending.) */
	int glass = glass_here(w), solid = w->managed && w->glass_said && !w->wob && alpha >= 0.999f;
	int argb = w->argb && !(w->managed && w->glass_said);
	if (w->managed) draw_shadow(x, y, ww, hh, alpha, argb ? 0 : r, argb || w->top_only ? 0 : r);
	int R = r && w->top_only ? r : 0;     /* (g4-wm's top corners: the glass goes round them) */
	if (glass && !solid) draw_frost(w, x, y, scale, alpha, R);
	textured(w->tex);
	int blend = (w->argb && !solid) || alpha < 0.999f;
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
	if (w->unpainted) {
		/* Its program hasn't drawn its first frame: the window's own colour there (and the
		 * frost under its glass), not what X left in it, which was what was behind it. */
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
		if (alpha < 0.999f) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
		float c = w->urgb * alpha * tint;
		glColor4f(c, c, c, alpha);
		glBegin(GL_QUADS);
		glVertex2f(x + w->ux * scale, y + w->uy * scale);
		glVertex2f(x + (w->ux + w->uw) * scale, y + w->uy * scale);
		glVertex2f(x + (w->ux + w->uw) * scale, y + (w->uy + w->uh) * scale);
		glVertex2f(x + w->ux * scale, y + (w->uy + w->uh) * scale);
		glEnd();
		if (glass) draw_frost(w, x, y, scale, alpha, R);
		textured(w->tex);
		glColor4f(alpha * tint, alpha * tint, alpha * tint, alpha);
	}
	if (solid && glass && !w->unpainted) {
		/* (Before the corners: they're drawn over the frost, through their masks.) */
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
		draw_frost(w, x, y, scale, 1, R);
		draw_over_frost(w, x, y, scale, R);
		textured(w->tex);
		glColor4f(alpha * tint, alpha * tint, alpha * tint, alpha);
	}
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

/* Where the jelly is drawn (its points' box: a Bezier patch stays inside the box of its
 * control points), and its shadow's reach: the damage for a step of it, where it was
 * and where it is, not the whole screen (each frame of a wobbly move was all of it). */
static void damage_wobble(Win *w)
{
	float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
	for (int k = 0; k < NODES * NODES; k++) {
		x0 = fminf(x0, w->px[k]); y0 = fminf(y0, w->py[k]);
		x1 = fmaxf(x1, w->px[k]); y1 = fmaxf(y1, w->py[k]);
	}
	int m = SHADOW + 2;
	damage_rect((int)floorf(x0) - m, (int)floorf(y0) - m, (int)ceilf(x1 - x0) + 2 * m, (int)ceilf(y1 - y0) + 2 * m + SHADOW_DROP);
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
	else if (w->opacity >= 0.999f && w->zoom == 1) draw_plain(w, 1, 1);
	else if (w->opacity > 0.002f) draw_plain(w, w->opacity, w->zoom);   /* (as its program asks: learn_look) */
}

/* On the workspace shown, or on all of them. g4-wm keeps other workspaces' windows
 * mapped (parked: below everything, out of the pointer's reach), so their pictures live
 * on for the cube and the Spaces bar: this is what keeps them off the screen. (Without a
 * compositor, and for full-screen windows, it unmaps them, as Window Maker did.) */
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
	w->rebind = 1;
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

/* The wallpaper's pixmap let go of, as a texture (a new wallpaper, a new screen size). */
static void root_unbind(void)
{
	if (root_glxpm) {
		glBindTexture(GL_TEXTURE_RECTANGLE_ARB, root_tex);
		release_tex(dpy, root_glxpm, GLX_FRONT_LEFT_EXT);
		glXDestroyPixmap(dpy, root_glxpm);
		root_glxpm = 0;
	}
	root_bound = 0;
}

static void draw_wallpaper(void)
{
	if (!root_pixmap) return;
	if (tfp && root_bound != root_pixmap) {
		/* The wallpaper straight from its pixmap, as windows are drawn: no copy of the
		 * screen's size held in video memory, none read back from X as it changes. */
		root_unbind();
		int attrs[] = {GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_RECTANGLE_EXT, GLX_TEXTURE_FORMAT_EXT, GLX_TEXTURE_FORMAT_RGB_EXT, None};
		root_glxpm = glXCreatePixmap(dpy, tfp_fb24, root_pixmap, attrs);
		if (root_glxpm) {
			if (!root_tex) glGenTextures(1, &root_tex);
			glBindTexture(GL_TEXTURE_RECTANGLE_ARB, root_tex);
			bind_tex(dpy, root_glxpm, GLX_FRONT_LEFT_EXT, NULL);
			glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			root_bound = root_pixmap;
			root_full = 0;
		}
	}
	if (!root_glxpm) {
		if (!root_tex) root_tex = new_texture(sw, sh, 0);
		/* (At most the pixmap's own size: the screen just changed size and g4-shell hasn't
		 * yet put up one of the new size, reading past it is an X error.) */
		if (root_full) { copy_rect(root_pixmap, 24, root_tex, 0, 0, MIN(sw, root_pw), MIN(sh, root_ph)); root_full = 0; }
	}
	int ww = MIN(sw, root_pw), wh = MIN(sh, root_ph);
	if (face_alpha < 0.999f) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
	if (ww < sw || wh < sh) {
		/* (Beyond an old, smaller wallpaper: plain, till the new one comes.) */
		glColor4f(0.12f * tint * face_alpha, 0.14f * tint * face_alpha, 0.2f * tint * face_alpha, face_alpha);
		glBegin(GL_QUADS); glVertex2f(0, 0); glVertex2f(sw, 0); glVertex2f(sw, sh); glVertex2f(0, sh); glEnd();
	}
	textured(root_tex);
	glColor4f(tint * face_alpha, tint * face_alpha, tint * face_alpha, face_alpha);
	glBegin(GL_QUADS); quad(0, 0, ww, wh, 0, 0, ww, wh); glEnd();
	glColor4f(1, 1, 1, 1);
	glDisable(GL_BLEND);
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

/* The desktop's own window (Files' icons), over the wallpaper and under everything else,
 * shaded as the wallpaper is (tint, face_alpha). */
static void draw_desktop_layer(float alpha)
{
	for (Win *w = wins; w; w = w->next) {
		if (!w->is_desk || !showing(w)) continue;
		if (!w->icons_known) { draw_at(w, w->x, w->y, 1, alpha); continue; }
		/* Just its icons (with their names): the rest of it is see-through, and each of
		 * the cube's sides drew all of it, a blended pass of the whole screen, for them. */
		textured(w->tex);
		glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		glColor4f(alpha * tint, alpha * tint, alpha * tint, alpha);
		glBegin(GL_QUADS);
		for (int i = 0; i < w->nicons; i++) {
			long *r = w->icons + 4 * i;
			float x0 = (float)MAX(r[0] - w->x, 0), y0 = (float)MAX(r[1] - w->y, 0);
			float x1 = (float)MIN(r[0] + r[2] - w->x, w->tw), y1 = (float)MIN(r[1] + r[3] - w->y, w->th);
			if (x1 > x0 && y1 > y0) quad(w->x + x0, w->y + y0, x1 - x0, y1 - y0, x0, y0, x1, y1);
		}
		glEnd();
		glColor4f(1, 1, 1, 1);
		glDisable(GL_BLEND);
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
	}
}

/* A workspace as it looked: its wallpaper and its windows (desktop d), drawn in
 * the current transform, for a face of the cube. */
static void draw_workspace(long d)
{
	draw_wallpaper();
	draw_desktop_layer(face_alpha);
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

/* The cube can be turned: on, three workspaces or more (up to 16), and not already turning. */
static int spin_possible(void)
{
	long n = prop_card(root, atom_num_desktops, 0);
	return fx.cube && n >= 3 && n <= 16 && cur_desktop >= 0 && !cube.on;
}

static void spin_start(int x, int y)
{
	long n = prop_card(root, atom_num_desktops, 0);
	if (!spin_possible()) return;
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
	 * Solid: see-through while held (as Compiz's was) drew every side and both lids,
	 * blended, and the 12-inch PowerBook turned it at 18-24 frames a second; solid, only
	 * the sides facing the eye, 29. (G4_SPIN_SEE=1 for see-through.) */
	double grip = ease(clamp01((t - spin.t0) / (0.3 * slow)));
	double hold = grip * (spin.held ? 1 : spin.settled ? 0 : 1 - ease(settle));
	double back = hold * sw * 0.55;
	static int see_through = -1;
	if (see_through < 0) { const char *e = getenv("G4_SPIN_SEE"); see_through = e && atoi(e); }
	float alpha = see_through ? (float)(1 - 0.4 * hold) : 1;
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
	float fx[EXPO_MAX], fy[EXPO_MAX], fs[EXPO_MAX];   /* where each was as the grid closed up (one went elsewhere) */
	double rt0;                                       /* when it did (0: not) */
} expo = {.hover = -1};
static Atom atom_active;

/* Mission Control's Spaces bar, in All Windows (F9): see draw_spaces. */
#define SP_MAX 16
enum { SP_NONE = -1, SP_PLUS = -2, SP_CLOSE = -3, SP_WIN = 100 };
static struct {
	int on, n, made[SP_MAX], dark;
	GLuint fbo, half, quarter, thumb[SP_MAX], label[SP_MAX];
	int fw, fh, lw[SP_MAX], lh[SP_MAX];
	char name[SP_MAX][64];
	float x[SP_MAX], y, w, h, bar;          /* where each desktop's picture is; the bar's height */
	float accent[3];
	int hover;                               /* under the pointer: a desktop, SP_PLUS or SP_CLOSE */
	int press, px, py, dragging;             /* what the button went down on (a window: SP_WIN + i) */
	int go;                                  /* the desktop to go to once the overview has closed */
} sp = {.hover = SP_NONE, .press = SP_NONE, .go = -1};
static Atom atom_desktop_names, atom_utf8, atom_appearance;
static int fbo_ok = -1;
static int sp_mx, sp_my;        /* the pointer, while a window is dragged */
static void sp_open(void);
static void sp_send(Window w, Atom type, long a, long b);
static void fill_rounded(float x, float y, float w, float h, float r);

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
	float ax = 40, ay = sp.on ? sp.bar + 30 : 24 + 36, aw = sw - 80, ah = sh - ay - 104;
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

/* ---- The overview's keys ----
 * Mission Control (All Windows), the front program's windows and the desktop: F9, F10
 * and F11 (as on Panther and Tiger), and Control-Up and Control-Down (the modern Mac's). On
 * the 15- and 17-inch aluminium PowerBooks (PowerBook5,1 to 5,9) F9 and F10 dim and
 * brighten the keyboard's light, so there it's Control-Up, Control-Down and F11.
 * ~/.config/g4linux/shortcuts, which System Settings > Keyboard > Shortcuts writes (and
 * g4-shell reads too: shortcuts.h has the format), changes them:
 *     mission-control=F9 Control+Up
 *     application-windows=F10 Control+Down
 *     show-desktop=F11
 *     cube-by-hand=Control+Option+drag
 * keys with spaces between, each its modifiers (Control, Option, Command, Shift) and an
 * X key name joined by "+", or none; one not there has this Mac's default. (cube-by-hand
 * is modifiers and "drag": grab_cube.) Read at start
 * and again when g4-shell sets _G4_SHORTCUTS on the root window (it has read them again),
 * or on SIGUSR1. Shift with one of them plays it slowly, as Mac OS X did. */
#define KEYS_MOST 4
typedef struct { KeySym sym; unsigned int mods; } Combo;
static Combo keys_for[3][KEYS_MOST];      /* EX_ALL, EX_APP, EX_DESKTOP (less one) */
static int nkeys_for[3];
static Atom atom_shortcuts, atom_overview;

/* The 15- and 17-inch aluminium PowerBooks, whose F8-F10 are the keyboard's light. */
static int keyboard_light(void)
{
	char model[64] = "";
	const char *m = getenv("G4_SHELL_MODEL");          /* (the tests: another G4's keyboard) */
	if (!m) {
		FILE *f = fopen("/proc/device-tree/model", "r");
		if (f) { size_t n = fread(model, 1, sizeof model - 1, f); model[n] = 0; fclose(f); }
		m = model;
	}
	return !strncmp(m, "PowerBook5,", 11);
}

static const char *keys_default(int i)
{
	int lit = keyboard_light();
	return i == 0 ? (lit ? "Control+Up" : "F9 Control+Up") : i == 1 ? (lit ? "Control+Down" : "F10 Control+Down") : "F11";
}

/* "Option+Command+l": its key (lower case, as the key's own) and modifiers. */
static int combo_parse(char *text, Combo *c)
{
	c->mods = 0;
	char *key = text;
	for (char *plus; (plus = strchr(key, '+')) && plus[1];) {
		*plus = 0;
		if (!strcasecmp(key, "Control")) c->mods |= ControlMask;
		else if (!strcasecmp(key, "Option")) c->mods |= Mod1Mask;
		else if (!strcasecmp(key, "Command")) c->mods |= Mod4Mask;
		else if (!strcasecmp(key, "Shift")) c->mods |= ShiftMask;
		else return 0;
		key = plus + 1;
	}
	KeySym lower, upper;
	XConvertCase(XStringToKeysym(key), &lower, &upper);
	c->sym = lower;
	return c->sym != NoSymbol;
}

static int grab_failed;
static int note_grab_error(Display *d, XErrorEvent *e) { (void)d; if (e->error_code == BadAccess) grab_failed = 1; return 0; }

/* ---- The cube by hand ----
 * Two ways. Control and a drag on the desktop's empty space: the root itself, or Files'
 * desktop window away from its icons (its _G4_DESKTOP_ICONS: x, y, width, height of each,
 * in the screen's pixels, read as it's pressed); a Control-click on an icon goes on to
 * Files, which adds it to the selection. And "cube-by-hand" in the shortcuts (Control-
 * Option-drag unless changed), anywhere, over any window, and never passed on: g4-wm's
 * Option-drag (moving a window) is Option alone, so the two don't meet. Both are taken on
 * the root, with Caps Lock and Num Lock too, and held (GrabModeSync) until it's seen
 * where: what isn't the cube's goes on as it was (ReplayPointer). */
static unsigned int cube_mods = ControlMask | Mod1Mask;      /* (0: none) */
static Atom atom_desktop_icons;

/* "Control+Option+drag": its modifiers; 0 for none, -1 if it isn't one. */
static long drag_parse(const char *text)
{
	char t[128];
	snprintf(t, sizeof t, "%s", text);
	if (!strcasecmp(t, "none")) return 0;
	unsigned int mods = 0;
	char *key = t;
	for (char *plus; (plus = strchr(key, '+'));) {
		*plus = 0;
		if (!strcasecmp(key, "Control")) mods |= ControlMask;
		else if (!strcasecmp(key, "Option")) mods |= Mod1Mask;
		else if (!strcasecmp(key, "Command")) mods |= Mod4Mask;
		else if (!strcasecmp(key, "Shift")) mods |= ShiftMask;
		else return -1;
		key = plus + 1;
	}
	return strcasecmp(key, "drag") || !mods ? -1 : (long)mods;
}

static void grab_cube(void)
{
	unsigned int locks[] = {0, LockMask, Mod2Mask, LockMask | Mod2Mask};
	XUngrabButton(dpy, Button1, AnyModifier, root);
	grab_failed = 0;
	XErrorHandler old = XSetErrorHandler(note_grab_error);
	for (unsigned int i = 0; i < sizeof locks / sizeof *locks; i++) {
		XGrabButton(dpy, Button1, ControlMask | locks[i], root, False, ButtonPressMask | ButtonReleaseMask | Button1MotionMask,
			    GrabModeSync, GrabModeAsync, None, None);
		if (cube_mods && cube_mods != ControlMask)
			XGrabButton(dpy, Button1, cube_mods | locks[i], root, False, ButtonPressMask | ButtonReleaseMask | Button1MotionMask,
				    GrabModeSync, GrabModeAsync, None, None);
	}
	XSync(dpy, False);
	XSetErrorHandler(old);
	if (grab_failed) say("shortcuts: cube-by-hand: another program has that click");
}

/* A press at x, y (the screen's) over sub, the top-level window there: the desktop's empty
 * space? */
static int on_empty_desktop(Window sub, int x, int y)
{
	if (sub == None) return 1;
	Win *w = find(sub);
	if (!w) return 0;
	Window d = w->is_desk ? w->client : None;
	if (!d && prop_card(sub, atom_type, None) == (long)atom_type_desktop) d = sub;
	if (!d) return 0;
	Atom type = None; int fmt = 0; unsigned long n = 0, after; unsigned char *data = NULL;
	int empty = 1;
	if (XGetWindowProperty(dpy, d, atom_desktop_icons, 0, 4 * 4096, False, XA_CARDINAL, &type, &fmt, &n, &after, &data) == Success &&
	    data && fmt == 32) {
		long *v = (long *)data;
		for (unsigned long i = 0; i + 3 < n && empty; i += 4)
			if (x >= v[i] && y >= v[i + 1] && x < v[i] + v[i + 2] && y < v[i + 1] + v[i + 3]) empty = 0;
	}
	if (data) XFree(data);
	return empty;
}

/* Read them, and take them (letting go of the ones before). */
static void read_keys(void)
{
	static const char *names[3] = {"mission-control", "application-windows", "show-desktop"};
	char path[512], line[256], value[3][256] = {"", "", ""};
	int have[3] = {0, 0, 0};
	char cube_value[128] = "";
	const char *home = getenv("HOME");
	snprintf(path, sizeof path, "%s/.config/g4linux/shortcuts", home ? home : "");
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof line, f)) {
		char *l = line;
		while (*l == ' ' || *l == '\t') l++;
		for (int i = 0; i < 3; i++) {
			size_t n = strlen(names[i]);
			if (!strncmp(l, names[i], n) && l[n] == '=') {
				snprintf(value[i], sizeof value[i], "%s", l + n + 1);
				value[i][strcspn(value[i], "\r\n")] = 0;
				have[i] = 1;
			}
		}
		if (!strncmp(l, "cube-by-hand=", 13)) {
			snprintf(cube_value, sizeof cube_value, "%s", l + 13);
			cube_value[strcspn(cube_value, " \t\r\n")] = 0;
		}
	}
	if (f) fclose(f);
	XUngrabKey(dpy, AnyKey, AnyModifier, root);
	unsigned int locks[] = {0, LockMask, Mod2Mask, LockMask | Mod2Mask};
	char said[512] = "";
	for (int i = 0; i < 3; i++) {
		char text[256];
		snprintf(said + strlen(said), sizeof said - strlen(said), "%s%s=", i ? ", " : "", names[i]);
		snprintf(text, sizeof text, "%.255s", have[i] ? value[i] : keys_default(i));
		nkeys_for[i] = 0;
		for (char *k = strtok(text, " ,\t"); k && nkeys_for[i] < KEYS_MOST; k = strtok(NULL, " ,\t")) {
			if (!strcasecmp(k, "none")) continue;
			char one[64];
			snprintf(one, sizeof one, "%s", k);
			Combo c;
			if (!combo_parse(one, &c)) { say("shortcuts: %s: \"%s\" isn't a key", names[i], k); continue; }
			KeyCode code = XKeysymToKeycode(dpy, c.sym);
			if (!code) continue;
			keys_for[i][nkeys_for[i]++] = c;
			/* With Caps and Num Lock, and (for playing it slowly) with Shift too. */
			grab_failed = 0;
			XErrorHandler old = XSetErrorHandler(note_grab_error);
			for (int s = 0; s < ((c.mods & ShiftMask) ? 1 : 2); s++)
				for (unsigned int m = 0; m < sizeof locks / sizeof *locks; m++)
					XGrabKey(dpy, code, c.mods | locks[m] | (s ? ShiftMask : 0), root, False, GrabModeAsync, GrabModeAsync);
			XSync(dpy, False);
			XSetErrorHandler(old);
			if (grab_failed) say("shortcuts: %s: %s is another program's", names[i], k);
			snprintf(said + strlen(said), sizeof said - strlen(said), "%s%s", nkeys_for[i] > 1 ? " " : "", k);
		}
		if (!nkeys_for[i]) snprintf(said + strlen(said), sizeof said - strlen(said), "none");
	}
	long cm = drag_parse(*cube_value ? cube_value : "Control+Option+drag");
	if (cm < 0) { say("shortcuts: cube-by-hand: \"%s\" isn't a drag (Control+Option+drag, say)", cube_value); cm = ControlMask | Mod1Mask; }
	cube_mods = (unsigned int)cm;
	grab_cube();
	say("shortcuts%s: %s, cube-by-hand=%s", keyboard_light() ? " (a lit keyboard)" : "", said,
	    *cube_value && drag_parse(cube_value) >= 0 ? cube_value : "Control+Option+drag");
}

/* Which of them this key is: EX_ALL, EX_APP, EX_DESKTOP, or 0. */
static int key_mode(XKeyEvent *e)
{
	KeySym k = XLookupKeysym(e, 0), lower, upper;
	XConvertCase(k, &lower, &upper);
	unsigned int state = e->state & (ControlMask | Mod1Mask | Mod4Mask | ShiftMask);
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < nkeys_for[i]; j++) {
			Combo *c = &keys_for[i][j];
			/* (Shift beyond its own is for playing it slowly.) */
			if (c->sym == lower && (state == c->mods || ((state & ~ShiftMask) == c->mods && !(c->mods & ShiftMask))))
				return i + 1;
		}
	return 0;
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
	if (!expo.n && mode != EX_ALL) return;
	sp.on = mode == EX_ALL;
	if (sp.on) sp_open();
	expo.on = 1; expo.mode = mode; expo.closing = 0; expo.hover = -1; expo.pick = NULL; expo.rt0 = 0;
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
	if (debug) {
		/* (Where each goes, and the desktops' pictures: for tests to find them.) */
		for (int i = 0; i < expo.n; i++)
			say("   0x%lx at %.0f,%.0f, %.0fx%.0f", expo.w[i]->client, expo.tx[i], expo.ty[i], expo.w[i]->tw * expo.ts[i], expo.w[i]->th * expo.ts[i]);
	}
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
	if (sp.go >= 0) {          /* a desktop chosen in the Spaces bar: there now (the cube turns to it) */
		sp_send(root, atom_cur_desktop, sp.go, CurrentTime);
		sp.go = -1;
	}
	sp.on = 0; sp.press = SP_NONE; sp.dragging = 0; sp.hover = SP_NONE;
	full_damage = dirty = 1;
}

/* Asked for through _G4_OVERVIEW on the root window ("all", "app" or "desktop"), as
 * g4-shell's Hot Corners do (hotcorners.h): as if its key were pressed, then the
 * property goes (taken and deleted at once, so the same corner again is asked again). */
static void overview_asked(void)
{
	Atom type; int fmt; unsigned long n = 0, after; unsigned char *data = NULL;
	if (XGetWindowProperty(dpy, root, atom_overview, 0, 16, True, AnyPropertyType, &type, &fmt, &n, &after, &data) != Success || !data)
		return;
	char what[17];
	snprintf(what, sizeof what, "%.*s", (int)n, (char *)data);
	XFree(data);
	int mode = !strcmp(what, "all") ? EX_ALL : !strcmp(what, "app") ? EX_APP : !strcmp(what, "desktop") ? EX_DESKTOP : 0;
	if (!mode) { say("_G4_OVERVIEW: \"%s\" isn't an overview", what); return; }
	if (expo.on) expo_close();
	else expo_start(mode, 0);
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
	for (int i = expo.n - 1; i >= 0 && h < 0 && !(sp.on && y < sp.bar); i--) {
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

/* ---- Mission Control's Spaces bar (All Windows, F9) ----
 * As the Mac's: along the top, a picture of each desktop (workspace) with its name
 * under it, the one shown outlined in the accent colour, and + at the right for one
 * more. A click on a desktop closes the overview and goes there; a window dragged from
 * the grid onto one is sent there (_NET_WM_DESKTOP, which g4-wm honours), and dropped
 * on + it goes to a new one; the x on the last desktop takes it away (its windows go
 * to the one before, as g4-wm does it). The pictures are drawn as the overview opens,
 * and again only when a window comes or goes: each desktop drawn into a texture
 * through a framebuffer object at half the screen's size, then halved twice (each step
 * the average of four), so it's smooth, not picked at; and kept. Framebuffer objects
 * are what the GeForce FX does right (glCopyTexSubImage2D gives it black). */

static void sp_send(Window w, Atom type, long a, long b)
{
	XEvent ev; memset(&ev, 0, sizeof ev);
	ev.xclient.type = ClientMessage; ev.xclient.window = w;
	ev.xclient.message_type = type; ev.xclient.format = 32;
	ev.xclient.data.l[0] = a; ev.xclient.data.l[1] = b;
	XSendEvent(dpy, root, False, SubstructureNotifyMask | SubstructureRedirectMask, &ev);
	XFlush(dpy);
}

/* Text as a texture (premultiplied, as cairo draws it), w by h. */
static GLuint text_texture(const char *text, double size, float r, float g, float b, int *w, int *h)
{
	cairo_surface_t *one = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
	cairo_t *c = cairo_create(one);
	cairo_select_font_face(c, "Inter", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(c, size);
	cairo_text_extents_t te; cairo_font_extents_t fe;
	cairo_text_extents(c, text, &te); cairo_font_extents(c, &fe);
	cairo_destroy(c); cairo_surface_destroy(one);
	*w = (int)ceil(te.x_advance) + 4; *h = (int)ceil(fe.ascent + fe.descent) + 2;
	if (*w > 400) *w = 400;
	cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, *w, *h);
	c = cairo_create(img);
	cairo_select_font_face(c, "Inter", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(c, size);
	cairo_set_source_rgb(c, r, g, b);
	cairo_move_to(c, 2, 1 + fe.ascent);
	cairo_show_text(c, text);
	cairo_destroy(c);
	cairo_surface_flush(img);
	GLuint t = new_texture(*w, *h, 1);      /* (bound) */
	/* (ARGB in a 32-bit word, as cairo keeps it: BGRA with 8_8_8_8_REV on either endian.) */
	glPixelStorei(GL_UNPACK_ROW_LENGTH, cairo_image_surface_get_stride(img) / 4);
	glTexSubImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, 0, 0, *w, *h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, cairo_image_surface_get_data(img));
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	cairo_surface_destroy(img);
	return t;
}

/* How many desktops, their names, and where each goes in the bar. */
static void sp_layout(void)
{
	sp.n = (int)prop_card(root, atom_num_desktops, 1);
	if (sp.n < 1) sp.n = 1;
	if (sp.n > SP_MAX) sp.n = SP_MAX;
	sp.bar = roundf(sh * 0.15f);
	float tw = roundf(sw * 0.105f), gap = roundf(tw * 0.24f), room = sw - 2 * 96.0f;
	if (sp.n * tw + (sp.n - 1) * gap > room) { tw = room / (sp.n + (sp.n - 1) * 0.24f); gap = roundf(tw * 0.24f); }
	sp.w = floorf(tw); sp.h = floorf(tw * sh / sw);
	float x0 = (sw - (sp.n * sp.w + (sp.n - 1) * gap)) / 2;
	for (int k = 0; k < sp.n; k++) sp.x[k] = roundf(x0 + k * (sp.w + gap));
	sp.y = roundf((sp.bar - sp.h - 17) / 2);
	bd_bar_ok = 0;
	if (debug)      /* (for tests to find them) */
		for (int k = 0; k < sp.n; k++) say("   desktop %d at %.0f,%.0f, %.0fx%.0f", k, sp.x[k], sp.y, sp.w, sp.h);
}

static void sp_names(void)
{
	bd_bar_ok = 0;
	for (int k = 0; k < SP_MAX; k++) {
		snprintf(sp.name[k], sizeof sp.name[k], "Desktop %d", k + 1);
		if (sp.label[k]) { glDeleteTextures(1, &sp.label[k]); sp.label[k] = 0; }
	}
	Atom type; int fmt; unsigned long n = 0, after; unsigned char *data = NULL;
	if (XGetWindowProperty(dpy, root, atom_desktop_names, 0, 4096, False, atom_utf8, &type, &fmt, &n, &after, &data) == Success && data) {
		unsigned long i = 0;
		for (int k = 0; i < n && k < SP_MAX; k++) {
			const char *name = (const char *)data + i;
			size_t len = strnlen(name, n - i);
			if (len) snprintf(sp.name[k], sizeof sp.name[k], "%.*s", (int)len, name);
			i += len + 1;
		}
	}
	if (data) XFree(data);
}

/* Light or Dark, and the accent, as g4-settingsd sets them (_G4_APPEARANCE). */
static void sp_look(void)
{
	sp.dark = 0; sp.accent[0] = 0.0f; sp.accent[1] = 0.48f; sp.accent[2] = 1.0f;
	Atom type; int fmt; unsigned long n = 0, after; unsigned char *data = NULL;
	if (XGetWindowProperty(dpy, root, atom_appearance, 0, 64, False, AnyPropertyType, &type, &fmt, &n, &after, &data) == Success && data && fmt == 8) {
		char buf[257]; snprintf(buf, sizeof buf, "%.*s", (int)n, (char *)data);
		sp.dark = !strncmp(buf, "dark", 4);
		char *a = strstr(buf, "accent=#");
		unsigned v;
		if (a && sscanf(a + 8, "%6x", &v) == 1) { sp.accent[0] = (v >> 16 & 255) / 255.0f; sp.accent[1] = (v >> 8 & 255) / 255.0f; sp.accent[2] = (v & 255) / 255.0f; }
	}
	if (data) XFree(data);
}

static void sp_open(void)
{
	bd_desk_ok = bd_bar_ok = 0;      /* (drawn afresh each time it opens) */
	sp_layout();
	sp_names();
	sp_look();
	for (int k = 0; k < SP_MAX; k++) sp.made[k] = 0;
	sp.hover = sp.press = SP_NONE; sp.dragging = 0; sp.go = -1;
}

static int sp_fbo(void)
{
	if (fbo_ok == 0) return 0;
	if (fbo_ok < 0) {
		const char *ext = (const char *)glGetString(GL_EXTENSIONS);
		fbo_ok = ext && strstr(ext, "GL_EXT_framebuffer_object") ? 1 : 0;
		if (!fbo_ok) { say("Spaces: no framebuffer objects: plain tiles"); return 0; }
		glGenFramebuffersEXT(1, &sp.fbo);
	}
	if (sp.fw != sw || sp.fh != sh) {
		if (sp.half) glDeleteTextures(1, &sp.half);
		if (sp.quarter) glDeleteTextures(1, &sp.quarter);
		for (int k = 0; k < SP_MAX; k++) if (sp.thumb[k]) { glDeleteTextures(1, &sp.thumb[k]); sp.thumb[k] = 0; sp.made[k] = 0; }
		sp.half = new_texture(sw / 2, sh / 2, 0);
		sp.quarter = new_texture(sw / 4, sh / 4, 0);
		sp.fw = sw; sp.fh = sh;
		GLint prev = 0; glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &prev);
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, sp.fbo);
		glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, sp.half, 0);
		fbo_ok = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)prev);
		say("Spaces: desktops drawn through a framebuffer object: %s", fbo_ok ? "yes" : "no (plain tiles)");
	}
	return fbo_ok;
}

/* from (w by h) into to, half the size: each texel the average of four (sampled
 * between them, filtered). Bottom-up, as textures are, so nothing turns over. */
static void sp_halve(GLuint from, int w, int h, GLuint to)
{
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, to, 0);
	glViewport(0, 0, w / 2, h / 2);
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, w / 2, 0, h / 2, -1, 1); glMatrixMode(GL_MODELVIEW);
	textured(from);
	glColor4f(1, 1, 1, 1);
	glBegin(GL_QUADS); quad(0, 0, w / 2.0f, h / 2.0f, 0, 0, (float)w, (float)h); glEnd();
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

/* Desktop k's picture: drawn once, kept (sw/8 by sh/8, its top at the texture's top). */
static void sp_make(int k)
{
	GLint prev = 0; glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &prev);
	GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
	glDisable(GL_SCISSOR_TEST);
	if (!sp.thumb[k]) sp.thumb[k] = new_texture(sw / 8, sh / 8, 0);
	glMatrixMode(GL_PROJECTION); glPushMatrix();
	glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadIdentity();
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, sp.fbo);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, sp.half, 0);
	glViewport(0, 0, sw / 2, sh / 2);
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, sw, sh, 0, -1, 1); glMatrixMode(GL_MODELVIEW);
	float t0 = tint, a0 = face_alpha;
	tint = 1; face_alpha = 1;
	if (!root_pixmap) {
		glColor4f(0.12f, 0.14f, 0.2f, 1);
		glBegin(GL_QUADS); glVertex2f(0, 0); glVertex2f(sw, 0); glVertex2f(sw, sh); glVertex2f(0, sh); glEnd();
		glColor4f(1, 1, 1, 1);
	}
	draw_workspace(k);
	tint = t0; face_alpha = a0;
	sp_halve(sp.half, sw / 2, sh / 2, sp.quarter);
	sp_halve(sp.quarter, sw / 4, sh / 4, sp.thumb[k]);
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)prev);
	glViewport(0, 0, sw, sh);
	glMatrixMode(GL_PROJECTION); glPopMatrix();
	glMatrixMode(GL_MODELVIEW); glPopMatrix();
	if (scissor) glEnable(GL_SCISSOR_TEST);
	sp.made[k] = 1;
	bd_bar_ok = 0;
}

/* What's at x, y in the bar: a desktop, its x (the last's), +, or nothing. */
static int sp_hit(int x, int y)
{
	if (!sp.on || y >= sp.bar) return SP_NONE;
	if (sp.n > 1) {
		float cx = sp.x[sp.n - 1], cy = sp.y;
		if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= 11 * 11 && (sp.hover == sp.n - 1 || sp.hover == SP_CLOSE)) return SP_CLOSE;
	}
	for (int k = 0; k < sp.n; k++)
		if (x >= sp.x[k] - 4 && x < sp.x[k] + sp.w + 4 && y >= sp.y - 4 && y < sp.y + sp.h + 20) return k;
	if (x >= sw - 70 && y >= sp.y && y < sp.y + sp.h) return SP_PLUS;
	return SP_NONE;
}

static void sp_rect(float x, float y, float w, float h)
{
	glBegin(GL_QUADS); glVertex2f(x, y); glVertex2f(x + w, y); glVertex2f(x + w, y + h); glVertex2f(x, y + h); glEnd();
}

/* A window out of the grid (sent to another desktop): the rest close up, sliding. */
static void expo_drop(int i)
{
	double t = now(), p = expo_p(t);
	for (int j = 0; j < expo.n; j++) {
		Win *w = expo.w[j];
		expo.fx[j] = w->x + (expo.tx[j] - w->x) * (float)p;
		expo.fy[j] = w->y + (expo.ty[j] - w->y) * (float)p;
		expo.fs[j] = 1 + (expo.ts[j] - 1) * (float)p;
	}
	for (int j = i; j < expo.n - 1; j++) {
		expo.w[j] = expo.w[j + 1]; expo.tx[j] = expo.tx[j + 1]; expo.ty[j] = expo.ty[j + 1];
		expo.ts[j] = expo.ts[j + 1]; expo.ta[j] = expo.ta[j + 1];
		expo.fx[j] = expo.fx[j + 1]; expo.fy[j] = expo.fy[j + 1]; expo.fs[j] = expo.fs[j + 1];
	}
	expo.n--;
	expo.hover = -1;
	expo_layout();          /* (the new places; fx, fy, fs where they are now) */
	expo.rt0 = t;
	full_damage = dirty = 1;
}

/* The button: down, along, up (while All Windows is showing). */
static void sp_press(int x, int y)
{
	sp.px = x; sp.py = y; sp.dragging = 0;
	sp.press = sp_hit(x, y);
	if (sp.press != SP_NONE) return;
	expo_motion(x, y);
	sp.press = expo.hover >= 0 ? SP_WIN + expo.hover : SP_NONE;
	if (sp.press == SP_NONE) expo_click(x, y);         /* nothing there: back, as before */
}

static void sp_motion(int x, int y)
{
	int h = sp_hit(x, y);
	if (h != sp.hover) { sp.hover = h; full_damage = dirty = 1; }
	if (sp.press >= SP_WIN && !sp.dragging && (abs(x - sp.px) > 5 || abs(y - sp.py) > 5)) sp.dragging = 1;
	sp_mx = x; sp_my = y;
	if (sp.dragging) full_damage = dirty = 1;
}

static void sp_release(int x, int y)
{
	int was = sp.press, h = sp_hit(x, y);
	sp.press = SP_NONE;
	if (was >= SP_WIN) {
		int i = was - SP_WIN;
		if (i >= expo.n) { sp.dragging = 0; return; }
		Win *w = expo.w[i];
		if (!sp.dragging) { expo_click(x, y); return; }     /* a click: that one, to the front */
		sp.dragging = 0;
		if (h == SP_PLUS && sp.n < SP_MAX) {
			/* Onto +: a new desktop, and the window to it. */
			sp_send(root, atom_num_desktops, sp.n + 1, 0);
			sp_send(w->client, atom_desktop, sp.n, 2);
			expo_drop(i);
		} else if (h >= 0 && h != cur_desktop) {
			sp_send(w->client, atom_desktop, h, 2);
			expo_drop(i);
		}
		full_damage = dirty = 1;
		return;
	}
	if (was != h || was == SP_NONE) return;
	if (h == SP_PLUS && sp.n < SP_MAX) sp_send(root, atom_num_desktops, sp.n + 1, 0);
	else if (h == SP_CLOSE && sp.n > 1) sp_send(root, atom_num_desktops, sp.n - 1, 0);
	else if (h >= 0) {
		/* A desktop: the overview closes and that one is shown (this one: just closes). */
		expo.pick = NULL;
		sp.go = h != cur_desktop ? h : -1;
		expo_close();
	}
}

/* The bar as it stands still, at y off: the band (the wallpaper undimmed under a veil,
 * light or dark), each desktop's picture and name, and +. */
static void draw_bar_still(float off)
{
	if (root_pixmap && root_tex) {
		textured(root_tex);
		glColor4f(1, 1, 1, 1);
		glBegin(GL_QUADS); quad(0, off, sw, sp.bar, 0, 0, sw, sp.bar); glEnd();
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
	} else {
		glColor4f(0.12f, 0.14f, 0.2f, 1);
		sp_rect(0, off, sw, sp.bar);
	}
	glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	if (sp.dark) glColor4f(0, 0, 0, 0.38f); else glColor4f(0.36f, 0.36f, 0.36f, 0.36f);
	sp_rect(0, off, sw, sp.bar);
	glColor4f(0, 0, 0, sp.dark ? 0.5f : 0.14f);
	sp_rect(0, off + sp.bar - 1, sw, 1);
	glDisable(GL_BLEND);
	float ink = sp.dark ? 0.96f : 0.11f;
	for (int k = 0; k < sp.n; k++) {
		float x = sp.x[k], y = sp.y + off;
		if (sp.made[k] && sp.thumb[k]) {
			textured(sp.thumb[k]);
			glColor4f(1, 1, 1, 1);
			glBegin(GL_QUADS); quad(x, y, sp.w, sp.h, 0, sh / 8.0f, sw / 8.0f, 0); glEnd();
			glDisable(GL_TEXTURE_RECTANGLE_ARB);
		} else {
			glColor4f(0.2f, 0.22f, 0.28f, 1);
			sp_rect(x, y, sp.w, sp.h);
		}
		if (!sp.label[k]) sp.label[k] = text_texture(sp.name[k], 12, ink, ink, ink, &sp.lw[k], &sp.lh[k]);
		glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		textured(sp.label[k]);
		glColor4f(1, 1, 1, 1);
		float lx = roundf(x + (sp.w - sp.lw[k]) / 2), ly = y + sp.h + 3;
		glBegin(GL_QUADS); quad(lx, ly, sp.lw[k], sp.lh[k], 0, 0, sp.lw[k], sp.lh[k]); glEnd();
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
		glDisable(GL_BLEND);
	}
	if (sp.n < SP_MAX) {
		float cx = sw - 40, cy = roundf(sp.y + sp.h / 2) + off;
		glColor4f(ink, ink, ink, 1);
		sp_rect(cx - 12, cy - 0.75f, 24, 1.5f);
		sp_rect(cx - 0.75f, cy - 12, 1.5f, 24);
	}
	glColor4f(1, 1, 1, 1);
}

/* Into a texture through the framebuffer object, at w by h, in the screen's coordinates
 * (its top at the texture's top); and back. */
static GLint bd_prev_fbo;
static GLboolean bd_scissor;
static void bd_into(GLuint tex, int w, int h)
{
	glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &bd_prev_fbo);
	bd_scissor = glIsEnabled(GL_SCISSOR_TEST);
	glDisable(GL_SCISSOR_TEST);
	glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity(); glOrtho(0, w, h, 0, -1, 1);
	glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadIdentity();
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, sp.fbo);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, tex, 0);
	glViewport(0, 0, w, h);
}

static void bd_back(void)
{
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)bd_prev_fbo);
	glViewport(0, 0, sw, sh);
	glMatrixMode(GL_PROJECTION); glPopMatrix();
	glMatrixMode(GL_MODELVIEW); glPopMatrix();
	if (bd_scissor) glEnable(GL_SCISSOR_TEST);
}

/* The kept textures: made, or made again, as needed. 0: no framebuffer objects here. */
static int bd_ready(void)
{
	if (effects_light || !sp_fbo()) return 0;
	if (!bd_desk || bd_w != sw || bd_h != sh) {
		if (bd_desk) glDeleteTextures(1, &bd_desk);
		bd_desk = new_texture(sw, sh, 0);
		bd_w = sw; bd_h = sh; bd_desk_ok = 0;
	}
	if (!bd_desk_ok) {
		bd_into(bd_desk, sw, sh);
		float t0 = tint, a0 = face_alpha;
		tint = 1; face_alpha = 1;
		if (!root_pixmap) {
			glColor4f(0.12f, 0.14f, 0.2f, 1);
			sp_rect(0, 0, sw, sh);
			glColor4f(1, 1, 1, 1);
		}
		draw_wallpaper();
		draw_desktop_layer(1);
		tint = t0; face_alpha = a0;
		bd_back();
		bd_desk_ok = 1;
	}
	if (sp.on) {
		int bh = (int)sp.bar;
		if (!bd_bar || bd_bh != bh || bd_bw != sw) {
			if (bd_bar) glDeleteTextures(1, &bd_bar);
			bd_bar = new_texture(sw, bh, 0);
			bd_bh = bh; bd_bw = sw; bd_bar_ok = 0;
		}
		if (!bd_bar_ok) {
			bd_into(bd_bar, sw, bh);
			draw_bar_still(0);
			bd_back();
			bd_bar_ok = 1;
		}
	}
	return 1;
}

/* An outline around a desktop's picture, t thick: drawn over it (the bar is kept). */
static void sp_frame(float x, float y, float w, float h, float t)
{
	sp_rect(x - t, y - t, w + 2 * t, t);
	sp_rect(x - t, y + h, w + 2 * t, t);
	sp_rect(x - t, y, t, h);
	sp_rect(x + w, y, t, h);
}

/* The bar, drawn over the overview (the menu bar and Dock too), sliding down as it
 * opens: kept as it stands still, with what moves drawn over it (the outlines, the x,
 * +'s light); and the window being dragged, over everything. */
static void draw_spaces(double t)
{
	if (!sp.on) return;
	double p = expo_p(t);
	float off = -(1 - (float)p) * sp.bar;
	if (bd_ready() && bd_bar_ok) {
		textured(bd_bar);
		glColor4f(1, 1, 1, 1);
		glBegin(GL_QUADS); quad(0, off, sw, sp.bar, 0, sp.bar, sw, 0); glEnd();
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
	} else {
		draw_bar_still(off);
	}
	float ink = sp.dark ? 0.96f : 0.11f;
	for (int k = 0; k < sp.n; k++) {
		float x = sp.x[k], y = sp.y + off;
		int target = sp.dragging && sp.hover == k && k != cur_desktop;
		if (k == cur_desktop || target) {
			glColor4f(sp.accent[0], sp.accent[1], sp.accent[2], 1);
			sp_frame(x, y, sp.w, sp.h, 3);
		} else if (k == sp.hover || (k == sp.n - 1 && sp.hover == SP_CLOSE)) {
			glColor4f(0.92f, 0.92f, 0.94f, 1);
			sp_frame(x, y, sp.w, sp.h, 2);
		}
	}
	glColor4f(1, 1, 1, 1);
	/* x on the last desktop, under the pointer: it goes. */
	if (sp.n > 1 && (sp.hover == sp.n - 1 || sp.hover == SP_CLOSE) && !sp.dragging) {
		float cx = sp.x[sp.n - 1], cy = sp.y + off;
		glColor4f(sp.hover == SP_CLOSE ? 0.15f : 0.3f, sp.hover == SP_CLOSE ? 0.15f : 0.3f, sp.hover == SP_CLOSE ? 0.15f : 0.3f, 1);
		glBegin(GL_POLYGON);
		for (int a = 0; a < 20; a++) glVertex2f(cx + 9 * cosf(a * (float)M_PI / 10), cy + 9 * sinf(a * (float)M_PI / 10));
		glEnd();
		glColor4f(1, 1, 1, 1);
		glLineWidth(1.6f);
		glBegin(GL_LINES);
		glVertex2f(cx - 3.5f, cy - 3.5f); glVertex2f(cx + 3.5f, cy + 3.5f);
		glVertex2f(cx + 3.5f, cy - 3.5f); glVertex2f(cx - 3.5f, cy + 3.5f);
		glEnd();
		glLineWidth(1);
	}
	/* +: one more desktop. */
	if (sp.n < SP_MAX) {
		float cx = sw - 40, cy = roundf(sp.y + sp.h / 2) + off;
		if (sp.hover == SP_PLUS) {
			glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
			glColor4f(ink * 0.18f, ink * 0.18f, ink * 0.18f, 0.18f);
			fill_rounded(cx - 20, cy - 20, 40, 40, 8);
			glDisable(GL_BLEND);
			glColor4f(ink, ink, ink, 1);
			sp_rect(cx - 12, cy - 0.75f, 24, 1.5f);
			sp_rect(cx - 0.75f, cy - 12, 1.5f, 24);
		}
	}
	glColor4f(1, 1, 1, 1);
	/* The window being dragged: at the pointer, at a desktop picture's scale over the bar. */
	if (sp.dragging && sp.press >= SP_WIN && sp.press - SP_WIN < expo.n) {
		int i = sp.press - SP_WIN;
		Win *w = expo.w[i];
		float sc = expo.ts[i], over = sp_my < sp.bar ? sp.w / (float)sw : sc;
		/* (held where it was taken, the grab point kept under the pointer) */
		float gx = (sp.px - expo.tx[i]) / sc, gy = (sp.py - expo.ty[i]) / sc;
		draw_at(w, sp_mx - gx * over, sp_my - gy * over, over, 0.92f);
	}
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
	if (sp.on && !effects_light && sp_fbo())
		for (int k = 0; k < sp.n; k++)
			if (!sp.made[k]) sp_make(k);
	double p = expo_p(t);
	tint = expo.mode == EX_DESKTOP ? 1 : (float)(1 - 0.45 * p);   /* the desktop dimmed behind */
	if (bd_ready() && bd_desk_ok) {
		/* The wallpaper and Files' icons, kept as one picture: one quad, no blending,
		 * darkened through its colour (the overview with the Spaces bar was 16 frames
		 * a second on the GeForce FX drawing them each frame; the icons a full-screen
		 * blend of their own). */
		textured(bd_desk);
		glColor4f(tint, tint, tint, 1);
		glBegin(GL_QUADS); quad(0, 0, sw, sh, 0, sh, sw, 0); glEnd();
		glColor4f(1, 1, 1, 1);
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
	} else {
		draw_wallpaper();
		draw_desktop_layer(1);
	}
	tint = 1;
	for (int pass = 0; pass < 2; pass++)          /* the chosen one last: in front as it returns */
		for (int i = 0; i < expo.n; i++) {
			Win *w = expo.w[i];
			if ((w == expo.pick) != (pass == 1)) continue;
			if (sp.dragging && sp.press == SP_WIN + i) continue;     /* (drawn at the pointer, over the bar) */
			float x = w->x + (expo.tx[i] - w->x) * (float)p, y = w->y + (expo.ty[i] - w->y) * (float)p;
			float sc = 1 + (expo.ts[i] - 1) * (float)p, a = 1 + (expo.ta[i] - 1) * (float)p;
			if (expo.rt0 > 0 && !expo.closing) {
				/* The grid closing up after one went to another desktop. */
				double q = (t - expo.rt0) / 0.25;
				if (q >= 1) expo.rt0 = 0;
				else {
					float e = (float)ease(q);
					x = expo.fx[i] + (x - expo.fx[i]) * e; y = expo.fy[i] + (y - expo.fy[i]) * e;
					sc = expo.fs[i] + (sc - expo.fs[i]) * e;
				}
			}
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

/* X's own screen-saver window up (it is whenever the display sleeps here): asleep, known
 * from its MapNotify and UnmapNotify without asking. */
static int xsaver_up;
static double screen_checked;

static void check_screen(void)
{
	double t = now();
	if (t - screen_checked < 0.5) return;      /* twice a second is enough */
	screen_checked = t;
	int lit = !xsaver_up && screen_lit();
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
		if (w->anim || w->wob || w->hold_until > 0 || w->first_until > 0 || w->unpainted) return 1;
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
	/* (A wobbly window says where it's drawn: damage_wobble.) */
	return cube.on || spin.on || expo.on;
}

/* Everything on the screen, back to front, within clip (scissored by the caller). */
/* ---- What's under a full-screen window its program fades (Launchpad) ----
 * Each frame of Launchpad fading in or out is all of the screen: the desktop and every
 * window, then Launchpad over them. On the GeForce FX that was 40 ms a frame, 20 a
 * second. What's under it doesn't change meanwhile, so it's drawn once into a texture of
 * the screen's size (through a framebuffer object, as the overview's backdrop), and each
 * frame is that and Launchpad: two passes, not four or five. Drawn again if anything
 * under it changes; let go of when nothing is fading. */
static GLuint under_tex;
static int under_ok;
static Win *under_for;

static Win *fading_cover(void)
{
	Win *f = NULL;
	for (Win *w = wins; w; w = w->next)
		if (showing(w) && here(w) && !w->anim && !w->wob && (w->opacity < 0.999f || w->zoom != 1) &&
		    w->x <= 0 && w->y <= 0 && w->x + w->tw >= sw && w->y + w->th >= sh)
			f = w;
	return f;
}

/* Below the fading window: anything there that changes means the kept picture is stale. */
static void under_changed(Win *w)
{
	if (!under_ok || w == under_for) return;
	for (Win *v = under_for ? under_for->next : NULL; v; v = v->next)
		if (v == w) return;        /* (above it: drawn each frame anyway) */
	under_ok = 0;
}

/* A box that lies wholly inside the window on top there, with nothing above it in the box,
 * where that window covers what's beneath: opaque (or solid glass: its glass shows only the
 * frosted wallpaper, never what's under it), at full opacity and its own size, still (no
 * effect, no wobble), the box within its shape and clear of its rounded corners. Then that
 * window alone is drawn in the box: the wallpaper, the desktop's icons and every window under
 * it would only be covered. (A view scrolled damages most of its window at each step, and
 * on the GeForce FX each layer drawn there first cost several milliseconds. G4_NO_OCCLUSION=1:
 * every layer, as before.) */
static int occlusion_off = -1, only_boxes;
static Win *covers_box(void)
{
	if (occlusion_off < 0) occlusion_off = getenv("G4_NO_OCCLUSION") != NULL;
	if (occlusion_off) return NULL;
	Win *top = NULL;
	for (Win *w = wins; w; w = w->next) {
		if (w->direct || !showing(w) || !here(w)) continue;
		int m = w->managed ? SHADOW : 0;
		if (!w->anim && !w->wob && w->zoom <= 1.0f && (w->x - m >= clip[2] || w->y - m >= clip[3] ||
				 w->x + w->tw + m <= clip[0] || w->y + w->th + m + SHADOW_DROP <= clip[1]))
			continue;
		top = w;     /* (the highest so far that reaches the box, its shadow included) */
	}
	Win *w = top;
	if (!w || w->anim || w->wob || w->zoom != 1.0f || w->opacity < 0.999f) return NULL;
	if (w->argb && !(w->managed && w->glass_said)) return NULL;
	if (clip[0] < w->x || clip[1] < w->y || clip[2] > w->x + w->tw || clip[3] > w->y + w->th) return NULL;
	if (w->nshape) {
		/* (Shaped, as g4-wm's frames are, to cut their corners: the box within one of its
		 * rectangles, relative to the window.) */
		int in = 0;
		for (int i = 0; i < w->nshape && !in; i++) {
			XRectangle *s = &w->shape[i];
			in = clip[0] >= w->x + s->x && clip[1] >= w->y + s->y &&
			     clip[2] <= w->x + s->x + s->width && clip[3] <= w->y + s->y + s->height;
		}
		if (!in) return NULL;
	}
	int r = corner_radius(w);
	if (r) {
		int top_band = clip[1] < w->y + r, bottom_band = !w->top_only && clip[3] > w->y + w->th - r;
		int left = clip[0] < w->x + r, right = clip[2] > w->x + w->tw - r;
		if ((top_band || bottom_band) && (left || right)) return NULL;
	}
	return w;
}

static void draw_scene(double t)
{
	if (cube.on || spin.on || expo.on) {
		if (expo.on) draw_expo(t); else if (spin.on) draw_spin(t); else draw_cube(t);
		/* The Dock and menu bar stay where they are while the desktop turns. */
		for (Win *w = wins; w; w = w->next)
			if (showing(w) && !w->managed && !w->is_desk) draw_win(w, t);
		if (expo.on) draw_spaces(t);
	} else {
		/* No glClear: on the GeForce FX a scissored clear of the kept screen clears
		 * all of it. The wallpaper (or a plain quad) covers everything anyway. */
		Win *fader = (!effects_light && sp_fbo()) ? fading_cover() : NULL;
		if (!fader && under_tex) { glDeleteTextures(1, &under_tex); under_tex = 0; under_ok = 0; under_for = NULL; }
		if (fader) {
			if (!under_tex) { under_tex = new_texture(sw, sh, 0); under_ok = 0; }
			if (!under_ok || under_for != fader) {
				bd_into(under_tex, sw, sh);
				if (!root_pixmap) {
					glColor4f(0.12f, 0.14f, 0.2f, 1);
					glBegin(GL_QUADS); glVertex2f(0, 0); glVertex2f(sw, 0); glVertex2f(sw, sh); glVertex2f(0, sh); glEnd();
					glColor4f(1, 1, 1, 1);
				}
				draw_wallpaper();
				for (Win *w = wins; w && w != fader; w = w->next)
					if (!w->direct && showing(w) && here(w) && (w->anim || !(w->x >= sw || w->y >= sh || w->x + w->tw <= 0 || w->y + w->th <= 0)))
						draw_win(w, t);
				bd_back();
				under_ok = 1; under_for = fader;
			}
			textured(under_tex);
			glBegin(GL_QUADS); quad(0, 0, sw, sh, 0, sh, sw, 0); glEnd();
			glDisable(GL_TEXTURE_RECTANGLE_ARB);
		} else {
		Win *only = covers_box();
		if (only) {
			draw_win(only, t);
			only_boxes++;
			return;
		}
		if (!root_pixmap) {
			glColor4f(0.12f, 0.14f, 0.2f, 1);
			glBegin(GL_QUADS); glVertex2f(0, 0); glVertex2f(sw, 0); glVertex2f(sw, sh); glVertex2f(0, sh); glEnd();
			glColor4f(1, 1, 1, 1);
		}
		draw_wallpaper();
		}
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
		for (Win *w = fader ? fader : wins; w; w = w->next) {
			if (w->direct) continue;        /* (X draws it, through the overlay's hole) */
			/* (Not where it can't show: outside the screen, or this box. A shadow reaches
			 * SHADOW beyond it, and SHADOW_DROP lower.) */
			int m = w->managed ? SHADOW : 0;
			if (!w->anim && !w->wob && w->zoom <= 1.0f && (w->x - m >= clip[2] || w->y - m >= clip[3] || w->x + w->tw + m <= clip[0] ||
					 w->y + w->th + m + SHADOW_DROP <= clip[1]))
				continue;
			if (showing(w) && here(w) && (w->anim || !(w->x >= sw || w->y >= sh || w->x + w->tw <= 0 || w->y + w->th <= 0)))
				draw_win(w, t);
		}
	}
}

static void damage_drawn(Win *w, int x, int y, int width, int height);

/* A window's program has drawn in it (its DamageNotify): where, into the frame's boxes. */
static void on_damage(XDamageNotifyEvent *d)
{
	Win *dw = find(d->drawable);
	if (dw && dw->direct) {     /* (X draws it: nothing for us to do) */
		XDamageSubtract(dpy, d->damage, None, None);
		return;
	}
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
		return;
	}
	if (dw) dw->rebind = 1;     /* (its picture to be attached again: see paint) */
	/* Another workspace's (parked, its program still drawing): its picture
	 * kept up to date, but nothing on this screen changed. */
	int away = dw && dw->managed && !here(dw);
	if (dw && !away) under_changed(dw);
	if (dw && dw->is_desk) bd_desk_ok = 0;      /* (Files' icons: in the overview's backdrop) */
	/* (Without a frame to tell apart: most of the window, its pieces counted together.) */
	if (dw && dw->hold_until > 0 && !dw->drawn_at && !dw->hold_damage &&
	    2 * (dw->hold_drawn += (long)d->area.width * d->area.height) >= (long)dw->tw * dw->th)
		dw->drawn_at = now();
	if (dw && dw->pending) {
		/* (Subtract sets its region to the parts: merge them into what's pending.) */
		static XserverRegion parts;
		if (!parts) parts = XFixesCreateRegion(dpy, NULL, 0);
		XDamageSubtract(dpy, d->damage, None, parts);
		XFixesUnionRegion(dpy, dw->pending, dw->pending, parts);
		dw->dmg = 1;
		/* (Where it was drawn; all of it while an effect, the jelly or a zoom draws it
		 * elsewhere than its place.) */
		if (away) ;
		else if (dw->anim || dw->wob || dw->zoom != 1.0f)
			damage_drawn(dw, dw->x, dw->y, dw->w + 2 * dw->bw, dw->h + 2 * dw->bw);
		else
			damage_drawn(dw, dw->x + dw->bw + d->area.x, dw->y + dw->bw + d->area.y, d->area.width, d->area.height);
	} else {
		XDamageSubtract(dpy, d->damage, None, None);
	}
	/* (Another workspace's drawing: its picture is attached again at the next
	 * frame there is, the cube's or the overview's; none needed for it.) */
	if (!away) dirty = 1;
}

/* A window's picture attached as its texture again (zero copy). */
static void attach_picture(Win *w)
{
	double b0 = tracing ? now() : 0;
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, w->tex);
	if (w->attached) release_tex(dpy, w->glxpm, GLX_FRONT_LEFT_EXT);
	bind_tex(dpy, w->glxpm, GLX_FRONT_LEFT_EXT, NULL);
	w->attached = 1;
	w->rebind = 0;
	if (tracing) {
		double b = now() - b0;
		bind_s += b;
		if (b > 0.002) trace("bound %lx %dx%d: %.1f ms", w->id, w->tw, w->th, b * 1e3);
	}
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
}

static int late_damage;     /* (this frame: damage taken in after its pictures were attached) */

static void paint(void)
{
	double t = now();
	only_boxes = 0;
	int age = 0;
	if (buffer_age) {
		unsigned int a = 0;
		glXQueryDrawable(dpy, overlay, GLX_BACK_BUFFER_AGE_EXT, &a);
		age = (int)a;
	}
	/* The frost, made again (a new wallpaper, or screen size) before the frame that shows it. */
	if (fx.glass && frost_stale)
		for (Win *w = wins; w; w = w->next)
			if (w->nglass && (w->mapped || showing(w))) { glass_frost(); break; }   /* (mapped: about to show) */
	/* Bring every picture up to date first. */
	double tu = now();
	for (Win *w = wins; w; w = w->next)
		if (!w->input_only && (w->mapped || w->tex)) picture(w);
	static double up_s, draw_s, swap_s;
	double td = now();
	up_s += td - tu;

	/* Zero copy: each picture attached as its texture again only when its program has
	 * drawn in it since (or it's new), and left attached between frames. Attaching is a
	 * round trip to the X server (Mesa waits for it with XSync), and attaching every
	 * window every frame, while X was busy with a program starting, cost the 12-inch
	 * PowerBook up to 95 ms a frame as a window opened. (G4_TFP_REBIND=1: every
	 * window, every frame, released after, as before.) */
	static int rebind_all = -1;
	if (rebind_all < 0) rebind_all = getenv("G4_TFP_REBIND") != NULL;
	bind_s = 0;
	if (tfp)
		for (Win *w = wins; w; w = w->next)
			if (bound(w) && (w->rebind || !w->attached || rebind_all)) {
				if (rebind_all) w->attached = 0;     /* (released after each frame: see below) */
				attach_picture(w);
			}

	/* Damage reported while the pictures were attached: into this frame, not the next.
	 * Each attach waits for the X server (Mesa's XSync), which meanwhile carries on with
	 * what programs have sent it: a list scrolled by copying (GTK) sends the copy, then
	 * the strip it paints, and the strip's damage used to come a frame after the copy's,
	 * two frames a step on the 12-inch PowerBook. Those windows' pictures are attached
	 * again, and no more is waited for. (G4_NO_LATE_DAMAGE=1: off.) */
	static int late_off = -1;
	if (late_off < 0) late_off = getenv("G4_NO_LATE_DAMAGE") != NULL;
	late_damage = 0;
	if (tfp && !late_off) {
		XEvent le;
		while (XCheckTypedEvent(dpy, damage_event + XDamageNotify, &le)) {
			on_damage((XDamageNotifyEvent *)&le);
			late_damage++;
		}
		if (late_damage)
			for (Win *w = wins; w; w = w->next)
				if (bound(w) && w->rebind) attach_picture(w);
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
			nbox = 0;
			return;
		}
	}

	/* The scene, once for each box (or the whole screen). */
	int nb = !all && subcopy && nbox > 0 ? nbox : 1, bx[NBOX][4];
	if (nb > 1 || (!all && subcopy && nbox == 1)) memcpy(bx, boxes, sizeof bx);
	else memcpy(bx[0], sc, sizeof sc);
	for (int b = 0; b < nb; b++) {
		if (all) { clip[0] = 0; clip[1] = 0; clip[2] = sw; clip[3] = sh; }
		else {
			memcpy(clip, bx[b], sizeof clip);
			glEnable(GL_SCISSOR_TEST);
			glScissor(clip[0], sh - clip[3], clip[2] - clip[0], clip[3] - clip[1]);
		}
		draw_scene(t);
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
	if (tfp && rebind_all)
		for (Win *w = wins; w; w = w->next)
			if (bound(w) && w->attached) {
				glBindTexture(GL_TEXTURE_RECTANGLE_ARB, w->tex);
				release_tex(dpy, w->glxpm, GLX_FRONT_LEFT_EXT);
				w->attached = 0;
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
		if (wait_msc && !refresh_dead) {
			static int64_t shown;
			int64_t ust, msc, sbc;
			int busy = shown && t - last_shown_at < 0.1;
			double w0 = now();
			if (busy) wait_msc(dpy, overlay, shown + 2, 0, 0, &ust, &msc, &sbc);
			else wait_msc(dpy, overlay, 0, 1, 0, &ust, &msc, &sbc);
			double waited = now() - w0;
			refresh_slow = waited > 0.1 ? refresh_slow + 1 : 0;
			if (waited > 0.25 || refresh_slow >= 2) {
				refresh_dead = 1;
				refresh_slow = 0;
				refresh_seen_msc = msc;
				refresh_seen_at = now();
				say("the screen's refresh stopped coming (a wait of %.0f ms): frames paced by the clock until it's back", waited * 1e3);
			}
			shown = msc;
			last_shown_at = refresh_paced_at = now();
		} else if (wait_msc && refresh_dead) {
			/* By the clock: a thirtieth of a second after the last, while they come one
			 * after another. And the refresh's count looked at (not waited for): moving
			 * again, it's waited for again from the next frame. */
			double due = refresh_paced_at + 1.0 / 30, n0 = now();
			if (t - last_shown_at < 0.1 && due > n0) {
				struct timespec ts = {0, (long)((due - n0) * 1e9)};
				nanosleep(&ts, NULL);
			}
			last_shown_at = refresh_paced_at = now();
			if (get_sync && refresh_paced_at - refresh_seen_at > 1.0) {
				int64_t ust, msc, sbc;
				if (get_sync(dpy, overlay, &ust, &msc, &sbc)) {
					if (msc - refresh_seen_msc >= 30) {
						refresh_dead = 0;
						say("the screen's refresh is back: frames at the refresh again");
					}
					refresh_seen_msc = msc;
				}
				refresh_seen_at = refresh_paced_at;
			}
		}
		if (!all && nbox > 1) {
			for (int b = 0; b < nbox; b++) {
				int *q = boxes[b];
				int qx0 = MAX(q[0], 0), qy0 = MAX(q[1], 0), qx1 = MIN(q[2], sw), qy1 = MIN(q[3], sh);
				if (qx1 > qx0 && qy1 > qy0) copy_sub(dpy, overlay, qx0, sh - qy1, qx1 - qx0, qy1 - qy0);
			}
		} else if (x1 > x0 && y1 > y0) copy_sub(dpy, overlay, x0, sh - y1, x1 - x0, y1 - y0);
		if (!wait_msc || refresh_dead) glFinish();    /* (no refresh to wait for: don't run ahead of the GPU) */
	} else {
		glXSwapBuffers(dpy, overlay);
	}
	swap_s += now() - ts;
	trace_check(t);
	if (tracing) {
		static double last_frame;
		double xm, wmm, shm, mem, allm, iom;
		trace_cpu(&xm, &wmm, &shm, &mem, &allm, &iom);
		int bw = all ? sw : sc[2] - sc[0], bh = all ? sh : sc[3] - sc[1];
		trace("frame: gap %.0f ms, pictures %.1f, binding %.1f, drawing %.1f, showing %.1f, %dx%d%s in %d%s%s; "
		      "processor since: X %.1f, g4-wm %.1f, g4-shell %.1f, this %.1f, all %.0f; disk wait %.0f",
		      last_frame ? (t - last_frame) * 1e3 : 0, (td - tu) * 1e3, bind_s * 1e3, (ts - td - bind_s) * 1e3,
		      (now() - ts) * 1e3, bw, bh, all ? " (all)" : "", all ? 1 : MAX(nbox, 1), only_boxes ? " (top window only)" : "", late_damage ? " (late damage)" : "", xm, wmm, shm, mem, allm, iom);
		last_frame = t;
	}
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
	/* Remember this frame's damage, for buffer age. */
	memmove(ring[1], ring[0], sizeof ring[0] * 2);
	if (all) { ring[0][0] = 0; ring[0][1] = 0; ring[0][2] = sw; ring[0][3] = sh; }
	else memcpy(ring[0], box, sizeof box);
	if (ring_n < 3) ring_n++;
	box[0] = box[1] = box[2] = box[3] = 0;
	nbox = 0;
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
	trace("effect %s on %lx", kind == A_OPEN ? "opening" : kind == A_CLOSE ? "closing" : kind == A_MIN ? "minimising" : "restoring", w->id);
	w->anim = kind; w->t0 = now(); w->dur = dur * slow;
	/* (Where it plays, the Genie's way to the Dock too: a whole-screen first frame
	 * cost the GeForce FX a dropped frame as each effect began.) */
	damage_anim(w);
}

/* A new window is shown once its program has drawn into it (with g4-wm's frame round it,
 * an undrawn window would show what X put there: what was behind it, the wallpaper). A
 * GTK program says exactly when: its frames are counted (_NET_WM_SYNC_REQUEST_COUNTER's
 * second counter, the extended one), odd from before its window is mapped while it draws
 * its first, even once that's done, whatever the window manager supports. Others: once
 * they've drawn most of it. At most this long, so a slow program still appears (with
 * g4-wm's window colour in it, not the wallpaper): */
#define FIRST_WAIT_FRAMES 1.0     /* a GTK program, drawing its first frame */
static double first_wait_frames(void)
{
	static double v = -1;
	if (v < 0) v = getenv("G4_FIRST_WAIT") ? atof(getenv("G4_FIRST_WAIT")) : FIRST_WAIT_FRAMES;   /* (tests) */
	return v;
}
static int backing_on(void)
{
	static int v = -1;
	if (v < 0) v = !(getenv("G4_FIRST_BACKING") && !strcmp(getenv("G4_FIRST_BACKING"), "0"));   /* (tests) */
	return v;
}
#define FIRST_WAIT 0.25           /* any other */
static int have_sync;

static XSyncCounter frame_counter(Window c)
{
	if (!have_sync || !c) return 0;
	Atom type = None; int fmt = 0; unsigned long n = 0, after; unsigned char *data = NULL;
	XSyncCounter k = 0;
	if (XGetWindowProperty(dpy, c, atom_sync_counter, 0, 2, False, XA_CARDINAL, &type, &fmt, &n, &after, &data) == Success &&
	    type == XA_CARDINAL && fmt == 32 && n == 2)
		k = (XSyncCounter)((unsigned long *)data)[1];
	if (data) XFree(data);
	return k;
}

/* Its first frame drawn: the count even, and past the 0 it starts at. (Gone: nothing to
 * wait for.) */
static int first_frame_drawn(XSyncCounter k)
{
	XSyncValue v;
	if (!XSyncQueryCounter(dpy, k, &v)) return 1;
	unsigned int lo = (unsigned int)XSyncValueLow32(v);
	return lo != 0 && lo % 2 == 0;
}

static void on_map(Win *w)
{
	trace("mapped %lx %dx%d%s%s", w->id, w->w, w->h, w->managed ? " managed" : "", w->override ? " override" : "");
	w->mapped = 1;
	learn_lock_cover(w);
	if (!w->input_only) { learn_look(w); learn_move(w); }
	if (w->is_desk) bd_desk_ok = 0;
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
	learn_glass(w);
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
		w->first_frames = frame_counter(w->client);
		w->first_since = now();
		w->first_until = w->first_since + (w->first_frames ? first_wait_frames() : FIRST_WAIT);
		w->unpainted = 0;
		{   /* (Where its program's window is in it, for the backing.) */
			int cx = 0, cy = 0; Window child;
			XTranslateCoordinates(dpy, w->client, w->id, 0, 0, &cx, &cy, &child);
			w->ux = cx; w->uy = cy; w->uw = w->hold_cw; w->uh = w->hold_ch;
		}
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
	trace("unmapped %lx%s", w->id, w->managed ? " managed" : "");
	expo_forget(w);
	w->mapped = 0;
	if (w->moving) { damage_win(w); w->moving = 0; w->x = w->real_x; w->y = w->real_y; }   /* (no longer dragged) */
	if (w->is_desk) bd_desk_ok = 0;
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
		if (w->unpainted && (first_frame_drawn(w->first_frames) || t - w->unpainted_since > 5 || !w->mapped)) {
			trace("painted %lx %.0f ms after it was shown", w->id, (t - w->unpainted_since) * 1000);
			w->unpainted = 0;
			damage_win(w);
		}
		if (w->first_until <= 0) continue;
		int ready = w->first_frames ? first_frame_drawn(w->first_frames) : (w->drawn_at > 0 && t - w->drawn_at > 0.05);
		if (t < w->first_until && !ready) continue;
		w->first_until = 0;
		trace("shown %lx after %.0f ms (%s)", w->id, (t - w->first_since) * 1000,
		      !ready ? "waited long enough" : w->first_frames ? "its first frame is drawn" : "its program has drawn");
		/* A GTK program not yet done with its first frame: shown all the same, with the
		 * window's own colour where its program's window is till that frame is drawn. */
		if (!ready && w->first_frames && backing_on() && w->uw > 0 && w->uh > 0) {
			w->unpainted = 1;
			w->unpainted_since = t;
			w->urgb = glass_dark() ? 0x32 / 255.0f : 0xec / 255.0f;
		}
		if (w->hold_damage) { XDamageDestroy(dpy, w->hold_damage); w->hold_damage = 0; }
		if (w->mapped && fx.fade && !cube.on && here(w)) start_anim(w, A_OPEN, 0.22);
		damage_win(w);
	}
}

/* Effects first. While a window opens, closes, goes to the Dock or comes back (a fifth
 * of a second or so), another window's large drawing waits until it has played: drawing
 * it too made the effect's frames miss the refresh (Activity Monitor redrawing its whole
 * window every two seconds took a window closing on the 12-inch PowerBook from 30
 * frames a second to 20). Its picture is attached as ever; only drawing its place on the
 * screen waits, a fraction of a second. Small drawing (a cursor, a clock's hand) goes
 * on at once. */
#define DEFER_LEAST (128 * 128)       /* pixels: smaller drawing isn't put off */
#define DEFER_MOST 8                  /* places kept apart (the menu bar and the Dock, say) */
static int deferred[DEFER_MOST][4], ndeferred;

static int effect_playing(void)
{
	for (Win *w = wins; w; w = w->next)
		if (w->anim == A_OPEN || w->anim == A_CLOSE || w->anim == A_MIN || w->anim == A_RESTORE) return 1;
	return 0;
}

/* Screen damage from a window's drawing: now, or after the effect playing. */
static void damage_drawn(Win *w, int x, int y, int width, int height)
{
	if (!w->anim && (long)width * height >= DEFER_LEAST && effect_playing()) {
		/* Kept as it is (they're drawn after as separate boxes, not one round them all,
		 * which the menu bar and the Dock made the whole screen); past DEFER_MOST, the
		 * last one takes it in. */
		if (ndeferred < DEFER_MOST) {
			int *d = deferred[ndeferred++];
			d[0] = x; d[1] = y; d[2] = x + width; d[3] = y + height;
		} else {
			int *d = deferred[DEFER_MOST - 1];
			if (x < d[0]) d[0] = x;
			if (y < d[1]) d[1] = y;
			if (x + width > d[2]) d[2] = x + width;
			if (y + height > d[3]) d[3] = y + height;
		}
		return;
	}
	damage_rect(x, y, width, height);
}

/* The effects have played: what waited, drawn now. */
static void release_deferred(void)
{
	if (!ndeferred || effect_playing()) return;
	for (int k = 0; k < ndeferred; k++)
		damage_rect(deferred[k][0], deferred[k][1], deferred[k][2] - deferred[k][0], deferred[k][3] - deferred[k][1]);
	memset(deferred, 0, sizeof deferred);
	ndeferred = 0;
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
		/* (Minimised without the Genie, a zero-copy picture is kept too, for coming back;
		 * and sent to another desktop, for the cube and the Spaces bar to show it there.) */
		int elsewhere = cur_desktop >= 0 && w->desktop >= 0 && w->desktop != 0xFFFFFFFFL && w->desktop != cur_desktop;
		if ((!tfp || !w->anim) && !(tfp && (w->minimised || elsewhere))) free_pixmap(w);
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
	else if (from < prop_card(root, atom_num_desktops, 0)) start_cube(from, d);   /* (not from one taken away) */
	full_damage = dirty = 1;
}

/* A managed window moving with the button down is being dragged: it wobbles. */
static void moved(Win *w)
{
	/* (Already held: known, without asking X again at each of its moves.) */
	if (!fx.wobbly || !w->managed || w->wob == 2) return;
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

/* The X server's own windows: its screen saver's above all (the overlay too), mapped
 * whenever the screen goes to sleep (DPMS off). Its IDs are its own client's, below any
 * program's (0x40000 even with 2048 clients allowed). Not a full-screen game: setting
 * the desktop aside for it, every time the display slept, made X draw every window
 * itself for a moment after it woke, and a screenshot then (Command-Shift-3 as the key
 * woke it) caught them half drawn. */
static int x_servers_own(Window id) { return id < 0x40000; }

static Win *fills_screen(void)
{
	if (cube.on || spin.on || expo.on) return NULL;
	Win *top = NULL;
	for (Win *w = wins; w; w = w->next) {
		if (w->anim || w->wob) return NULL;
		if (w->input_only || !w->mapped || x_servers_own(w->id) || !here(w)) continue;
		int clear = w->argb || w->opacity < 0.999f;    /* (see-through, or faded by its program) */
		if (w->x <= 0 && w->y <= 0 && w->x + w->w + 2 * w->bw >= sw && w->y + w->h + 2 * w->bw >= sh &&
		    !clear && !w->no_bypass && !w->nshape && (w->managed || (w->override && !w->client)))
			top = w;          /* a program's window, or a game's own full-screen one */
		else if (top && clear)
			top = NULL;       /* see-through, above it */
	}
	return top;
}

/* g4-lock's cover up (locked, or the screen saver): the lock screen and the saver are
 * drawn by X in a window of g4-lock's inside the overlay window, over whatever this
 * draws. While it's up nothing is drawn here (the desktop underneath would be work for
 * the graphics chip that no one sees, taken from the saver), and the overlay stays
 * as it is (not set aside for a full-screen window). With g4-compositor-3, Dylan's
 * lock screen didn't show on the 12-inch PowerBook: locked, his desktop showing, until
 * the compositor was stopped. Tied to the cover itself, not to a property: if g4-lock
 * goes, so does its cover, and drawing starts again. */
static int locked_over(void)
{
	/* (Its 32-bit cover: the one g4-lock makes when it sees a compositor, the lock
	 * screen in its window in the overlay. Without one, it draws in a 24-bit cover,
	 * which is drawn here as any window is.) */
	for (Win *w = wins; w; w = w->next)
		if (w->lock_cover && w->mapped && w->argb) return 1;
	return 0;
}

/* ---- A focused window that asks to draw straight to the screen ----
 * A program that sets _NET_WM_BYPASS_COMPOSITOR=1 on its window (SDL's games do) is asking
 * not to be composited. Full screen, the whole screen goes back to X (check_fills_screen);
 * in a window, that window alone is given back (unredirected) and the overlay has a hole
 * cut where it is, X drawing it straight to the screen while the rest stays composited.
 * On the GeForce FX a game in a window spent its frames waiting for the compositor's
 * pass over the whole screen (Chromium B.S.U. at about 20 frames a second, the processor
 * 71% idle).
 * Only while it's safe, and composited again the moment it isn't:
 *   - it's the focused window, and opaque, mapped, on this desktop, playing no effect;
 *   - nothing above it overlaps it (a see-through window, as the Dock, by where it takes
 *     clicks, its input shape: the bar, not its whole window);
 *   - no lock screen (g4-lock's is in the overlay: never a hole in it), no overview, no
 *     cube.
 * Half a second of that first, so a window passing through changes nothing. */
static int direct_check = 1;      /* windows came, went, moved, or the focus changed: look again */

/* Where a window above could cover another: a dock (g4-shell's Dock, as wide as the
 * screen, drawn round its bar) by where it takes clicks, its input shape; every other by
 * its whole frame (g4-lock's cover above all: see-through and taking no clicks, it was
 * taken by its input shape to cover nothing, and a game went on drawing straight to the
 * screen through the lock screen). */
static void covers(Win *w, int r[4])
{
	r[0] = w->x; r[1] = w->y; r[2] = w->x + w->w + 2 * w->bw; r[3] = w->y + w->h + 2 * w->bw;
	if (!w->is_dock || w->nshape) return;
	int n = 0, ordering;
	XRectangle *rs = XShapeGetRectangles(dpy, w->id, ShapeInput, &n, &ordering);
	if (!rs || n == 0) { if (rs) XFree(rs); r[2] = r[0]; r[3] = r[1]; return; }   /* takes no clicks: covers nothing that counts */
	int x0 = rs[0].x, y0 = rs[0].y, x1 = rs[0].x + rs[0].width, y1 = rs[0].y + rs[0].height;
	for (int i = 1; i < n; i++) {
		if (rs[i].x < x0) x0 = rs[i].x;
		if (rs[i].y < y0) y0 = rs[i].y;
		if (rs[i].x + rs[i].width > x1) x1 = rs[i].x + rs[i].width;
		if (rs[i].y + rs[i].height > y1) y1 = rs[i].y + rs[i].height;
	}
	XFree(rs);
	r[0] = w->x + x0; r[1] = w->y + y0; r[2] = w->x + x1; r[3] = w->y + y1;
}

static int locked_over(void);

/* The window that may draw straight to the screen now, or none. */
static Win *direct_candidate(void)
{
	if (locked_over() || expo.on || cube.on || spin.on) return NULL;
	Window active = (Window)prop_card(root, atom_active, 0);
	Win *g = NULL;
	for (Win *w = wins; w && active; w = w->next)
		if (w->client == active || w->id == active) g = w;
	if (!g || !g->mapped || g->anim || g->wob || g->argb || g->minimised || !here(g) || g->hide_at > 0 ||
	    g->hold_until > 0 || g->first_until > 0 || g->input_only)
		return NULL;
	if (prop_card(g->client ? g->client : g->id, atom_bypass, 0) != 1) return NULL;
	int gx0 = g->x, gy0 = g->y, gx1 = g->x + g->w + 2 * g->bw, gy1 = g->y + g->h + 2 * g->bw;
	int above = 0;
	for (Win *w = wins; w; w = w->next) {
		if (w == g) { above = 1; continue; }
		if (!above || w->input_only || !(w->mapped || w->anim)) continue;
		int r[4];
		covers(w, r);
		if (r[0] < gx1 && r[2] > gx0 && r[1] < gy1 && r[3] > gy0) return NULL;
	}
	return g;
}

static void direct_end(const char *why)
{
	Win *g = direct_win;
	direct_win = NULL;
	XFixesSetWindowShapeRegion(dpy, overlay, ShapeBounding, 0, 0, None);
	if (g) {
		say("0x%lx composited again (%s)", g->client ? g->client : g->id, why);
		g->direct = 0;
		XCompositeRedirectWindow(dpy, g->id, CompositeRedirectManual);
		free_pixmap(g);
		damage_win(g);
	}
	full_damage = dirty = 1;
}

static void direct_begin(Win *g)
{
	say("0x%lx draws straight to the screen (it asks, _NET_WM_BYPASS_COMPOSITOR)", g->client ? g->client : g->id);
	XCompositeUnredirectWindow(dpy, g->id, CompositeRedirectManual);
	free_pixmap(g);
	XRectangle all = {0, 0, (unsigned short)sw, (unsigned short)sh};
	XRectangle hole = {(short)g->x, (short)g->y, (unsigned short)(g->w + 2 * g->bw), (unsigned short)(g->h + 2 * g->bw)};
	XserverRegion keep = XFixesCreateRegion(dpy, &all, 1), out = XFixesCreateRegion(dpy, &hole, 1);
	XFixesSubtractRegion(dpy, keep, keep, out);
	XFixesSetWindowShapeRegion(dpy, overlay, ShapeBounding, 0, 0, keep);
	XFixesDestroyRegion(dpy, keep);
	XFixesDestroyRegion(dpy, out);
	g->direct = 1;
	direct_win = g;
	full_damage = dirty = 1;
}

static double fills_due, direct_due;   /* (half a second to settle: when to look again) */

static void check_direct(double t)
{
	static double since, looked;
	direct_due = 0;
	static Window which;
	/* (Ended at once when it can't go on: the lock screen first of all.) */
	if (direct_win && (locked_over() || expo.on || cube.on || spin.on)) { direct_end("the lock screen, the overview or the cube"); return; }
	if (!direct_check && t - looked < 0.5) return;
	direct_check = 0;
	looked = t;
	Win *c = direct_candidate();
	if (direct_win && c != direct_win) { direct_end("covered, moved, or no longer in front"); since = 0; return; }
	if (direct_win || !c) { if (!c) since = 0; return; }
	if (c->id != which || since == 0) { which = c->id; since = t; direct_check = 1; direct_due = t + 0.5; return; }
	if (t - since < 0.5) { direct_check = 1; direct_due = since + 0.5; return; }
	direct_begin(c);
}

static void check_fills_screen(double t)
{
	static double since;
	static Window which;
	if (locked_over() && !bypass) { since = 0; return; }
	Win *f = fills_screen();
	if (!bypass) {
		/* Half a second first, so a window passing through full size changes nothing. */
		fills_due = 0;
		if (!f) { since = 0; return; }
		if (f->id != which || since == 0) { which = f->id; since = t; fills_due = t + 0.5; return; }
		if (t - since < 0.5) { fills_due = since + 0.5; return; }
		if (direct_win) direct_end("one fills the screen");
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
	cm_owner = w;     /* (glass_announce says it) */
}

/* The watchdog: the compositor runs as a child, telling the parent as each frame
 * begins and ends (beat). A frame not ended in five seconds (the GPU stopped), it is
 * killed, and X draws the desktop again by itself. Between frames the watchdog waits
 * without a limit: a desktop at rest wakes neither of them. */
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
	int busy = 0;
	for (;;) {
		fd_set r; FD_ZERO(&r); FD_SET(p[0], &r);
		struct timeval t = {5, 0};
		int n = select(p[0] + 1, &r, NULL, NULL, busy ? &t : NULL);
		char buf[64];
		if (n > 0) {
			ssize_t k = read(p[0], buf, sizeof buf);
			if (k <= 0) break;
			busy = buf[k - 1] == 'B';
			continue;
		}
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
	beat('B');                       /* (setting up OpenGL counts as a frame) */
	signal(SIGUSR1, on_usr1);
	signal(SIGUSR2, on_usr2);
	if (getenv("G4_BOXES")) use_boxes = atoi(getenv("G4_BOXES")) != 0;
	if (!(dpy = XOpenDisplay(NULL))) die("no display");
	screen = DefaultScreen(dpy); root = RootWindow(dpy, screen);
	{
		/* The X server serves this first when others are waiting too (SYNC's client
		 * priority, which its scheduler puts before all else): the few requests a frame
		 * needs, and the round trips under them, needn't wait behind a program that has
		 * just started and is sending X a great deal. */
		int ev, er, maj, min;
		have_sync = XSyncQueryExtension(dpy, &ev, &er) && XSyncInitialize(dpy, &maj, &min);
		if (have_sync && XSyncSetPriority(dpy, None, 10))
			say("served first by X (SYNC priority 10)");
	}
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
	/* One with no depth or stencil buffer, which nothing here uses: GLX puts the deepest
	 * first, and the first was a full screen of video memory held for nothing (3 MB of
	 * the 12-inch PowerBook's 32 at 1024x768, 8 MB at 1920x1080). Its visual must be
	 * the overlay window's depth. (The first, if none is.) */
	XWindowAttributes oa;
	int odepth = XGetWindowAttributes(dpy, overlay, &oa) ? oa.depth : 24, pick = 0, pd = -1, ps = -1;
	for (int i = 0; i < n; i++) {
		int d = 0, st = 0, ms = 0;
		glXGetFBConfigAttrib(dpy, fc[i], GLX_DEPTH_SIZE, &d);
		glXGetFBConfigAttrib(dpy, fc[i], GLX_STENCIL_SIZE, &st);
		glXGetFBConfigAttrib(dpy, fc[i], GLX_SAMPLES, &ms);
		XVisualInfo *vi = glXGetVisualFromFBConfig(dpy, fc[i]);
		int vd = vi ? vi->depth : 0;
		if (vi) XFree(vi);
		if (d == 0 && st == 0 && ms <= 1 && vd == odepth) { pick = i; break; }
	}
	glXGetFBConfigAttrib(dpy, fc[pick], GLX_DEPTH_SIZE, &pd);
	glXGetFBConfigAttrib(dpy, fc[pick], GLX_STENCIL_SIZE, &ps);
	say("OpenGL config: depth %d, stencil %d (%s)", pd, ps, pd == 0 && ps == 0 ? "none held" : "the driver offers none without");
	ctx = glXCreateNewContext(dpy, fc[pick], GLX_RGBA_TYPE, NULL, True);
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
		if (glx && strstr(glx, "GLX_OML_sync_control"))
			get_sync = (PFNGLXGETSYNCVALUESOMLPROC)glXGetProcAddress((const GLubyte *)"glXGetSyncValuesOML");
		if (getenv("G4_FAKE_DEAD_VBLANK") && atoi(getenv("G4_FAKE_DEAD_VBLANK"))) {
			wait_msc = fake_wait_msc;      /* (the tests: a refresh that never comes) */
			get_sync = fake_get_sync;
		}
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
	{
		/* The effects as the chip and its video memory allow (screen_allows). */
		typedef Bool (*QueryRenderer)(int attribute, unsigned int *value);
		QueryRenderer q = glx && strstr(glx, "GLX_MESA_query_renderer") ?
			(QueryRenderer)glXGetProcAddress((const GLubyte *)"glXQueryCurrentRendererIntegerMESA") : NULL;
		if (q) q(0x8187 /* GLX_RENDERER_VIDEO_MEMORY_MESA */, &video_mb);
		glGetIntegerv(0x84F8 /* GL_MAX_RECTANGLE_TEXTURE_SIZE_ARB, _NV */, &max_rect);
		glGetIntegerv(GL_MAX_VIEWPORT_DIMS, max_vp);
		while (glGetError() != GL_NO_ERROR) ;
		if (getenv("G4_CHIP_MAX"))   /* (for tests: a chip whose largest picture is this) */
			max_rect = max_vp[0] = max_vp[1] = atoi(getenv("G4_CHIP_MAX"));
		const char *why;
		int mode = screen_allows(&why);
		say("%s", why);
		if (mode == 0) { XUngrabServer(dpy); die((max_rect && (sw > max_rect || sh > max_rect)) || (max_vp[0] && (sw > max_vp[0] || sh > max_vp[1])) ? why : "too little video memory to composite this screen"); }
		effects_light = mode == 1;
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
	atom_desktop_names = XInternAtom(dpy, "_NET_DESKTOP_NAMES", False);
	atom_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
	atom_appearance = XInternAtom(dpy, "_G4_APPEARANCE", False);
	atom_active = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
	atom_bypass = XInternAtom(dpy, "_NET_WM_BYPASS_COMPOSITOR", False);
	/* The overview's keys (F9-F11, Control-Up and Down, or the person's: read_keys). */
	atom_shortcuts = XInternAtom(dpy, "_G4_SHORTCUTS", False);
	atom_overview = XInternAtom(dpy, "_G4_OVERVIEW", False);
	atom_desktop_icons = XInternAtom(dpy, "_G4_DESKTOP_ICONS", False);
	atom_desk_icons = atom_desktop_icons;
	atom_opacity = XInternAtom(dpy, "_NET_WM_WINDOW_OPACITY", False);
	atom_sync_counter = XInternAtom(dpy, "_NET_WM_SYNC_REQUEST_COUNTER", False);
	atom_zoom = XInternAtom(dpy, "_G4_WINDOW_ZOOM", False);
	atom_move_to = XInternAtom(dpy, "_G4_MOVE_TO", False);
	atom_glass = XInternAtom(dpy, "_G4_GLASS", False);
	atom_glass_region = XInternAtom(dpy, "_G4_GLASS_REGION", False);
	read_keys();
	XSelectInput(dpy, root, SubstructureNotifyMask | ExposureMask | StructureNotifyMask | PropertyChangeMask);
	/* (The cube by hand's clicks are taken with the keys: read_keys, grab_cube.) */
	Window r, parent, *kids = NULL;
	unsigned int nk = 0;
	if (XQueryTree(dpy, root, &r, &parent, &kids, &nk)) {
		taking_in = 1;
		for (unsigned int i = 0; i < nk; i++) add(kids[i], i ? kids[i - 1] : None);
		taking_in = 0;
		if (kids) XFree(kids);
	}
	XUngrabServer(dpy);
	wallpaper();
	cur_desktop = prop_card(root, atom_cur_desktop, -1);

	int fd = ConnectionNumber(dpy);
	double last = now();
	beat('E');                       /* (set up: from here, only frames count) */
	for (;;) {
		if (reread) { reread = 0; read_effects(); read_keys(); }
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
			case DestroyNotify: under_ok = 0; destroy(e.xdestroywindow.window); break;
			case MapNotify:
				if ((w = find(e.xmap.window))) { under_changed(w); on_map(w); }
				/* (Not the overlay: X makes that one too, and maps it again after a game.) */
				if (x_servers_own(e.xmap.window) && e.xmap.window != overlay) { xsaver_up = 1; screen_checked = 0; }
				direct_check = 1;
				break;
			case UnmapNotify:
				if ((w = find(e.xunmap.window))) { under_changed(w); on_unmap(w); }
				if (x_servers_own(e.xunmap.window) && e.xunmap.window != overlay) { xsaver_up = 0; screen_checked = 0; dirty = 1; }   /* (awake: looked at at once) */
				direct_check = 1;
				break;
			case ReparentNotify:
				if (e.xreparent.parent == root) add(e.xreparent.window, TOP); else destroy(e.xreparent.window);
				break;
			case ConfigureNotify:
				direct_check = 1;
				under_ok = 0;
				if (e.xconfigure.window == root) {
					if (e.xconfigure.width == sw && e.xconfigure.height == sh) break;
					/* The screen changed size (a game switching mode as it goes full screen,
					 * a projector, Displays): everything kept at the old size goes. */
					say("the screen is %dx%d now (it was %dx%d)", e.xconfigure.width, e.xconfigure.height, sw, sh);
					sw = e.xconfigure.width; sh = e.xconfigure.height;
					{
						/* (A second display, or a larger one, can take the screen past
						 * what the chip can composite: then X draws the desktop, and the
						 * effects come back at the next login.) */
						const char *why;
						int mode = screen_allows(&why);
						say("%s", why);
						if (mode == 0) die(why);
						effects_light = mode == 1;
					}
					/* (The overlay window follows the root, but GL's buffers may not: with
					 * region copies only, software GL kept them at the old size, and at
					 * 800x600 everything was drawn 168 pixels low. One whole swap has it
					 * look again; the frame after is drawn whole anyway.) */
					XSync(dpy, False);
					beat('B');
					glXMakeCurrent(dpy, None, NULL);
					glXMakeCurrent(dpy, overlay, ctx);
					glXSwapBuffers(dpy, overlay);
					beat('E');
					glViewport(0, 0, sw, sh); glMatrixMode(GL_PROJECTION); glLoadIdentity();
					glOrtho(0, sw, sh, 0, -1, 1); glMatrixMode(GL_MODELVIEW);
					root_unbind();
					if (root_tex) { glDeleteTextures(1, &root_tex); root_tex = 0; root_full = 1; }
					frost_stale = 1;
					/* (The kept screen, made again at the new size: whole frames till then.) */
					scene_ok = 0;
					if (scene_fbo) {
						if (scene_tex) glDeleteTextures(1, &scene_tex);
						scene_tex = new_texture(sw, sh, 0);
						glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, scene_fbo);
						glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, scene_tex, 0);
						scene_ok = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
						glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
					}
					/* (A game drawing straight to the screen: its hole was cut for the old
					 * size. The overview, the cube: laid out for it. All end.) */
					if (direct_win) direct_end("the screen changed size");
					if (expo.on) { expo.pick = NULL; expo_end(); }
					cube.on = 0; spin.on = 0;
					direct_check = 1;
					ring_n = 0;
					full_damage = dirty = 1; break; }
				if ((w = find(e.xconfigure.window))) {
					damage_win(w);
					int resized = w->w != e.xconfigure.width || w->h != e.xconfigure.height || w->bw != e.xconfigure.border_width;
					int moved_ = w->moving ? w->real_x != e.xconfigure.x || w->real_y != e.xconfigure.y
								: w->x != e.xconfigure.x || w->y != e.xconfigure.y;
					if (resized) free_pixmap(w);
					if (resized || moved_)
						trace("configured %lx %dx%d+%d+%d%s", w->id, e.xconfigure.width, e.xconfigure.height,
						      e.xconfigure.x, e.xconfigure.y, resized ? " (resized)" : "");
					/* (Being dragged: drawn where it's going, learn_move; X's place kept for after.) */
					if (w->moving) { w->real_x = e.xconfigure.x; w->real_y = e.xconfigure.y; }
					else { w->x = e.xconfigure.x; w->y = e.xconfigure.y; }
					w->w = e.xconfigure.width;
					w->h = e.xconfigure.height; w->bw = e.xconfigure.border_width;
					unlink_win(w); insert_above(w, e.xconfigure.above);
					if (moved_ && !resized && w->mapped) { moved(w); w->moved_at = now(); }
					if (resized) w->wob = 0;
					if (resized && w->nglass) learn_glass(w);
					damage_win(w);
				} else if ((w = find_by_client(e.xconfigure.window)) && w->nglass) {
					learn_glass(w);    /* (its program's window moved in the frame: its glass with it) */
				}
				break;
			case CirculateNotify:
				direct_check = 1;
				if ((w = find(e.xcirculate.window))) {
					unlink_win(w);
					if (e.xcirculate.place == PlaceOnTop) { Win **p = &wins; while (*p) p = &(*p)->next; w->next = NULL; *p = w; }
					else { w->next = wins; wins = w; }
					damage_win(w);
				}
				break;
			case PropertyNotify:
				if (e.xproperty.window == root) {
					if (e.xproperty.atom == atom_rootpmap || e.xproperty.atom == atom_esetroot) { wallpaper(); under_ok = 0; }
					else if (e.xproperty.atom == atom_appearance) { frost_stale = 1; full_damage = dirty = 1; }   /* (the frost is Light's or Dark's) */
					else if (e.xproperty.atom == atom_cur_desktop) { desktop_changed(); direct_check = 1; under_ok = 0; }
					else if (e.xproperty.atom == atom_active) direct_check = 1;
					else if (e.xproperty.atom == atom_shortcuts) read_keys();   /* (g4-shell has read them again) */
					else if (e.xproperty.atom == atom_overview && e.xproperty.state == PropertyNewValue) overview_asked();   /* (a Hot Corner) */
					else if (sp.on && e.xproperty.atom == atom_num_desktops) {
						/* One more or one fewer (the Spaces bar's +, or its x): laid out again. */
						int was = sp.n;
						sp_layout();
						for (int k = was; k < sp.n; k++) sp.made[k] = 0;
						if (sp.n != was) { expo_layout(); expo.rt0 = 0; }
						full_damage = dirty = 1;
					} else if (sp.on && e.xproperty.atom == atom_desktop_names) { sp_names(); full_damage = dirty = 1; }
				} else if (e.xproperty.atom == atom_wm_state && (w = find_by_client(e.xproperty.window)) && w->mapped &&
					   prop_card(w->client, atom_wm_state, WithdrawnState) == IconicState) {
					snapshot(w);     /* going into the Dock: keep its picture while we can */
				} else if (e.xproperty.atom == atom_bypass) {
					direct_check = 1;
					if ((w = find(e.xproperty.window)) || (w = find_by_client(e.xproperty.window))) learn_look(w);
				} else if ((e.xproperty.atom == atom_opacity || e.xproperty.atom == atom_zoom) &&
					   ((w = find(e.xproperty.window)) || (w = find_by_client(e.xproperty.window)))) {
					damage_look(w);      /* (where it was drawn, and where it will be) */
					learn_look(w);
					damage_look(w);
				} else if (e.xproperty.atom == atom_glass_region &&
					   ((w = find(e.xproperty.window)) || (w = find_by_client(e.xproperty.window)))) {
					learn_glass(w);
				} else if (e.xproperty.atom == atom_move_to && (w = find(e.xproperty.window))) {
					learn_move(w);
				} else if (e.xproperty.atom == atom_desk_icons &&
					   ((w = find_by_client(e.xproperty.window)) || (w = find(e.xproperty.window)))) {
					learn_icons(w);
				} else if (e.xproperty.atom == XA_WM_CLASS && (w = find(e.xproperty.window))) {
					learn_lock_cover(w);
				} else if (e.xproperty.atom == atom_desktop && (w = find_by_client(e.xproperty.window))) {
					long was = w->desktop;
					w->desktop = prop_card(w->client, atom_desktop, -1);
					/* (Sent to another desktop: both pictures in the Spaces bar again.) */
					if (sp.on && was != w->desktop) {
						if (was >= 0 && was < SP_MAX) sp.made[was] = 0;
						if (w->desktop >= 0 && w->desktop < SP_MAX) sp.made[w->desktop] = 0;
						full_damage = dirty = 1;
					}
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
				int km = key_mode(&e.xkey);
				if (km) {
					if (expo.on) expo_close();
					else expo_start(km, (e.xkey.state & ShiftMask) != 0);
				} else if (expo.on && k == XK_Escape) {
					expo.pick = NULL; expo_close();
				} else if (expo.on && (k == XK_Return || k == XK_KP_Enter)) {
					expo.pick = expo.hover >= 0 ? expo.w[expo.hover] : NULL; expo_close();
				}
				break;
			}
			case ButtonPress:
				if (expo.on && sp.on && !expo.closing && e.xbutton.button == Button1) { sp_press(e.xbutton.x_root, e.xbutton.y_root); break; }
				if (expo.on) { expo_click(e.xbutton.x_root, e.xbutton.y_root); break; }
				/* The cube by hand (grab_cube): Control on the desktop's empty space, or
				 * cube-by-hand anywhere. Anything else goes on as it was. (With the cube
				 * off or too few workspaces, nothing would happen: the click goes on too.) */
				if (e.xbutton.button == Button1) {
					unsigned int st = e.xbutton.state & (ShiftMask | ControlMask | Mod1Mask | Mod4Mask);
					int anywhere = cube_mods && st == cube_mods;
					if (!spin.on && spin_possible() &&
					    (anywhere || (st == ControlMask && on_empty_desktop(e.xbutton.subwindow, e.xbutton.x_root, e.xbutton.y_root)))) {
						XAllowEvents(dpy, AsyncPointer, e.xbutton.time);
						spin_start(e.xbutton.x_root, e.xbutton.y_root);
						break;
					}
					if (anywhere && spin.on) {       /* (still settling from the last: not passed on either) */
						XAllowEvents(dpy, AsyncPointer, e.xbutton.time);
						break;
					}
				}
				XAllowEvents(dpy, ReplayPointer, e.xbutton.time);
				break;
			case MotionNotify:
				while (XCheckTypedEvent(dpy, MotionNotify, &e)) {}
				if (expo.on) expo_motion(e.xmotion.x_root, e.xmotion.y_root);
				if (expo.on && sp.on) sp_motion(e.xmotion.x_root, e.xmotion.y_root);
				spin_move(e.xmotion.x_root, e.xmotion.y_root);
				break;
			case ButtonRelease:
				if (expo.on && sp.on && !expo.closing && e.xbutton.button == Button1) sp_release(e.xbutton.x_root, e.xbutton.y_root);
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
					on_damage((XDamageNotifyEvent *)&e);
				}
			}
		}
		double t = now();
		settle_hidden(t);
		release_deferred();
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
				damage_wobble(w);           /* (where it was) */
				for (float left = dt; left > 0; left -= 1 / 240.0f)
					still = wobble_step(w, fminf(left, 1 / 240.0f) / (float)slow, w->wob == 2);
				damage_wobble(w);           /* (where it is) */
				if (!still) { w->wob = 0; damage_win(w); }
				dirty = 1;
			}

		/* (The screen's state is asked only when there's something to draw, or while
		 * it's off: never at rest.) */
		if (dirty || asleep) check_screen();
		check_fills_screen(t);
		if (!bypass) check_direct(t);
		{
			static int was_locked;
			int lk = locked_over();
			if (lk != was_locked) {
				say(lk ? "g4-lock's cover is up: not drawing until it goes" : "g4-lock's cover is gone: drawing again");
				was_locked = lk;
				if (!lk) { full_damage = dirty = 1; ring_n = 0; }
			}
			if (lk) dirty = 0;
		}
		if (dirty && !asleep && !bypass) {
			/* (G4_PACE=ms, for tests: frames no closer than that, so what changes in
			 * between comes together in one frame, as at the GeForce FX's 30 a second;
			 * in the VM each change was a frame of its own.) */
			static double pace = -1, painted;
			if (pace < 0) pace = getenv("G4_PACE") ? atof(getenv("G4_PACE")) / 1000 : 0;
			if (pace > 0 && now() - painted < pace) {
				double wait = pace - (now() - painted);
				struct timespec ts = {0, (long)(wait * 1e9)};
				nanosleep(&ts, NULL);
				continue;      /* (and gather what came meanwhile) */
			}
			painted = now();
			beat('B');
			paint();
			{   /* (G4_TEST_HANG=N, for the tests: the Nth frame never ends, as if the GPU stopped) */
				static int hang = -1, frames_n;
				if (hang < 0) hang = getenv("G4_TEST_HANG") ? atoi(getenv("G4_TEST_HANG")) : 0;
				if (hang > 0 && ++frames_n == hang) sleep(30);
			}
			beat('E');
			continue;
		}
		fd_set rd;
		FD_ZERO(&rd); FD_SET(fd, &rd);
		/* Asleep until something is due (a window being hidden, one settling after a move,
		 * a full-screen window or a game's settling, with --debug the end of a run of
		 * frames) or X has news: never in 10 ms steps, which woke it a hundred times a
		 * second while the Dock redrew, nor every second for the watchdog and the
		 * display's state, as it did at rest. */
		double never = now() + 1e6, due = never;
		if (fills_due > 0) due = fmin(due, fills_due + 0.001);
		if (direct_due > 0) due = fmin(due, direct_due + 0.001);
		/* (The display off with something to draw, and no saver window to say when it
		 * wakes: looked at each second until it does.) */
		if (asleep && dirty && !xsaver_up) due = fmin(due, now() + 1);
		for (Win *w = wins; w; w = w->next) {
			if (w->hide_at > 0) due = fmin(due, w->hide_at + 0.001);
			/* A window held till its program has drawn: shown at its time at the latest
			 * (nothing else may come to wake this); a GTK program's count looked at
			 * meanwhile, as it says nothing when it changes. */
			if (w->first_until > 0) due = fmin(due, w->first_frames ? fmin(w->first_until, now() + 0.015) : w->first_until + 0.001);
			if (w->unpainted) due = fmin(due, now() + 0.015);
			if (w->hold_until > 0) due = fmin(due, w->hold_until + 0.001);
			/* A window that just stopped moving: its picture is due once it settles. */
			if (w->dmg && w->moved_at > 0) {
				if (now() - w->moved_at >= MOVE_SETTLE) { w->moved_at = 0; damage_win(w); }
				else due = fmin(due, w->moved_at + MOVE_SETTLE + 0.001);
			}
		}
		if (debug) {
			run_said(now());
			if (run.frames) due = fmin(due, run.last + 0.151);    /* (to say how the run went) */
		}
		/* Nothing left behind before sleeping: requests made since the last flush sent,
		 * and events read in by the round trips since the top of the loop (the display's
		 * state, the pointer, properties) handled first. Asleep with either waiting, X
		 * would have nothing more to say and nothing here would wake: before, the sleep
		 * was a second at most and hid it. */
		if (XEventsQueued(dpy, QueuedAfterFlush) > 0) continue;
		double wait = fmax(0, due - now());
		struct timeval tick = {(time_t)wait, (suseconds_t)((wait - (time_t)wait) * 1e6)};
		select(fd + 1, &rd, NULL, NULL, due < never ? &tick : NULL);
		last = now();
	}
}
