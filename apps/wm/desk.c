/* Four workspaces (Desktop 1 to 4). Each window stays on its own; switching maps one
 * set and unmaps the other. In the same order Window Maker did it, which the
 * compositor expects: the new workspace's windows mapped, the old one's unmapped
 * (their WM_STATE left Normal: hidden, not minimised), then _NET_CURRENT_DESKTOP
 * changed, at which the compositor turns the cube. */
#include "wm.h"

#include <stdlib.h>

/* The window last in front on each workspace (by its id: it may have gone since). */
static Window last_on[NDESKTOPS];

void desk_note_focus(Client *c)
{
	if (c && cur_desktop < NDESKTOPS)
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
	if (d >= NDESKTOPS || d == cur_desktop)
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
	if (d != ALL_DESKTOPS && d >= NDESKTOPS)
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
	if (c->snap)
		snap_refit(c, false);           /* (a tile among the tiles there) */
	if (c->has_strut)
		dirty_workarea = true;
	dirty_stack = true;
}
