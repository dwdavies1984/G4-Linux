/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-wm: G4 Linux's window manager.
 *
 * Mac OS X's frames (a title bar with its traffic lights, round top corners) around
 * every program's window, drawn with cairo and shaped by X itself so they look right
 * with or without the compositor; workspaces, the Dock's minimising, full screen and
 * zoom; snapping and tiling (snap.c, assist.c); the Command-Tab switcher (switcher.c)
 * and Force Quit Applications (forcequit.c), knowing programs as the Dock does (apps.c);
 * and the ICCCM and EWMH, so every kind of program is at home.
 *
 *   g4-wm [--replace] [--debug]
 *
 * --replace takes over from the window manager running (WM_S0, as the ICCCM has it).
 * SIGHUP starts it afresh, keeping every window; SIGTERM ends it, leaving every window
 * where it was. Its log is ~/.cache/g4-wm.log. */
#include "wm.h"

#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>
#include <X11/Xproto.h>
#include <X11/cursorfont.h>
#include <X11/Xcursor/Xcursor.h>
#include <X11/extensions/shape.h>
#include <X11/extensions/sync.h>
#include <X11/extensions/Xinerama.h>
#include <X11/extensions/Xrandr.h>

Display *dpy;
int scr;
Window root, wmwin;
int sw, sh;
Client *clients;
Client *active;
unsigned long cur_desktop;
unsigned long ndesktops = NDESKTOPS;
Time last_time, last_user_time;
int shape_event, sync_event;
bool has_shape, has_xinerama, has_sync;
unsigned numlock_mask;
bool debug_on;
XContext ctx_client;
unsigned long focus_counter;
bool dirty_stack, dirty_lists, dirty_workarea, dirty_titles;
Cursor cur_normal, cur_move, cur_resize[16], cur_col, cur_row;

static volatile sig_atomic_t want_quit, want_restart, want_census;
static bool replaced;           /* another window manager took over (WM_S0) */
static int sync_major;
static int wake[2] = {-1, -1};
static bool other_wm;
static Atom wm_sn;

/* ---- Errors ---- */

/* Programs' windows vanish at any moment, between any two of our requests: errors
 * about them are expected, and only noted. Anything else is logged (not too often). */
static int on_x_error(Display *d, XErrorEvent *e)
{
	(void)d;
	bool expected = e->error_code == BadWindow || e->error_code == BadDrawable ||
		(e->error_code == BadMatch && (e->request_code == X_SetInputFocus || e->request_code == X_ConfigureWindow)) ||
		(e->error_code == BadAccess && e->request_code == X_GrabButton) ||
		(e->error_code == BadValue && e->request_code == X_KillClient) ||
		(sync_major && e->request_code == sync_major);     /* a program's counter gone */
	if (expected) {
		debug("X error %d (request %d.%d) on 0x%lx: ignored", e->error_code, e->request_code, e->minor_code,
		      e->resourceid);
		return 0;
	}
	static time_t window_start;
	static int count;
	time_t now = time(NULL);
	if (now - window_start > 60) {
		window_start = now;
		count = 0;
	}
	if (++count <= 20) {
		char text[128] = "";
		XGetErrorText(dpy, e->error_code, text, sizeof text);
		say("X error: %s (request %d.%d, resource 0x%lx)", text, e->request_code, e->minor_code, e->resourceid);
		if (e->error_code == BadAccess && e->request_code == X_GrabKey)
			say("(a key g4-wm uses is taken by another program)");
	}
	return 0;
}

static int on_start_error(Display *d, XErrorEvent *e)
{
	(void)d;
	if (e->error_code == BadAccess && e->request_code == X_ChangeWindowAttributes)
		other_wm = true;
	return 0;
}

static int on_io_error(Display *d)
{
	(void)d;
	say("the X server has gone: leaving");
	exit(0);
}

/* ---- Signals ---- */

static void on_signal(int sig)
{
	if (sig == SIGHUP)
		want_restart = 1;
	else if (sig == SIGUSR1)
		want_census = 1;          /* (what wakes g4-wm: log.c) */
	else
		want_quit = 1;
	int saved = errno;
	if (wake[1] >= 0 && write(wake[1], "", 1) < 0) {
		/* (full: it's awake already) */
	}
	errno = saved;
}


static void signals_init(void)
{
	if (pipe(wake) == 0) {
		fcntl(wake[0], F_SETFL, O_NONBLOCK);
		fcntl(wake[1], F_SETFL, O_NONBLOCK);
		fcntl(wake[0], F_SETFD, FD_CLOEXEC);
		fcntl(wake[1], F_SETFD, FD_CLOEXEC);
	}
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGUSR1, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	sa.sa_handler = SIG_IGN;
	sa.sa_flags = SA_NOCLDWAIT;
	sigaction(SIGCHLD, &sa, NULL);
}

/* ---- Becoming the window manager ---- */

/* WM_S0, as the ICCCM's managers do: told to (--replace), the one running is asked
 * to go by our taking it, and we wait for it to. */
static bool take_selection(bool replace)
{
	char name[32];
	snprintf(name, sizeof name, "WM_S%d", scr);
	wm_sn = XInternAtom(dpy, name, False);
	Window old = XGetSelectionOwner(dpy, wm_sn);
	if (old && !replace) {
		fprintf(stderr, "g4-wm: another window manager is running (g4-wm --replace takes over from it)\n");
		say("another window manager is running: not starting");
		return false;
	}
	if (old)
		XSelectInput(dpy, old, StructureNotifyMask);
	XSync(dpy, False);
	Time t = server_time();
	XSetSelectionOwner(dpy, wm_sn, wmwin, t);
	if (XGetSelectionOwner(dpy, wm_sn) != wmwin) {
		fprintf(stderr, "g4-wm: couldn't become the window manager\n");
		say("couldn't take %s", name);
		return false;
	}
	if (old) {
		say("taking over from the window manager running (0x%lx)", old);
		XEvent e;
		for (int i = 0; i < 200; i++) {
			if (XCheckTypedWindowEvent(dpy, old, DestroyNotify, &e))
				break;
			if (i == 199)
				say("the old window manager hasn't left after 10 seconds: going on");
			struct timespec ts = {0, 50 * 1000000L};
			nanosleep(&ts, NULL);
		}
	}
	XEvent m;
	memset(&m, 0, sizeof m);
	m.xclient.type = ClientMessage;
	m.xclient.window = root;
	m.xclient.message_type = A(MANAGER);
	m.xclient.format = 32;
	m.xclient.data.l[0] = (long)t;
	m.xclient.data.l[1] = (long)wm_sn;
	m.xclient.data.l[2] = (long)wmwin;
	XSendEvent(dpy, root, False, StructureNotifyMask, &m);
	return true;
}

/* SubstructureRedirect on the root: only one program may have it. Told to replace a
 * window manager that doesn't follow the ICCCM's WM_S0 (Window Maker 0.96 doesn't),
 * after a second its connection is ended (the one its _NET_SUPPORTING_WM_CHECK window
 * belongs to): X gives its windows back to the root, and they're taken in from there. */
static bool take_root(bool replace)
{
	XSetErrorHandler(on_start_error);
	for (int i = 0; i < (replace ? 50 : 1); i++) {
		other_wm = false;
		XSelectInput(dpy, root, SubstructureRedirectMask | SubstructureNotifyMask | StructureNotifyMask |
				    PropertyChangeMask);
		XSync(dpy, False);
		if (!other_wm)
			break;
		if (i == 10) {
			Window w = get_window_prop(root, A(NET_SUPPORTING_WM_CHECK));
			if (w && w != wmwin) {
				say("the window manager running didn't leave when asked: ending its connection");
				XKillClient(dpy, w);
				XSync(dpy, False);
			}
		}
		struct timespec ts = {0, 100 * 1000000L};
		nanosleep(&ts, NULL);
	}
	XSetErrorHandler(on_x_error);
	if (other_wm) {
		fprintf(stderr, "g4-wm: another window manager is running\n");
		say("another window manager has the screen: not starting");
		return false;
	}
	return true;
}

static Cursor load_cursor(const char *name, unsigned fallback)
{
	Cursor c = XcursorLibraryLoadCursor(dpy, name);
	return c ? c : XCreateFontCursor(dpy, fallback);
}

static void cursors_init(void)
{
	/* The size G4 Linux's GTK settings give, unless set otherwise. */
	if (!getenv("XCURSOR_SIZE") && !XGetDefault(dpy, "Xcursor", "size"))
		XcursorSetDefaultSize(dpy, 24);
	cur_normal = load_cursor("left_ptr", XC_left_ptr);
	cur_move = load_cursor("fleur", XC_fleur);
	cur_resize[E_LEFT] = load_cursor("left_side", XC_left_side);
	cur_resize[E_RIGHT] = load_cursor("right_side", XC_right_side);
	cur_resize[E_TOP] = load_cursor("top_side", XC_top_side);
	cur_resize[E_BOTTOM] = load_cursor("bottom_side", XC_bottom_side);
	cur_resize[E_TOP | E_LEFT] = load_cursor("top_left_corner", XC_top_left_corner);
	cur_resize[E_TOP | E_RIGHT] = load_cursor("top_right_corner", XC_top_right_corner);
	cur_resize[E_BOTTOM | E_LEFT] = load_cursor("bottom_left_corner", XC_bottom_left_corner);
	cur_resize[E_BOTTOM | E_RIGHT] = load_cursor("bottom_right_corner", XC_bottom_right_corner);
	cur_col = load_cursor("col-resize", XC_sb_h_double_arrow);     /* (a seam between tiles) */
	cur_row = load_cursor("row-resize", XC_sb_v_double_arrow);
	XDefineCursor(dpy, root, cur_normal);
}

/* The windows already open (a restart, or taking over): taken in, bottom to top. */
static void adopt_windows(void)
{
	Window r, p, *kids = NULL;
	unsigned n = 0;
	if (!XQueryTree(dpy, root, &r, &p, &kids, &n))
		return;
	for (unsigned i = 0; i < n; i++)
		if (kids[i] != wmwin)
			manage(kids[i], true);
	if (kids)
		XFree(kids);
}

/* ---- Events ---- */

/* The screen has changed size (xrandr; a game switching mode; a projector). Full-screen,
 * zoomed and snapped windows follow it (their places are kept as states and fractions);
 * the rest are fitted to it, every Space's, and given back their places when the screen
 * returns to the size they were arranged at, unless someone has moved them since. The
 * work area follows the menu bar and Dock (update_workarea), which move by themselves. */
static int randr_event = -1;    /* RandR's first event, if X has it */

/* The displays rearranged, or another made the main one, the screen the same size (Displays;
 * a display plugged in beside a mirrored one): no ConfigureNotify comes, so RandR says so.
 * The screens again; full-screen, zoomed and snapped windows to their display's new place. */
static void displays_moved(void)
{
	Rect *m;
	int n = monitor_list(&m);
	Rect old[8];
	int n_old = MIN(n, 8);
	memcpy(old, m, n_old * sizeof *old);
	monitors_init();
	n = monitor_list(&m);
	if (n == n_old && !memcmp(old, m, n * sizeof *m))
		return;
	say("the displays are arranged anew: %d of them", n);
	for (Client *c = clients; c; c = c->next)
		if (c->has_strut)
			read_strut(c);
	for (Client *c = clients; c; c = c->next)
		if (c->fullscreen || c->max_v || c->max_h || c->snap)
			refit(c);
	dirty_workarea = dirty_stack = true;
}

static void root_resized(int w, int h)
{
	if (w == sw && h == sh) {
		displays_moved();
		return;
	}
	int osw = sw, osh = sh;
	say("the screen is now %dx%d (was %dx%d)", w, h, osw, osh);
	sw = w;
	sh = h;
	monitors_init();
	for (Client *c = clients; c; c = c->next)
		if (c->has_strut)
			read_strut(c);
	int restored = 0, fitted = 0;
	for (Client *c = clients; c; c = c->next) {
		if (c->fullscreen || c->max_v || c->max_h || c->snap) {
			refit(c);
			continue;
		}
		if (!c->decorated || c->type == T_DOCK || c->type == T_DESKTOP)
			continue;
		Rect now = {c->x, c->y, c->w, c->h};
		bool untouched = c->home.valid && !memcmp(&now, &c->fit, sizeof now);
		if (untouched && c->home.sw == sw && c->home.sh == sh) {
			move_resize(c, c->home.r.x, c->home.r.y, c->home.r.w, c->home.r.h);
			c->home.valid = false;
			clamp_to_workarea(c);
			restored++;
			continue;
		}
		/* (arranged at the size before: that's the place to give back) */
		if (!untouched) {
			c->home.sw = osw;
			c->home.sh = osh;
			c->home.r = now;
			c->home.valid = true;
		}
		fit_to_screen(c);
		c->fit = (Rect){c->x, c->y, c->w, c->h};
		fitted++;
	}
	if (restored || fitted)
		debug("%d window(s) given back their places, %d fitted", restored, fitted);
	dirty_workarea = dirty_stack = true;
}

static bool trace_on;           /* G4_WM_TRACE: every event about windows coming and going */

static void handle_event(XEvent *e)
{
	Client *c;
	if (census_on)
		census_event(e);
	if (assist_shown() && assist_event(e))
		return;                 /* (Snap Assist's cards, while they show) */
	if (switcher_event(e) || fq_event(e))
		return;                 /* (the switcher's panel, Force Quit's window) */
	if (trace_on && (e->type == MapRequest || e->type == UnmapNotify || e->type == DestroyNotify ||
			 e->type == ReparentNotify || e->type == CreateNotify))
		debug("event %d on 0x%lx for 0x%lx, serial %lu (next %lu)", e->type, e->xany.window,
		      e->type == MapRequest ? e->xmaprequest.window : e->type == UnmapNotify ? e->xunmap.window :
		      e->type == DestroyNotify ? e->xdestroywindow.window : e->type == ReparentNotify ?
		      e->xreparent.window : e->xcreatewindow.window, e->xany.serial, NextRequest(dpy));
	switch (e->type) {
	case MapRequest:
		map_request(e->xmaprequest.window);
		break;
	case ConfigureRequest:
		configure_request(&e->xconfigurerequest);
		break;
	case UnmapNotify:
		c = client_of(e->xunmap.window);
		if (!c || e->xany.serial < c->serial)
			break;          /* (not ours, or about an earlier window with its id) */
		if (e->xunmap.event == c->frame) {
			if (c->ignore_unmap > 0)
				c->ignore_unmap--;
			else
				unmanage(c, U_WITHDRAWN);
		} else if (e->xunmap.send_event && e->xunmap.event == root) {
			/* The ICCCM's way to withdraw a window that isn't mapped (minimised). */
			if (!c->visible)
				unmanage(c, U_WITHDRAWN);
		}
		break;
	case DestroyNotify:
		if ((c = client_of(e->xdestroywindow.window))) {
			if (e->xany.serial < c->serial)
				break;
			unmanage(c, U_DESTROYED);
		} else if ((c = find_client(e->xdestroywindow.window)) && c->user_time_win == e->xdestroywindow.window) {
			XDeleteContext(dpy, c->user_time_win, ctx_client);
			c->user_time_win = c->win;
		}
		break;
	case ReparentNotify:
		c = client_of(e->xreparent.window);
		if (c && e->xreparent.parent != c->frame && e->xany.serial >= c->serial) {
			/* Taken elsewhere by its program (into another, say): not ours now. */
			if (!fq_is_own(c->win))
				XRemoveFromSaveSet(dpy, c->win);
			unmanage(c, U_DESTROYED);
		}
		break;
	case PropertyNotify:
		last_time = e->xproperty.time;
		if (e->xproperty.window == root && e->xproperty.atom == A(G4_APPEARANCE))
			look_changed();     /* (Light or Dark, or the accent, chosen in Settings) */
		if (e->xproperty.window == root || e->xproperty.window == wmwin)
			break;
		if ((c = find_client(e->xproperty.window)))
			property_changed(c, e->xproperty.atom, e->xproperty.state);
		break;
	case ClientMessage:
		handle_client_message(&e->xclient);
		break;
	case ButtonPress:
		handle_button(&e->xbutton);
		break;
	case ButtonRelease:
		handle_button_release(&e->xbutton);
		break;
	case MotionNotify:
		handle_motion(&e->xmotion);
		break;
	case EnterNotify:
	case LeaveNotify:
		last_time = e->xcrossing.time;
		if (e->type == EnterNotify && reveal_enter(&e->xcrossing))
			break;
		handle_crossing(&e->xcrossing);
		break;
	case KeyPress:
		handle_key(&e->xkey);
		break;
	case KeyRelease:
		handle_key_release(&e->xkey);
		break;
	case FocusIn:
		/* A program moving the keyboard to another of its windows itself. */
		if (e->xfocus.mode == NotifyGrab || e->xfocus.mode == NotifyUngrab)
			break;
		if (e->xfocus.detail == NotifyPointer || e->xfocus.detail == NotifyPointerRoot ||
		    e->xfocus.detail == NotifyDetailNone)
			break;
		c = client_of(e->xfocus.window);
		if (c && c->parked && !cycling) {
			/* (Parked on another workspace, it took the keyboard itself: given back.) */
			debug("0x%lx (parked) took the focus: given back", c->win);
			focus_client(active && active->visible ? active : NULL, last_time);
			break;
		}
		if (c && c != active && c->visible && !cycling) {
			debug("0x%lx took the focus itself (detail %d)", c->win, e->xfocus.detail);
			set_active(c);
		}
		break;
	case Expose:
		snap_expose(&e->xexpose);
		break;
	case ConfigureNotify:
		if (e->xconfigure.window == root)
			root_resized(e->xconfigure.width, e->xconfigure.height);
		break;
	case MappingNotify:
		XRefreshKeyboardMapping(&e->xmapping);
		if (e->xmapping.request == MappingKeyboard || e->xmapping.request == MappingModifier) {
			keys_grab();
			for (c = clients; c; c = c->next)
				grab_buttons(c, c == active);
		}
		break;
	case SelectionClear:
		if (e->xselectionclear.selection == wm_sn && e->xselectionclear.window == wmwin) {
			say("another window manager is taking over: standing by until it leaves");
			replaced = true;
		}
		break;
	case SelectionRequest: {
		XSelectionEvent r;
		memset(&r, 0, sizeof r);
		r.type = SelectionNotify;
		r.requestor = e->xselectionrequest.requestor;
		r.selection = e->xselectionrequest.selection;
		r.target = e->xselectionrequest.target;
		r.property = None;
		r.time = e->xselectionrequest.time;
		XSendEvent(dpy, r.requestor, False, NoEventMask, (XEvent *)&r);
		break;
	}
	default:
		if (reveal_cursor_event(e)) {
			/* (the pointer's picture: a game's full-screen window hiding it) */
		} else if (desk_selection_event(e)) {
			/* (a compositor come or gone) */
		} else if (has_sync && e->type == sync_event + XSyncAlarmNotify) {
			drag_sync_alarm(e);
		} else if (randr_event >= 0 && e->type == randr_event + RRScreenChangeNotify) {
			XRRUpdateConfiguration(e);
			XRRScreenChangeNotifyEvent *re = (XRRScreenChangeNotifyEvent *)e;
			root_resized(re->width, re->height);     /* (the same size: displays_moved) */
		} else if (has_shape && e->type == shape_event + ShapeNotify) {
			XShapeEvent *se = (XShapeEvent *)e;
			if (se->kind == ShapeBounding && (c = client_of(se->window)))
				client_shape_changed(c);
		}
		break;
	}
}

/* What waited for the events to be handled: done once, however many asked. */
static void flush_dirty(void)
{
	if (dirty_titles) {
		dirty_titles = false;
		for (Client *c = clients; c; c = c->next)
			if (c->name_dirty) {
				c->name_dirty = false;
				read_name(c);
				frame_redraw(c);
			}
	}
	if (dirty_workarea) {
		dirty_workarea = false;
		update_workarea();
	}
	if (dirty_stack) {
		dirty_stack = false;
		restack();
	}
	if (dirty_lists) {
		dirty_lists = false;
		update_client_lists();
	}
}

static void run(void)
{
	int xfd = ConnectionNumber(dpy);
	while (!want_quit && !want_restart && !replaced) {
		while (XPending(dpy) && !want_quit && !want_restart && !replaced) {
			XEvent e;
			XNextEvent(dpy, &e);
			handle_event(&e);
		}
		if (replaced)
			break;
		flush_dirty();
		XFlush(dpy);
		if (XPending(dpy) || want_quit || want_restart)
			continue;
		fd_set rd;
		FD_ZERO(&rd);
		FD_SET(xfd, &rd);
		if (wake[0] >= 0)
			FD_SET(wake[0], &rd);
		int top = MAX(xfd, wake[0]);
		/* (Asleep until an event, or until a program being resized has been waited
		 * on long enough.) */
		apps_warm();               /* (new windows' programs and icons, while it's quiet) */
		if (XPending(dpy))
			continue;
		long wait = drag_wait_ms(), fade = snap_wait_ms(), rv = reveal_wait_ms(), fq = fq_wait_ms();
		if (fade >= 0 && (wait < 0 || fade < wait))
			wait = fade;           /* (the snap preview fading in or out) */
		if (rv >= 0 && (wait < 0 || rv < wait))
			wait = rv;             /* (a panel over full screen: has the pointer left it?) */
		if (fq >= 0 && (wait < 0 || fq < wait))
			wait = fq;             /* (Force Quit: pings, a close watched, a process ending) */
		struct timeval tv = {wait / 1000, (wait % 1000) * 1000};
		int n = select(top + 1, &rd, NULL, NULL, wait >= 0 ? &tv : NULL);
		if (n < 0 && errno != EINTR)
			break;
		if (census_on)
			census_wake(n == 0 ? 1 : wake[0] >= 0 && FD_ISSET(wake[0], &rd) && !FD_ISSET(xfd, &rd) ? 2 : 0);
		if (want_census) {
			want_census = 0;
			census_toggle();
		}
		if (n == 0)
			drag_timer();
		snap_timer();
		reveal_timer();
		fq_timer();
		if (wake[0] >= 0 && FD_ISSET(wake[0], &rd)) {
			char b[16];
			while (read(wake[0], b, sizeof b) > 0) {
			}
		}
	}
}

/* Leaving: every window put back on the root where it was, so nothing is lost. */
static void leave(bool restarting)
{
	if (dragging())
		end_drag(false);
	for (Client *c = clients; c; c = c->next)
		snap_save(c);
	unmanage_all();
	ewmh_quit(restarting);
	XUngrabKey(dpy, AnyKey, AnyModifier, root);
	XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
	XDestroyWindow(dpy, wmwin);
	XSync(dpy, False);
	XCloseDisplay(dpy);
}

/* Replaced by another window manager (one being tried out, say): the session lasts as
 * long as g4-wm does, so it doesn't end. It waits for the other one to leave (its WM_S0
 * window to go), then starts afresh and takes the windows back. SIGTERM still ends it. */
static void stand_by(void)
{
	Display *d = XOpenDisplay(NULL);
	if (!d)
		return;
	char name[32];
	snprintf(name, sizeof name, "WM_S%d", scr);
	Atom sel = XInternAtom(d, name, False);
	Window owner = XGetSelectionOwner(d, sel);
	if (owner) {
		XSelectInput(d, owner, StructureNotifyMask);
		XSync(d, False);
	}
	int fd = ConnectionNumber(d);
	while (!want_quit && owner && XGetSelectionOwner(d, sel) == owner) {
		bool gone = false;
		while (XPending(d)) {
			XEvent e;
			XNextEvent(d, &e);
			gone |= e.type == DestroyNotify && e.xdestroywindow.window == owner;
		}
		if (gone)
			break;
		fd_set rd;
		FD_ZERO(&rd);
		FD_SET(fd, &rd);
		if (wake[0] >= 0)
			FD_SET(wake[0], &rd);
		struct timeval tv = {5, 0};      /* (and a look now and then, in case) */
		select(MAX(fd, wake[0]) + 1, &rd, NULL, NULL, &tv);
		if (wake[0] >= 0 && FD_ISSET(wake[0], &rd)) {
			char b[16];
			while (read(wake[0], b, sizeof b) > 0) {
			}
		}
	}
	XCloseDisplay(d);
}

static void usage(FILE *f)
{
	fprintf(f, "usage: g4-wm [--replace] [--debug] [--version]\n"
		   "  --replace  take over from the window manager running\n"
		   "  --debug    log everything (to ~/.cache/g4-wm.log and the terminal)\n");
}

int main(int argc, char **argv)
{
	bool replace = false;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--replace"))
			replace = true;
		else if (!strcmp(argv[i], "--debug"))
			debug_on = true;
		else if (!strcmp(argv[i], "--version")) {
			printf("g4-wm %s, G4 Linux's window manager\n", WM_VERSION);
			return 0;
		} else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			usage(stdout);
			return 0;
		} else {
			usage(stderr);
			return 2;
		}
	}
	if (getenv("G4_WM_DEBUG"))
		debug_on = true;
	trace_on = debug_on && getenv("G4_WM_TRACE");
	setlocale(LC_ALL, "");
	if (!XSupportsLocale())
		setlocale(LC_ALL, "C");
	dpy = XOpenDisplay(NULL);
	if (!dpy) {
		fprintf(stderr, "g4-wm: can't open the display %s\n", getenv("DISPLAY") ? getenv("DISPLAY") : "(none)");
		return 1;
	}
	fcntl(ConnectionNumber(dpy), F_SETFD, FD_CLOEXEC);
	scr = DefaultScreen(dpy);
	root = RootWindow(dpy, scr);
	sw = DisplayWidth(dpy, scr);
	sh = DisplayHeight(dpy, scr);
	log_open();
	say("g4-wm %s starting on %s (%dx%d)", WM_VERSION, DisplayString(dpy), sw, sh);
	XSetIOErrorHandler(on_io_error);
	XSetErrorHandler(on_x_error);
	atoms_init();
	signals_init();

	/* Our own window: it says a window manager is here, owns WM_S0, and has the
	 * keyboard when no window does. */
	XSetWindowAttributes a;
	memset(&a, 0, sizeof a);
	a.override_redirect = True;
	a.event_mask = PropertyChangeMask;
	wmwin = XCreateWindow(dpy, root, -100, -100, 1, 1, 0, 0, InputOnly, CopyFromParent,
			      CWOverrideRedirect | CWEventMask, &a);
	XMapWindow(dpy, wmwin);
	if (!take_selection(replace) || !take_root(replace))
		return 1;

	int er;
	has_shape = XShapeQueryExtension(dpy, &shape_event, &er);
	int xe, xr;
	has_xinerama = XineramaQueryExtension(dpy, &xe, &xr);
	if (XRRQueryExtension(dpy, &randr_event, &er))
		XRRSelectInput(dpy, root, RRScreenChangeNotifyMask);
	else
		randr_event = -1;
	int smaj, smin;
	has_sync = XSyncQueryExtension(dpy, &sync_event, &er) && XSyncInitialize(dpy, &smaj, &smin);
	int sev, serr;
	if (has_sync && !XQueryExtension(dpy, "SYNC", &sync_major, &sev, &serr))
		sync_major = 0;
	if (!has_shape)
		say("no Shape extension: square corners");
	ctx_client = XUniqueContext();
	cursors_init();
	frame_init();
	monitors_init();
	reveal_init();
	desk_init();
	Window was_active = get_window_prop(root, A(NET_ACTIVE_WINDOW));
	ewmh_init();
	keys_grab();
	look_init();
	apps_start();
	adopt_windows();
	flush_dirty();
	Client *c = client_of(was_active);
	if (c && c->visible)
		focus_client(c, CurrentTime);
	else
		focus_fallback(NULL, CurrentTime);
	say("managing %d window(s); workspace %lu", nstack, cur_desktop + 1);

	run();

	bool restarting = want_restart && !want_quit;
	say(replaced ? "letting the other window manager have the windows" : restarting ? "starting afresh" : "leaving");
	leave(restarting);
	if (replaced && !want_quit) {
		stand_by();
		if (want_quit) {
			say("leaving (while standing by)");
			return 0;
		}
		say("the other window manager has left: taking the windows back");
		restarting = true;
	}
	if (restarting) {
		execvp(argv[0], argv);
		say("couldn't start %s again: %s", argv[0], strerror(errno));
		execlp("g4-wm", "g4-wm", (char *)NULL);
		return 1;
	}
	return 0;
}
