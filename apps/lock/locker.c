/* SPDX-License-Identifier: GPL-2.0-or-later */
/* locker.c: holding the keyboard and pointer, covering the screens, reading the
 * password, and looking after the lock screen's two helpers (g4-lock-ui draws, and
 * g4-lock-auth checks the password).
 *
 * Fails closed: nothing here unlocks the screen except a password PAM has accepted.
 * The grabs are on the root window, so no window can lose them for us; the cover is
 * override-redirect, raised again whenever anything else is mapped or restacked;
 * and the X server keeps the cover after this process ends (RetainPermanent), with
 * the keyboard's focus on it, until the next g4-lock puts its own in its place.
 *
 * A compositor (g4-compositor) draws every window itself, into its overlay window, and
 * shows only what it draws: if it ever didn't draw the cover (out of graphics memory, a
 * fault, anything), the desktop would show through, locked. So with a compositor
 * running there are two covers: the usual one (32-bit, which also keeps a compositor
 * from setting itself aside for a full-screen window, as g4-compositor does), and an
 * opaque black one inside the compositor's overlay window, which X draws straight to
 * the screen above whatever the compositor draws. The lock screen and the saver are
 * drawn in that one. Both go up the moment the screen locks, before the lock screen
 * has drawn itself: black first, never the desktop. */
#define _GNU_SOURCE
#include "lock.h"

#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/keysym.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

Display *dpy;
bool locked, shown;
double last_input;

typedef struct {
	Window root, cover;
	Window overlay, inner;          /* the compositor's overlay window (held), and our cover in it */
	Visual *argb;                   /* a 32-bit visual for the cover, with a compositor */
	Colormap argb_cmap;
	int w, h;
	GC gc;
	unsigned long bg, fg, grey;
} Scr;

static Scr scr[MAX_SCREENS];
static int nscr;
static Window owner;                    /* holds the selection; `g4-lock --now` writes to it */
static Atom a_state, a_owners, a_instance, a_mode, a_cmd, a_sel, a_bypass, a_cm;
static bool have_composite;
static XFontStruct *font;
static Cursor blank;
static XIC xic;

static bool have_kbd, have_ptr;         /* the grabs */
static bool mapped;                     /* the cover is on the screen */
static double map_by;                   /* show it by then, whether the lock screen is ready or not */
static int view = VIEW_PASSWORD;
static Window old_focus;
static bool need_raise, dark;
static double next_raise_check, next_grab_try, request_until, next_request_try;
static int saver_x = -1, saver_y = -1;  /* where the pointer was when the screen saver began */

/* The password: never written anywhere, wiped after each try. */
static char pw[PW_MAX];
static int pw_len, pw_chars;
static bool caps;
static char message[200];
static int failures;
static double wait_until;               /* no tries until then, after several wrong ones */
static int delay_for(int failures);
static int wait_shown;

/* The lock screen (g4-lock-ui) */
static pid_t ui_pid;
static Window ui_win;                   /* its window, inside the cover: shown by the locker */
static int ui_cmd = -1, ui_out = -1;
static bool ui_ready;
static unsigned ping_sent, pong_got;    /* "ping N" / "pong N": a lock screen that stops answering is restarted */
static double ping_at, next_ping;
static double ui_restart_at, ui_deaths_since;
static int ui_deaths;
static char ui_buf[128];
static size_t ui_len;

/* The password check (g4-lock-auth) */
static pid_t auth_pid;
static int auth_out = -1;
static double auth_started;
static char auth_buf[2048];
static size_t auth_len;

double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

void say(const char *fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	fputs("g4-lock: ", stderr);
	vfprintf(stderr, fmt, a);
	fputc('\n', stderr);
	va_end(a);
}

static void wipe(void)
{
	explicit_bzero(pw, sizeof pw);
	pw_len = 0;
}

Window lock_root(void) { return scr[0].root; }

void lock_watchdog(void)
{
	/* (From a signal handler: kill() only.) */
	saver_kill_now();
	if (ui_pid > 0)
		kill(ui_pid, SIGKILL);
}

void set_state(const char *state)
{
	XChangeProperty(dpy, scr[0].root, a_state, XA_STRING, 8, PropModeReplace,
			(const unsigned char *)state, strlen(state));
	XFlush(dpy);
}

/* Where the lock screen and the saver are drawn: the cover inside the compositor's
 * overlay window when there is one, else the cover itself. */
static Window host(int s)
{
	return scr[s].inner ? scr[s].inner : scr[s].cover;
}

/* ---- The helpers ---- */

static void ui_send(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void ui_send(const char *fmt, ...)
{
	if (ui_cmd < 0)
		return;
	char line[300];
	va_list a;
	va_start(a, fmt);
	int n = vsnprintf(line, sizeof line - 1, fmt, a);
	va_end(a);
	if (n < 0)
		return;
	if (n > (int)sizeof line - 2)
		n = sizeof line - 2;
	line[n++] = '\n';
	/* Non-blocking: a lock screen that has stopped reading can't stop the locker. */
	if (write(ui_cmd, line, n) < 0) {
		/* (Gone, or full: its exit, if it has gone, comes with SIGCHLD.) */
	}
}

static const char *state_word(void)
{
	return auth_pid ? "busy" : wait_until > now() ? "wait" : "idle";
}

static void ui_tell_all(void)
{
	ui_send("locked %d", locked);
	ui_send("view %s", view == VIEW_SAVER ? "saver" : "password");
	ui_send("dots %d", pw_chars);
	ui_send("caps %d", caps);
	ui_send("state %s", state_word());
	ui_send("msg %s", message);
}

static void ui_start(void)
{
	if (ui_pid || !shown || !locked || !host(0))
		return;
	int cmd[2], out[2];
	if (pipe2(cmd, O_CLOEXEC) < 0)
		return;
	if (pipe2(out, O_CLOEXEC) < 0) {
		close(cmd[0]);
		close(cmd[1]);
		return;
	}
	char win[32];
	snprintf(win, sizeof win, "0x%lx", host(0));
	char *argv[] = {"g4-lock-ui", "--window", win, NULL};
	pid_t pid = spawn(LIBEXEC "/g4-lock-ui", argv, cmd[0], out[1], false, NULL);
	close(cmd[0]);
	close(out[1]);
	if (pid < 0) {
		close(cmd[1]);
		close(out[0]);
		return;
	}
	ui_pid = pid;
	ui_cmd = cmd[1];
	ui_out = out[0];
	ui_ready = false;
	ui_win = None;
	ui_len = 0;
	ping_sent = pong_got = 0;
	fcntl(ui_cmd, F_SETFL, O_NONBLOCK);
	fcntl(ui_out, F_SETFL, O_NONBLOCK);
	ui_tell_all();
}

static void ui_close(void)
{
	if (ui_cmd >= 0)
		close(ui_cmd);
	if (ui_out >= 0)
		close(ui_out);
	ui_cmd = ui_out = -1;
	ui_ready = false;
	ui_win = None;
}

static void ui_stop(void)
{
	ui_close();
	if (ui_pid)
		kill(ui_pid, SIGTERM);     /* (reaped when its SIGCHLD comes) */
	ui_pid = 0;
	ui_restart_at = 0;
}

/* ---- Drawing the plain screen ---- */

/* The lock screen of last resort: drawn by the locker itself whenever g4-lock-ui
 * isn't (starting, stopped, or missing). Core fonts, ASCII. */
static void draw_plain(int s)
{
	Scr *c = &scr[s];
	Window w = host(s);
	if (!w || !mapped)
		return;
	XClearWindow(dpy, w);
	if (s != 0 || !locked || ui_ready || view == VIEW_SAVER || !font)
		return;
	char stars[2 * 40 + 1] = "";
	for (int i = 0; i < pw_chars && i < 40; i++)
		strcat(stars, "* ");
	const char *lines[5] = {
		"This computer is locked.",
		"Type your password, then press Return.",
		stars,
		auth_pid ? "Checking the password..." : message,
		caps ? "Caps Lock is on." : "",
	};
	int lh = font->ascent + font->descent + 8;
	int y = c->h / 2 - 2 * lh;
	for (int i = 0; i < 5; i++, y += lh) {
		char line[200];
		size_t k = 0;
		/* Core fonts are Latin-1 at best: anything else shows as a question mark. */
		for (const unsigned char *p = (const unsigned char *)lines[i]; *p && k < sizeof line - 1; p++) {
			if (*p >= 0x80) {
				while ((p[1] & 0xc0) == 0x80)
					p++;
				line[k++] = *p == 0xe2 ? '\'' : '?';
			} else {
				line[k++] = *p;
			}
		}
		line[k] = 0;
		if (!k)
			continue;
		XSetForeground(dpy, c->gc, i == 1 || i == 4 ? c->grey : c->fg);
		int w = XTextWidth(font, line, k);
		XDrawString(dpy, host(s), c->gc, (c->w - w) / 2, y, line, k);
	}
}

static void redraw(void)
{
	if (!ui_ready && mapped)
		draw_plain(0);
	ui_tell_all();
}

/* ---- The cover ---- */

/* Is a compositor drawing this screen? (It owns _NET_WM_CM_Sn.) */
static bool compositor_on(int s)
{
	char name[32];
	snprintf(name, sizeof name, "_NET_WM_CM_S%d", s);
	return have_composite && XGetSelectionOwner(dpy, s == 0 ? a_cm : XInternAtom(dpy, name, False)) != None;
}

/* Our opaque black cover inside the compositor's overlay window (made if there's a
 * compositor and it isn't there yet). True if there is one now. */
static bool inner_create(int s)
{
	Scr *c = &scr[s];
	if (c->inner)
		return true;
	if (!compositor_on(s))
		return false;
	if (!c->overlay) {
		c->overlay = XCompositeGetOverlayWindow(dpy, c->root);
		/* (Told at once if the compositor takes it down, as it does to set itself aside.) */
		if (c->overlay)
			XSelectInput(dpy, c->overlay, StructureNotifyMask);
	}
	if (!c->overlay)
		return false;
	XSetWindowAttributes a = {0};
	a.background_pixel = BlackPixel(dpy, s);
	a.backing_store = NotUseful;
	a.event_mask = ExposureMask | StructureNotifyMask;
	c->inner = XCreateWindow(dpy, c->overlay, 0, 0, c->w, c->h, 0, CopyFromParent, InputOutput, CopyFromParent,
				 CWBackPixel | CWBackingStore | CWEventMask, &a);
	XStoreName(dpy, c->inner, "Lock Screen (over the compositor)");
	say("a compositor is drawing the screen: the lock screen goes in its overlay window too");
	return true;
}

static void covers_create(void)
{
	for (int s = 0; s < nscr; s++) {
		Scr *c = &scr[s];
		/* With a compositor: our cover in its overlay window first. */
		bool comp = compositor_on(s) && inner_create(s);
		if (!c->cover) {
			XSetWindowAttributes a = {0};
			a.override_redirect = True;
			a.background_pixel = c->bg;
			a.backing_store = NotUseful;
			a.event_mask = ExposureMask | VisibilityChangeMask;
			unsigned long mask = CWOverrideRedirect | CWBackPixel | CWBackingStore | CWEventMask;
			int depth = CopyFromParent;
			Visual *visual = CopyFromParent;
			if (comp && c->argb) {
				/* 32-bit and opaque black: nothing is drawn in it (the lock screen is in
				 * the overlay window's cover), and a compositor doesn't set itself aside
				 * for it. */
				a.background_pixel = 0xff000000;
				a.border_pixel = 0;
				a.colormap = c->argb_cmap;
				mask |= CWBorderPixel | CWColormap;
				depth = 32;
				visual = c->argb;
			}
			c->cover = XCreateWindow(dpy, c->root, 0, 0, c->w, c->h, 0, depth, InputOutput, visual, mask, &a);
			XClassHint hint = {"g4-lock", "G4-lock"};
			XSetClassHint(dpy, c->cover, &hint);
			XStoreName(dpy, c->cover, "Lock Screen");
			/* Composited desktops: draw it straight to the screen. */
			long one = 1;
			XChangeProperty(dpy, c->cover, a_bypass, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&one, 1);
		}
	}
	mapped = false;
}

static void raise_covers(void)
{
	for (int s = 0; s < nscr; s++) {
		if (scr[s].cover)
			XRaiseWindow(dpy, scr[s].cover);
		if (scr[s].inner)
			XRaiseWindow(dpy, scr[s].inner);
	}
}

static void covers_map(void)
{
	for (int s = 0; s < nscr; s++) {
		if (scr[s].cover)
			XMapRaised(dpy, scr[s].cover);
		if (scr[s].inner) {
			/* (The overlay window too: a compositor setting itself aside unmaps it.) */
			XMapWindow(dpy, scr[s].overlay);
			XMapRaised(dpy, scr[s].inner);
		}
	}
	/* The keys' focus on the cover too: if the locker were ever killed, keys typed
	 * before the next one starts go to the cover, which nobody reads. */
	XSetInputFocus(dpy, scr[0].cover, RevertToPointerRoot, CurrentTime);
	mapped = true;
	next_raise_check = now() + 1;
	set_state(locked ? "locked" : "saver");
	XFlush(dpy);
}

static void covers_destroy(void)
{
	for (int s = 0; s < nscr; s++) {
		if (scr[s].inner) {
			XDestroyWindow(dpy, scr[s].inner);
			scr[s].inner = None;
		}
		if (scr[s].overlay) {
			XCompositeReleaseOverlayWindow(dpy, scr[s].root);
			scr[s].overlay = None;
		}
		if (scr[s].cover) {
			XDestroyWindow(dpy, scr[s].cover);
			scr[s].cover = None;
		}
	}
	mapped = false;
}

static bool is_cover(Window w)
{
	for (int s = 0; s < nscr; s++)
		if (w && (w == scr[s].cover || w == scr[s].inner))
			return true;
	return false;
}

/* Is our cover in the overlay window still above anything else there (a compositor
 * may put its own window there)? */
static void inner_on_top(int s)
{
	Scr *c = &scr[s];
	if (!c->inner)
		return;
	Window r, p, *kids = NULL;
	unsigned int n = 0;
	if (!XQueryTree(dpy, c->overlay, &r, &p, &kids, &n))
		return;
	Window top = n ? kids[n - 1] : None;
	if (kids)
		XFree(kids);
	if (top != c->inner)
		XRaiseWindow(dpy, c->inner);
	XWindowAttributes a;
	if (XGetWindowAttributes(dpy, c->overlay, &a) && a.map_state == IsUnmapped)
		XMapWindow(dpy, c->overlay);
}

/* Is the cover still above everything on the first screen? Checked every second,
 * besides the map and restack events that raise it at once. */
static void check_top(void)
{
	/* A compositor started while locked: our cover in its overlay window, and the lock
	 * screen (and the saver) moved into it. */
	if (!scr[0].inner && compositor_on(0) && inner_create(0)) {
		XMapWindow(dpy, scr[0].overlay);
		XMapRaised(dpy, scr[0].inner);
		saver_stop();
		ui_stop();
		ui_start();
		if (view == VIEW_SAVER)
			saver_start(host(0), scr[0].w, scr[0].h);
		draw_plain(0);
	}
	inner_on_top(0);
	Window r, p, *kids = NULL;
	unsigned int n = 0;
	if (!XQueryTree(dpy, scr[0].root, &r, &p, &kids, &n))
		return;
	Window top = n ? kids[n - 1] : None;
	if (kids)
		XFree(kids);
	if (top == scr[0].cover)
		return;
	XWindowAttributes a;
	if (top && XGetWindowAttributes(dpy, top, &a) && a.map_state == IsViewable && a.class == InputOutput)
		raise_covers();
}

/* ---- The grabs ---- */

static bool grab_try(void)
{
	Window r = scr[0].root;
	if (!have_kbd)
		have_kbd = XGrabKeyboard(dpy, r, False, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess;
	if (!have_ptr)
		have_ptr = XGrabPointer(dpy, r, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
					GrabModeAsync, GrabModeAsync, None, view == VIEW_SAVER ? blank : None,
					CurrentTime) == GrabSuccess;
	return have_kbd && have_ptr;
}

/* Try for a while: a menu that is open holds them until it closes (and g4-shell
 * closes its own when it sees "locking"). */
static bool grab_wait(double seconds)
{
	double end = now() + seconds;
	while (!grab_try()) {
		if (now() > end)
			return false;
		usleep(50000);
	}
	return true;
}

static void ungrab(void)
{
	if (have_kbd)
		XUngrabKeyboard(dpy, CurrentTime);
	if (have_ptr)
		XUngrabPointer(dpy, CurrentTime);
	have_kbd = have_ptr = false;
}

/* The lock screen's window, if it's ready and it's wanted: shown over the saver. */
static void show_ui(void)
{
	if (!ui_win)
		return;
	if (view == VIEW_PASSWORD && ui_ready)
		XMapRaised(dpy, ui_win);
	else
		XUnmapWindow(dpy, ui_win);
}

static void set_view(int v)
{
	if (view == v)
		return;
	view = v;
	if (have_ptr)
		XChangeActivePointerGrab(dpy, ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
					 v == VIEW_SAVER ? blank : None, CurrentTime);
	if (v == VIEW_SAVER) {
		Window r, c;
		int wx, wy;
		unsigned int m;
		XQueryPointer(dpy, scr[0].root, &r, &c, &saver_x, &saver_y, &wx, &wy, &m);
		show_ui();
		saver_start(host(0), scr[0].w, scr[0].h);
	} else {
		/* Someone is back: the lock screen first, then the saver goes. */
		show_ui();
		saver_stop();
	}
	XFlush(dpy);
	redraw();
}

/* ---- Locking and unlocking ---- */

static void dismiss(void)
{
	saver_stop();
	ui_stop();
	if (auth_pid) {
		kill(auth_pid, SIGKILL);
		auth_pid = 0;
	}
	if (auth_out >= 0)
		close(auth_out);
	auth_out = -1;
	covers_destroy();
	ungrab();
	/* The keys back where they were. (Errors, if that window has gone, are ignored.) */
	if (old_focus != None && old_focus != PointerRoot)
		XSetInputFocus(dpy, old_focus, RevertToPointerRoot, CurrentTime);
	old_focus = None;
	shown = false;
	view = VIEW_PASSWORD;
	wipe();
	pw_chars = 0;
	dark = false;
	message[0] = 0;
	XFlush(dpy);
}

static void unlock(void)
{
	say("unlocked");
	locked = false;
	failures = 0;
	wait_until = 0;
	state_clear();
	dismiss();
	set_state("unlocked");
	idle_activity();
}

static void remember_focus(void)
{
	int revert;
	Window f = None;
	XGetInputFocus(dpy, &f, &revert);
	old_focus = is_cover(f) ? None : f;
}

/* After a restart: the wrong tries so far (from the note), so the wait after
 * several isn't reset by the locker stopping. */
void lock_restore_failures(int n)
{
	failures = n > 0 ? n : 0;
	/* (A wait that was under way starts again in full.) */
	if (delay_for(failures)) {
		wait_until = now() + delay_for(failures);
		wait_shown = 0;
	}
}

bool lock_now(bool relock)
{
	if (locked)
		return true;
	if (shown) {                    /* the screen saver: the password is now needed */
		saver_to_locked();
		return true;
	}
	if (!relock) {
		set_state("locking");
		if (!grab_wait(3.0)) {
			say("couldn't lock: another program holds the %s (an open menu?)", have_kbd ? "pointer" : "keyboard");
			ungrab();
			set_state("unlocked");
			return false;
		}
	}
	remember_focus();
	locked = shown = true;
	view = VIEW_PASSWORD;
	last_input = now();
	dark = false;
	wipe();
	pw_chars = 0;
	message[0] = 0;
	state_write(failures);
	covers_create();
	if (relock) {
		/* After a crash: the cover first, then the keyboard, for as long as it takes. */
		say("locking again: the last locker stopped while the screen was locked");
		covers_map();
		grab_try();
		next_grab_try = now() + .1;
	} else {
		/* Black at once; the lock screen over it as soon as it has drawn itself. */
		covers_map();
	}
	ui_start();
	return true;
}

void lock_request(double seconds)
{
	if (lock_now(false)) {
		request_until = 0;
		return;
	}
	request_until = now() + seconds;
	next_request_try = now() + 2;
}

bool saver_show(void)
{
	if (shown)
		return true;
	set_state("saver");
	if (!grab_wait(1.0)) {
		ungrab();
		set_state("unlocked");
		return false;
	}
	remember_focus();
	shown = true;
	locked = false;
	view = VIEW_PASSWORD;
	last_input = now();
	covers_create();
	set_view(VIEW_SAVER);
	covers_map();
	return true;
}

void saver_to_locked(void)
{
	if (locked || !shown)
		return;
	locked = true;
	state_write(failures);
	if (mapped)
		set_state("locked");
	ui_start();                     /* ready behind the saver for when someone is back */
}

void saver_hide(void)
{
	if (locked || !shown)
		return;
	dismiss();
	set_state("unlocked");
	idle_activity();
}

void lock_wake(void)
{
	if (!shown || view != VIEW_SAVER)
		return;
	if (locked)
		set_view(VIEW_PASSWORD);
	else
		saver_hide();
}

/* ---- The password ---- */

/* After three wrong passwords, a wait: 5 seconds, doubling each time, to 5 minutes. */
static int delay_for(int n)
{
	int d = n < 3 ? 0 : 5 << (n - 3 < 6 ? n - 3 : 6);
	return d > 300 ? 300 : d;
}


static void failed(const char *why)
{
	failures++;
	state_write(failures);
	pw_chars = 0;
	wipe();
	int delay = delay_for(failures);
	wait_until = delay ? now() + delay : 0;
	wait_shown = 0;
	if (why && *why)
		snprintf(message, sizeof message, "%s", why);
	else if (delay)
		snprintf(message, sizeof message, delay >= 120 ? "Too many tries. Try again in %d minutes." : "Too many tries. Try again in %d seconds.",
			 delay >= 120 ? (delay + 59) / 60 : delay);
	else
		snprintf(message, sizeof message, "That didn't match. Try again.");
	say("a wrong password (%d in a row)", failures);
	ui_send("wrong");
	redraw();
}

static void auth_done(int status)
{
	/* What it said: "msg TEXT" lines from PAM, then "ok" or "fail". */
	if (auth_out >= 0) {
		ssize_t n;
		while (auth_len < sizeof auth_buf - 1 && (n = read(auth_out, auth_buf + auth_len, sizeof auth_buf - 1 - auth_len)) > 0)
			auth_len += n;
		close(auth_out);
		auth_out = -1;
	}
	auth_buf[auth_len] = 0;
	bool ok_line = false;
	char said[200] = "";
	for (char *l = strtok(auth_buf, "\n"); l; l = strtok(NULL, "\n")) {
		if (!strcmp(l, "ok"))
			ok_line = true;
		else if (!strncmp(l, "msg ", 4) && strlen(said) + strlen(l) < sizeof said - 2) {
			/* PAM's own words (an account locked after many tries, say), joined up. */
			if (said[0])
				strcat(said, " ");
			strcat(said, l + 4);
		}
	}
	explicit_bzero(auth_buf, sizeof auth_buf);
	auth_len = 0;
	auth_pid = 0;
	/* Only a helper that ran to the end, said so, and exited 0 unlocks. */
	if (ok_line && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
		unlock();
		return;
	}
	if (WIFEXITED(status) && WEXITSTATUS(status) == 127)
		failed("The password couldn't be checked (g4-lock-auth is missing).");
	else if (!WIFEXITED(status))
		failed("The password couldn't be checked. Try again.");
	else
		failed(said);
}

static void submit(void)
{
	if (auth_pid)
		return;
	int in[2], out[2];
	if (pipe2(in, O_CLOEXEC) < 0)
		return;
	if (pipe2(out, O_CLOEXEC) < 0) {
		close(in[0]);
		close(in[1]);
		return;
	}
	char *argv[] = {"g4-lock-auth", NULL};
	pid_t pid = spawn(LIBEXEC "/g4-lock-auth", argv, in[0], out[1], false, NULL);
	close(in[0]);
	close(out[1]);
	if (pid < 0) {
		close(in[1]);
		close(out[0]);
		failed("The password couldn't be checked. Try again.");
		return;
	}
	/* At most PW_MAX bytes: a pipe takes them all at once. */
	ssize_t left = pw_len;
	const char *p = pw;
	while (left > 0) {
		ssize_t n = write(in[1], p, left);
		if (n <= 0)
			break;
		p += n;
		left -= n;
	}
	close(in[1]);
	wipe();                         /* (the dots stay while it's checked, as on the Mac) */
	auth_pid = pid;
	auth_out = out[0];
	fcntl(auth_out, F_SETFL, O_NONBLOCK);
	auth_started = now();
	auth_len = 0;
	message[0] = 0;
	redraw();
}

static int utf8_from_latin1(const char *in, int n, char *out, int room)
{
	int k = 0;
	for (int i = 0; i < n; i++) {
		unsigned char c = in[i];
		if (c < 0x80) {
			if (k + 1 > room) break;
			out[k++] = c;
		} else {
			if (k + 2 > room) break;
			out[k++] = 0xc0 | c >> 6;
			out[k++] = 0x80 | (c & 0x3f);
		}
	}
	return k;
}

static void key_press(XKeyEvent *e)
{
	char buf[64];
	KeySym ks = NoSymbol;
	int n = 0;
	if (xic) {
		Status st = XLookupNone;
		n = Xutf8LookupString(xic, e, buf, sizeof buf - 1, &ks, &st);
		if (st == XBufferOverflow || st == XLookupNone || st == XLookupKeySym)
			n = 0;
		if (st == XLookupChars)
			ks = NoSymbol;
	} else {
		char l1[32];
		int m = XLookupString(e, l1, sizeof l1, &ks, NULL);
		n = utf8_from_latin1(l1, m, buf, sizeof buf - 1);
		explicit_bzero(l1, sizeof l1);
	}
	if (n < 0)
		n = 0;

	last_input = now();
	dark = false;
	idle_activity();
	Window r, c;
	int rx, ry, wx, wy;
	unsigned int mods = 0;
	XQueryPointer(dpy, scr[0].root, &r, &c, &rx, &ry, &wx, &wy, &mods);
	bool caps_now = mods & LockMask;
	if (caps_now != caps) {
		caps = caps_now;
		redraw();
	}

	if (view == VIEW_SAVER) {       /* the key that wakes it isn't typed */
		lock_wake();
		goto done;
	}
	if (!locked || auth_pid || now() < wait_until)
		goto done;              /* checking, or waiting after wrong ones: keys are dropped */

	if (ks == XK_Return || ks == XK_KP_Enter || ks == XK_ISO_Enter) {
		submit();
		goto done;
	}
	if (ks == XK_Escape || ((e->state & ControlMask) && (ks == XK_u || ks == XK_U))) {
		wipe();
		pw_chars = 0;
	} else if (ks == XK_BackSpace) {
		while (pw_len > 0 && ((unsigned char)pw[pw_len - 1] & 0xc0) == 0x80)
			pw[--pw_len] = 0;
		if (pw_len > 0) {
			pw[--pw_len] = 0;
			pw_chars--;
		}
	} else if (n > 0 && !(e->state & ControlMask) && (unsigned char)buf[0] >= 0x20 && buf[0] != 0x7f) {
		if (pw_len + n < PW_MAX) {
			memcpy(pw + pw_len, buf, n);
			pw_len += n;
			for (int i = 0; i < n; i++)
				if (((unsigned char)buf[i] & 0xc0) != 0x80)
					pw_chars++;
		}
	} else {
		goto done;
	}
	if (message[0] && !wait_until)
		message[0] = 0;
	redraw();
done:
	explicit_bzero(buf, sizeof buf);
}

/* ---- Events ---- */

static void root_resized(int s, int w, int h)
{
	if (scr[s].w == w && scr[s].h == h)
		return;
	scr[s].w = w;
	scr[s].h = h;
	/* A screen plugged in while locked makes the root bigger: the cover follows. */
	if (scr[s].cover)
		XMoveResizeWindow(dpy, scr[s].cover, 0, 0, w, h);
	if (scr[s].inner)
		XMoveResizeWindow(dpy, scr[s].inner, 0, 0, w, h);
	if (s == 0)
		saver_resize(w, h);
}

void lock_event(XEvent *e)
{
	switch (e->type) {
	case KeyPress:
		if (shown)
			key_press(&e->xkey);
		break;
	case ButtonPress:
	case MotionNotify:
		if (!shown)
			break;
		if (e->type == MotionNotify && view == VIEW_SAVER && saver_x >= 0 &&
		    abs(e->xmotion.x_root - saver_x) < 6 && abs(e->xmotion.y_root - saver_y) < 6)
			break;          /* a nudge of the table isn't someone back */
		last_input = now();
		dark = false;
		idle_activity();
		lock_wake();
		break;
	case Expose:
		if (e->xexpose.count == 0)
			for (int s = 0; s < nscr; s++)
				if (e->xexpose.window == host(s))
					draw_plain(s);
		break;
	case VisibilityNotify:
		if (is_cover(e->xvisibility.window) && e->xvisibility.state != VisibilityUnobscured)
			need_raise = true;
		break;
	case MapNotify:
		if (!is_cover(e->xmap.window))
			need_raise = true;
		break;
	case UnmapNotify:
		/* Only we take the cover down: anyone else who does, it goes straight back. */
		if (is_cover(e->xunmap.window) && mapped && e->xunmap.event != e->xunmap.window) {
			say("something unmapped the cover: putting it back");
			XMapRaised(dpy, e->xunmap.window);
			XSetInputFocus(dpy, scr[0].cover, RevertToPointerRoot, CurrentTime);
		}
		for (int s = 0; s < nscr; s++)
			if (e->xunmap.window == scr[s].overlay && scr[s].overlay && scr[s].inner && mapped)
				XMapWindow(dpy, scr[s].overlay);
		for (int s = 0; s < nscr; s++)
			if (e->xunmap.window == scr[s].inner && scr[s].inner && mapped) {
				say("something unmapped the cover over the compositor: putting it back");
				XMapRaised(dpy, scr[s].inner);
			}
		break;
	case DestroyNotify:
		for (int s = 0; s < nscr; s++)
			if (e->xdestroywindow.window == scr[s].inner && scr[s].inner) {
				/* (Gone with the overlay window, or destroyed: made again, the lock
				 * screen and saver with it.) */
				say("the cover over the compositor went: making it again");
				scr[s].inner = None;
				if (s == 0) {
					saver_stop();
					ui_stop();
				}
				if (shown && inner_create(s)) {
					XMapWindow(dpy, scr[s].overlay);
					XMapRaised(dpy, scr[s].inner);
				}
				if (s == 0 && shown) {
					if (view == VIEW_SAVER)
						saver_start(host(0), scr[0].w, scr[0].h);
					ui_start();
					draw_plain(0);
				}
			}
		for (int s = 0; s < nscr; s++)
			if (e->xdestroywindow.window == scr[s].cover && scr[s].cover && e->xdestroywindow.event == scr[s].root) {
				say("something destroyed the cover: making it again");
				scr[s].cover = None;
				if (s == 0) {
					saver_stop();
					ui_stop();
				}
				covers_create();
				covers_map();
				if (s == 0) {
					if (view == VIEW_SAVER)
						saver_start(host(0), scr[0].w, scr[0].h);
					ui_start();
				}
			}
		break;
	case ConfigureNotify:
		for (int s = 0; s < nscr; s++)
			if (e->xconfigure.window == scr[s].root) {
				root_resized(s, e->xconfigure.width, e->xconfigure.height);
				return;
			}
		if (!is_cover(e->xconfigure.window))
			need_raise = true;
		break;
	case CirculateNotify:
	case ReparentNotify:
		need_raise = true;
		break;
	case ClientMessage:
		if (e->xclient.window == owner && e->xclient.message_type == a_cmd && e->xclient.data.l[0] == 1) {
			say("asked to lock (g4-lock --now)");
			lock_request(10);
		}
		break;
	case SelectionClear:
		say("another program took the lock screen's selection");
		break;
	case MappingNotify:
		XRefreshKeyboardMapping(&e->xmapping);
		break;
	}
}

/* ---- The children's pipes ---- */

int lock_poll_fds(struct pollfd *fds)
{
	int n = 0;
	if (ui_out >= 0)
		fds[n++] = (struct pollfd){.fd = ui_out, .events = POLLIN};
	if (auth_out >= 0)
		fds[n++] = (struct pollfd){.fd = auth_out, .events = POLLIN};
	return n;
}

void lock_fds_ready(struct pollfd *fds, int n)
{
	for (int i = 0; i < n; i++) {
		if (!fds[i].revents)
			continue;
		if (fds[i].fd == ui_out && ui_out >= 0) {
			ssize_t k = read(ui_out, ui_buf + ui_len, sizeof ui_buf - 1 - ui_len);
			if (k <= 0) {
				if (k == 0) {   /* it closed its side: it's going */
					close(ui_out);
					ui_out = -1;
				}
				continue;
			}
			ui_len += k;
			ui_buf[ui_len] = 0;
			char *nl;
			while ((nl = strchr(ui_buf, '\n'))) {
				*nl = 0;
				unsigned long id = 0;
				unsigned n = 0;
				if (!ui_ready && sscanf(ui_buf, "ready %lx", &id) == 1) {
					/* Its window, if it really is inside our cover. */
					Window r, parent = None, *kids = NULL;
					unsigned int nk;
					if (XQueryTree(dpy, id, &r, &parent, &kids, &nk) && parent == host(0))
						ui_win = id;
					if (kids)
						XFree(kids);
					ui_ready = ui_win != None;
					next_ping = now() + 2;
					show_ui();
					if (shown && !mapped)
						covers_map();
				} else if (sscanf(ui_buf, "pong %u", &n) == 1) {
					pong_got = n;
				}
				memmove(ui_buf, nl + 1, ui_len - (nl + 1 - ui_buf) + 1);
				ui_len -= nl + 1 - ui_buf;
			}
			if (ui_len >= sizeof ui_buf - 1)
				ui_len = 0;
		} else if (fds[i].fd == auth_out && auth_out >= 0) {
			ssize_t k = read(auth_out, auth_buf + auth_len, sizeof auth_buf - 1 - auth_len);
			if (k > 0)
				auth_len += k;
			else if (k == 0) {
				close(auth_out);
				auth_out = -1;
			}
		}
	}
}

void lock_child_exited(pid_t pid, int status)
{
	if (saver_child_exited(pid, status))
		return;
	if (pid == auth_pid && pid) {
		auth_done(status);
		return;
	}
	if (pid != ui_pid || !pid)
		return;                 /* an old lock screen, already replaced */
	ui_pid = 0;
	ui_close();
	if (!shown)
		return;
	if (WIFSIGNALED(status))
		say("the lock screen stopped (signal %d): the plain one until it's back", WTERMSIG(status));
	else
		say("the lock screen stopped (status %d): the plain one until it's back", WEXITSTATUS(status));
	double t = now();
	if (t - ui_deaths_since > 60) {
		ui_deaths = 0;
		ui_deaths_since = t;
	}
	/* Started again, sooner or later; after five stops in a minute, not until the next lock. */
	if (++ui_deaths <= 5)
		ui_restart_at = t + .25 * (1 << (ui_deaths - 1));
	if (!mapped)
		covers_map();
	draw_plain(0);
}

/* ---- Timers ---- */

static void at(double *next, double t)
{
	if (t < *next)
		*next = t;
}

void lock_timers(double t, double *next)
{
	if (need_raise) {
		need_raise = false;
		if (shown && mapped)
			raise_covers();
	}
	if (request_until && !locked) {
		if (t > request_until)
			request_until = 0;
		else if (t >= next_request_try) {
			if (lock_now(false))
				request_until = 0;
			else
				next_request_try = t + 2;
		}
		if (request_until)
			at(next, next_request_try);
	}
	if (!shown)
		return;
	if (!mapped) {
		if (t >= map_by)
			covers_map();
		else
			at(next, map_by);
	}
	if (locked && !(have_kbd && have_ptr)) {
		if (t >= next_grab_try) {
			if (grab_try())
				say("the keyboard and pointer are held again");
			next_grab_try = t + .1;
		}
		at(next, next_grab_try);
	}
	if (ui_restart_at && !ui_pid) {
		if (t >= ui_restart_at) {
			ui_restart_at = 0;
			ui_start();
		} else {
			at(next, ui_restart_at);
		}
	}
	/* Is the lock screen still answering? One that hangs is killed (the plain
	 * screen shows) and started again. */
	if (ui_pid && ui_ready) {
		if (t >= next_ping) {
			if (ping_sent != pong_got && t - ping_at > 6) {
				say("the lock screen stopped answering: starting it again");
				kill(ui_pid, SIGKILL);
			} else if (ping_sent == pong_got) {
				ui_send("ping %u", ++ping_sent);
				ping_at = t;
			}
			next_ping = t + 2;
		}
		at(next, next_ping);
	}
	saver_timers(t, next);
	if (mapped) {
		if (t >= next_raise_check) {
			check_top();
			next_raise_check = t + 1;
		}
		at(next, next_raise_check);
	}
	if (wait_until) {
		int left = (int)ceil(wait_until - t);
		if (left <= 0) {
			wait_until = 0;
			message[0] = 0;
			redraw();
		} else if (left != wait_shown) {
			wait_shown = left;
			snprintf(message, sizeof message, "Too many tries. Try again in %d second%s.", left, left == 1 ? "" : "s");
			redraw();
		}
		at(next, t + .25);
	}
	if (auth_pid && t - auth_started > 60) {
		say("the password check took too long: stopped");
		kill(auth_pid, SIGKILL);
		auth_started = t;       /* (its end comes with SIGCHLD) */
	}
	/* A minute on the lock screen with nothing typed: what was typed goes, and the
	 * screen turns off (if it turns off at all). */
	if (locked && view == VIEW_PASSWORD && !auth_pid && !dark) {
		if (t - last_input >= 60) {
			dark = true;
			if (pw_chars) {
				wipe();
				pw_chars = 0;
				redraw();
			}
			if (settings.screen_saver > 0)
				set_view(VIEW_SAVER);
			else if (settings.display_sleep > 0)
				display_off();
		} else {
			at(next, last_input + 60);
		}
	}
}

/* ---- Starting ---- */

static unsigned long colour(int s, int r, int g, int b)
{
	XColor c = {.red = r * 257, .green = g * 257, .blue = b * 257, .flags = DoRed | DoGreen | DoBlue};
	Colormap cm = DefaultColormap(dpy, s);
	return XAllocColor(dpy, cm, &c) ? c.pixel : (r + g + b > 382 ? WhitePixel(dpy, s) : BlackPixel(dpy, s));
}

static bool owner_is_session(Window w)
{
	Atom type;
	int format;
	unsigned long n, left;
	unsigned char *v = NULL;
	bool yes = false;
	if (XGetWindowProperty(dpy, w, a_mode, 0, 16, False, XA_STRING, &type, &format, &n, &left, &v) == Success && v)
		yes = n == 7 && !memcmp(v, "session", 7);
	if (v)
		XFree(v);
	return yes;
}

bool lock_init(bool session)
{
	a_state = XInternAtom(dpy, STATE_ATOM, False);
	a_owners = XInternAtom(dpy, "_G4_LOCK_OWNERS", False);
	a_instance = XInternAtom(dpy, "_G4_LOCK_INSTANCE", False);
	a_mode = XInternAtom(dpy, "_G4_LOCK_MODE", False);
	a_cmd = XInternAtom(dpy, "_G4_LOCK_COMMAND", False);
	a_sel = XInternAtom(dpy, "_G4_LOCK_S0", False);
	a_bypass = XInternAtom(dpy, "_NET_WM_BYPASS_COMPOSITOR", False);
	a_cm = XInternAtom(dpy, "_NET_WM_CM_S0", False);
	int ev, er, major = 0, minor = 2;
	have_composite = XCompositeQueryExtension(dpy, &ev, &er) && XCompositeQueryVersion(dpy, &major, &minor) &&
			 (major > 0 || minor >= 3);       /* (the overlay window: Composite 0.3) */

	nscr = ScreenCount(dpy) < MAX_SCREENS ? ScreenCount(dpy) : MAX_SCREENS;
	font = XLoadQueryFont(dpy, "9x15bold");
	if (!font)
		font = XLoadQueryFont(dpy, "fixed");
	for (int s = 0; s < nscr; s++) {
		Scr *c = &scr[s];
		c->root = RootWindow(dpy, s);
		c->w = DisplayWidth(dpy, s);
		c->h = DisplayHeight(dpy, s);
		c->bg = colour(s, 0, 0, 0);             /* black: the cover of last resort, as the overlay's */
		c->fg = colour(s, 255, 255, 255);
		c->grey = colour(s, 190, 196, 214);
		c->gc = XCreateGC(dpy, c->root, 0, NULL);
		XVisualInfo vi;
		if (XMatchVisualInfo(dpy, s, 32, TrueColor, &vi)) {
			c->argb = vi.visual;
			c->argb_cmap = XCreateColormap(dpy, c->root, vi.visual, AllocNone);
		}
		if (font)
			XSetFont(dpy, c->gc, font->fid);
		/* Windows mapped or restacked (to raise the cover over them), and the root's
		 * own size (a screen plugged in). */
		XSelectInput(dpy, c->root, SubstructureNotifyMask | StructureNotifyMask);
	}
	Pixmap none = XCreatePixmap(dpy, scr[0].root, 1, 1, 1);
	XColor black = {0};
	blank = XCreatePixmapCursor(dpy, none, none, &black, &black, 0, 0);
	XFreePixmap(dpy, none);

	XSetWindowAttributes a = {.override_redirect = True};
	owner = XCreateWindow(dpy, scr[0].root, -10, -10, 1, 1, 0, CopyFromParent, InputOutput, CopyFromParent,
			      CWOverrideRedirect, &a);
	XChangeProperty(dpy, owner, a_instance, XA_STRING, 8, PropModeReplace, (unsigned char *)"g4-lock", 7);
	XChangeProperty(dpy, owner, a_mode, XA_STRING, 8, PropModeReplace,
			(unsigned char *)(session ? "session" : "now"), session ? 7 : 3);

	/* One locker for each display. The session's own waits for one that `g4-lock
	 * --now` started alone to finish; any other leaves it be. */
	for (bool told = false;;) {
		Window cur = XGetSelectionOwner(dpy, a_sel);
		if (cur == None) {
			XSetSelectionOwner(dpy, a_sel, owner, CurrentTime);
			if (XGetSelectionOwner(dpy, a_sel) == owner)
				break;
			continue;
		}
		if (!session || owner_is_session(cur)) {
			XDestroyWindow(dpy, owner);
			XFlush(dpy);
			return false;
		}
		if (!told)
			say("waiting for the lock screen that's up to finish");
		told = true;
		usleep(500000);
	}

	/* Keys as the person types them (their keyboard's layout, dead keys), through
	 * Xlib's own input method: never an input method server, which would see them. */
	XIM xim = XOpenIM(dpy, NULL, NULL, NULL);
	if (xim)
		xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
				XNClientWindow, owner, XNFocusWindow, scr[0].root, NULL);
	if (xic)
		XSetICFocus(xic);
	else
		say("no input method: keys are read as Latin-1");

	/* The password is never swapped out. (If memory can't be locked, carry on.) */
	mlock(pw, sizeof pw);
	/* Our windows stay if we're killed: the cover keeps the screen hidden until the
	 * next locker takes over (and clears away what this one leaves). */
	XSetCloseDownMode(dpy, RetainPermanent);
	XFlush(dpy);
	return true;
}

/* The windows of lockers that stopped, which the X server kept: gone, now that this
 * one is running (and, if the screen was locked, has its own cover up). */
void lock_cleanup_retained(void)
{
	Atom type;
	int format;
	unsigned long n = 0, left;
	unsigned char *v = NULL;
	Window *old = NULL;
	if (XGetWindowProperty(dpy, scr[0].root, a_owners, 0, 64, False, XA_WINDOW, &type, &format, &n, &left, &v) == Success &&
	    v && format == 32)
		old = (Window *)v;
	else
		n = 0;
	/* Ourselves first, so if this one stops part-way the next clears up both. */
	XChangeProperty(dpy, scr[0].root, a_owners, XA_WINDOW, 32, PropModeAppend, (unsigned char *)&owner, 1);
	for (unsigned long i = 0; i < n; i++) {
		if (old[i] == owner || old[i] == None)
			continue;
		unsigned char *mark = NULL;
		unsigned long mn = 0;
		if (XGetWindowProperty(dpy, old[i], a_instance, 0, 4, False, XA_STRING, &type, &format, &mn, &left, &mark) == Success &&
		    mark && mn == 7 && !memcmp(mark, "g4-lock", 7) && XGetSelectionOwner(dpy, a_sel) != old[i]) {
			say("clearing away a stopped locker's windows");
			XKillClient(dpy, old[i]);
		}
		if (mark)
			XFree(mark);
	}
	if (v)
		XFree(v);
	XChangeProperty(dpy, scr[0].root, a_owners, XA_WINDOW, 32, PropModeReplace, (unsigned char *)&owner, 1);
	XSync(dpy, False);
}

void lock_finish(void)
{
	if (shown && !locked)
		saver_hide();
	if (!locked) {
		set_state("unlocked");
		/* Leaving normally: nothing of ours is kept. */
		XSetCloseDownMode(dpy, DestroyAll);
	}
	XSync(dpy, False);
}
