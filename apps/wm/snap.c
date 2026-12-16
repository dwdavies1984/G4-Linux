/* Snapping and tiling: a window dragged to an edge of the screen takes half of the work
 * area (between the menu bar and the Dock), a quarter in a corner, all of it at the top;
 * Command-Option and an arrow or U, I, J, K does the same by key. Two windows side by side
 * share the edge between them: dragging it resizes both.
 *
 * A snapped window keeps its region as fractions of its screen's work area (x0, y0, x1, y1
 * in c->sx0...). That's the record of which windows share edges, workspace by workspace
 * (with c->desktop): two windows share one where their fractions meet. Every window works
 * out an edge's pixel from the same fraction the same way, so a shared edge stays shared,
 * whatever the screen's size; when the menu bar or the Dock changes, they all follow.
 * Moving a window by hand, or resizing an edge it shares with no one, takes it out.
 *
 * Zooming (the green light, the top edge, Command-Option-Up) is the EWMH's maximised
 * state, as before. The size a window had before it was snapped or zoomed is kept in
 * c->saved, for dragging it away or Command-Option-Down. */
#include "wm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <cairo-xlib.h>
#include <X11/extensions/shape.h>

#define EDGE_ZONE 6          /* pixels from a screen's edge where a drag snaps */
#define CORNER_ZONE 40       /* ...and how far along it a corner reaches */
#define FADE_IN_MS 90
#define FADE_OUT_MS 110
#define PREVIEW_RADIUS 10

/* ---- Regions ---- */

static void region_of(int target, int step, double f[4])
{
	static const double third = 1.0 / 3, two_thirds = 2.0 / 3;
	double half_w[3] = {0.5, third, two_thirds};
	double w = half_w[CLAMP(step, 0, 2)];
	switch (target) {
	case SNAP_LEFT: f[0] = 0; f[1] = 0; f[2] = w; f[3] = 1; break;
	case SNAP_RIGHT: f[0] = 1 - w; f[1] = 0; f[2] = 1; f[3] = 1; break;
	case SNAP_TL: f[0] = 0; f[1] = 0; f[2] = 0.5; f[3] = 0.5; break;
	case SNAP_TR: f[0] = 0.5; f[1] = 0; f[2] = 1; f[3] = 0.5; break;
	case SNAP_BL: f[0] = 0; f[1] = 0.5; f[2] = 0.5; f[3] = 1; break;
	case SNAP_BR: f[0] = 0.5; f[1] = 0.5; f[2] = 1; f[3] = 1; break;
	default: f[0] = 0; f[1] = 0; f[2] = 1; f[3] = 1; break;
	}
	/* (1 - 1/3 is exactly what 2/3 is, as doubles go: right thirds meet left ones.) */
	if (target == SNAP_RIGHT && step == 1) f[0] = two_thirds;
	if (target == SNAP_RIGHT && step == 2) f[0] = third;
}

/* The pixel a fraction of the work area falls on: the same for every window using it. */
static int at(int base, int len, double f)
{
	return base + (int)floor(f * len + 0.5);
}

static Rect region_rect(Rect wa, double x0, double y0, double x1, double y1)
{
	int l = at(wa.x, wa.w, x0), r = at(wa.x, wa.w, x1), t = at(wa.y, wa.h, y0), b = at(wa.y, wa.h, y1);
	return (Rect){l, t, r - l, b - t};
}

static bool same(double a, double b)
{
	return fabs(a - b) < 1e-9;
}

/* Snapped or not: tiles have square corners, so the frame changes with it. */
void snap_set(Client *c, int snap)
{
	bool was = c->snap != SNAP_NONE;
	c->snap = snap;
	if (was != (snap != SNAP_NONE) && !c->managing)
		frame_update_corners(c);
}

bool snappable(Client *c)
{
	if (c->fullscreen || c->managing)
		return false;
	return c->type == T_NORMAL || c->type == T_DIALOG || c->type == T_UTILITY || c->type == T_TOOLBAR;
}

/* Where a window goes in a region (its frame's top left, and its own size): as large as
 * the region, as far as the program allows (its steps: a terminal in whole characters,
 * the largest number that fits; its minimum and maximum; a fixed size stays). One smaller
 * is put against the edges of the screen the region is against (a terminal on the right
 * half, against the right; a dialog in a corner, in the corner); across a region the
 * whole height or width, one much smaller goes in the middle. One larger (its minimum)
 * stays on the screen if it can. */
static void fit_region(Client *c, Rect wa, Rect r, int *x, int *y, int *w, int *h)
{
	int cw = r.w + c->csd.l + c->csd.r - c->ext.l - c->ext.r;
	int ch = r.h + c->csd.t + c->csd.b - c->ext.t - c->ext.b;
	if (resizable(c)) {
		constrain_size(c, &cw, &ch, true);
	} else {
		cw = c->w;
		ch = c->h;
	}
	int vw = cw + c->ext.l + c->ext.r - c->csd.l - c->csd.r;
	int vh = ch + c->ext.t + c->ext.b - c->csd.t - c->csd.b;
	bool tl = r.x <= wa.x, tr = r.x + r.w >= wa.x + wa.w, tt = r.y <= wa.y, tb = r.y + r.h >= wa.y + wa.h;
	int vx, vy;
	if (tr && !tl)
		vx = r.x + r.w - vw;
	else if (tl && tr && 2 * vw <= r.w)
		vx = r.x + (r.w - vw) / 2;
	else
		vx = r.x;
	if (tb && !tt)
		vy = r.y + r.h - vh;
	else if (tt && tb && 2 * vh <= r.h)
		vy = r.y + (r.h - vh) / 2;
	else
		vy = r.y;
	/* Larger than the region (its minimum): on the work area, if it fits. */
	if (vw <= wa.w)
		vx = CLAMP(vx, wa.x, wa.x + wa.w - vw);
	else
		vx = wa.x;
	if (vh <= wa.h)
		vy = CLAMP(vy, wa.y, wa.y + wa.h - vh);
	else
		vy = wa.y;
	*x = vx - c->csd.l;
	*y = vy - c->csd.t;
	*w = cw;
	*h = ch;
}

/* Ask the compositor to glide the window from one place to the other: _G4_SNAP on the
 * frame, CARDINAL[8]: the frame's x, y, width and height before, then after, on the
 * root; set just before the frame is moved. (It changes each time, so each snap is a
 * PropertyNotify of its own.) */
static void glide_hint(Client *c, int x, int y, int w, int h)
{
	Rect f = frame_rect(c);
	long v[8] = {f.x, f.y, f.w, f.h, x, y, w + c->ext.l + c->ext.r, h + c->ext.t + c->ext.b};
	XChangeProperty(dpy, c->frame, A(G4_SNAP), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)v, 8);
}

static void put(Client *c, int x, int y, int w, int h, bool glide)
{
	if (glide && (x != c->x || y != c->y || w != c->w || h != c->h))
		glide_hint(c, x, y, w, h);
	move_resize(c, x, y, w, h);
	frame_update_grip(c);
}

/* The window in its region again (the work area changed, or an edge it shares moved). */
void snap_refit(Client *c, bool glide)
{
	if (!c->snap)
		return;
	Rect wa = workarea_of(monitor_of(c));
	int x, y, w, h;
	fit_region(c, wa, region_rect(wa, c->sx0, c->sy0, c->sx1, c->sy1), &x, &y, &w, &h);
	put(c, x, y, w, h, glide);
}

/* The size before: kept once, when it's first snapped or zoomed. */
static void keep_size(Client *c)
{
	if (!c->snap && !c->max_v && !c->max_h) {
		c->saved = (Rect){c->x, c->y, c->w, c->h};
		c->have_saved = true;
	}
}

/* Where a target would put the window, on a screen: its frame (for the preview). */
static Rect target_frame(Client *c, int target, int step, Rect mon)
{
	Rect wa = workarea_of(mon);
	int x, y, w, h;
	if (target == SNAP_FILL && resizable(c)) {
		fit_region(c, wa, wa, &x, &y, &w, &h);
	} else if (target == SNAP_FILL) {
		x = wa.x + (wa.w - (c->w + c->ext.l + c->ext.r)) / 2;
		y = wa.y + (wa.h - (c->h + c->ext.t + c->ext.b)) / 2;
		w = c->w;
		h = c->h;
	} else {
		double f[4];
		region_of(target, step, f);
		fit_region(c, wa, region_rect(wa, f[0], f[1], f[2], f[3]), &x, &y, &w, &h);
	}
	return (Rect){x, y, w + c->ext.l + c->ext.r, h + c->ext.t + c->ext.b};
}

/* Snap a window to a target on a screen (step: which width, for the halves). */
void snap_to_on(Client *c, int target, int step, Rect mon)
{
	if (!snappable(c))
		return;
	keep_size(c);
	if (target == SNAP_FILL) {
		/* Zoomed: as the green light does, the size before kept for coming back. */
		snap_set(c, SNAP_NONE);
		if (!resizable(c)) {
			Rect f = target_frame(c, target, 0, mon);
			put(c, f.x, f.y, c->w, c->h, true);
			return;
		}
		Rect wa = workarea_of(mon);
		int x, y, w, h;
		fit_region(c, wa, wa, &x, &y, &w, &h);
		c->max_v = c->max_h = true;
		put(c, x, y, w, h, true);
		set_net_state(c);
		frame_update_grip(c);
		debug("0x%lx zoomed (snapped to the top)", c->win);
		return;
	}
	double f[4];
	region_of(target, step, f);
	if (c->max_v || c->max_h) {
		c->max_v = c->max_h = false;
		set_net_state(c);
	}
	snap_set(c, target);
	c->snap_step = step;
	c->sx0 = f[0];
	c->sy0 = f[1];
	c->sx1 = f[2];
	c->sy1 = f[3];
	Rect wa = workarea_of(mon);
	int x, y, w, h;
	fit_region(c, wa, region_rect(wa, f[0], f[1], f[2], f[3]), &x, &y, &w, &h);
	put(c, x, y, w, h, true);
	debug("0x%lx snapped: %d (step %d) %dx%d+%d+%d", c->win, target, step, w, h, x, y);
}

void snap_to(Client *c, int target, int step)
{
	snap_to_on(c, target, step, monitor_of(c));
}

/* Out of the record (moved, or an edge resized, by hand): it keeps its size. */
void snap_forget(Client *c)
{
	if (c->snap)
		debug("0x%lx no longer snapped", c->win);
	snap_set(c, SNAP_NONE);
}

/* Back to the size before the snap or zoom, at the place it had then. */
void snap_restore(Client *c)
{
	if (!c->snap && !c->max_v && !c->max_h)
		return;
	snap_set(c, SNAP_NONE);
	bool was_max = c->max_v || c->max_h;
	c->max_v = c->max_h = false;
	if (c->have_saved) {
		put(c, c->saved.x, c->saved.y, c->saved.w, c->saved.h, true);
		c->have_saved = false;
		clamp_to_workarea(c);
	}
	if (was_max)
		set_net_state(c);
	frame_update_grip(c);
}

/* Taken hold of by the pointer at (px, py) while snapped or zoomed: back to its size
 * before, the pointer at the same place on it (across the title bar, as a fraction; down
 * it, as many pixels if in the title bar). */
void snap_unsnap_at(Client *c, int px, int py)
{
	if (!c->snap && !c->max_v && !c->max_h)
		return;
	snap_set(c, SNAP_NONE);
	bool was_max = c->max_v || c->max_h;
	c->max_v = c->max_h = false;
	if (was_max)
		set_net_state(c);
	if (!c->have_saved)
		return;
	Rect f = frame_rect(c);
	int nfw = c->saved.w + c->ext.l + c->ext.r, nfh = c->saved.h + c->ext.t + c->ext.b;
	double rx = f.w > 0 ? (double)(px - f.x) / f.w : 0.5;
	int x = px - (int)lround(rx * nfw), y;
	if (py - f.y < c->ext.t + c->csd.t || f.h <= 0)
		y = f.y;
	else
		y = py - (int)lround((double)(py - f.y) / f.h * nfh);
	c->have_saved = false;
	move_resize(c, x, y, c->saved.w, c->saved.h);
	frame_update_grip(c);
	debug("0x%lx unsnapped to %dx%d", c->win, c->saved.w, c->saved.h);
}

/* ---- By key ---- */

void snap_key(Client *c, int action)
{
	if (!c || !snappable(c))
		return;
	switch (action) {
	case SNAP_LEFT:
	case SNAP_RIGHT: {
		/* Again on the same side: a half, a third, two thirds, and round again. */
		int step = c->snap == action && c->snap_step >= 0 ? (c->snap_step + 1) % 3 : 0;
		snap_to(c, action, step);
		break;
	}
	case SNAP_FILL:
	case SNAP_TL:
	case SNAP_TR:
	case SNAP_BL:
	case SNAP_BR:
		snap_to(c, action, 0);
		break;
	case SNAP_RESTORE:
		snap_restore(c);
		break;
	case SNAP_CENTRE: {
		Rect wa = workarea_of(monitor_of(c));
		Rect f = frame_rect(c);
		int vw = f.w - c->csd.l - c->csd.r, vh = f.h - c->csd.t - c->csd.b;
		int x = wa.x + (wa.w - vw) / 2 - c->csd.l, y = wa.y + MAX(0, (wa.h - vh) / 2) - c->csd.t;
		snap_forget(c);
		if (c->max_v || c->max_h) {
			c->max_v = c->max_h = false;
			set_net_state(c);
		}
		put(c, x, y, c->w, c->h, true);
		break;
	}
	}
}

/* ---- A drag to an edge ---- */

static bool on_a_screen(int x, int y)
{
	Rect m = monitor_at(x, y);
	return x >= m.x && x < m.x + m.w && y >= m.y && y < m.y + m.h;
}

/* The target under the pointer during a drag: a screen's edge (not one another screen
 * continues past), its corners, or nothing. */
int snap_target_at(int x, int y, Rect *mon)
{
	Rect m = monitor_at(x, y);
	*mon = m;
	bool left = x < m.x + EDGE_ZONE && !on_a_screen(m.x - 1, y);
	bool right = x >= m.x + m.w - EDGE_ZONE && !on_a_screen(m.x + m.w, y);
	bool top = y < m.y + EDGE_ZONE && !on_a_screen(x, m.y - 1);
	bool bottom = y >= m.y + m.h - EDGE_ZONE && !on_a_screen(x, m.y + m.h);
	bool near_top = y < m.y + CORNER_ZONE, near_bottom = y >= m.y + m.h - CORNER_ZONE;
	bool near_left = x < m.x + CORNER_ZONE, near_right = x >= m.x + m.w - CORNER_ZONE;
	if ((left && near_top) || (top && near_left))
		return SNAP_TL;
	if ((right && near_top) || (top && near_right))
		return SNAP_TR;
	if ((left && near_bottom) || (bottom && near_left))
		return SNAP_BL;
	if ((right && near_bottom) || (bottom && near_right))
		return SNAP_BR;
	if (left)
		return SNAP_LEFT;
	if (right)
		return SNAP_RIGHT;
	if (top)
		return SNAP_FILL;
	return SNAP_NONE;
}

/* ---- The preview: where it will go ----
 * With the compositor: a see-through rounded rectangle of G4 Linux's blue, on a window
 * with an alpha channel, fading in and out. Without: a plain blue outline (X's shape). It
 * sits just below the window being dragged. */

static struct {
	Window win;
	bool argb;
	Visual *visual;
	Colormap cmap;
	int depth;
	Rect r;
	bool shown, leaving;
	double t0, alpha, from, drawn;   /* (drawn: when last drawn, for the fade's pace) */
	Client *below;
} pv;

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static bool compositor_running(void)
{
	char name[32];
	snprintf(name, sizeof name, "_NET_WM_CM_S%d", scr);
	return XGetSelectionOwner(dpy, XInternAtom(dpy, name, False)) != None;
}

static void preview_destroy(void)
{
	if (pv.win)
		XDestroyWindow(dpy, pv.win);
	if (pv.cmap)
		XFreeColormap(dpy, pv.cmap);
	pv.win = None;
	pv.cmap = None;
	pv.shown = pv.leaving = false;
	pv.below = NULL;
}

static void preview_make(bool argb)
{
	preview_destroy();
	XSetWindowAttributes a;
	memset(&a, 0, sizeof a);
	a.override_redirect = True;
	a.event_mask = ExposureMask;
	unsigned long mask = CWOverrideRedirect | CWEventMask | CWBorderPixel | CWBackPixel;
	XVisualInfo vi;
	if (argb && XMatchVisualInfo(dpy, scr, 32, TrueColor, &vi)) {
		pv.argb = true;
		pv.visual = vi.visual;
		pv.depth = 32;
		pv.cmap = XCreateColormap(dpy, root, vi.visual, AllocNone);
		a.colormap = pv.cmap;
		a.background_pixel = 0;          /* see-through, until drawn */
		mask |= CWColormap;
	} else {
		pv.argb = false;
		pv.visual = DefaultVisual(dpy, scr);
		pv.depth = DefaultDepth(dpy, scr);
		XColor xc = {.red = 0x0a0a, .green = 0x7878, .blue = 0xf0f0};
		a.background_pixel = XAllocColor(dpy, DefaultColormap(dpy, scr), &xc) ? xc.pixel : BlackPixel(dpy, scr);
	}
	a.border_pixel = 0;
	pv.win = XCreateWindow(dpy, root, 0, 0, 1, 1, 0, pv.depth, InputOutput, pv.visual, mask, &a);
	XStoreName(dpy, pv.win, "g4-wm snap preview");
}

static void preview_draw(void)
{
	if (!pv.win || !pv.argb || pv.r.w <= 0 || pv.r.h <= 0)
		return;
	cairo_surface_t *s = cairo_xlib_surface_create(dpy, pv.win, pv.visual, pv.r.w, pv.r.h);
	cairo_t *cr = cairo_create(s);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	double a = pv.alpha, in = 4, rr = PREVIEW_RADIUS, w = pv.r.w - 2 * in, h = pv.r.h - 2 * in;
	if (w > 2 * rr && h > 2 * rr) {
		cairo_new_sub_path(cr);
		cairo_arc(cr, in + w - rr, in + rr, rr, -M_PI / 2, 0);
		cairo_arc(cr, in + w - rr, in + h - rr, rr, 0, M_PI / 2);
		cairo_arc(cr, in + rr, in + h - rr, rr, M_PI / 2, M_PI);
		cairo_arc(cr, in + rr, in + rr, rr, M_PI, 1.5 * M_PI);
		cairo_close_path(cr);
		/* G4 Linux's blue (#0a78f0), about a third solid, and a lighter edge. */
		cairo_set_source_rgba(cr, 0x0a / 255.0, 0x78 / 255.0, 0xf0 / 255.0, 0.35 * a);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0x6c / 255.0, 0xb4 / 255.0, 0xff / 255.0, 0.85 * a);
		cairo_set_line_width(cr, 2);
		cairo_stroke(cr);
	}
	cairo_destroy(cr);
	cairo_surface_flush(s);
	cairo_surface_destroy(s);
}

/* The outline (no compositor): the window shaped to a frame three pixels wide. */
static void preview_outline(void)
{
	int b = 3, w = pv.r.w, h = pv.r.h;
	if (w <= 2 * b || h <= 2 * b) {
		XShapeCombineMask(dpy, pv.win, ShapeBounding, 0, 0, None, ShapeSet);
		return;
	}
	XRectangle r[4] = {
		{0, 0, (unsigned short)w, (unsigned short)b},
		{0, (short)(h - b), (unsigned short)w, (unsigned short)b},
		{0, (short)b, (unsigned short)b, (unsigned short)(h - 2 * b)},
		{(short)(w - b), (short)b, (unsigned short)b, (unsigned short)(h - 2 * b)},
	};
	XShapeCombineRectangles(dpy, pv.win, ShapeBounding, 0, 0, r, 4, ShapeSet, Unsorted);
	XShapeCombineRectangles(dpy, pv.win, ShapeInput, 0, 0, NULL, 0, ShapeSet, Unsorted);
}

void snap_preview_show(Client *c, Rect r)
{
	bool argb = compositor_running();
	if (!pv.win || pv.argb != argb)
		preview_make(argb);
	if (!pv.win)
		return;
	bool moved = r.x != pv.r.x || r.y != pv.r.y || r.w != pv.r.w || r.h != pv.r.h;
	pv.r = r;
	pv.below = c;
	XMoveResizeWindow(dpy, pv.win, r.x, r.y, MAX(1, r.w), MAX(1, r.h));
	if (!pv.argb) {
		preview_outline();
	} else {
		/* (Not even a click goes to it.) */
		XShapeCombineRectangles(dpy, pv.win, ShapeInput, 0, 0, NULL, 0, ShapeSet, Unsorted);
	}
	if (!pv.shown || pv.leaving) {
		/* Fading in from wherever it had got to. */
		pv.from = pv.shown ? pv.alpha : 0;
		pv.t0 = now_ms();
		pv.alpha = pv.argb ? pv.from : 1;
		pv.leaving = false;
		if (!pv.shown) {
			XWindowChanges ch = {.sibling = c->frame, .stack_mode = Below};
			XConfigureWindow(dpy, pv.win, CWSibling | CWStackMode, &ch);
			XMapWindow(dpy, pv.win);
		}
		pv.shown = true;
	}
	if (moved || pv.argb)
		preview_draw();
	dirty_stack = true;
}

void snap_preview_hide(void)
{
	if (!pv.shown || pv.leaving)
		return;
	if (!pv.argb) {
		XUnmapWindow(dpy, pv.win);
		pv.shown = false;
		pv.below = NULL;
		dirty_stack = true;
		return;
	}
	pv.leaving = true;
	pv.from = pv.alpha;
	pv.t0 = now_ms();
}

/* The fade, a step at a time: how long until the next step (-1: none due). */
long snap_wait_ms(void)
{
	if (!pv.shown || !pv.argb)
		return -1;
	if (!pv.leaving && pv.alpha >= 1)
		return -1;
	return 16;
}

void snap_timer(void)
{
	if (!pv.shown || !pv.argb || (!pv.leaving && pv.alpha >= 1))
		return;
	double now = now_ms();
	if (now - pv.drawn < 14)
		return;              /* (a step a frame at most, however many events come) */
	pv.drawn = now;
	double t = now - pv.t0;
	if (pv.leaving) {
		double p = CLAMP(t / FADE_OUT_MS, 0, 1);
		pv.alpha = pv.from * (1 - p);
		if (p >= 1) {
			XUnmapWindow(dpy, pv.win);
			pv.shown = pv.leaving = false;
			pv.below = NULL;
			dirty_stack = true;
			return;
		}
	} else if (pv.alpha < 1) {
		double p = CLAMP(t / FADE_IN_MS, 0, 1);
		pv.alpha = pv.from + (1 - pv.from) * p;
	} else {
		return;
	}
	preview_draw();
}

void snap_expose(XExposeEvent *e)
{
	if (pv.win && e->window == pv.win && e->count == 0)
		preview_draw();
}

/* The preview's window, if it's showing, and the window it goes just below (restack). */
Window snap_preview_below(Client **c)
{
	if (!pv.shown || !pv.below) {
		*c = NULL;
		return None;
	}
	*c = pv.below;
	return pv.win;
}

void snap_preview_forget(Client *c)
{
	if (pv.below == c) {
		if (pv.win)
			XUnmapWindow(dpy, pv.win);
		pv.shown = pv.leaving = false;
		pv.below = NULL;
	}
}

/* Where a window being dragged would go, for the preview (and the release). */
Rect snap_target_frame(Client *c, int target, Rect mon)
{
	return target_frame(c, target, 0, mon);
}

/* ---- Two windows sharing an edge: dragging it resizes both ---- */

#define MAX_LINE 32

typedef struct {
	Client *c;
	int side;                     /* 0: the line is its right (bottom) edge; 1: its left (top) */
} Member;

static struct {
	bool on;
	Rect wa;
	int edges;                    /* which of the window's edges are being dragged */
	double vf, hf;                /* the lines' fractions when the drag began */
	Member v[MAX_LINE], h[MAX_LINE];
	int nv, nh;
} split;

/* The snapped windows on the same workspace and screen as c that a line runs along. */
static int line_members(Client *c, bool vertical, double f, Rect mon, Member *out)
{
	int n = 0;
	for (Client *o = clients; o && n < MAX_LINE; o = o->next) {
		if (!o->snap || !o->visible || !resizable(o) || o->desktop != c->desktop || o->desktop == ALL_DESKTOPS)
			continue;
		Rect m = monitor_of(o);
		if (m.x != mon.x || m.y != mon.y || m.w != mon.w || m.h != mon.h)
			continue;
		double lo = vertical ? o->sx0 : o->sy0, hi = vertical ? o->sx1 : o->sy1;
		if (same(hi, f))
			out[n++] = (Member){o, 0};
		else if (same(lo, f))
			out[n++] = (Member){o, 1};
	}
	return n;
}

/* Is the line along this edge of c shared: someone on the other side of it, beside c? */
static bool shared(Client *c, bool vertical, int side, Member *m, int n)
{
	for (int i = 0; i < n; i++) {
		Client *o = m[i].c;
		if (o == c || m[i].side == side)
			continue;
		if (vertical ? (o->sy0 < c->sy1 && c->sy0 < o->sy1) : (o->sx0 < c->sx1 && c->sx0 < o->sx1))
			return true;
	}
	return false;
}

/* A resize of a snapped window beginning: if every edge taken hold of is one it shares,
 * it's the shared edge that moves, for all the windows along it. */
bool split_begin(Client *c, int edges)
{
	split.on = false;
	if (!c->snap || !resizable(c) || !(edges & (E_LEFT | E_RIGHT | E_TOP | E_BOTTOM)))
		return false;
	Rect mon = monitor_of(c);
	split.wa = workarea_of(mon);
	split.nv = split.nh = 0;
	split.edges = edges;
	if (edges & (E_LEFT | E_RIGHT)) {
		int side = edges & E_RIGHT ? 0 : 1;
		split.vf = side == 0 ? c->sx1 : c->sx0;
		split.nv = line_members(c, true, split.vf, mon, split.v);
		if (!shared(c, true, side, split.v, split.nv))
			return false;
	}
	if (edges & (E_TOP | E_BOTTOM)) {
		int side = edges & E_BOTTOM ? 0 : 1;
		split.hf = side == 0 ? c->sy1 : c->sy0;
		split.nh = line_members(c, false, split.hf, mon, split.h);
		if (!shared(c, false, side, split.h, split.nh))
			return false;
	}
	split.on = true;
	debug("0x%lx: dragging a shared edge (%d and %d windows along it)", c->win, split.nv, split.nh);
	return true;
}

/* The smallest a window can be across (its frame), as a fraction of len. */
static double min_frac(Client *c, bool vertical, int len)
{
	int w = 1, h = 1;
	constrain_size(c, &w, &h, true);
	int px = vertical ? w + c->ext.l + c->ext.r - c->csd.l - c->csd.r : h + c->ext.t + c->ext.b - c->csd.t - c->csd.b;
	return len > 0 ? (double)px / len : 0;
}

static double move_line(Member *m, int n, bool vertical, double f0, int delta)
{
	int len = vertical ? split.wa.w : split.wa.h;
	if (len <= 0)
		return f0;
	double f = f0 + (double)delta / len;
	/* Every window along it keeps at least its minimum. */
	for (int i = 0; i < n; i++) {
		Client *o = m[i].c;
		double lo = vertical ? o->sx0 : o->sy0, hi = vertical ? o->sx1 : o->sy1, mf = min_frac(o, vertical, len);
		if (m[i].side == 0)
			f = MAX(f, lo + mf);
		else
			f = MIN(f, hi - mf);
	}
	f = CLAMP(f, 0.02, 0.98);
	/* On a whole pixel, so every window works the edge out the same. */
	f = floor(f * len + 0.5) / len;
	for (int i = 0; i < n; i++) {
		Client *o = m[i].c;
		if (vertical) {
			if (m[i].side == 0) o->sx1 = f; else o->sx0 = f;
		} else {
			if (m[i].side == 0) o->sy1 = f; else o->sy0 = f;
		}
		o->snap_step = -1;          /* (no longer a half or a third) */
	}
	return f;
}

void split_motion(int dx, int dy)
{
	if (!split.on)
		return;
	if (split.nv)
		move_line(split.v, split.nv, true, split.vf, dx);
	if (split.nh)
		move_line(split.h, split.nh, false, split.hf, dy);
	for (int i = 0; i < split.nv; i++)
		snap_refit(split.v[i].c, false);
	for (int i = 0; i < split.nh; i++)
		snap_refit(split.h[i].c, false);
}

bool split_active(void)
{
	return split.on;
}

void split_end(void)
{
	split.on = false;
	split.nv = split.nh = 0;
}

void split_forget(Client *c)
{
	if (!split.on)
		return;
	for (int i = 0; i < split.nv; i++)
		if (split.v[i].c == c)
			split.v[i] = split.v[--split.nv];
	for (int i = 0; i < split.nh; i++)
		if (split.h[i].c == c)
			split.h[i] = split.h[--split.nh];
}

/* ---- Kept across a restart ----
 * Starting afresh (SIGHUP, a new build) or handing over, each window keeps its snap and
 * its size from before in _G4_WM_SNAP (INTEGER[11]: snap, step + 1, the region's four
 * fractions in millionths, whether a size is kept, and that size's x, y, width, height),
 * which the next g4-wm reads as it takes the window back, and removes. */
void snap_save(Client *c)
{
	if (!c->snap && !c->have_saved) {
		XDeleteProperty(dpy, c->win, A(G4_WM_SNAP));
		return;
	}
	long v[11] = {c->snap, c->snap_step + 1, lround(c->sx0 * 1e6), lround(c->sy0 * 1e6), lround(c->sx1 * 1e6),
		      lround(c->sy1 * 1e6), c->have_saved, c->saved.x, c->saved.y, c->saved.w, c->saved.h};
	XChangeProperty(dpy, c->win, A(G4_WM_SNAP), XA_INTEGER, 32, PropModeReplace, (unsigned char *)v, 11);
}

void snap_load(Client *c)
{
	unsigned long n;
	long *v = get_cardinals(c->win, A(G4_WM_SNAP), XA_INTEGER, &n, 11);
	if (!v)
		return;
	if (n == 11 && v[0] >= SNAP_NONE && v[0] <= SNAP_BR && v[0] != SNAP_FILL) {
		double f[4];
		for (int i = 0; i < 4; i++)
			f[i] = CLAMP(v[2 + i], 0, 1000000) / 1e6;
		if (v[0] == SNAP_NONE || (f[0] < f[2] && f[1] < f[3])) {
			c->snap = (int)v[0];
			c->snap_step = (int)CLAMP(v[1] - 1, -1, 2);
			c->sx0 = f[0];
			c->sy0 = f[1];
			c->sx1 = f[2];
			c->sy1 = f[3];
		}
		if (v[6] && v[9] > 0 && v[10] > 0) {
			c->saved = (Rect){(int)v[7], (int)v[8], (int)CLAMP(v[9], 1, 32767), (int)CLAMP(v[10], 1, 32767)};
			c->have_saved = true;
		}
	}
	XFree(v);
	XDeleteProperty(dpy, c->win, A(G4_WM_SNAP));
}
