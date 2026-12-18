/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The keyboard and the pointer: the shortcuts, the title bar's lights and clicks,
 * moving and resizing, and going round the windows with Command-Tab.
 *
 *   Command-M  minimise          Command-W  close        Command-H  hide the program
 *   Command-Control-F  zoom      Command-Tab, Command-Shift-Tab  the switcher (switcher.c)
 *   Command-`  the program's next window (with Shift: the one before)
 *   Command-Option-Escape  Force Quit Applications (forcequit.c)
 *   Control-Left, Control-Right  the workspace before or after (round from 4 to 1)
 *   Control-Option-Shift-Left, -Right  the window to that workspace, and along
 *
 * Snapping, as Rectangle does it on the Mac (snap.c):
 *   Command-Option-Left, -Right  the left or right half; again: a third, two thirds, a half
 *   Command-Option-Up  all the work area (zoom)    Command-Option-Down  the size before
 *   Command-Option-U, I, J, K  the top left, top right, bottom left, bottom right quarter
 *   Command-Option-C  in the middle, its size kept
 *
 * (Command is Mod4 and Option is Mod1, as G4 Linux's keyboards have them. F9, F10 and
 * F11 are the compositor's.) */
#include "wm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <X11/keysym.h>
#include <X11/extensions/sync.h>

enum { K_MIN, K_CLOSE, K_HIDE, K_ZOOM, K_NEXT, K_PREV, K_DESK_L, K_DESK_R, K_MOVE_L, K_MOVE_R, K_APP_NEXT, K_APP_PREV,
       K_FORCE_QUIT, K_SNAP };       /* (K_SNAP + a SNAP_ target or action: the snapping keys) */

static const struct { unsigned mods; KeySym sym; int action; } keys[] = {
	{Mod4Mask, XK_m, K_MIN},
	{Mod4Mask, XK_w, K_CLOSE},
	{Mod4Mask, XK_h, K_HIDE},
	{Mod4Mask | ControlMask, XK_f, K_ZOOM},
	{Mod4Mask, XK_Tab, K_NEXT},
	{Mod4Mask | ShiftMask, XK_Tab, K_PREV},
	{ControlMask, XK_Left, K_DESK_L},
	{ControlMask, XK_Right, K_DESK_R},
	{ControlMask | Mod1Mask | ShiftMask, XK_Left, K_MOVE_L},
	{ControlMask | Mod1Mask | ShiftMask, XK_Right, K_MOVE_R},
	{Mod4Mask, XK_grave, K_APP_NEXT},
	{Mod4Mask | ShiftMask, XK_grave, K_APP_PREV},
	{Mod4Mask | Mod1Mask, XK_Escape, K_FORCE_QUIT},
	{Mod4Mask | Mod1Mask, XK_Left, K_SNAP + SNAP_LEFT},
	{Mod4Mask | Mod1Mask, XK_Right, K_SNAP + SNAP_RIGHT},
	{Mod4Mask | Mod1Mask, XK_Up, K_SNAP + SNAP_FILL},
	{Mod4Mask | Mod1Mask, XK_Down, K_SNAP + SNAP_RESTORE},
	{Mod4Mask | Mod1Mask, XK_u, K_SNAP + SNAP_TL},
	{Mod4Mask | Mod1Mask, XK_i, K_SNAP + SNAP_TR},
	{Mod4Mask | Mod1Mask, XK_j, K_SNAP + SNAP_BL},
	{Mod4Mask | Mod1Mask, XK_k, K_SNAP + SNAP_BR},
	{Mod4Mask | Mod1Mask, XK_c, K_SNAP + SNAP_CENTRE},
};
#define NKEYS (sizeof keys / sizeof keys[0])
#define MODS (ShiftMask | ControlMask | Mod1Mask | Mod4Mask)

static KeyCode mod4_codes[16];
static int nmod4;

/* Which modifier bit Num Lock is (it varies), and which keys are Command. */
static void read_modifiers(void)
{
	XModifierKeymap *m = XGetModifierMapping(dpy);
	KeyCode nl = XKeysymToKeycode(dpy, XK_Num_Lock);
	numlock_mask = 0;
	nmod4 = 0;
	if (!m)
		return;
	for (int i = 0; i < 8; i++)
		for (int j = 0; j < m->max_keypermod; j++) {
			KeyCode k = m->modifiermap[i * m->max_keypermod + j];
			if (!k)
				continue;
			if (k == nl)
				numlock_mask = 1u << i;
			if (i == Mod4MapIndex && nmod4 < 16)
				mod4_codes[nmod4++] = k;
		}
	XFreeModifiermap(m);
}

void keys_grab(void)
{
	read_modifiers();
	XUngrabKey(dpy, AnyKey, AnyModifier, root);
	unsigned locks[4] = {0, LockMask, numlock_mask, numlock_mask | LockMask};
	for (unsigned i = 0; i < NKEYS; i++) {
		KeyCode code = XKeysymToKeycode(dpy, keys[i].sym);
		if (!code)
			continue;
		for (int l = 0; l < 4; l++) {
			if (l >= 2 && !numlock_mask)
				break;
			XGrabKey(dpy, code, keys[i].mods | locks[l], root, True, GrabModeAsync, GrabModeAsync);
		}
	}
}

/* ---- Going round the windows (Command-Tab, Command-`) ---- */

static struct {
	bool on;
	Client **list;
	int n, i;
	Client *orig;
	bool by_class;
} cyc;

static int by_stamp(const void *a, const void *b)
{
	const Client *x = *(Client *const *)a, *y = *(Client *const *)b;
	return x->focus_stamp < y->focus_stamp ? 1 : x->focus_stamp > y->focus_stamp ? -1 : 0;
}

static void end_cycle(bool keep)
{
	if (!cyc.on)
		return;
	cyc.on = false;
	cycling = false;
	XUngrabKeyboard(dpy, CurrentTime);
	if (!keep && cyc.orig)
		activate(cyc.orig, last_time, false);
	if (active)
		active->focus_stamp = ++focus_counter;
	free(cyc.list);
	cyc.list = NULL;
	cyc.n = 0;
}

void cycle_forget(Client *c)
{
	if (c == cyc.orig)
		cyc.orig = NULL;
	for (int i = 0; i < cyc.n; i++)
		if (cyc.list[i] == c) {
			memmove(cyc.list + i, cyc.list + i + 1, sizeof *cyc.list * (cyc.n - i - 1));
			cyc.n--;
			if (cyc.i >= i && cyc.i > 0)
				cyc.i--;
			break;
		}
	if (cyc.on && cyc.n == 0)
		end_cycle(true);
}

static bool mod4_down(void)
{
	char k[32];
	XQueryKeymap(dpy, k);
	for (int i = 0; i < nmod4; i++)
		if (k[mod4_codes[i] / 8] & (1 << (mod4_codes[i] % 8)))
			return true;
	return false;
}

bool mod4_held(void)
{
	return mod4_down();
}

bool is_mod4_key(KeyCode k)
{
	for (int i = 0; i < nmod4; i++)
		if (k == mod4_codes[i])
			return true;
	return false;
}

static void cycle(int dir, bool by_class, Time t)
{
	if (cyc.on) {
		if (cyc.n > 1) {
			cyc.i = (cyc.i + dir + cyc.n) % cyc.n;
			activate(cyc.list[cyc.i], t, false);
		}
		return;
	}
	if (by_class && !active)
		return;
	int n = 0;
	for (Client *c = clients; c; c = c->next)
		n++;
	Client **list = malloc(sizeof *list * (n ? n : 1));
	if (!list)
		return;
	n = 0;
	for (Client *c = clients; c; c = c->next) {
		if (!c->visible || !focusable(c) || owner_of(c) || c->skip_taskbar)
			continue;
		if (c->type != T_NORMAL && c->type != T_DIALOG && c->type != T_UTILITY && c->type != T_TOOLBAR)
			continue;
		/* (The program as the Dock sees it: Claude's windows apart from Terminal's.) */
		if (by_class && strcmp(app_key(c), app_key(active)))
			continue;
		list[n++] = c;
	}
	qsort(list, n, sizeof *list, by_stamp);
	if (n < 2) {
		if (n == 1 && list[0] != active)
			activate(list[0], t, false);
		free(list);
		return;
	}
	cyc.list = list;
	cyc.n = n;
	cyc.orig = active;
	cyc.by_class = by_class;
	cyc.i = dir > 0 ? 1 : n - 1;
	if (XGrabKeyboard(dpy, root, True, GrabModeAsync, GrabModeAsync, t) == GrabSuccess) {
		cyc.on = true;
		cycling = true;
		activate(list[cyc.i], t, false);
		/* Command let go already (a quick press): that's the choice made. */
		if (!mod4_down())
			end_cycle(true);
	} else {
		activate(list[cyc.i], t, false);
		free(list);
		cyc.list = NULL;
		cyc.n = 0;
	}
}

/* ---- Keys ---- */

static void zoom(Client *c)
{
	bool full = c->max_v && c->max_h;
	set_maximised(c, !full, !full);
}

/* Hide the program: all its windows into the Dock (as the menu bar's Hide does); its
 * program as the Dock sees it (apps.c), so hiding Claude leaves Terminal. A window that
 * isn't one of a program's (a panel): just it. */
static void hide_program(Client *c)
{
	if (!app_window(c)) {
		minimise(c);
		return;
	}
	app_hide(c);
}

static void drag_key(XKeyEvent *e);

void handle_key(XKeyEvent *e)
{
	last_time = last_user_time = e->time;
	if (dragging()) {
		drag_key(e);
		return;
	}
	if (switcher_on()) {
		switcher_key(e);
		return;
	}
	KeySym sym = XLookupKeysym(e, 0);
	unsigned mods = e->state & MODS;
	if (cyc.on) {
		if (sym == XK_Escape)
			end_cycle(false);
		else if (sym == XK_Tab || sym == XK_ISO_Left_Tab) {
			/* (Going round a program's windows, then Tab: the switcher.) */
			end_cycle(true);
			switcher_start(mods & ShiftMask || sym == XK_ISO_Left_Tab ? -1 : 1, e->time);
		}
		else if (sym == XK_grave)
			cycle(mods & ShiftMask ? -1 : 1, true, e->time);
		else if (sym == XK_Return)
			end_cycle(true);
		return;
	}
	for (unsigned i = 0; i < NKEYS; i++) {
		if (keys[i].sym != sym || keys[i].mods != mods)
			continue;
		Client *c = active;
		unsigned long next = (cur_desktop + 1) % ndesktops, prev = (cur_desktop + ndesktops - 1) % ndesktops;
		if (keys[i].action >= K_SNAP) {
			snap_key(c, keys[i].action - K_SNAP);
			return;
		}
		switch (keys[i].action) {
		case K_MIN: if (c) minimise(c); break;
		case K_CLOSE: if (c) close_client(c, e->time); break;
		case K_HIDE: if (c) hide_program(c); break;
		case K_ZOOM: if (c) zoom(c); break;
		case K_NEXT: switcher_start(1, e->time); break;
		case K_PREV: switcher_start(-1, e->time); break;
		case K_FORCE_QUIT: fq_open(e->time); break;
		case K_APP_NEXT: cycle(1, true, e->time); break;
		case K_APP_PREV: cycle(-1, true, e->time); break;
		case K_DESK_L: switch_desktop(prev, e->time); break;
		case K_DESK_R: switch_desktop(next, e->time); break;
		case K_MOVE_L: case K_MOVE_R: {
			unsigned long d = keys[i].action == K_MOVE_L ? prev : next;
			if (c && c->desktop != ALL_DESKTOPS && c->type != T_DOCK && c->type != T_DESKTOP) {
				Client *top = c, *o;
				for (int k = 0; k < 32 && (o = owner_of(top)); k++)
					top = o;
				send_to_desktop(top, d);
				switch_desktop(d, e->time);
				activate(c, e->time, false);
			} else {
				switch_desktop(d, e->time);
			}
			break;
		}
		}
		return;
	}
}

void handle_key_release(XKeyEvent *e)
{
	last_time = e->time;
	if (switcher_on()) {
		switcher_release(e);
		return;
	}
	if (!cyc.on)
		return;
	for (int i = 0; i < nmod4; i++)
		if (e->keycode == mod4_codes[i]) {
			end_cycle(true);
			return;
		}
}

/* ---- Moving and resizing ---- */

static struct {
	Client *c;
	bool on, move, keyboard;
	int edges;
	int x0, y0;              /* the pointer where it started */
	Rect f;                  /* the frame's position and the window's size then */
	unsigned button;
	int kx, ky;              /* a drag by the keyboard: how far the arrows have gone */
	bool split;              /* resizing the edge snapped windows share (snap.c) */
	Client before;           /* moving: the window as it was (snapped, zoomed), for Escape */
	int target;              /* moving: the snap the pointer is at (SNAP_NONE: none) */
	Rect target_mon;         /* ...on that screen */
	bool say;                /* moving with the compositor's jelly on: _G4_MOVE_TO (move_say) */
	double real_at;          /* ...the last real move */
	bool behind;             /* ...and the real window not where it's said to be yet */
} drag;

#define REAL_MOVE_MS (1000.0 / 15)      /* (said moves: the real one at most 15 times a second) */

/* The compositor's jelly (wobbly windows) on? As the compositor reads it:
 * ~/.config/g4linux/effects, wobbly=1. Read as each drag starts. */
static bool wobbly_on(void)
{
	const char *home = getenv("HOME");
	char path[512], line[128];
	snprintf(path, sizeof path, "%s/.config/g4linux/effects", home ? home : "");
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	bool on = false;
	while (fgets(line, sizeof line, f))
		if (!strncmp(line, "wobbly=", 7))
			on = atoi(line + 7) != 0;
	fclose(f);
	return on;
}

static double now_ms(void);

/* The dragged window, and its dialogs that go with it, really where they're said to be. */
static void drag_catch_up(void)
{
	for (Client *t = clients; t; t = t->next)
		if (t->move_said)
			move_catch_up(t);
	drag.real_at = now_ms();
	drag.behind = false;
}

bool dragging(void) { return drag.on; }
Client *drag_client(void) { return drag.on ? drag.c : NULL; }

/* ---- Resizing in step with the program (_NET_WM_SYNC_REQUEST) ----
 * A program that says so (GTK does) is asked to tell, by an X Sync counter, when it has
 * drawn each new size; the next size waits for that. On a G4 a program may take a while
 * to draw, and sizes sent faster than it draws only pile up: the frame would run ahead
 * of what's in it. A program slow to answer (or that never does) isn't waited on long. */
#define SYNC_WAIT_MS 200

static struct {
	XSyncAlarm alarm;
	bool waiting, pending;
	double sent;
	int dx, dy;              /* the latest drag, waiting to be shown */
} sync_state;

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static bool sync_usable(Client *c)
{
	return has_sync && c->can_sync && c->sync_counter;
}

static void sync_reset(void)
{
	if (sync_state.alarm)
		XSyncDestroyAlarm(dpy, sync_state.alarm);
	sync_state.alarm = None;
	sync_state.waiting = sync_state.pending = false;
}

static void sync_request(Client *c)
{
	c->sync_value++;
	unsigned lo = (unsigned)(c->sync_value & 0xffffffff);
	int hi = (int)(c->sync_value >> 32);
	XEvent e;
	memset(&e, 0, sizeof e);
	e.xclient.type = ClientMessage;
	e.xclient.window = c->win;
	e.xclient.message_type = A(WM_PROTOCOLS);
	e.xclient.format = 32;
	e.xclient.data.l[0] = (long)A(NET_WM_SYNC_REQUEST);
	e.xclient.data.l[1] = (long)last_time;
	e.xclient.data.l[2] = (long)lo;
	e.xclient.data.l[3] = (long)hi;
	XSendEvent(dpy, c->win, False, NoEventMask, &e);
	XSyncAlarmAttributes a;
	memset(&a, 0, sizeof a);
	a.trigger.counter = c->sync_counter;
	a.trigger.value_type = XSyncAbsolute;
	XSyncIntsToValue(&a.trigger.wait_value, lo, hi);
	a.trigger.test_type = XSyncPositiveComparison;
	XSyncIntToValue(&a.delta, 0);
	a.events = True;
	unsigned long mask = XSyncCACounter | XSyncCAValueType | XSyncCAValue | XSyncCATestType | XSyncCADelta |
			     XSyncCAEvents;
	if (sync_state.alarm)
		XSyncChangeAlarm(dpy, sync_state.alarm, mask, &a);
	else
		sync_state.alarm = XSyncCreateAlarm(dpy, mask, &a);
	sync_state.waiting = true;
	sync_state.sent = now_ms();
}

/* How long until a program that hasn't answered stops being waited on (-1: nothing
 * waits). The main loop sleeps no longer than this. */
long drag_wait_ms(void)
{
	if (drag.on && drag.behind) {
		/* (the pointer stopped: the real window catches up) */
		double left = drag.real_at + REAL_MOVE_MS - now_ms();
		return left < 0 ? 0 : (long)left + 1;
	}
	if (!drag.on || !sync_state.waiting)
		return -1;
	double left = sync_state.sent + SYNC_WAIT_MS - now_ms();
	return left < 0 ? 0 : (long)left + 1;
}

static void drag_to(int dx, int dy);

static void sync_done(void)
{
	sync_state.waiting = false;
	if (sync_state.pending && drag.on) {
		sync_state.pending = false;
		drag_to(sync_state.dx, sync_state.dy);
	}
}

void drag_timer(void)
{
	if (drag.on && drag.behind && now_ms() - drag.real_at >= REAL_MOVE_MS)
		drag_catch_up();
	if (drag.on && sync_state.waiting && now_ms() - sync_state.sent >= SYNC_WAIT_MS)
		sync_done();
}

void drag_sync_alarm(XEvent *ev)
{
	XSyncAlarmNotifyEvent *e = (XSyncAlarmNotifyEvent *)ev;
	if (drag.on && sync_state.alarm && e->alarm == sync_state.alarm)
		sync_done();
}

/* A click on a title bar that may become a drag: once the pointer has moved a little. */
static struct {
	Client *c;
	int x, y;
} pending;

static struct {
	Window w;
	Time t;
	int x, y;
} last_click;

void drag_forget(Client *c)
{
	if (pending.c == c)
		pending.c = NULL;
	split_forget(c);
	seams_forget(c);
	snap_preview_forget(c);
	if (drag.on && drag.c == c) {
		XUngrabPointer(dpy, CurrentTime);
		XUngrabKeyboard(dpy, CurrentTime);
		sync_reset();
		split_end();
		drag.on = false;
		drag.c = NULL;
		drag.target = SNAP_NONE;
		drag.say = drag.behind = false;
		for (Client *t = clients; t; t = t->next)
			if (t != c && t->move_said)
				move_said_done(t);      /* (its dialogs, said to be going with it) */
	}
}

/* Moving keeps the arrow, as on the Mac (by the keyboard: the four-way arrows). */
static Cursor drag_cursor(bool keyboard)
{
	if (drag.move)
		return keyboard ? cur_move : cur_normal;
	return cur_resize[drag.edges & 15] ? cur_resize[drag.edges & 15] : cur_normal;
}

static bool by_keyboard;     /* the drag starting is a keyboard one (no button) */

void start_drag(Client *c, int edges, bool move, int x_root, int y_root, unsigned button)
{
	if (drag.on)
		end_drag(false);
	end_cycle(true);
	if (c->fullscreen || c->type == T_DOCK || c->type == T_DESKTOP)
		return;
	if (!move && !resizable(c))
		return;
	drag.move = move;
	drag.edges = edges;
	drag.button = button;
	drag.keyboard = false;
	drag.kx = drag.ky = 0;
	if (XGrabPointer(dpy, root, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync,
			 GrabModeAsync, None, drag_cursor(by_keyboard), CurrentTime) != GrabSuccess)
		return;
	if (!by_keyboard) {
		/* Only if the button is still held (let go before the grab, its release would
		 * be missed, and the window would follow the pointer with no button down). A
		 * program asking (a GTK header bar) may not say which: any of them. */
		Window r, ch;
		int rx, ry, wx, wy;
		unsigned mask = 0;
		XQueryPointer(dpy, root, &r, &ch, &rx, &ry, &wx, &wy, &mask);
		unsigned want = button >= 1 && button <= 5 ? (Button1Mask << (button - 1))
				 : (Button1Mask | Button2Mask | Button3Mask);
		if (!(mask & want)) {
			XUngrabPointer(dpy, CurrentTime);
			return;
		}
	}
	XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync, CurrentTime);
	drag.split = false;
	drag.target = SNAP_NONE;
	if (move) {
		/* A snapped or zoomed window taken hold of: its size from before, under the
		 * pointer where it was taken hold of; out of the snapped record. */
		drag.before = *c;
		snap_unsnap_at(c, x_root, y_root);
	} else {
		/* Resizing: an edge snapped windows share moves for them all; any other edge
		 * takes this one out of the record (it keeps its size). A zoomed window is no
		 * longer zoomed the way it's resized. */
		drag.split = split_begin(c, edges);
		if (!drag.split)
			snap_forget(c);
		if (c->max_h && (edges & (E_LEFT | E_RIGHT))) c->max_h = false;
		if (c->max_v && (edges & (E_TOP | E_BOTTOM))) c->max_v = false;
		set_net_state(c);
	}
	frame_update_grip(c);
	drag.c = c;
	drag.on = true;
	drag.x0 = x_root;
	drag.y0 = y_root;
	drag.f = (Rect){c->x, c->y, c->w, c->h};
	drag.say = move && !by_keyboard && compositing && wobbly_on();
	drag.real_at = now_ms();
	drag.behind = false;
	sync_reset();
	if (!move && sync_usable(c)) {
		/* Counting on from where its counter is. */
		XSyncValue v;
		if (XSyncQueryCounter(dpy, c->sync_counter, &v))
			c->sync_value = ((long long)XSyncValueHigh32(v) << 32) | XSyncValueLow32(v);
		else
			c->can_sync = false;     /* not a counter: not waited on, then */
		debug("0x%lx: resizing in step with it (counter 0x%lx at %lld)", c->win, c->sync_counter, c->sync_value);
	}
	debug("0x%lx: %s", c->win, move ? "moving" : "resizing");
}

void start_keyboard_drag(Client *c, bool move)
{
	Window r, ch;
	int rx, ry, wx, wy;
	unsigned mask;
	XQueryPointer(dpy, root, &r, &ch, &rx, &ry, &wx, &wy, &mask);
	by_keyboard = true;
	start_drag(c, move ? 0 : E_RIGHT | E_BOTTOM, move, rx, ry, 0);
	by_keyboard = false;
	drag.keyboard = drag.on;
}

void end_drag(bool cancel)
{
	if (!drag.on)
		return;
	XUngrabPointer(dpy, CurrentTime);
	XUngrabKeyboard(dpy, CurrentTime);
	Client *c = drag.c;
	/* Where the pointer let go, whether or not the program has caught up. */
	if (!cancel && c && sync_state.pending) {
		sync_state.waiting = false;
		sync_done();
	}
	sync_reset();
	split_end();
	snap_preview_hide();
	int target = drag.target;
	drag.target = SNAP_NONE;
	drag.on = false;
	drag.c = NULL;
	if (!c)
		return;
	if (cancel && drag.move) {
		/* Put back as it was before it was taken hold of: snapped, zoomed, or not. */
		Client *b = &drag.before;
		snap_set(c, b->snap);
		c->snap_step = b->snap_step;
		c->sx0 = b->sx0;
		c->sy0 = b->sy0;
		c->sx1 = b->sx1;
		c->sy1 = b->sy1;
		c->saved = b->saved;
		c->have_saved = b->have_saved;
		if (c->max_v != b->max_v || c->max_h != b->max_h) {
			c->max_v = b->max_v;
			c->max_h = b->max_h;
			set_net_state(c);
		}
		move_resize(c, b->x, b->y, b->w, b->h);
	} else if (cancel) {
		move_resize(c, drag.f.x, drag.f.y, drag.f.w, drag.f.h);
	} else if (target != SNAP_NONE)
		snap_to_on(c, target, 0, drag.target_mon);     /* let go at an edge: snapped there */
	clamp_to_workarea(c);
	/* Said moves: the last real one, then _G4_MOVE_TO taken off (in that order). */
	for (Client *t = clients; t; t = t->next)
		if (t->move_said)
			move_said_done(t);
	drag.say = drag.behind = false;
	frame_update_grip(c);
	send_configure(c);
}

static int snap(int v, int edge)
{
	return abs(v - edge) < SNAP ? edge : v;
}

/* The drag, with the pointer dx, dy from where it started. */
static void drag_to(int dx, int dy)
{
	Client *c = drag.c;
	Rect wa = workarea_of(monitor_at(drag.x0 + dx, drag.y0 + dy));
	int fw = drag.f.w + c->ext.l + c->ext.r, fh = drag.f.h + c->ext.t + c->ext.b;
	if (drag.move) {
		int x = drag.f.x + dx, y = drag.f.y + dy;
		/* The edges of what shows (not a program's own shadow) snap to the work area's. */
		int vx = x + c->csd.l, vy = y + c->csd.t;
		int vw = fw - c->csd.l - c->csd.r, vh = fh - c->csd.t - c->csd.b;
		vx = snap(vx, wa.x);
		vx = snap(vx + vw, wa.x + wa.w) - vw;
		vy = snap(vy, wa.y);
		vy = snap(vy + vh, wa.y + wa.h) - vh;
		/* Never under the menu bar; never so low the title bar is out of reach. */
		if (vy < wa.y && c->type != T_SPLASH)
			vy = wa.y;
		if (vy > wa.y + wa.h - MIN(vh, TITLE_H))
			vy = wa.y + wa.h - MIN(vh, TITLE_H);
		x = vx - c->csd.l;
		y = vy - c->csd.t;
		int mx = x - c->x, my = y - c->y;
		if (drag.say) {
			/* Said at once; really moved now and then (move_say). */
			if (mx || my) {
				move_say(c, x, y);
				for (Client *t = clients; t; t = t->next)
					if (t->visible && t->modal && owner_of(t) == c)
						move_say(t, t->x + mx, t->y + my);
				drag.behind = true;
			}
			if (drag.behind && now_ms() - drag.real_at >= REAL_MOVE_MS)
				drag_catch_up();
		} else {
			move_resize(c, x, y, c->w, c->h);
			/* Its dialogs that it waits on go with it. */
			for (Client *t = clients; t; t = t->next)
				if (t->visible && t->modal && owner_of(t) == c && (mx || my))
					move_resize(t, t->x + mx, t->y + my, t->w, t->h);
		}
		/* Near an edge of the screen: where it will snap to, shown. */
		if (!drag.keyboard && snappable(c)) {
			Rect mon;
			int t = snap_target_at(drag.x0 + dx, drag.y0 + dy, &mon);
			if (t != drag.target || (t && memcmp(&mon, &drag.target_mon, sizeof mon))) {
				drag.target = t;
				drag.target_mon = mon;
				if (t)
					snap_preview_show(c, snap_target_frame(c, t, mon));
				else
					snap_preview_hide();
			}
		}
		return;
	}
	if (drag.split) {
		split_motion(dx, dy);
		return;
	}
	int x = drag.f.x, y = drag.f.y, w = fw, h = fh;
	if (drag.edges & E_LEFT) { x += dx; w -= dx; }
	if (drag.edges & E_RIGHT) w += dx;
	if (drag.edges & E_TOP) {
		int ny = MAX(drag.f.y + dy, wa.y - c->csd.t);
		h -= ny - drag.f.y;
		y = ny;
	}
	if (drag.edges & E_BOTTOM) h += dy;
	int cw = w - c->ext.l - c->ext.r, ch = h - c->ext.t - c->ext.b;
	constrain_size(c, &cw, &ch, true);
	/* The far edge stays put. */
	if (drag.edges & E_LEFT)
		x = drag.f.x + fw - (cw + c->ext.l + c->ext.r);
	if (drag.edges & E_TOP)
		y = drag.f.y + fh - (ch + c->ext.t + c->ext.b);
	if (x == c->x && y == c->y && cw == c->w && ch == c->h)
		return;
	if (sync_usable(c) && !drag.keyboard) {
		if (sync_state.waiting && now_ms() - sync_state.sent < SYNC_WAIT_MS) {
			/* Still drawing the last size: this one waits (only the latest is kept). */
			sync_state.pending = true;
			sync_state.dx = dx;
			sync_state.dy = dy;
			return;
		}
		if (cw != c->w || ch != c->h)
			sync_request(c);
	}
	move_resize(c, x, y, cw, ch);
}

static void drag_key(XKeyEvent *e)
{
	KeySym sym = XLookupKeysym(e, 0);
	int step = e->state & ShiftMask ? 1 : 10;
	if (sym == XK_Escape) {
		end_drag(true);
		return;
	}
	if (sym == XK_Return || sym == XK_KP_Enter || sym == XK_space) {
		end_drag(false);
		return;
	}
	if (!drag.keyboard) {
		/* (During a drag by the pointer, the workspaces still change by key, and the
		 * window goes along.) */
		unsigned mods = e->state & MODS;
		if (mods == ControlMask && (sym == XK_Left || sym == XK_Right))
			switch_desktop((cur_desktop + (sym == XK_Left ? ndesktops - 1 : 1)) % ndesktops, e->time);
		return;
	}
	if (sym == XK_Left) drag.kx -= step;
	else if (sym == XK_Right) drag.kx += step;
	else if (sym == XK_Up) drag.ky -= step;
	else if (sym == XK_Down) drag.ky += step;
	else return;
	drag_to(drag.kx, drag.ky);
}

/* ---- The pointer ---- */

static void title_action(Client *c, int b, Time t)
{
	switch (b) {
	case B_CLOSE: close_client(c, t); break;
	case B_MIN: minimise(c); break;
	case B_ZOOM: zoom(c); break;
	}
}

static void title_press(Client *c, XButtonEvent *e)
{
	if (e->button != Button1) {
		if (e->button == Button3 || e->button == Button2)
			activate(c, e->time, false);
		return;
	}
	int b = button_at(c, e->x, e->y);
	if (b >= 0 && button_enabled(c, b)) {
		c->pressed = b;
		c->pressed_in = 1;
		frame_redraw(c);
		return;
	}
	/* A double click: into the Dock, as on the Mac. */
	if (last_click.w == c->win && e->time - last_click.t < DOUBLE_CLICK_MS &&
	    abs(e->x_root - last_click.x) < 5 && abs(e->y_root - last_click.y) < 5) {
		last_click.w = None;
		pending.c = NULL;
		if (button_enabled(c, B_MIN))
			minimise(c);
		return;
	}
	last_click.w = c->win;
	last_click.t = e->time;
	last_click.x = e->x_root;
	last_click.y = e->y_root;
	activate(c, e->time, false);
	pending.c = c;
	pending.x = e->x_root;
	pending.y = e->y_root;
}

static int grip_edges(Client *c, int px, int py)
{
	int fw = frame_width(c), fh = frame_height(c), e = 0;
	if (px < GRIP) e |= E_LEFT;
	else if (px >= GRIP + fw) e |= E_RIGHT;
	if (py < GRIP) e |= E_TOP;
	else if (py >= GRIP + fh) e |= E_BOTTOM;
	/* Near a corner, along either edge: the corner. */
	if ((e & (E_TOP | E_BOTTOM)) && !(e & (E_LEFT | E_RIGHT))) {
		if (px < GRIP + GRIP_CORNER) e |= E_LEFT;
		else if (px >= GRIP + fw - GRIP_CORNER) e |= E_RIGHT;
	}
	if ((e & (E_LEFT | E_RIGHT)) && !(e & (E_TOP | E_BOTTOM))) {
		if (py < GRIP + GRIP_CORNER) e |= E_TOP;
		else if (py >= GRIP + fh - GRIP_CORNER) e |= E_BOTTOM;
	}
	return e;
}

void handle_button(XButtonEvent *e)
{
	last_time = last_user_time = e->time;
	if (drag.on) {
		/* (Another button pressed during a drag, or a click during one by the keyboard:
		 * it ends there.) */
		end_drag(false);
		return;
	}
	if (seam_press(e))
		return;
	Client *c = find_client(e->window);
	if (!c) {
		XAllowEvents(dpy, ReplayPointer, e->time);
		return;
	}
	if (e->window == c->frame) {
		/* One of our grabs on the frame. Option and a drag: move or resize. */
		bool alt = (e->state & Mod1Mask) && (e->button == Button1 || e->button == Button3);
		if (alt && c->type != T_DOCK && c->type != T_DESKTOP && c->type != T_MENU && !c->fullscreen) {
			XAllowEvents(dpy, AsyncPointer, e->time);
			activate(c, e->time, false);
			int edges = 0;
			if (e->button == Button3) {
				Rect f = frame_rect(c);
				edges = (e->x_root < f.x + f.w / 2 ? E_LEFT : E_RIGHT) | (e->y_root < f.y + f.h / 2 ? E_TOP : E_BOTTOM);
			}
			start_drag(c, edges, e->button == Button1, e->x_root, e->y_root, e->button);
			return;
		}
		/* A click on a window behind: it comes forward, and the click goes on to it.
		 * (Not for the lights: a window behind can be closed without coming forward;
		 * nor for the wheel.) */
		int lx = e->x_root - c->x, ly = e->y_root - c->y;
		bool light = c->title && ly < title_h(c) && button_at(c, lx, ly) >= 0;
		if (!light && e->button >= Button1 && e->button <= Button3 && c->type != T_DOCK)
			activate(c, e->time, false);
		XAllowEvents(dpy, ReplayPointer, e->time);
		return;
	}
	if (e->window == c->title) {
		title_press(c, e);
		return;
	}
	if (e->window == c->grip && e->button == Button1) {
		int edges = grip_edges(c, e->x, e->y);
		activate(c, e->time, false);
		if (edges)
			start_drag(c, edges, false, e->x_root, e->y_root, Button1);
	}
}

void handle_button_release(XButtonEvent *e)
{
	last_time = e->time;
	if (drag.on) {
		if (!drag.keyboard && (!drag.button || e->button == drag.button))
			end_drag(false);
		return;
	}
	pending.c = NULL;
	Client *c = find_client(e->window);
	if (!c || e->window != c->title || c->pressed < 0)
		return;
	int b = c->pressed;
	bool in = button_at(c, e->x, e->y) == b;
	c->pressed = -1;
	c->pressed_in = 0;
	c->hover = in_button_group(c, e->x, e->y);
	frame_redraw(c);
	if (in && button_enabled(c, b))
		title_action(c, b, e->time);
}

void handle_motion(XMotionEvent *e)
{
	XEvent ev;
	/* Only the latest: on a slow G4 a queue of motions would trail behind. */
	while (XCheckTypedWindowEvent(dpy, e->window, MotionNotify, &ev))
		*e = ev.xmotion;
	last_time = e->time;
	if (drag.on) {
		if (drag.keyboard)
			return;
		unsigned held = drag.button >= 1 && drag.button <= 5 ? (Button1Mask << (drag.button - 1))
				: (Button1Mask | Button2Mask | Button3Mask);
		if (!(e->state & held)) {
			end_drag(false);        /* its release was missed: it's over */
			return;
		}
		drag_to(e->x_root - drag.x0, e->y_root - drag.y0);
		return;
	}
	Client *c = find_client(e->window);
	if (!c)
		return;
	if (e->window == c->title) {
		if (pending.c == c && (e->state & Button1Mask) &&
		    (abs(e->x_root - pending.x) >= DRAG_START || abs(e->y_root - pending.y) >= DRAG_START)) {
			pending.c = NULL;
			last_click.w = None;
			start_drag(c, 0, true, pending.x, pending.y, Button1);
			if (drag.on)
				drag_to(e->x_root - drag.x0, e->y_root - drag.y0);
			return;
		}
		int hover = in_button_group(c, e->x, e->y);
		int in = c->pressed >= 0 && button_at(c, e->x, e->y) == c->pressed;
		if (hover != c->hover || in != c->pressed_in) {
			c->hover = hover;
			c->pressed_in = in;
			frame_redraw(c);
		}
	} else if (e->window == c->grip) {
		int edges = grip_edges(c, e->x, e->y);
		if (edges != c->grip_cur) {
			c->grip_cur = edges;
			XDefineCursor(dpy, c->grip, edges ? cur_resize[edges] : None);
		}
	}
}

void handle_crossing(XCrossingEvent *e)
{
	Client *c = find_client(e->window);
	if (!c || e->window != c->title)
		return;
	int hover = e->type == EnterNotify && in_button_group(c, e->x, e->y);
	if (hover != c->hover) {
		c->hover = hover;
		frame_redraw(c);
	}
}
