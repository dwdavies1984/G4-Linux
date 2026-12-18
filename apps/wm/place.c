/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Screens, the work area, and where new windows go.
 *
 * The work area is a screen less what the menu bar and Dock reserve (their
 * _NET_WM_STRUT_PARTIAL). New windows go in the middle of it, a little above centre as
 * the Mac puts them, each one that would land on another stepping down and right;
 * dialogs go in the middle of their window; and nothing new goes under the menu bar or
 * the Dock. */
#include "wm.h"

#include <stdlib.h>
#include <X11/extensions/Xinerama.h>

static Rect *mons;
static int nmons;

void monitors_init(void)
{
	free(mons);
	mons = NULL;
	nmons = 0;
	if (has_xinerama && XineramaIsActive(dpy)) {
		int n = 0;
		XineramaScreenInfo *si = XineramaQueryScreens(dpy, &n);
		if (si && n > 0 && (mons = calloc(n, sizeof *mons))) {
			for (int i = 0; i < n; i++) {
				/* (A screen mirrored on another is one screen.) */
				bool seen = false;
				for (int j = 0; j < nmons; j++)
					seen |= mons[j].x == si[i].x_org && mons[j].y == si[i].y_org &&
						mons[j].w == si[i].width && mons[j].h == si[i].height;
				if (!seen && si[i].width > 0 && si[i].height > 0)
					mons[nmons++] = (Rect){si[i].x_org, si[i].y_org, si[i].width, si[i].height};
			}
		}
		if (si)
			XFree(si);
	}
	if (!nmons) {
		free(mons);
		mons = malloc(sizeof *mons);
		if (!mons)
			return;
		mons[0] = (Rect){0, 0, sw, sh};
		nmons = 1;
	}
	debug("%d screen(s), the first %dx%d+%d+%d", nmons, mons[0].w, mons[0].h, mons[0].x, mons[0].y);
}

int monitor_list(Rect **out)
{
	if (!nmons)
		monitors_init();
	*out = mons;
	return nmons;
}

/* The screen a point is on (or the nearest one). */
Rect monitor_at(int x, int y)
{
	if (!nmons)
		return (Rect){0, 0, sw, sh};
	int best = 0;
	long best_d = -1;
	for (int i = 0; i < nmons; i++) {
		Rect m = mons[i];
		if (x >= m.x && x < m.x + m.w && y >= m.y && y < m.y + m.h)
			return m;
		long dx = x < m.x ? m.x - x : x >= m.x + m.w ? x - (m.x + m.w - 1) : 0;
		long dy = y < m.y ? m.y - y : y >= m.y + m.h ? y - (m.y + m.h - 1) : 0;
		if (best_d < 0 || dx * dx + dy * dy < best_d) {
			best_d = dx * dx + dy * dy;
			best = i;
		}
	}
	return mons[best];
}

Rect frame_rect(Client *c)
{
	return (Rect){c->x, c->y, c->w + c->ext.l + c->ext.r, c->h + c->ext.t + c->ext.b};
}

Rect monitor_of(Client *c)
{
	Rect f = frame_rect(c);
	return monitor_at(f.x + f.w / 2, f.y + f.h / 2);
}

/* A screen less the struts that reach into it. */
Rect workarea_of(Rect mon)
{
	int left = mon.x, right = mon.x + mon.w, top = mon.y, bottom = mon.y + mon.h;
	for (Client *c = clients; c; c = c->next) {
		if (!c->has_strut || c->minimised || !(c->sticky || c->desktop == cur_desktop || c->desktop == ALL_DESKTOPS))
			continue;
		const long *s = c->strut;
		/* Each strut reaches in from its edge of the whole screen, along its range. */
		if (s[0] > 0 && s[0] > mon.x && s[4] < mon.y + mon.h && s[5] >= mon.y)
			left = MAX(left, (int)s[0]);
		if (s[1] > 0 && sw - s[1] < mon.x + mon.w && s[6] < mon.y + mon.h && s[7] >= mon.y)
			right = MIN(right, sw - (int)s[1]);
		if (s[2] > 0 && s[2] > mon.y && s[8] < mon.x + mon.w && s[9] >= mon.x)
			top = MAX(top, (int)s[2]);
		if (s[3] > 0 && sh - s[3] < mon.y + mon.h && s[10] < mon.x + mon.w && s[11] >= mon.x)
			bottom = MIN(bottom, sh - (int)s[3]);
	}
	/* Struts that would leave almost nothing are mistakes: the whole screen instead. */
	if (right - left < 200 || bottom - top < 150)
		return mon;
	return (Rect){left, top, right - left, bottom - top};
}

/* Shrink to fit the area (as far as the program allows), then move it inside. The
 * part that counts is what shows: not a program's own invisible shadow. */
static void fit_inside(Client *c, Rect wa)
{
	int fw = c->w + c->ext.l + c->ext.r - c->csd.l - c->csd.r;
	int fh = c->h + c->ext.t + c->ext.b - c->csd.t - c->csd.b;
	if (fw > wa.w || fh > wa.h) {
		int w = c->w - MAX(0, fw - wa.w), h = c->h - MAX(0, fh - wa.h);
		constrain_size(c, &w, &h, true);
		c->w = w;
		c->h = h;
		fw = c->w + c->ext.l + c->ext.r - c->csd.l - c->csd.r;
		fh = c->h + c->ext.t + c->ext.b - c->csd.t - c->csd.b;
	}
	int vx = c->x + c->csd.l, vy = c->y + c->csd.t;
	vx = MAX(wa.x, MIN(vx, wa.x + wa.w - fw));
	vy = MAX(wa.y, MIN(vy, wa.y + wa.h - fh));
	c->x = vx - c->csd.l;
	c->y = vy - c->csd.t;
}

/* Would a window there hide another's title bar (its top left too close to another's)? */
static bool taken(Client *c, int x, int y)
{
	for (Client *o = clients; o; o = o->next)
		if (o != c && !o->managing && is_visible_here(o) && o->decorated && o->type != T_DOCK &&
		    o->type != T_DESKTOP && abs(o->x - x) < TITLE_H && abs(o->y - y) < TITLE_H)
			return true;
	return false;
}

/* Where a new window goes. Its size and frame are known; c->x, c->y hold where it
 * asked to be (its frame's top left). */
void place(Client *c)
{
	if (c->type == T_DOCK || c->type == T_DESKTOP || c->type == T_MENU || c->type == T_NOTIFICATION)
		return;                 /* exactly where they ask */
	Rect f = frame_rect(c);
	Client *o = owner_of(c);
	Rect mon;
	if (o && o->visible) {
		mon = monitor_of(o);
	} else {
		Window r, ch;
		int px = sw / 2, py = sh / 2, wx, wy;
		unsigned mask;
		XQueryPointer(dpy, root, &r, &ch, &px, &py, &wx, &wy, &mask);
		mon = monitor_at(px, py);
	}
	Rect wa = workarea_of(mon);

	if (c->type == T_SPLASH) {
		c->x = mon.x + (mon.w - f.w) / 2;
		c->y = mon.y + (mon.h - f.h) / 2;
		return;
	}
	if (o && o->visible) {
		/* A dialog: in the middle of its window. */
		Rect of = frame_rect(o);
		c->x = of.x + (of.w - f.w) / 2;
		c->y = of.y + (of.h - f.h) / 2;
	} else if (c->us_pos || (c->p_pos && (c->x != 0 || c->y != 0))) {
		/* Where it asked (the person asked, or the program knows best). */
	} else {
		/* In the middle, a little high, stepping down and right past windows there. */
		int x = wa.x + (wa.w - f.w) / 2, y = wa.y + MAX(0, (wa.h - f.h) / 3);
		for (int i = 0; i < 24 && taken(c, x, y); i++) {
			x += TITLE_H;
			y += TITLE_H;
			if (x + f.w > wa.x + wa.w || y + f.h > wa.y + wa.h) {
				x = wa.x + TITLE_H * (i % 4);
				y = wa.y;
			}
		}
		c->x = x;
		c->y = y;
	}
	fit_inside(c, wa);
}

/* Keep a framed window's title bar out from under the menu bar and on the screen, so
 * it can always be taken hold of. */
void clamp_to_workarea(Client *c)
{
	if (!c->decorated || c->fullscreen || c->type == T_DOCK || c->type == T_DESKTOP)
		return;
	Rect f = frame_rect(c);
	Rect wa = workarea_of(monitor_of(c));
	int x = c->x, y = c->y;
	if (y < wa.y)
		y = wa.y;
	if (y > wa.y + wa.h - TITLE_H)
		y = MAX(wa.y, wa.y + wa.h - TITLE_H);
	if (x + f.w < wa.x + 60)
		x = wa.x + 60 - f.w;
	if (x > wa.x + wa.w - 60)
		x = wa.x + wa.w - 60;
	if (x != c->x || y != c->y)
		move_resize(c, x, y, c->w, c->h);
}

/* The screen has changed size: a window that no longer fits is made smaller (as far as
 * its minimum size lets it), and one that fits is moved wholly into the work area (it
 * was wholly on the screen before); one that can't fit keeps its title bar reachable. */
void fit_to_screen(Client *c)
{
	if (!c->decorated || c->fullscreen || c->type == T_DOCK || c->type == T_DESKTOP)
		return;
	Rect wa = workarea_of(monitor_of(c));
	Rect f = frame_rect(c);
	int w = c->w, h = c->h;
	if (f.w > wa.w)
		w -= f.w - wa.w;
	if (f.h > wa.h)
		h -= f.h - wa.h;
	if (w != c->w || h != c->h)
		constrain_size(c, &w, &h, false);
	int fw = w + c->ext.l + c->ext.r, fh = h + c->ext.t + c->ext.b;
	int x = c->x, y = c->y;
	if (fw <= wa.w)
		x = CLAMP(x, wa.x, wa.x + wa.w - fw);
	if (fh <= wa.h)
		y = CLAMP(y, wa.y, wa.y + wa.h - fh);
	if (x != c->x || y != c->y || w != c->w || h != c->h)
		move_resize(c, x, y, w, h);
	clamp_to_workarea(c);
}
