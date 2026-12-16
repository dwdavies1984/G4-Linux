/* Workspaces (Desktop 1 to 4 at first). Each window stays on its own; switching maps
 * one set and unmaps the other. In the same order Window Maker did it, which the
 * compositor expects: the new workspace's windows mapped, the old one's unmapped
 * (their WM_STATE left Normal: hidden, not minimised), then _NET_CURRENT_DESKTOP
 * changed, at which the compositor turns the cube.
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

void switch_desktop(unsigned long d, Time t)
{
	if (d >= ndesktops || d == cur_desktop)
		return;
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
			hide_client(o[i]);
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
		hide_client(c);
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
