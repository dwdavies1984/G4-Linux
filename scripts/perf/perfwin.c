/* SPDX-License-Identifier: GPL-2.0-or-later */
/* perfwin: start a program and time its first window, or close windows, for the
 * performance pass (scripts/perf/measure.sh).
 *
 *   perfwin start [--settle MS] [--timeout S] -- PROGRAM [ARG...]
 *       Starts PROGRAM and waits for its first window: a new top-level window (not a
 *       menu or tooltip) whose _NET_WM_PID is PROGRAM's, or a process with PROGRAM's
 *       name (a program that hands its window to one already running, as Files does
 *       to its daemon). Prints one line:
 *           PID WINDOW MAPPED DRAWN OWNER FIRST
 *       PID is PROGRAM's; WINDOW the window (hex); MAPPED the seconds from starting it
 *       to the window being mapped; DRAWN to the last time it was drawn into before
 *       SETTLE ms (300) with no drawing: "drawn" is X's Damage extension reporting the
 *       program's own drawing into its window. (G4 Linux's window manager has no
 *       _NET_WM_FRAME_DRAWN, so a frame can't be counted that way.) OWNER is the
 *       window's process; FIRST the seconds to its first drawing. Further windows it opens
 *       meanwhile are listed after it, as
 *       "also WINDOW". Exits 2 if no window comes within TIMEOUT seconds (30).
 *   perfwin close WINDOW...
 *       Asks each window to close, as its close button does (WM_DELETE_WINDOW).
 *   perfwin close-pid PID
 *       Asks every window of process PID to close (those the window manager lists, by
 *       their _NET_WM_PID): its dialogs and sheets first (WM_TRANSIENT_FOR), as a window
 *       with a sheet up won't close (Mail's "Add Account" with no account yet), then
 *       the rest. Prints how many.
 *
 * It waits on the X connection and does nothing else: it costs nothing while it waits. */
#define _GNU_SOURCE
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xdamage.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_WIN 64

typedef struct {
	Window w;
	Damage damage;
	int mapped;
} Win;

static Display *dpy;
static Win wins[MAX_WIN];
static int nwins;
static int xerror;

static int on_xerror(Display *d, XErrorEvent *e)
{
	(void)d;
	xerror = e->error_code;
	return 0;
}

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static long window_pid(Window w)
{
	Atom type;
	int format;
	unsigned long n, after;
	unsigned char *data = NULL;
	long pid = -1;
	xerror = 0;
	if (XGetWindowProperty(dpy, w, XInternAtom(dpy, "_NET_WM_PID", False), 0, 1, False, XA_CARDINAL,
			       &type, &format, &n, &after, &data) == Success && data && n == 1 && format == 32)
		pid = (long)*(unsigned long *)data;
	if (data)
		XFree(data);
	return pid;
}

/* The process's name (/proc/PID/comm), to tell a program that has handed over its window. */
static int same_program(long pid, const char *name)
{
	char path[64], comm[64];
	snprintf(path, sizeof path, "/proc/%ld/comm", pid);
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	int ok = fgets(comm, sizeof comm, f) != NULL;
	fclose(f);
	if (!ok)
		return 0;
	comm[strcspn(comm, "\n")] = 0;
	return strncmp(comm, name, 15) == 0;
}

static Win *find(Window w)
{
	for (int i = 0; i < nwins; i++)
		if (wins[i].w == w)
			return &wins[i];
	return NULL;
}

/* A new child of the root: watch it, and what is drawn into it. */
static void watch(Window w)
{
	if (find(w) || nwins >= MAX_WIN)
		return;
	XWindowAttributes a;
	xerror = 0;
	if (!XGetWindowAttributes(dpy, w, &a) || xerror || a.override_redirect || a.class == InputOnly)
		return;
	Win *it = &wins[nwins++];
	it->w = w;
	XSelectInput(dpy, w, StructureNotifyMask);
	it->damage = XDamageCreate(dpy, w, XDamageReportNonEmpty);
	it->mapped = a.map_state == IsViewable;
}

static int start(int argc, char **argv)
{
	int settle_ms = 300, timeout = 30, i = 0;
	for (; i < argc && strcmp(argv[i], "--"); i++) {
		if (!strcmp(argv[i], "--settle") && i + 1 < argc)
			settle_ms = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--timeout") && i + 1 < argc)
			timeout = atoi(argv[++i]);
	}
	if (i + 1 >= argc) {
		fprintf(stderr, "perfwin start: nothing to start\n");
		return 1;
	}
	char **cmd = argv + i + 1;
	const char *base = strrchr(cmd[0], '/') ? strrchr(cmd[0], '/') + 1 : cmd[0];

	int ev, er;
	if (!XDamageQueryExtension(dpy, &ev, &er)) {
		fprintf(stderr, "perfwin: the X server has no Damage extension\n");
		return 1;
	}
	Window root = DefaultRootWindow(dpy);
	XSelectInput(dpy, root, SubstructureNotifyMask);
	XSync(dpy, False);

	double t0 = now();
	pid_t pid = fork();
	if (pid < 0)
		return 1;
	if (pid == 0) {
		close(ConnectionNumber(dpy));
		setsid();
		execvp(cmd[0], cmd);
		_exit(127);
	}
	signal(SIGCHLD, SIG_DFL);

	Win *found = NULL;
	long owner = -1;
	double mapped = 0, first_draw = 0, last_draw = 0;
	int fd = ConnectionNumber(dpy);
	for (;;) {
		while (XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			double t = now();
			if (e.type == CreateNotify && e.xcreatewindow.parent == root) {
				watch(e.xcreatewindow.window);
			} else if (e.type == MapNotify) {
				Win *it = find(e.xmap.window);
				if (!it)
					continue;
				it->mapped = 1;
				if (found)
					continue;
				long p = window_pid(it->w);
				if (p > 0 && (p == pid || same_program(p, base))) {
					found = it;
					owner = p;
					mapped = t;
				}
			} else if (e.type == ev + XDamageNotify) {
				XDamageNotifyEvent *d = (XDamageNotifyEvent *)&e;
				XDamageSubtract(dpy, d->damage, None, None);
				if (found && d->drawable == found->w) {
					if (!first_draw)
						first_draw = t;
					last_draw = t;
				}
			}
		}
		double t = now();
		if (found && last_draw && t - last_draw >= settle_ms / 1000.0)
			break;
		if (found && !last_draw && t - mapped > 10)
			break;                          /* mapped but never drawn into: say so below */
		if (t - t0 > timeout) {
			fprintf(stderr, "perfwin: no window from %s within %d s\n", base, timeout);
			printf("%d 0 - - -\n", (int)pid);
			return 2;
		}
		/* Wait for X, no longer than until something is due. */
		double wait = found ? settle_ms / 1000.0 : 0.5;
		struct timeval tv = {(time_t)wait, (suseconds_t)((wait - (time_t)wait) * 1e6)};
		fd_set r;
		FD_ZERO(&r);
		FD_SET(fd, &r);
		XFlush(dpy);
		select(fd + 1, &r, NULL, NULL, &tv);
	}
	if (last_draw)
		printf("%d 0x%lx %.3f %.3f %ld %.3f\n", (int)pid, found->w, mapped - t0, last_draw - t0, owner, first_draw - t0);
	else
		printf("%d 0x%lx %.3f - %ld -\n", (int)pid, found->w, mapped - t0, owner);
	/* Its other windows, open by now (Stickies' notes, say): closed with it. */
	for (int k = 0; k < nwins; k++)
		if (&wins[k] != found && wins[k].mapped && window_pid(wins[k].w) == owner)
			printf("also 0x%lx\n", wins[k].w);
	return 0;
}

static void close_one(Window w, const char *name)
{
	Atom protocols = XInternAtom(dpy, "WM_PROTOCOLS", False), del = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
	{
		XEvent e = {0};
		e.xclient.type = ClientMessage;
		e.xclient.window = w;
		e.xclient.message_type = protocols;
		e.xclient.format = 32;
		e.xclient.data.l[0] = del;
		e.xclient.data.l[1] = CurrentTime;
		xerror = 0;
		XSendEvent(dpy, w, False, NoEventMask, &e);
		XSync(dpy, False);
		if (xerror)
			fprintf(stderr, "perfwin: window %s has gone\n", name);
	}
}

static int close_windows(int argc, char **argv)
{
	for (int i = 0; i < argc; i++)
		close_one(strtoul(argv[i], NULL, 0), argv[i]);
	return 0;
}

static int close_pid(long pid)
{
	Atom type;
	int format;
	unsigned long n = 0, after;
	unsigned char *data = NULL;
	Window *list = NULL;
	if (XGetWindowProperty(dpy, DefaultRootWindow(dpy), XInternAtom(dpy, "_NET_CLIENT_LIST", False), 0, 4096, False,
			       XA_WINDOW, &type, &format, &n, &after, &data) == Success && data)
		list = (Window *)data;
	int closed = 0;
	for (int pass = 0; pass < 2; pass++) {          /* dialogs and sheets, then the rest */
		for (unsigned long i = 0; list && i < n; i++) {
			if (window_pid(list[i]) != pid)
				continue;
			Window parent = None;
			int transient = XGetTransientForHint(dpy, list[i], &parent) && parent != None;
			if (transient != (pass == 0))
				continue;
			char name[32];
			snprintf(name, sizeof name, "0x%lx", list[i]);
			close_one(list[i], name);
			closed++;
		}
		if (pass == 0 && closed)
			usleep(300000);         /* (its dialog gone before its window is asked) */
	}
	if (data)
		XFree(data);
	printf("%d\n", closed);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: perfwin start [--settle MS] [--timeout S] -- PROGRAM [ARG...]\n"
				"       perfwin close WINDOW...\n"
				"       perfwin close-pid PID\n");
		return 1;
	}
	dpy = XOpenDisplay(NULL);
	if (!dpy) {
		fprintf(stderr, "perfwin: can't open the display\n");
		return 1;
	}
	XSetErrorHandler(on_xerror);
	if (!strcmp(argv[1], "start"))
		return start(argc - 2, argv + 2);
	if (!strcmp(argv[1], "close"))
		return close_windows(argc - 2, argv + 2);
	if (!strcmp(argv[1], "close-pid") && argc == 3)
		return close_pid(atol(argv[2]));
	fprintf(stderr, "perfwin: no such command %s\n", argv[1]);
	return 1;
}
