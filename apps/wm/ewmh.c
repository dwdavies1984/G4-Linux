/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What g4-wm tells other programs, and what they ask of it: the ICCCM's and the
 * EWMH's properties and messages. The menu bar and Dock (g4-shell) and the compositor
 * rely on these: the list of windows, the one in front, the workspaces, the work area
 * left by the menu bar and Dock, and each window's state. */
#include "wm.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

Atom atoms[ATOM_COUNT];

static const char *atom_names[ATOM_COUNT] = {
	"WM_PROTOCOLS", "WM_DELETE_WINDOW", "WM_TAKE_FOCUS", "WM_STATE", "WM_CHANGE_STATE", "WM_CLIENT_LEADER",
	"UTF8_STRING", "MANAGER", "_MOTIF_WM_HINTS", "_GTK_FRAME_EXTENTS", "_G4_FRAME", "_G4_WM_TIME", "_G4_SNAP", "_G4_WM_SNAP", "_G4_ASSIST", "_G4_SWITCHER", "_G4_FORCE_QUIT", "_G4_APPEARANCE", "_G4_MOVE_TO", "_G4_FRAME_STYLE", "_G4_FRAME_BG",
	"_NET_SUPPORTED", "_NET_SUPPORTING_WM_CHECK", "_NET_WM_NAME", "_NET_WM_VISIBLE_NAME", "_NET_WM_ICON_NAME",
	"_NET_CLIENT_LIST", "_NET_CLIENT_LIST_STACKING", "_NET_NUMBER_OF_DESKTOPS", "_NET_DESKTOP_GEOMETRY",
	"_NET_DESKTOP_VIEWPORT", "_NET_CURRENT_DESKTOP", "_NET_DESKTOP_NAMES", "_NET_ACTIVE_WINDOW", "_NET_WORKAREA",
	"_NET_SHOWING_DESKTOP", "_NET_CLOSE_WINDOW", "_NET_MOVERESIZE_WINDOW", "_NET_WM_MOVERESIZE",
	"_NET_RESTACK_WINDOW", "_NET_REQUEST_FRAME_EXTENTS", "_NET_FRAME_EXTENTS", "_NET_WM_DESKTOP",
	"_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DESKTOP", "_NET_WM_WINDOW_TYPE_DOCK",
	"_NET_WM_WINDOW_TYPE_TOOLBAR", "_NET_WM_WINDOW_TYPE_MENU", "_NET_WM_WINDOW_TYPE_UTILITY",
	"_NET_WM_WINDOW_TYPE_SPLASH", "_NET_WM_WINDOW_TYPE_DIALOG", "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU",
	"_NET_WM_WINDOW_TYPE_POPUP_MENU", "_NET_WM_WINDOW_TYPE_TOOLTIP", "_NET_WM_WINDOW_TYPE_NOTIFICATION",
	"_NET_WM_WINDOW_TYPE_COMBO", "_NET_WM_WINDOW_TYPE_DND", "_NET_WM_WINDOW_TYPE_NORMAL",
	"_NET_WM_STATE", "_NET_WM_STATE_MODAL", "_NET_WM_STATE_STICKY", "_NET_WM_STATE_MAXIMIZED_VERT",
	"_NET_WM_STATE_MAXIMIZED_HORZ", "_NET_WM_STATE_SHADED", "_NET_WM_STATE_SKIP_TASKBAR",
	"_NET_WM_STATE_SKIP_PAGER", "_NET_WM_STATE_HIDDEN", "_NET_WM_STATE_FULLSCREEN", "_NET_WM_STATE_ABOVE",
	"_NET_WM_STATE_BELOW", "_NET_WM_STATE_DEMANDS_ATTENTION", "_NET_WM_STATE_FOCUSED",
	"_NET_WM_ALLOWED_ACTIONS", "_NET_WM_ACTION_MOVE", "_NET_WM_ACTION_RESIZE", "_NET_WM_ACTION_MINIMIZE",
	"_NET_WM_ACTION_MAXIMIZE_HORZ", "_NET_WM_ACTION_MAXIMIZE_VERT", "_NET_WM_ACTION_FULLSCREEN",
	"_NET_WM_ACTION_CHANGE_DESKTOP", "_NET_WM_ACTION_CLOSE", "_NET_WM_ACTION_ABOVE", "_NET_WM_ACTION_BELOW",
	"_NET_WM_STRUT", "_NET_WM_STRUT_PARTIAL", "_NET_WM_ICON_GEOMETRY", "_NET_WM_ICON", "_NET_WM_PID",
	"_NET_WM_USER_TIME", "_NET_WM_USER_TIME_WINDOW", "_NET_WM_PING", "_NET_WM_FULL_PLACEMENT",
	"_NET_WM_SYNC_REQUEST", "_NET_WM_SYNC_REQUEST_COUNTER",
};

void atoms_init(void)
{
	XInternAtoms(dpy, (char **)atom_names, ATOM_COUNT, False, atoms);
}

/* ---- Reading properties ---- */

/* A property of 32-bit items (CARDINAL, ATOM, WINDOW), at most max of them, as Xlib
 * gives them (longs). NULL if it isn't there or isn't of that type; XFree the rest. */
long *get_cardinals(Window w, Atom prop, Atom type, unsigned long *n, long max)
{
	Atom rt;
	int fmt;
	unsigned long left;
	unsigned char *data = NULL;
	*n = 0;
	if (XGetWindowProperty(dpy, w, prop, 0, max, False, type, &rt, &fmt, n, &left, &data) != Success)
		return NULL;
	if (!data)
		return NULL;
	if (fmt != 32 || !*n || (type != AnyPropertyType && rt != type)) {
		XFree(data);
		*n = 0;
		return NULL;
	}
	return (long *)data;
}

bool get_long_prop(Window w, Atom prop, Atom type, long *out)
{
	unsigned long n;
	long *v = get_cardinals(w, prop, type, &n, 1);
	if (!v)
		return false;
	*out = v[0];
	XFree(v);
	return true;
}

Window get_window_prop(Window w, Atom prop)
{
	long v;
	return get_long_prop(w, prop, XA_WINDOW, &v) ? (Window)v : None;
}

void set_cardinals(Window w, Atom prop, Atom type, const long *v, int n)
{
	XChangeProperty(dpy, w, prop, type, 32, PropModeReplace, (const unsigned char *)v, n);
}

/* The X server's time now, for asking things that need a real timestamp: a property
 * changed on our own window, and the time of its PropertyNotify. */
static Bool is_time_event(Display *d, XEvent *e, XPointer arg)
{
	(void)d; (void)arg;
	return e->type == PropertyNotify && e->xproperty.window == wmwin && e->xproperty.atom == A(G4_WM_TIME);
}

Time server_time(void)
{
	XEvent e;
	XChangeProperty(dpy, wmwin, A(G4_WM_TIME), XA_CARDINAL, 32, PropModeAppend, NULL, 0);
	XIfEvent(dpy, &e, is_time_event, NULL);
	last_time = e.xproperty.time;
	return e.xproperty.time;
}

/* A WM_PROTOCOLS message to the program: closing, taking focus, a ping. */
void send_protocol(Client *c, Atom proto, Time t)
{
	XEvent e;
	memset(&e, 0, sizeof e);
	e.xclient.type = ClientMessage;
	e.xclient.window = c->win;
	e.xclient.message_type = A(WM_PROTOCOLS);
	e.xclient.format = 32;
	e.xclient.data.l[0] = (long)proto;
	e.xclient.data.l[1] = (long)t;
	e.xclient.data.l[2] = proto == A(NET_WM_PING) ? (long)c->win : 0;
	XSendEvent(dpy, c->win, False, NoEventMask, &e);
}

/* ---- Telling ---- */

void set_wm_state(Client *c, long state)
{
	long v[2] = {state, None};
	set_cardinals(c->win, A(WM_STATE), A(WM_STATE), v, 2);
}

void set_frame_extents(Window w, Extents e)
{
	long v[4] = {e.l, e.r, e.t, e.b};
	set_cardinals(w, A(NET_FRAME_EXTENTS), XA_CARDINAL, v, 4);
}

/* For the compositor, on the frame: the top corners' radius, where the program's
 * window sits in the frame, and whether we drew the frame (0: the program draws its own,
 * or has none). It draws smooth corners and the shadow from these. */
void set_g4_frame(Client *c)
{
	long v[4] = {0, 0, 0, 0};
	if (c->decorated && !c->fullscreen) {
		v[0] = frame_radius(c);
		v[1] = c->ext.l;
		v[2] = c->ext.t;
		v[3] = 1;
	}
	set_cardinals(c->frame, A(G4_FRAME), XA_CARDINAL, v, 4);
}

void set_desktop_prop(Client *c)
{
	long d = (long)c->desktop;
	set_cardinals(c->win, A(NET_WM_DESKTOP), XA_CARDINAL, &d, 1);
}

void set_net_state(Client *c)
{
	long v[16];
	int n = 0;
	if (c->modal) v[n++] = A(NET_WM_STATE_MODAL);
	if (c->sticky) v[n++] = A(NET_WM_STATE_STICKY);
	if (c->max_v) v[n++] = A(NET_WM_STATE_MAXIMIZED_VERT);
	if (c->max_h) v[n++] = A(NET_WM_STATE_MAXIMIZED_HORZ);
	if (c->skip_taskbar) v[n++] = A(NET_WM_STATE_SKIP_TASKBAR);
	if (c->skip_pager) v[n++] = A(NET_WM_STATE_SKIP_PAGER);
	if (c->minimised) v[n++] = A(NET_WM_STATE_HIDDEN);
	if (c->fullscreen) v[n++] = A(NET_WM_STATE_FULLSCREEN);
	if (c->above) v[n++] = A(NET_WM_STATE_ABOVE);
	if (c->below) v[n++] = A(NET_WM_STATE_BELOW);
	if (c->attention) v[n++] = A(NET_WM_STATE_DEMANDS_ATTENTION);
	if (c->focused) v[n++] = A(NET_WM_STATE_FOCUSED);
	set_cardinals(c->win, A(NET_WM_STATE), XA_ATOM, v, n);
}

void set_allowed_actions(Client *c)
{
	long v[12];
	int n = 0;
	bool dock = c->type == T_DOCK || c->type == T_DESKTOP;
	if (!dock) {
		v[n++] = A(NET_WM_ACTION_MOVE);
		if (resizable(c)) {
			v[n++] = A(NET_WM_ACTION_RESIZE);
			v[n++] = A(NET_WM_ACTION_MAXIMIZE_HORZ);
			v[n++] = A(NET_WM_ACTION_MAXIMIZE_VERT);
		}
		v[n++] = A(NET_WM_ACTION_FULLSCREEN);
		v[n++] = A(NET_WM_ACTION_MINIMIZE);
		v[n++] = A(NET_WM_ACTION_CHANGE_DESKTOP);
		v[n++] = A(NET_WM_ACTION_ABOVE);
		v[n++] = A(NET_WM_ACTION_BELOW);
	}
	v[n++] = A(NET_WM_ACTION_CLOSE);
	set_cardinals(c->win, A(NET_WM_ALLOWED_ACTIONS), XA_ATOM, v, n);
}

void set_active_prop(void)
{
	long w = active ? (long)active->win : None;
	set_cardinals(root, A(NET_ACTIVE_WINDOW), XA_WINDOW, &w, 1);
}

/* _NET_CLIENT_LIST (in the order managed) and _NET_CLIENT_LIST_STACKING (bottom to
 * top), rewritten only when they change: the Dock redraws on each change. */
void update_client_lists(void)
{
	static long *last_list, *last_stack;
	static int last_n, last_ns;
	int n = 0;
	for (Client *c = clients; c; c = c->next)
		n++;
	long *list = malloc(sizeof(long) * (n ? n : 1));
	long *stk = malloc(sizeof(long) * (n ? n : 1));
	if (!list || !stk) {
		free(list);
		free(stk);
		return;
	}
	int i = 0;
	/* (clients is newest first: the list is oldest first, as EWMH has it.) */
	for (Client *c = clients; c; c = c->next)
		list[n - 1 - i++] = (long)c->win;
	Client **order;
	int ns = stacking_order(&order);
	for (i = 0; i < ns; i++)
		stk[i] = (long)order[i]->win;
	if (n != last_n || !last_list || memcmp(list, last_list, sizeof(long) * n))
		set_cardinals(root, A(NET_CLIENT_LIST), XA_WINDOW, list, n);
	if (ns != last_ns || !last_stack || memcmp(stk, last_stack, sizeof(long) * ns))
		set_cardinals(root, A(NET_CLIENT_LIST_STACKING), XA_WINDOW, stk, ns);
	free(last_list);
	free(last_stack);
	last_list = list;
	last_stack = stk;
	last_n = n;
	last_ns = ns;
}

/* _NET_WORKAREA: the screen less the menu bar and Dock, the same on each workspace. */
void update_workarea(void)
{
	Rect full = {0, 0, sw, sh};
	Rect wa = workarea_of(full);
	/* Only when something changed: a desktop switch marks the work area dirty, but it's
	 * the same on every desktop, and rewriting it made Files redraw its whole desktop
	 * window on every switch (half of X's time while the cube turned). */
	static bool written;
	static Rect last_wa;
	static unsigned long last_n;
	static int last_sw, last_sh;
	if (written && !memcmp(&wa, &last_wa, sizeof wa) && last_n == ndesktops && last_sw == sw && last_sh == sh)
		return;
	written = true;
	last_wa = wa;
	last_n = ndesktops;
	last_sw = sw;
	last_sh = sh;
	long v[MAX_DESKTOPS * 4];
	for (unsigned long d = 0; d < ndesktops; d++) {
		v[d * 4] = wa.x;
		v[d * 4 + 1] = wa.y;
		v[d * 4 + 2] = wa.w;
		v[d * 4 + 3] = wa.h;
	}
	set_cardinals(root, A(NET_WORKAREA), XA_CARDINAL, v, (int)ndesktops * 4);
	long geom[2] = {sw, sh};
	set_cardinals(root, A(NET_DESKTOP_GEOMETRY), XA_CARDINAL, geom, 2);
	/* Zoomed and full-screen windows follow it; and no title bar is left under the
	 * menu bar (it may have come after the windows did, at login). */
	for (Client *c = clients; c; c = c->next) {
		if (c->max_v || c->max_h || c->fullscreen || c->snap) {
			refit(c);
		} else if (c->decorated && !c->managing) {
			/* (a window waiting for its place back, moved by this alone, is still
			 * untouched: see root_resized) */
			Rect now = {c->x, c->y, c->w, c->h};
			bool untouched = c->home.valid && !memcmp(&now, &c->fit, sizeof now);
			clamp_to_workarea(c);
			if (untouched)
				c->fit = (Rect){c->x, c->y, c->w, c->h};
		}
	}
}

void ewmh_init(void)
{
	/* The window that says a window manager is here (and owns WM_S0). */
	long w = (long)wmwin;
	set_cardinals(root, A(NET_SUPPORTING_WM_CHECK), XA_WINDOW, &w, 1);
	set_cardinals(wmwin, A(NET_SUPPORTING_WM_CHECK), XA_WINDOW, &w, 1);
	XChangeProperty(dpy, wmwin, A(NET_WM_NAME), A(UTF8_STRING), 8, PropModeReplace,
			(const unsigned char *)"g4-wm", 5);
	long pid = (long)getpid();
	set_cardinals(wmwin, A(NET_WM_PID), XA_CARDINAL, &pid, 1);

	/* What it understands. (Not _GTK_FRAME_EXTENTS: GTK then draws its own windows'
	 * shadows, and on the G4 the compositor draws every shadow itself, more cheaply.) */
	static const int supported[] = {
		NET_SUPPORTED, NET_SUPPORTING_WM_CHECK, NET_WM_NAME, NET_WM_VISIBLE_NAME, NET_CLIENT_LIST,
		NET_CLIENT_LIST_STACKING, NET_NUMBER_OF_DESKTOPS, NET_DESKTOP_GEOMETRY, NET_DESKTOP_VIEWPORT,
		NET_CURRENT_DESKTOP, NET_DESKTOP_NAMES, NET_ACTIVE_WINDOW, NET_WORKAREA, NET_CLOSE_WINDOW,
		NET_MOVERESIZE_WINDOW, NET_WM_MOVERESIZE, NET_RESTACK_WINDOW, NET_REQUEST_FRAME_EXTENTS,
		NET_FRAME_EXTENTS, NET_WM_DESKTOP, NET_WM_WINDOW_TYPE, NET_WM_WINDOW_TYPE_DESKTOP,
		NET_WM_WINDOW_TYPE_DOCK, NET_WM_WINDOW_TYPE_TOOLBAR, NET_WM_WINDOW_TYPE_MENU,
		NET_WM_WINDOW_TYPE_UTILITY, NET_WM_WINDOW_TYPE_SPLASH, NET_WM_WINDOW_TYPE_DIALOG,
		NET_WM_WINDOW_TYPE_DROPDOWN_MENU, NET_WM_WINDOW_TYPE_POPUP_MENU, NET_WM_WINDOW_TYPE_TOOLTIP,
		NET_WM_WINDOW_TYPE_NOTIFICATION, NET_WM_WINDOW_TYPE_COMBO, NET_WM_WINDOW_TYPE_DND,
		NET_WM_WINDOW_TYPE_NORMAL, NET_WM_STATE, NET_WM_STATE_MODAL, NET_WM_STATE_STICKY,
		NET_WM_STATE_MAXIMIZED_VERT, NET_WM_STATE_MAXIMIZED_HORZ, NET_WM_STATE_SKIP_TASKBAR,
		NET_WM_STATE_SKIP_PAGER, NET_WM_STATE_HIDDEN, NET_WM_STATE_FULLSCREEN, NET_WM_STATE_ABOVE,
		NET_WM_STATE_BELOW, NET_WM_STATE_DEMANDS_ATTENTION, NET_WM_STATE_FOCUSED, NET_WM_ALLOWED_ACTIONS,
		NET_WM_ACTION_MOVE, NET_WM_ACTION_RESIZE, NET_WM_ACTION_MINIMIZE, NET_WM_ACTION_MAXIMIZE_HORZ,
		NET_WM_ACTION_MAXIMIZE_VERT, NET_WM_ACTION_FULLSCREEN, NET_WM_ACTION_CHANGE_DESKTOP,
		NET_WM_ACTION_CLOSE, NET_WM_ACTION_ABOVE, NET_WM_ACTION_BELOW, NET_WM_STRUT,
		NET_WM_STRUT_PARTIAL, NET_WM_ICON_GEOMETRY, NET_WM_ICON, NET_WM_PID, NET_WM_USER_TIME,
		NET_WM_USER_TIME_WINDOW, NET_WM_PING, NET_WM_FULL_PLACEMENT, NET_WM_SYNC_REQUEST,
		NET_WM_SYNC_REQUEST_COUNTER,
	};
	int ns = sizeof supported / sizeof supported[0];
	long v[sizeof supported / sizeof supported[0]];
	for (int i = 0; i < ns; i++)
		v[i] = (long)atoms[supported[i]];
	set_cardinals(root, A(NET_SUPPORTED), XA_ATOM, v, ns);

	/* How many workspaces: as many as before a restart (or as the last window manager
	 * left), else four; their names, as they were (desktops_publish keeps them). */
	long nd;
	if (get_long_prop(root, A(NET_NUMBER_OF_DESKTOPS), XA_CARDINAL, &nd) && nd >= 1 && nd <= MAX_DESKTOPS)
		ndesktops = (unsigned long)nd;
	desktops_publish();
	long zero = 0;
	set_cardinals(root, A(NET_SHOWING_DESKTOP), XA_CARDINAL, &zero, 1);

	/* The workspace shown before a restart, kept. */
	long d;
	if (get_long_prop(root, A(NET_CURRENT_DESKTOP), XA_CARDINAL, &d) && d >= 0 && (unsigned long)d < ndesktops)
		cur_desktop = (unsigned long)d;
	d = (long)cur_desktop;
	set_cardinals(root, A(NET_CURRENT_DESKTOP), XA_CARDINAL, &d, 1);
	update_workarea();
	set_active_prop();
}

/* Leaving: nothing left that says a window manager is here. Starting afresh, the
 * lists of windows stay (the next one rewrites them), so the Dock doesn't empty and
 * fill again; leaving for good, no window is managed any more. */
void ewmh_quit(bool restarting)
{
	XDeleteProperty(dpy, root, A(NET_SUPPORTING_WM_CHECK));
	XDeleteProperty(dpy, root, A(NET_SUPPORTED));
	if (!restarting) {
		XDeleteProperty(dpy, root, A(NET_CLIENT_LIST));
		XDeleteProperty(dpy, root, A(NET_CLIENT_LIST_STACKING));
		long none = None;
		set_cardinals(root, A(NET_ACTIVE_WINDOW), XA_WINDOW, &none, 1);
	}
}

/* _NET_WM_STATE as the program left it before mapping its window. */
void read_net_state(Client *c)
{
	unsigned long n;
	long *v = get_cardinals(c->win, A(NET_WM_STATE), XA_ATOM, &n, 32);
	for (unsigned long i = 0; v && i < n; i++) {
		Atom a = (Atom)v[i];
		if (a == A(NET_WM_STATE_MODAL)) c->modal = true;
		else if (a == A(NET_WM_STATE_STICKY)) c->sticky = true;
		else if (a == A(NET_WM_STATE_MAXIMIZED_VERT)) c->max_v = true;
		else if (a == A(NET_WM_STATE_MAXIMIZED_HORZ)) c->max_h = true;
		else if (a == A(NET_WM_STATE_SKIP_TASKBAR)) c->skip_taskbar = true;
		else if (a == A(NET_WM_STATE_SKIP_PAGER)) c->skip_pager = true;
		else if (a == A(NET_WM_STATE_FULLSCREEN)) c->fullscreen = true;
		else if (a == A(NET_WM_STATE_ABOVE)) c->above = true;
		else if (a == A(NET_WM_STATE_BELOW)) c->below = true;
		else if (a == A(NET_WM_STATE_DEMANDS_ATTENTION)) c->attention = true;
	}
	if (v)
		XFree(v);
}

/* One state changed by a message: 0 takes it away, 1 adds it, 2 turns it over. */
void apply_state(Client *c, Atom s, int action)
{
	if (!s)
		return;
#define NEW(cur) (action == 2 ? !(cur) : action == 1)
	if (s == A(NET_WM_STATE_FULLSCREEN))
		set_fullscreen(c, NEW(c->fullscreen));
	else if (s == A(NET_WM_STATE_MAXIMIZED_VERT))
		set_maximised(c, NEW(c->max_v), c->max_h);
	else if (s == A(NET_WM_STATE_MAXIMIZED_HORZ))
		set_maximised(c, c->max_v, NEW(c->max_h));
	else if (s == A(NET_WM_STATE_ABOVE)) {
		c->above = NEW(c->above);
		if (c->above) c->below = false;
		dirty_stack = true;
	} else if (s == A(NET_WM_STATE_BELOW)) {
		c->below = NEW(c->below);
		if (c->below) c->above = false;
		dirty_stack = true;
	} else if (s == A(NET_WM_STATE_MODAL)) {
		c->modal = NEW(c->modal);
		dirty_stack = true;
	} else if (s == A(NET_WM_STATE_STICKY)) {
		send_to_desktop(c, NEW(c->sticky) ? ALL_DESKTOPS : cur_desktop);
	} else if (s == A(NET_WM_STATE_SKIP_TASKBAR)) {
		c->skip_taskbar = NEW(c->skip_taskbar);
	} else if (s == A(NET_WM_STATE_SKIP_PAGER)) {
		c->skip_pager = NEW(c->skip_pager);
	} else if (s == A(NET_WM_STATE_DEMANDS_ATTENTION)) {
		c->attention = NEW(c->attention);
	}
	/* (HIDDEN is the manager's to say, as EWMH has it; SHADED and FOCUSED likewise.) */
#undef NEW
	set_net_state(c);
}

static void state_message(Client *c, XClientMessageEvent *e)
{
	int action = (int)e->data.l[0];
	Atom a = (Atom)e->data.l[1], b = (Atom)e->data.l[2];
	Atom mv = A(NET_WM_STATE_MAXIMIZED_VERT), mh = A(NET_WM_STATE_MAXIMIZED_HORZ);
	if (action < 0 || action > 2)
		return;
	/* Both ways of zooming in one message (the Dock's Zoom, a title bar's double click
	 * in GTK): turned over together, so a window zoomed one way only is zoomed fully. */
	if ((a == mv && b == mh) || (a == mh && b == mv)) {
		bool on = action == 2 ? !(c->max_v && c->max_h) : action == 1;
		set_maximised(c, on, on);
		set_net_state(c);
		return;
	}
	apply_state(c, a, action);
	if (b && b != a)
		apply_state(c, b, action);
}

/* _NET_REQUEST_FRAME_EXTENTS: what the frame will add, asked before the window maps. */
static void frame_extents_request(Window w)
{
	Client tmp;
	memset(&tmp, 0, sizeof tmp);
	tmp.win = w;
	read_type(&tmp);
	read_motif(&tmp);
	read_transient(&tmp);
	read_net_state(&tmp);
	Extents e = wants_decoration(&tmp) && !tmp.fullscreen ? decor_extents(&tmp) : (Extents){0, 0, 0, 0};
	set_frame_extents(w, e);
}

static void moveresize_message(Client *c, XClientMessageEvent *e)
{
	long dir = e->data.l[2];
	static const int edges[8] = {
		E_TOP | E_LEFT, E_TOP, E_TOP | E_RIGHT, E_RIGHT, E_BOTTOM | E_RIGHT, E_BOTTOM, E_BOTTOM | E_LEFT, E_LEFT,
	};
	if (dir == 11) {                 /* cancel */
		if (dragging())
			end_drag(true);
		return;
	}
	if (c->fullscreen || c->type == T_DOCK || c->type == T_DESKTOP)
		return;
	if (dir == 8)
		start_drag(c, 0, true, (int)e->data.l[0], (int)e->data.l[1], (unsigned)e->data.l[3]);
	else if (dir >= 0 && dir < 8 && resizable(c))
		start_drag(c, edges[dir], false, (int)e->data.l[0], (int)e->data.l[1], (unsigned)e->data.l[3]);
	else if (dir == 9 && resizable(c))
		start_keyboard_drag(c, false);
	else if (dir == 10)
		start_keyboard_drag(c, true);
}

/* Two windows of the same program (its process, its group, or its WM_CLASS). */
static bool same_program(Client *a, Client *b)
{
	if (!a || !b)
		return false;
	if (a->pid && a->pid == b->pid)
		return true;
	if (a->group && a->group == b->group)
		return true;
	return a->res_class && b->res_class && !strcmp(a->res_class, b->res_class);
}

void handle_client_message(XClientMessageEvent *e)
{
	Atom t = e->message_type;
	Client *c = client_of(e->window);

	if (t == A(NET_CURRENT_DESKTOP)) {
		switch_desktop(CARD32(e->data.l[0]), CARD32(e->data.l[1]));
		return;
	}
	if (t == A(NET_NUMBER_OF_DESKTOPS)) {
		/* A pager (Mission Control's Spaces bar) adding or taking away a workspace. */
		set_desktop_count(CARD32(e->data.l[0]), last_time);
		return;
	}
	if (t == A(WM_PROTOCOLS) && e->window == root && (Atom)e->data.l[0] == A(NET_WM_PING)) {
		Client *p = client_of((Window)e->data.l[2]);
		if (p) {
			p->ping_answer = CARD32(e->data.l[1]);
			fq_ping_answered(p);
		}
		return;
	}
	if (t == A(NET_SHOWING_DESKTOP) && e->window == root) {
		/* Show the desktop (1) or cover it again (0): Hot Corners' Desktop without the
		 * compositor, or a pager. */
		show_desktop(e->data.l[0] != 0);
		return;
	}
	if (t == A(G4_FORCE_QUIT) && e->window == root) {
		/* The menu bar's Force Quit… (the G4 menu): the window Option-Command-Escape
		 * opens, in front. (Its time, or ours: the shell sends CurrentTime.) */
		Time when = CARD32(e->data.l[0]);
		fq_open(when ? when : last_time);
		return;
	}
	if (t == A(NET_REQUEST_FRAME_EXTENTS)) {
		if (c)
			set_frame_extents(c->win, c->fullscreen ? (Extents){0, 0, 0, 0} : c->ext);
		else
			frame_extents_request(e->window);
		return;
	}
	if (!c)
		return;
	if (debug_on) {
		char *name = XGetAtomName(dpy, t);
		debug("message %s for 0x%lx", name ? name : "?", c->win);
		if (name)
			XFree(name);
	}
	if (t == A(NET_ACTIVE_WINDOW)) {
		assist_forget(NULL);             /* (another window chosen: the cards go) */
		long source = e->data.l[0];
		Time when = CARD32(e->data.l[1]);
		bool pager = source != 1;
		/* A program (not a pager) may bring its own window forward only if nothing is
		 * in front, the one in front is its own, or it asks with a time later than the
		 * person's last click or key there. */
		user_time_fresh(active);
		Time last = last_user_time;
		if (active && active->has_user_time && active->user_time > last)
			last = active->user_time;
		if (!pager && active && active != c && !same_program(active, c) &&
		    (when == CurrentTime || (last && when < last))) {
			/* A program pushing itself forward while the person works in another:
			 * it asks for attention instead. */
			debug("0x%lx: not brought forward (asked at %lu, last input %lu)", c->win, when, last);
			c->attention = true;
			set_net_state(c);
			return;
		}
		activate(c, when ? when : last_time, pager);
	} else if (t == A(NET_CLOSE_WINDOW)) {
		close_client(c, CARD32(e->data.l[0]));
	} else if (t == A(NET_WM_STATE)) {
		state_message(c, e);
	} else if (t == A(NET_WM_DESKTOP)) {
		send_to_desktop(c, CARD32(e->data.l[0]));
	} else if (t == A(NET_WM_MOVERESIZE)) {
		moveresize_message(c, e);
	} else if (t == A(NET_MOVERESIZE_WINDOW)) {
		long f = e->data.l[0];
		unsigned mask = 0;
		if (f & (1 << 8)) mask |= CWX;
		if (f & (1 << 9)) mask |= CWY;
		if (f & (1 << 10)) mask |= CWWidth;
		if (f & (1 << 11)) mask |= CWHeight;
		request_geometry(c, mask, (int)e->data.l[1], (int)e->data.l[2], (int)e->data.l[3], (int)e->data.l[4],
				 (int)(f & 0xff));
	} else if (t == A(NET_RESTACK_WINDOW)) {
		if (e->data.l[2] == Below || e->data.l[2] == BottomIf)
			lower_client(c);
		else
			raise_client(c);
	} else if (t == A(WM_CHANGE_STATE)) {
		if (e->data.l[0] == IconicState)
			minimise(c);
	}
}
