/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Which window is above which, and which has the keyboard.
 *
 * Windows are kept in the order they were last brought forward (stack[], bottom to
 * top). The order on screen is worked out from that each time it may have changed:
 * by layer (the desktop, windows kept below, ordinary windows, windows kept above,
 * the menu bar and Dock, a full-screen window in front), and within a layer each
 * window's dialogs straight above it. Then the X server is told in one go. */
#include "wm.h"

#include <stdlib.h>
#include <string.h>

Client **stack;
int nstack;
static int stack_cap;
bool cycling;

void stack_add(Client *c)
{
	if (nstack == stack_cap) {
		int cap = stack_cap ? stack_cap * 2 : 64;
		Client **s = realloc(stack, sizeof *s * cap);
		if (!s)
			return;
		stack = s;
		stack_cap = cap;
	}
	stack[nstack++] = c;
	dirty_stack = true;
}

static int stack_index(Client *c)
{
	for (int i = 0; i < nstack; i++)
		if (stack[i] == c)
			return i;
	return -1;
}

void stack_remove(Client *c)
{
	int i = stack_index(c);
	if (i < 0)
		return;
	memmove(stack + i, stack + i + 1, sizeof *stack * (nstack - i - 1));
	nstack--;
	dirty_stack = true;
}

static void move_to(Client *c, int to)
{
	int i = stack_index(c);
	if (i < 0)
		return;
	memmove(stack + i, stack + i + 1, sizeof *stack * (nstack - i - 1));
	nstack--;
	to = CLAMP(to, 0, nstack);
	memmove(stack + to + 1, stack + to, sizeof *stack * (nstack - to));
	stack[to] = c;
	nstack++;
	dirty_stack = true;
}

/* To the front: the window, and the windows it belongs to (a dialog brings its
 * window with it; the window brings its dialogs, which stay above it). */
void raise_client(Client *c)
{
	move_to(c, nstack);
	Client *o = c;
	for (int i = 0; i < 32 && (o = owner_of(o)); i++)
		move_to(o, nstack);
}

void lower_client(Client *c)
{
	Client *o;
	for (int i = 0; i < 32 && (o = owner_of(c)); i++)
		c = o;
	move_to(c, 0);
}

/* Just behind the window in front (a new window not given the focus). */
void stack_below_active(Client *c)
{
	if (!active || active == c) {
		move_to(c, nstack);
		return;
	}
	Client *a = active, *o;
	for (int i = 0; i < 32 && (o = owner_of(a)); i++)
		a = o;
	int i = stack_index(a);
	move_to(c, i < 0 ? nstack : i);
}

/* Is the window in front this one, or one of its dialogs? */
static bool front_tree(Client *c)
{
	for (Client *a = active; a; a = owner_of(a))
		if (a == c)
			return true;
	return false;
}

static int own_layer(Client *c)
{
	if (c->type == T_DESKTOP)
		return L_DESKTOP;
	if (c->below)
		return L_BELOW;
	if (c->type == T_DOCK)
		return reveal_over_fullscreen(c) ? L_REVEAL : L_DOCK;     /* (brought over full screen) */
	if (c->fullscreen && front_tree(c))
		return L_FULLSCREEN;
	/* A game that covers the screen without asking for full screen, in front. */
	if (!c->decorated && c->type == T_NORMAL && front_tree(c)) {
		Rect f = frame_rect(c), m = monitor_of(c);
		if (f.x <= m.x && f.y <= m.y && f.x + f.w >= m.x + m.w && f.y + f.h >= m.y + m.h)
			return L_FULLSCREEN;
	}
	if (c->above || c->type == T_SPLASH || c->type == T_NOTIFICATION || c->type == T_MENU)
		return L_ABOVE;
	return L_NORMAL;
}

int layer_of(Client *c)
{
	int l = own_layer(c);
	Client *o = c;
	for (int i = 0; i < 32 && (o = owner_of(o)); i++)
		l = MAX(l, own_layer(o));
	return l;
}

/* ---- The order on screen ---- */

static Client **order;
static int norder, order_cap;

static void emit(Client *c, int depth)
{
	if (c->s_mark || norder >= order_cap)
		return;
	c->s_mark = 1;
	order[norder++] = c;
	if (depth > 32)
		return;
	for (int i = 0; i < nstack; i++) {
		Client *t = stack[i];
		if (t->s_owner == c && t->s_layer == c->s_layer)
			emit(t, depth + 1);
	}
}

/* The windows, bottom to top, as they are to be on screen. */
int stacking_order(Client ***out)
{
	if (order_cap < nstack) {
		Client **o = realloc(order, sizeof *o * (nstack + 64));
		if (!o) {
			*out = stack;
			return nstack;
		}
		order = o;
		order_cap = nstack + 64;
	}
	for (int i = 0; i < nstack; i++) {
		stack[i]->s_owner = owner_of(stack[i]);
		stack[i]->s_layer = layer_of(stack[i]);
		stack[i]->s_mark = 0;
	}
	norder = 0;
	for (int l = 0; l < L_COUNT; l++)
		for (int i = 0; i < nstack; i++) {
			Client *c = stack[i];
			if (c->s_layer != l)
				continue;
			if (c->s_owner && c->s_owner->s_layer == l)
				continue;     /* goes with its window */
			emit(c, 0);
		}
	/* Anything left out (a ring of owners): on top, rather than lost. */
	for (int i = 0; i < nstack && norder < order_cap; i++)
		if (!stack[i]->s_mark)
			order[norder++] = stack[i];
	*out = order;
	return norder;
}

/* Tell the X server the order, if it changed: frames top to bottom, each with its
 * grip just below it. */
void restack(void)
{
	static Window *last;
	static int nlast;
	Client **o;
	int n = stacking_order(&o);
	Window *w = malloc(sizeof *w * (2 * n + 2));
	if (!w)
		return;
	int k = 0;
	Client *below;
	Window preview = snap_preview_below(&below);
	for (int i = n - 1; i >= 0; i--) {
		if (o[i]->parked)
			continue;
		w[k++] = o[i]->frame;
		w[k++] = o[i]->grip;
		if (preview && o[i] == below)
			w[k++] = preview;      /* (where a window being dragged will snap to: just below it) */
	}
	/* Other workspaces' windows, parked (mapped for their pictures): below everything, the
	 * desktop too, so nothing of them shows whatever happens (X drawing the screen itself
	 * for a full-screen game, or the compositor gone). */
	for (int i = n - 1; i >= 0; i--)
		if (o[i]->parked) {
			w[k++] = o[i]->frame;
			w[k++] = o[i]->grip;
		}
	if (k != nlast || !last || memcmp(w, last, sizeof *w * k)) {
		if (k > 1)
			XRestackWindows(dpy, w, k);
		dirty_lists = true;
		free(last);
		last = w;
		nlast = k;
	} else {
		free(w);
	}
	reveal_update();
	seams_update();
	switcher_raise();
}

/* ---- Focus ---- */

void grab_buttons(Client *c, bool focused)
{
	if (!c->frame)
		return;
	XUngrabButton(dpy, AnyButton, AnyModifier, c->frame);
	bool panel = c->type == T_DOCK || c->type == T_MENU || c->type == T_NOTIFICATION;
	/* Behind: a click anywhere in it brings it forward first (and then goes on to it). */
	if (!focused && !panel)
		XGrabButton(dpy, AnyButton, AnyModifier, c->frame, False, ButtonPressMask, GrabModeSync, GrabModeAsync,
			    None, None);
	if (panel || c->type == T_DESKTOP)
		return;
	/* Alt and a drag anywhere in it moves it (the left button) or resizes it (the right). */
	unsigned locks[4] = {0, LockMask, numlock_mask, numlock_mask | LockMask};
	for (int i = 0; i < 4; i++) {
		if (i >= 2 && !numlock_mask)
			break;
		XGrabButton(dpy, Button1, Mod1Mask | locks[i], c->frame, False,
			    ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync, GrabModeAsync, None, None);
		XGrabButton(dpy, Button3, Mod1Mask | locks[i], c->frame, False,
			    ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync, GrabModeAsync, None, None);
	}
}

/* The window in front: its title bar lit, its lights in colour, and the others told. */
void set_active(Client *c)
{
	if (active != c)
		user_time_fresh(active);    /* (its last click or key, counted before it goes behind) */
	if (c == active) {
		if (c && !cycling)
			c->focus_stamp = ++focus_counter;
		desk_note_focus(c);
		return;
	}
	Client *old = active;
	active = c;
	debug("in front: 0x%lx (was 0x%lx)", c ? c->win : 0, old ? old->win : 0);
	if (old) {
		old->focused = false;
		frame_set_focus_look(old);
		set_net_state(old);
		grab_buttons(old, false);
	}
	if (c) {
		c->focused = true;
		c->attention = false;
		c->never_focused = false;
		if (!cycling)
			c->focus_stamp = ++focus_counter;
		frame_set_focus_look(c);
		set_net_state(c);
		grab_buttons(c, true);
	}
	desk_note_focus(c);
	set_active_prop();
	dirty_stack = true;     /* (a full-screen window is above the Dock only while in front) */
}

/* Give a window the keyboard, as its WM_HINTS and WM_PROTOCOLS say it takes it: set
 * on it, or told it may take it (WM_TAKE_FOCUS), or both. NULL: no window. */
void focus_client(Client *c, Time t)
{
	if (c && (!c->visible || c->type == T_DOCK || c->type == T_MENU || c->type == T_NOTIFICATION))
		c = NULL;
	if (!c) {
		XSetInputFocus(dpy, wmwin, RevertToPointerRoot, CurrentTime);
		set_active(NULL);
		return;
	}
	/* (CurrentTime: a time of ours could be older than a program's own focus change,
	 * and the server would ignore it.) */
	XSetInputFocus(dpy, c->input ? c->win : wmwin, RevertToPointerRoot, CurrentTime);
	if (c->take_focus)
		send_protocol(c, A(WM_TAKE_FOCUS), t ? t : last_time ? last_time : server_time());
	set_active(c);
}

static bool same_class(Client *a, Client *b)
{
	return a && b && a->res_class && b->res_class && !strcmp(a->res_class, b->res_class);
}

static bool can_take_focus(Client *c, Client *gone)
{
	return c != gone && c->visible && focusable(c) && c->type != T_DESKTOP && !c->managing;
}

/* Who gets the keyboard when the window that had it goes: the window it belonged to,
 * else its program's window nearest the front, else whatever window is in front. */
Client *next_focus(Client *gone)
{
	Client *o = gone ? owner_of(gone) : NULL;
	if (o && can_take_focus(o, gone))
		return o;
	Client **s;
	int n = stacking_order(&s);
	if (gone && gone->res_class)
		for (int i = n - 1; i >= 0; i--)
			if (can_take_focus(s[i], gone) && same_class(s[i], gone))
				return s[i];
	for (int i = n - 1; i >= 0; i--)
		if (can_take_focus(s[i], gone) && (s[i]->type == T_NORMAL || s[i]->type == T_DIALOG ||
						   s[i]->type == T_UTILITY || s[i]->type == T_TOOLBAR))
			return s[i];
	return NULL;
}

void focus_fallback(Client *gone, Time t)
{
	focus_client(next_focus(gone), t);
}

/* A window's dialog that the window waits on (modal), if one is showing. */
static Client *modal_of(Client *c)
{
	Client *found = NULL;
	for (int i = 0; i < nstack; i++) {
		Client *t = stack[i];
		if (t != c && t->modal && t->visible && owner_of(t) == c)
			found = t;
	}
	if (found) {
		Client *deeper = modal_of(found);
		if (deeper && deeper != c)
			return deeper;
	}
	return found;
}

/* Bring a window forward and give it the keyboard (a click on it, the Dock, a pager):
 * out of the Dock, round to its workspace, in front. A window waiting on its dialog
 * gives the dialog the keyboard. */
void activate(Client *c, Time t, bool from_pager)
{
	(void)from_pager;
	if (c->type == T_DOCK)
		return;
	show_desktop(false);         /* (a window brought forward: the desktop shown is covered again) */
	/* In front first, and the X server told so, then shown: a window coming back from
	 * the Dock appears (and plays its Genie) in front of the others, not for a moment
	 * behind the one that was in front. */
	raise_client(c);
	if (c->minimised) {
		restack();
		dirty_stack = false;
		restore(c);
	}
	if (c->desktop != ALL_DESKTOPS && c->desktop != cur_desktop)
		switch_desktop(c->desktop, t);
	Client *m = modal_of(c);
	focus_client(m ? m : c, t);
}

/* May a new window come in front of the one in front (and take the keyboard, if it
 * takes any)? Yes, unless it says it was opened before the person last typed or clicked
 * in that one (_NET_WM_USER_TIME), or says it wants no focus (a time of 0). Its own
 * program's windows and dialogs may. */
bool focus_allowed(Client *c)
{
	if (c->type == T_DESKTOP || c->type == T_DOCK || c->type == T_MENU || c->type == T_NOTIFICATION)
		return false;
	user_time_fresh(c);
	user_time_fresh(active);
	if (c->has_user_time && c->user_time == 0)
		return false;
	if (!active || active == c)
		return true;
	for (Client *o = owner_of(c); o; o = owner_of(o))
		if (o == active)
			return true;
	if (active->pid && active->pid == c->pid)
		return true;
	if (c->has_user_time) {
		Time last = last_user_time;
		if (active->has_user_time && active->user_time > last)
			last = active->user_time;
		return c->user_time >= last;
	}
	return true;
}
