/* SPDX-License-Identifier: GPL-2.0-or-later */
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
	if (!snap)
		c->squeeze_w = c->squeeze_h = false;
	if (was != (snap != SNAP_NONE) && !c->managing)
		frame_update_corners(c);
}

bool snappable(Client *c)
{
	if (c->fullscreen || c->managing)
		return false;
	return c->type == T_NORMAL || c->type == T_DIALOG || c->type == T_UTILITY || c->type == T_TOOLBAR;
}

/* Where a window goes in a region (its frame's top left, and its own size): exactly the
 * region, as Split View's windows fill theirs, its resize steps ignored (a terminal pads
 * what's over a whole character), within its maximum, and its minimum unless the layout
 * had to squeeze it (c->squeeze_w, _h: two minimums that don't fit side by side). A fixed
 * size stays. One smaller is put against the edges of the screen the region is against
 * (a dialog in a corner, in the corner); across a region the whole height or width, one
 * much smaller goes in the middle. One larger (its minimum) stays on the screen if it can. */
static void fit_region(Client *c, Rect wa, Rect r, int *x, int *y, int *w, int *h)
{
	int cw = r.w + c->csd.l + c->csd.r - c->ext.l - c->ext.r;
	int ch = r.h + c->csd.t + c->csd.b - c->ext.t - c->ext.b;
	if (resizable(c)) {
		int mw = 1, mh = 1;
		constrain_size(c, &mw, &mh, false);
		if (!c->squeeze_w)
			cw = MAX(cw, mw);
		if (!c->squeeze_h)
			ch = MAX(ch, mh);
		if (c->max_width)
			cw = MIN(cw, c->max_width);
		if (c->max_height)
			ch = MIN(ch, c->max_height);
		cw = MAX(cw, 1);
		ch = MAX(ch, 1);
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

/* ---- The tiles at a place (a workspace's screen): lines where both sides fit ----
 * A line is a fraction two or more tiles' edges are on. Where tiles face each other
 * across it, it goes where every one of them can be its size: no tile under another and
 * none short of its neighbour. Its minimum and maximum say where it can go (a fixed size
 * both); if they can't all be met, the newest snapped window's are, and the others are
 * squeezed below their minimum. An edge facing no one is the window's own: it goes where
 * the window can be (a window whose minimum is more than half takes more than half, and
 * a window snapped beside it later fills what's left). */

#define MAX_TILES 64
#define EPS 1e-9

static unsigned long snap_counter;

static bool same_rect(Rect a, Rect b)
{
	return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

/* The snapped windows on a workspace's screen (minimised ones aren't on it). */
static int tiles_at(unsigned long desk, Rect mon, Client *also, Client **out)
{
	int n = 0;
	for (Client *o = clients; o && n < MAX_TILES; o = o->next) {
		/* (Full screen, it's out of the tiling until it's back: refit re-tiles it.) */
		if (!o->snap || o->minimised || o->fullscreen || o->desktop == ALL_DESKTOPS || o->desktop != desk)
			continue;
		if (o != also && !same_rect(monitor_of(o), mon))
			continue;
		out[n++] = o;
	}
	return n;
}

static double *lo_of(Client *c, bool v) { return v ? &c->sx0 : &c->sy0; }
static double *hi_of(Client *c, bool v) { return v ? &c->sx1 : &c->sy1; }

/* Does a tile face a region (f: x0, y0, x1, y1) across a line of this axis: do they
 * overlap along the other one? */
static bool facing_span(Client *o, const double f[4], bool v)
{
	return v ? (o->sy0 < f[3] - EPS && f[1] < o->sy1 - EPS) : (o->sx0 < f[2] - EPS && f[0] < o->sx1 - EPS);
}

static bool facing(Client *a, Client *b, bool v)
{
	double f[4] = {b->sx0, b->sy0, b->sx1, b->sy1};
	return facing_span(a, f, v);
}

/* How small and how large a window's frame can be across (the program's minimum and
 * maximum, no steps; a fixed size both), in pixels. */
static void frame_range(Client *c, bool v, int *mn, int *mx)
{
	int e = v ? c->ext.l + c->ext.r - c->csd.l - c->csd.r : c->ext.t + c->ext.b - c->csd.t - c->csd.b;
	if (!resizable(c)) {
		*mn = *mx = (v ? c->w : c->h) + e;
		return;
	}
	int w = 1, h = 1;
	constrain_size(c, &w, &h, false);
	*mn = (v ? w : h) + e;
	/* (Never so small its title bar's lights wouldn't fit, as for resizing by hand.) */
	if (c->decorated)
		*mn = MAX(*mn, v ? 100 : TITLE_H + 20);
	int m = v ? c->max_width : c->max_height;
	*mx = m ? m + e : 1 << 20;
	*mx = MAX(*mx, *mn);
}

static double on_pixel(double f, int len)
{
	return len > 0 ? floor(f * len + 0.5) / len : f;
}

/* Where a line may go for one tile on it (side 0: the line is its right or bottom edge). */
static void line_range(Client *c, bool v, int side, int len, double *lo, double *hi)
{
	int mn, mx;
	frame_range(c, v, &mn, &mx);
	if (side == 0) {
		*lo = *lo_of(c, v) + (double)mn / len;
		*hi = *lo_of(c, v) + (double)mx / len;
	} else {
		*lo = *hi_of(c, v) - (double)mx / len;
		*hi = *hi_of(c, v) - (double)mn / len;
	}
}

static void tidy_axis(Client **t, int n, bool v, int len)
{
	if (len <= 0)
		return;
	double fs[2 * MAX_TILES];
	int nf = 0;
	for (int i = 0; i < n; i++) {
		double e[2] = {*lo_of(t[i], v), *hi_of(t[i], v)};
		for (int k = 0; k < 2; k++) {
			bool seen = e[k] <= EPS || e[k] >= 1 - EPS;
			for (int j = 0; j < nf && !seen; j++)
				seen = same(fs[j], e[k]);
			if (!seen)
				fs[nf++] = e[k];
		}
	}
	for (int j = 0; j < nf; j++) {
		double f = fs[j];
		Client *s0[MAX_TILES], *s1[MAX_TILES];
		int n0 = 0, n1 = 0;
		for (int i = 0; i < n; i++) {
			if (same(*hi_of(t[i], v), f))
				s0[n0++] = t[i];
			else if (same(*lo_of(t[i], v), f))
				s1[n1++] = t[i];
		}
		bool shared_line = false;
		for (int a = 0; a < n0; a++)
			for (int b = 0; b < n1; b++)
				shared_line |= facing(s0[a], s1[b], v);
		double lo, hi;
		if (shared_line) {
			double A = 1.0 / len, B = 1 - 1.0 / len;
			Client *newest = NULL;
			int newest_side = 0;
			for (int a = 0; a < n0 + n1; a++) {
				Client *c = a < n0 ? s0[a] : s1[a - n0];
				line_range(c, v, a < n0 ? 0 : 1, len, &lo, &hi);
				A = MAX(A, lo);
				B = MIN(B, hi);
				if (!newest || c->snap_serial > newest->snap_serial) {
					newest = c;
					newest_side = a < n0 ? 0 : 1;
				}
			}
			double g;
			if (A <= B + EPS) {
				g = CLAMP(f, A, B);
			} else {
				/* They can't all fit: the newest can, the others are squeezed. */
				line_range(newest, v, newest_side, len, &lo, &hi);
				g = CLAMP(f, lo, hi);
			}
			/* (Moved only if it must: a half or a third stays one, for cycling.) */
			if (!same(g, f))
				g = CLAMP(on_pixel(g, len), 1.0 / len, 1 - 1.0 / len);
			if (!same(g, f)) {
				for (int a = 0; a < n0; a++) {
					*hi_of(s0[a], v) = g;
					s0[a]->snap_step = -1;
				}
				for (int b = 0; b < n1; b++) {
					*lo_of(s1[b], v) = g;
					s1[b]->snap_step = -1;
				}
			}
		} else {
			/* Facing no one: each window's edge goes where the window can be. */
			for (int a = 0; a < n0; a++) {
				line_range(s0[a], v, 0, len, &lo, &hi);
				double g = CLAMP(f, lo, MIN(hi, 1.0));
				if (!same(g, f))
					g = on_pixel(g, len);
				if (!same(g, f) && g > *lo_of(s0[a], v)) {
					*hi_of(s0[a], v) = MIN(g, 1.0);
					s0[a]->snap_step = -1;
				}
			}
			for (int b = 0; b < n1; b++) {
				line_range(s1[b], v, 1, len, &lo, &hi);
				double g = CLAMP(f, MAX(lo, 0.0), hi);
				if (!same(g, f))
					g = on_pixel(g, len);
				if (!same(g, f) && g < *hi_of(s1[b], v)) {
					*lo_of(s1[b], v) = MAX(g, 0.0);
					s1[b]->snap_step = -1;
				}
			}
		}
	}
}

/* A tile in its region, exactly (squeezed if its minimum is more than it's been given). */
static void apply_tile(Client *c, Rect wa, bool glide)
{
	Rect r = region_rect(wa, c->sx0, c->sy0, c->sx1, c->sy1);
	int mn, mx, x, y, w, h;
	frame_range(c, true, &mn, &mx);
	c->squeeze_w = resizable(c) && r.w < mn;
	frame_range(c, false, &mn, &mx);
	c->squeeze_h = resizable(c) && r.h < mn;
	fit_region(c, wa, r, &x, &y, &w, &h);
	put(c, x, y, w, h, glide);
}

/* Every tile at a place where it should be, its lines settled. */
static void tidy_place(unsigned long desk, Rect mon, Client *also, Client *glide)
{
	Client *t[MAX_TILES];
	int n = tiles_at(desk, mon, also, t);
	Rect wa = workarea_of(mon);
	for (int pass = 0; pass < 3; pass++) {
		tidy_axis(t, n, true, wa.w);
		tidy_axis(t, n, false, wa.h);
	}
	for (int i = 0; i < n; i++)
		apply_tile(t[i], wa, t[i] == glide);
	dirty_stack = true;          /* (the seams follow, after the restack) */
}

/* The window's place tidied again (the work area or its size hints changed, it came
 * back from the Dock, it moved to another workspace). */
static bool plan_beside(Client *c, double f[4], Rect mon, bool move);

/* Fitted to its tile again (its hints changed; or it's back in the tiling, from full
 * screen, the Dock or another workspace: then it fills what's left beside the others,
 * as they may have changed while it was away). */
void snap_refit(Client *c, bool glide)
{
	if (!c->snap || c->minimised || c->fullscreen)
		return;
	Rect mon = monitor_of(c);
	double f[4] = {c->sx0, c->sy0, c->sx1, c->sy1};
	if (c->snap != SNAP_FILL && plan_beside(c, f, mon, false)) {
		c->sx0 = f[0];
		c->sy0 = f[1];
		c->sx1 = f[2];
		c->sy1 = f[3];
		c->snap_step = -1;
	}
	tidy_place(c->desktop, mon, c, glide ? c : NULL);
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
		plan_beside(c, f, mon, false);
		fit_region(c, wa, region_rect(wa, f[0], f[1], f[2], f[3]), &x, &y, &w, &h);
	}
	return (Rect){x, y, w + c->ext.l + c->ext.r, h + c->ext.t + c->ext.b};
}

/* A region (f) for a window snapped beside tiles already at the place: each of its inner
 * edges goes to theirs, so it fills what's left (a window snapped to the free side of a
 * Terminal on two thirds takes the third). If the window was a tile and that edge was one
 * it shared, its neighbours follow it instead (a half going to a third takes the
 * neighbour from a half to two thirds), when move is set. True if f changed. */
static bool plan_beside(Client *c, double f[4], Rect mon, bool move)
{
	Client *t[MAX_TILES];
	int n = tiles_at(c->desktop, mon, NULL, t);
	bool was = c->snap && !c->minimised && same_rect(monitor_of(c), mon);
	double old[4] = {c->sx0, c->sy0, c->sx1, c->sy1}, start[4] = {f[0], f[1], f[2], f[3]};
	for (int k = 0; k < 4; k++) {
		if (f[k] <= EPS || f[k] >= 1 - EPS)
			continue;            /* on the work area's own edge */
		bool v = k == 0 || k == 2, high = k >= 2;
		bool moved = false;
		for (int i = 0; was && move && i < n; i++) {
			Client *o = t[i];
			if (o == c)
				continue;
			double *e = high ? lo_of(o, v) : hi_of(o, v);
			if (same(*e, old[k]) && facing_span(o, old, v)) {
				*e = f[k];
				o->snap_step = -1;
				moved = true;
			}
		}
		if (moved)
			continue;
		double lo_f = v ? f[0] : f[1], hi_f = v ? f[2] : f[3], best = high ? 2 : -1;
		for (int i = 0; i < n; i++) {
			Client *o = t[i];
			if (o == c || !facing_span(o, f, v))
				continue;
			double olo = *lo_of(o, v), ohi = *hi_of(o, v);
			if (high && olo > lo_f + EPS && ohi > hi_f - EPS)
				best = MIN(best, olo);
			if (!high && ohi < hi_f - EPS && olo < lo_f + EPS)
				best = MAX(best, ohi);
		}
		if (high && best <= 1 && best > lo_f + 0.05)
			f[k] = best;
		if (!high && best >= 0 && best < hi_f - 0.05)
			f[k] = best;
	}
	return memcmp(start, f, sizeof start) != 0;
}

/* Its tile, on the workspace it's on now (moved there by a pager, or with its workspace
 * gone): does it fit among the tiles there? It fills what's left beside them (as a
 * window snapped there would); then it mustn't overlap any of them, and must have room
 * for its minimum size. A window zoomed by snapping (all the work area) always fits. */
bool snap_fits(Client *c)
{
	if (!c->snap || c->snap == SNAP_FILL)
		return true;
	Rect mon = monitor_of(c), wa = workarea_of(mon);
	double f[4] = {c->sx0, c->sy0, c->sx1, c->sy1};
	plan_beside(c, f, mon, false);
	Client *t[MAX_TILES];
	int n = tiles_at(c->desktop, mon, NULL, t);
	for (int i = 0; i < n; i++) {
		Client *o = t[i];
		if (o == c)
			continue;
		if (o->sx0 < f[2] - EPS && f[0] < o->sx1 - EPS && o->sy0 < f[3] - EPS && f[1] < o->sy1 - EPS)
			return false;
	}
	int mn, mx;
	frame_range(c, true, &mn, &mx);
	if (at(wa.x, wa.w, f[2]) - at(wa.x, wa.w, f[0]) < mn)
		return false;
	frame_range(c, false, &mn, &mx);
	if (at(wa.y, wa.h, f[3]) - at(wa.y, wa.h, f[1]) < mn)
		return false;
	return true;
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
	bool adopted = plan_beside(c, f, mon, true);
	snap_set(c, target);
	c->snap_step = adopted ? -1 : step;
	c->snap_serial = ++snap_counter;
	c->sx0 = f[0];
	c->sy0 = f[1];
	c->sx1 = f[2];
	c->sy1 = f[3];
	tidy_place(c->desktop, mon, c, c);
	debug("0x%lx snapped: %d (step %d) %dx%d+%d+%d", c->win, target, step, c->w, c->h, c->x, c->y);
	/* A half, the other empty: the workspace's other windows offered for it. */
	assist_offer(c, target, mon);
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
		a.background_pixel = screen_pixel(look.accent);    /* (the outline: the accent) */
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
		/* The accent (Settings' choice), about a third solid, and a lighter edge. */
		rgba(cr, look.accent, 0.35 * a);
		cairo_fill_preserve(cr);
		rgba(cr, look.accent_light, 0.85 * a);
		cairo_set_line_width(cr, 2);
		cairo_stroke(cr);
	}
	cairo_destroy(cr);
	cairo_surface_flush(s);
	cairo_surface_destroy(s);
}

/* Light or Dark, or the accent, changed: the preview in the new colour (made again next
 * time, if it isn't showing). */
void snap_restyle(void)
{
	if (!pv.win)
		return;
	if (!pv.shown) {
		preview_destroy();
		return;
	}
	if (pv.argb) {
		preview_draw();
	} else {
		XSetWindowBackground(dpy, pv.win, screen_pixel(look.accent));
		XClearWindow(dpy, pv.win);
	}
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
		if (!o->snap || o->minimised || o->fullscreen || o->desktop != c->desktop || o->desktop == ALL_DESKTOPS)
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
	if (!c->snap || c->minimised || c->fullscreen || !resizable(c) || !(edges & (E_LEFT | E_RIGHT | E_TOP | E_BOTTOM)))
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

/* The line moved by the pointer: as far as every window along it can be its size (no
 * steps; a fixed size holds it). If they can't all be (squeezed already), it stays. */
static void move_line(Member *m, int n, bool vertical, double f0, int delta)
{
	int len = vertical ? split.wa.w : split.wa.h;
	if (len <= 0)
		return;
	double f = f0 + (double)delta / len, A = 0.02, B = 0.98, lo, hi;
	for (int i = 0; i < n; i++) {
		line_range(m[i].c, vertical, m[i].side, len, &lo, &hi);
		A = MAX(A, lo);
		B = MIN(B, hi);
	}
	if (A > B + EPS)
		return;
	f = on_pixel(CLAMP(f, A, B), len);
	for (int i = 0; i < n; i++) {
		Client *o = m[i].c;
		if (vertical) {
			if (m[i].side == 0) o->sx1 = f; else o->sx0 = f;
		} else {
			if (m[i].side == 0) o->sy1 = f; else o->sy0 = f;
		}
		o->snap_step = -1;          /* (no longer a half or a third) */
	}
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
		apply_tile(split.v[i].c, split.wa, false);
	for (int i = 0; i < split.nh; i++)
		apply_tile(split.h[i].c, split.wa, false);
	seams_update();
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

/* ---- Seams: where tiles meet, a strip across the line to take hold of ----
 * Ten pixels wide, straddling it, with the column (or row) resize pointer, just above the
 * higher of the tiles there: easy to find, whichever is in front. Taking hold of it moves
 * the line, as dragging either window's edge does. Only on the workspace shown. */

#define MAX_SEAMS 16
#define SEAM 10

static struct {
	Window w;
	bool shown;
	Client *a;              /* the tile whose edge it drags (resizable) */
	int edges;
} seams[MAX_SEAMS];

static void seam_put(int i, Rect r, bool vertical, Client *a, int edges, Client *top)
{
	if (!seams[i].w) {
		XSetWindowAttributes at;
		memset(&at, 0, sizeof at);
		at.override_redirect = True;
		at.event_mask = ButtonPressMask;
		seams[i].w = XCreateWindow(dpy, root, r.x, r.y, 1, 1, 0, 0, InputOnly, CopyFromParent,
					   CWOverrideRedirect | CWEventMask, &at);
		XStoreName(dpy, seams[i].w, "g4-wm seam");
	}
	XDefineCursor(dpy, seams[i].w, vertical ? cur_col : cur_row);
	XMoveResizeWindow(dpy, seams[i].w, r.x, r.y, MAX(1, r.w), MAX(1, r.h));
	XWindowChanges ch = {.sibling = top->frame, .stack_mode = Above};
	XConfigureWindow(dpy, seams[i].w, CWSibling | CWStackMode, &ch);
	if (!seams[i].shown)
		XMapWindow(dpy, seams[i].w);
	seams[i].shown = true;
	seams[i].a = a;
	seams[i].edges = edges;
}

/* Where the seams go now (after each restack, and as a line is dragged). */
void seams_update(void)
{
	int used = 0;
	Rect *mons;
	int nm = monitor_list(&mons);
	Client **order;
	int no = stacking_order(&order);
	for (int m = 0; m < nm && used < MAX_SEAMS; m++) {
		Client *t[MAX_TILES];
		int n = tiles_at(cur_desktop, mons[m], NULL, t), k = 0;
		for (int i = 0; i < n; i++)
			if (t[i]->visible)
				t[k++] = t[i];
		n = k;
		Rect wa = workarea_of(mons[m]);
		for (int axis = 0; axis < 2; axis++) {
			bool v = axis == 0;
			double fs[2 * MAX_TILES];
			int nf = 0;
			for (int i = 0; i < n; i++) {
				double e = *hi_of(t[i], v);
				bool seen = e >= 1 - EPS;
				for (int j = 0; j < nf && !seen; j++)
					seen = same(fs[j], e);
				if (!seen)
					fs[nf++] = e;
			}
			for (int j = 0; j < nf && used < MAX_SEAMS; j++) {
				double f = fs[j], s_lo = 2, s_hi = -1;
				Client *a = NULL, *top = NULL;
				int edges = 0, top_at = -1;
				for (int x = 0; x < n; x++) {
					if (!same(*hi_of(t[x], v), f))
						continue;
					for (int y = 0; y < n; y++) {
						if (!same(*lo_of(t[y], v), f) || !facing(t[x], t[y], v))
							continue;
						double o_lo = MAX(v ? t[x]->sy0 : t[x]->sx0, v ? t[y]->sy0 : t[y]->sx0);
						double o_hi = MIN(v ? t[x]->sy1 : t[x]->sx1, v ? t[y]->sy1 : t[y]->sx1);
						s_lo = MIN(s_lo, o_lo);
						s_hi = MAX(s_hi, o_hi);
						if (!a && resizable(t[x])) {
							a = t[x];
							edges = v ? E_RIGHT : E_BOTTOM;
						}
						if (!a && resizable(t[y])) {
							a = t[y];
							edges = v ? E_LEFT : E_TOP;
						}
						for (int z = 0; z < no; z++)
							if ((order[z] == t[x] || order[z] == t[y]) && z > top_at) {
								top_at = z;
								top = order[z];
							}
					}
				}
				if (!a || !top || s_hi <= s_lo)
					continue;
				Rect r;
				if (v) {
					int x = at(wa.x, wa.w, f), y0 = at(wa.y, wa.h, s_lo), y1 = at(wa.y, wa.h, s_hi);
					r = (Rect){x - SEAM / 2, y0, SEAM, y1 - y0};
				} else {
					int y = at(wa.y, wa.h, f), x0 = at(wa.x, wa.w, s_lo), x1 = at(wa.x, wa.w, s_hi);
					r = (Rect){x0, y - SEAM / 2, x1 - x0, SEAM};
				}
				seam_put(used++, r, v, a, edges, top);
			}
		}
	}
	for (int i = used; i < MAX_SEAMS; i++)
		if (seams[i].shown) {
			XUnmapWindow(dpy, seams[i].w);
			seams[i].shown = false;
			seams[i].a = NULL;
		}
}

/* A press on a seam: the line taken hold of. */
bool seam_press(XButtonEvent *e)
{
	for (int i = 0; i < MAX_SEAMS; i++)
		if (seams[i].w && e->window == seams[i].w) {
			if (e->button == Button1 && seams[i].shown && seams[i].a)
				start_drag(seams[i].a, seams[i].edges, false, e->x_root, e->y_root, Button1);
			return true;
		}
	return false;
}

void seams_forget(Client *c)
{
	for (int i = 0; i < MAX_SEAMS; i++)
		if (seams[i].a == c) {
			seams[i].a = NULL;
			dirty_stack = true;
		}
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
