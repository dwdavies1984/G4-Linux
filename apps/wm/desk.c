/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Workspaces (Desktop 1 to 4 at first). Each window stays on its own; switching shows
 * one set and hides the other: the new workspace's windows shown, the old one's hidden
 * (their WM_STATE left Normal: hidden, not minimised), then _NET_CURRENT_DESKTOP
 * changed, at which the compositor turns the cube. With a compositor, hidden is parked
 * (park_client: still mapped, below everything, out of reach), so the windows coming
 * round keep their pictures and their programs needn't draw them again mid-turn;
 * without one (or for a full-screen window), unmapped, as Window Maker did it.
 *
 * There may be more or fewer (1 to MAX_DESKTOPS): a pager, Mission Control's Spaces bar,
 * asks with _NET_NUMBER_OF_DESKTOPS (as the EWMH has it). One more: a new one at the
 * end. One fewer: the last goes, and its windows go to the one before it (each keeping
 * its tile if the tiles there leave room for it: snap_fits). How many, and their names
 * (_NET_DESKTOP_NAMES, which a pager may change), are kept across a restart. */
#include "wm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <X11/extensions/Xfixes.h>

/* The window last in front on each workspace (by its id: it may have gone since). */
static Window last_on[MAX_DESKTOPS];

void desk_note_focus(Client *c)
{
	if (c && cur_desktop < MAX_DESKTOPS)
		last_on[cur_desktop] = c->win;
}

/* The window to have the keyboard on the workspace shown: the one in front when it was
 * last shown, else its own window most recently in front, else one on every workspace. */
static Client *last_focused_here(void)
{
	Client *c = client_of(last_on[cur_desktop]);
	if (c && c->visible && focusable(c))
		return c;
	Client *best = NULL;
	for (int pass = 0; pass < 2 && !best; pass++)
		for (c = clients; c; c = c->next)
			if (c->visible && focusable(c) && c->type != T_DESKTOP && (pass || c->desktop != ALL_DESKTOPS) &&
			    (!best || c->focus_stamp > best->focus_stamp))
				best = c;
	return best;
}

/* ---- Showing the desktop (_NET_SHOWING_DESKTOP) ----
 * Without the compositor, whose overview slides the windows aside: this workspace's
 * windows hidden, as Hot Corners' Desktop (g4-shell) and pagers ask, and shown again
 * when asked again, when one of them or a new one is brought forward (activate, manage),
 * or on going to another workspace. Minimised ones stay in the Dock; the desktop's own
 * window and the Dock's stay. */
static bool showing_desktop;

void show_desktop(bool on)
{
	if (on == showing_desktop)
		return;
	showing_desktop = on;
	assist_forget(NULL);
	Client *keep = NULL;
	for (Client *c = clients; c; c = c->next) {
		if (on && c->visible && is_visible_here(c) && c->type != T_DOCK && c->type != T_DESKTOP) {
			c->desk_hidden = true;
			hide_client(c);
		} else if (!on && c->desk_hidden) {
			c->desk_hidden = false;
			if (is_visible_here(c))
				show_client(c);
		}
	}
	if (!on) {
		restack();
		keep = last_focused_here();
	}
	focus_client(keep, last_time);
	long v = on;
	set_cardinals(root, A(NET_SHOWING_DESKTOP), XA_CARDINAL, &v, 1);
	say("desktop %s", on ? "shown: this workspace's windows hidden" : "covered again: its windows back");
	dirty_stack = dirty_lists = true;
}

void switch_desktop(unsigned long d, Time t)
{
	if (d >= ndesktops || d == cur_desktop)
		return;
	show_desktop(false);
	assist_forget(NULL);
	debug("workspace %lu -> %lu", cur_desktop, d);
	Client *keep = NULL;
	/* A window held by the pointer (being dragged) goes along. */
	Client *held = drag_client();
	if (held && held->desktop != ALL_DESKTOPS) {
		held->desktop = d;
		set_desktop_prop(held);
		keep = held;
	}
	cur_desktop = d;
	Client **o;
	int n = stacking_order(&o);
	for (int i = n - 1; i >= 0; i--)
		if (is_visible_here(o[i]))
			show_client(o[i]);
	for (int i = 0; i < n; i++)
		if (!is_visible_here(o[i]))
			park_client(o[i]);
	restack();      /* (in their places before the cube starts turning) */
	long v = (long)d;
	XChangeProperty(dpy, root, A(NET_CURRENT_DESKTOP), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&v, 1);
	if (!keep)
		keep = last_focused_here();
	focus_client(keep, t);
	dirty_stack = dirty_workarea = dirty_lists = true;
}

void send_to_desktop(Client *c, unsigned long d)
{
	if (d != ALL_DESKTOPS && d >= ndesktops)
		return;
	if ((c->type == T_DOCK || c->type == T_DESKTOP) && d != ALL_DESKTOPS)
		return;
	if (c->desktop == d)
		return;
	c->desktop = d;
	c->sticky = d == ALL_DESKTOPS;
	set_desktop_prop(c);
	set_net_state(c);
	if (is_visible_here(c)) {
		show_client(c);
	} else {
		park_client(c);
		if (c == active)
			focus_fallback(c, last_time);
	}
	for (Client *t = clients; t; t = t->next)
		if (t != c && owner_of(t) == c && t->desktop != d)
			send_to_desktop(t, d);
	if (c->snap && !c->minimised && !c->fullscreen) {
		/* A tile among the tiles there, if they leave room for it (it fills what's left);
		 * if not, its size before the snap back. */
		if (snap_fits(c)) {
			snap_refit(c, false);
		} else {
			debug("0x%lx: its tile doesn't fit on workspace %lu: unsnapped", c->win, d + 1);
			snap_restore(c);
		}
	}
	if (c->has_strut)
		dirty_workarea = true;
	dirty_stack = true;
}

/* ---- How many ---- */

/* The per-workspace lists for the count; and _NET_DESKTOP_NAMES as it is (a pager may
 * have named them), any missing made up ("Desktop N"). Names past the count are kept, as
 * the EWMH has it: reserved for when there are more again. */
#define MAX_NAMES 32
void desktops_publish(void)
{
	long nd = (long)ndesktops;
	set_cardinals(root, A(NET_NUMBER_OF_DESKTOPS), XA_CARDINAL, &nd, 1);
	long vp[MAX_DESKTOPS * 2] = {0};
	set_cardinals(root, A(NET_DESKTOP_VIEWPORT), XA_CARDINAL, vp, (int)ndesktops * 2);
	Atom type;
	int format;
	unsigned long n = 0, left;
	unsigned char *data = NULL;
	XGetWindowProperty(dpy, root, A(NET_DESKTOP_NAMES), 0, 4096, False, A(UTF8_STRING), &type, &format, &n, &left,
			   &data);
	const char *have[MAX_NAMES];
	unsigned long nhave = 0;
	for (unsigned long at = 0; data && format == 8 && at < n && nhave < MAX_NAMES;) {
		have[nhave++] = (const char *)data + at;
		at += strnlen((const char *)data + at, n - at) + 1;
	}
	unsigned long total = nhave > ndesktops ? nhave : ndesktops;
	char out[MAX_NAMES * 64];
	size_t len = 0;
	for (unsigned long d = 0; d < total; d++) {
		char made[32];
		const char *name = d < nhave && *have[d] ? have[d] : NULL;
		if (!name) {
			snprintf(made, sizeof made, "Desktop %lu", d + 1);
			name = made;
		}
		size_t l = strnlen(name, 63);
		memcpy(out + len, name, l);
		len += l;
		out[len++] = 0;
	}
	XChangeProperty(dpy, root, A(NET_DESKTOP_NAMES), A(UTF8_STRING), 8, PropModeReplace, (unsigned char *)out,
			(int)len);
	if (data)
		XFree(data);
	update_workarea();
}

/* As many workspaces as asked (1 to MAX_DESKTOPS): new ones at the end; gone, the last
 * ones, their windows to the last one left (shown, if one of them was). */
void set_desktop_count(unsigned long n, Time t)
{
	if (n < 1)
		n = 1;
	if (n > MAX_DESKTOPS)
		n = MAX_DESKTOPS;
	if (n == ndesktops)
		return;
	unsigned long old = ndesktops, to = n - 1;
	say("workspaces: %lu -> %lu", old, n);
	if (n < old) {
		bool here = cur_desktop >= n;
		Client *keep = here && active && active->desktop != ALL_DESKTOPS ? active : NULL;
		/* Each window (its dialogs go with it), then any left (a dialog whose window
		 * isn't there). */
		for (int pass = 0; pass < 2; pass++)
			for (Client *c = clients; c; c = c->next)
				if (c->desktop != ALL_DESKTOPS && c->desktop >= n && (pass || !owner_of(c)))
					send_to_desktop(c, to);
		for (unsigned long d = n; d < old; d++)
			last_on[d] = None;
		ndesktops = n;
		if (here) {
			switch_desktop(to, t);
			if (keep && keep->visible && focusable(keep))
				focus_client(keep, t);
		}
	} else {
		ndesktops = n;
	}
	desktops_publish();
	dirty_lists = dirty_stack = true;
}

/* ---- The compositor ----
 * Parking needs one: whether a compositor holds _NET_WM_CM_S, followed as it comes and
 * goes (XFixes). Gone, the parked windows are unmapped at once (nothing would keep them
 * off the screen); come, the hidden ones are parked, for their pictures. */
bool compositing;
static Atom cm_sel;
static int cm_event = -1;

void desk_init(void)
{
	char name[32];
	snprintf(name, sizeof name, "_NET_WM_CM_S%d", scr);
	cm_sel = XInternAtom(dpy, name, False);
	int ev, er;
	if (XFixesQueryExtension(dpy, &ev, &er)) {
		cm_event = ev + XFixesSelectionNotify;
		XFixesSelectSelectionInput(dpy, root, cm_sel, XFixesSetSelectionOwnerNotifyMask |
					   XFixesSelectionWindowDestroyNotifyMask | XFixesSelectionClientCloseNotifyMask);
	}
	compositing = XGetSelectionOwner(dpy, cm_sel) != None;
}

bool desk_selection_event(XEvent *e)
{
	if (cm_event < 0 || e->type != cm_event)
		return false;
	XFixesSelectionNotifyEvent *s = (XFixesSelectionNotifyEvent *)e;
	if (s->selection != cm_sel)
		return true;
	/* (Who has it now, asked: not the notice's subtype, which an X server of the other
	 * byte order didn't copy when it swapped the event, the G4's build tested in the VM.) */
	bool now = XGetSelectionOwner(dpy, cm_sel) != None;
	debug("_NET_WM_CM_S: subtype %d, owner 0x%lx: %s", s->subtype, s->owner, now ? "held" : "free");
	if (now == compositing)
		return true;
	compositing = now;
	say("compositor %s: other workspaces' windows %s", now ? "started" : "gone", now ? "parked" : "unmapped");
	for (Client *c = clients; c; c = c->next) {
		if (!now)
			park_check(c);
		else if (!c->visible && !c->parked && !c->minimised && !c->managing && !is_visible_here(c))
			park_client(c);
	}
	dirty_stack = true;
	return true;
}
