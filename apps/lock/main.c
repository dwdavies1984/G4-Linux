/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-lock: G4 Linux's lock screen and screen saver (see lock.h).
 *
 *   g4-lock --session   the session's locker: g4-session keeps it running, and starts
 *                       it again at once if it stops while the screen is locked
 *   g4-lock --now       lock the screen now (the menu bar's Lock Screen). Asks the
 *                       session's locker; with none, locks by itself until unlocked.
 *                       Exits 0 once the screen is locked, 1 if it couldn't be.
 *   g4-lock --lid       the lid has closed: lock if the person asked for that
 *   g4-lock --sleep     the Mac is going to sleep: lock unless the password is never needed
 *   g4-lock --status    say unlocked, saver, locking or locked
 *
 * Run as root (pbbuttonsd's lid script), --now, --lid and --sleep signal every
 * person's locker: SIGUSR1 locks, SIGUSR2 is the lid, SIGRTMIN+1 sleep. */
#define _GNU_SOURCE
#include "lock.h"

#include <X11/Xatom.h>
#include <dirent.h>
#include <errno.h>
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum { M_SESSION, M_NOW, M_LID, M_SLEEP, M_STATUS };

static int x_errors;

/* The watchdog: if the locker is held up for 8 seconds (a saver that grabbed the X
 * server, say), the saver and the lock screen are killed, which frees it. */
static void on_alarm(int s)
{
	(void)s;
	lock_watchdog();
}

static int x_error(Display *d, XErrorEvent *e)
{
	/* Windows go away between asking and doing: expected, and harmless. */
	if (getenv("G4_LOCK_DEBUG") && x_errors++ < 50) {
		char text[128];
		XGetErrorText(d, e->error_code, text, sizeof text);
		say("X error: %s (request %d.%d)", text, e->request_code, e->minor_code);
	}
	return 0;
}

static int x_gone(Display *d)
{
	(void)d;
	/* The X server has gone, or someone cut us off. Either way, g4-session starts us
	 * again: we lock again if it's still there, and stop if it isn't. */
	_exit(3);
}

static void usage(FILE *f)
{
	fputs("usage: g4-lock --session | --now | --lid | --sleep | --status\n"
	      "  --session  watch for the Mac being left alone, and lock (what g4-session runs)\n"
	      "  --now      lock the screen now\n"
	      "  --lid      the lid has closed: lock if lock-on-lid is set\n"
	      "  --sleep    going to sleep: lock unless the password is never needed\n"
	      "  --status   unlocked, saver, locking or locked\n"
	      "Settings: ~/.config/g4linux/lock\n", f);
}

/* As root: tell every person's locker. */
static int signal_lockers(int sig)
{
	DIR *d = opendir("/proc");
	int told = 0;
	for (struct dirent *e; d && (e = readdir(d));) {
		char *end;
		long pid = strtol(e->d_name, &end, 10);
		if (*end || pid <= 1 || pid == getpid())
			continue;
		char path[64], comm[32] = "";
		snprintf(path, sizeof path, "/proc/%ld/comm", pid);
		FILE *f = fopen(path, "re");
		if (!f)
			continue;
		if (!fgets(comm, sizeof comm, f))
			comm[0] = 0;
		fclose(f);
		struct stat st;
		snprintf(path, sizeof path, "/proc/%ld", pid);
		if (strcmp(comm, "g4-lock\n") || stat(path, &st) < 0 || st.st_uid == 0)
			continue;
		if (kill(pid, sig) == 0)
			told++;
	}
	if (d)
		closedir(d);
	return told ? 0 : 1;
}

static bool read_state(Display *d, Atom a, char *out, size_t room)
{
	Atom type;
	int format;
	unsigned long n = 0, left;
	unsigned char *v = NULL;
	out[0] = 0;
	if (XGetWindowProperty(d, DefaultRootWindow(d), a, 0, 8, False, XA_STRING, &type, &format, &n, &left, &v) == Success && v) {
		snprintf(out, room, "%.*s", (int)n, (char *)v);
	}
	if (v)
		XFree(v);
	return out[0] != 0;
}

/* `g4-lock --now` with the session's locker running: ask it, and wait until the
 * screen is locked. */
static int ask_locker(Window locker)
{
	Atom a_state = XInternAtom(dpy, STATE_ATOM, False);
	Window root = DefaultRootWindow(dpy);
	char st[32];
	XSelectInput(dpy, root, PropertyChangeMask);
	if (read_state(dpy, a_state, st, sizeof st) && !strcmp(st, "locked"))
		return 0;
	XEvent e = {0};
	e.xclient.type = ClientMessage;
	e.xclient.window = locker;
	e.xclient.message_type = XInternAtom(dpy, "_G4_LOCK_COMMAND", False);
	e.xclient.format = 32;
	e.xclient.data.l[0] = 1;
	XSendEvent(dpy, locker, False, NoEventMask, &e);
	XFlush(dpy);
	double end = now() + 12;
	while (now() < end) {
		while (XPending(dpy)) {
			XNextEvent(dpy, &e);
			if (e.type == PropertyNotify && e.xproperty.atom == a_state &&
			    read_state(dpy, a_state, st, sizeof st) && !strcmp(st, "locked"))
				return 0;
		}
		struct pollfd p = {.fd = ConnectionNumber(dpy), .events = POLLIN};
		poll(&p, 1, 200);
	}
	fprintf(stderr, "g4-lock: the screen couldn't be locked: another program is holding the keyboard or pointer\n");
	return 1;
}

static bool note_exists(void)
{
	/* (Before X is open: the session loop's own test, for the exit status.) */
	const char *rt = getenv("XDG_RUNTIME_DIR"), *disp = getenv("DISPLAY");
	if (!rt || !*rt || !disp)
		return false;
	char name[128], path[700];
	snprintf(name, sizeof name, "%s", disp);
	for (char *c = name; *c; c++)
		if (*c == '/')
			*c = '_';
	snprintf(path, sizeof path, "%s/g4-lock/locked%s", rt, name);
	return access(path, F_OK) == 0;
}

int main(int argc, char **argv)
{
	int mode = -1;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--session")) mode = M_SESSION;
		else if (!strcmp(argv[i], "--now") || !strcmp(argv[i], "-l")) mode = M_NOW;
		else if (!strcmp(argv[i], "--lid")) mode = M_LID;
		else if (!strcmp(argv[i], "--sleep")) mode = M_SLEEP;
		else if (!strcmp(argv[i], "--status")) mode = M_STATUS;
		else if (!strcmp(argv[i], "--version")) { printf("g4-lock %s, for G4 Linux\n", LOCK_VERSION); return 0; }
		else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(stdout); return 0; }
		else { usage(stderr); return 2; }
	}
	if (mode < 0) {
		usage(stderr);
		return 2;
	}

	/* Signals are read in the main loop (signalfd): blocked from the start, so one
	 * that comes early can't end us before we're ready for it. */
	sigset_t sigs;
	sigemptyset(&sigs);
	int list[] = {SIGCHLD, SIGTERM, SIGINT, SIGHUP, SIGUSR1, SIGUSR2, SIGRTMIN + 1};
	for (unsigned i = 0; i < sizeof list / sizeof *list; i++)
		sigaddset(&sigs, list[i]);
	sigprocmask(SIG_BLOCK, &sigs, NULL);
	signal(SIGPIPE, SIG_IGN);

	if (getuid() == 0 && mode != M_STATUS) {
		if (mode == M_SESSION) {
			fprintf(stderr, "g4-lock: run as the person whose screen it locks, not as root\n");
			return 2;
		}
		return signal_lockers(mode == M_NOW ? SIGUSR1 : mode == M_LID ? SIGUSR2 : SIGRTMIN + 1);
	}
	if (mode == M_LID || mode == M_SLEEP) {
		fprintf(stderr, "g4-lock: --lid and --sleep are for root (pbbuttonsd)\n");
		return 2;
	}

	setlocale(LC_ALL, "");
	if (!XSupportsLocale())
		setlocale(LC_CTYPE, "C.UTF-8");
	XSetLocaleModifiers("@im=none");

	for (int i = 0; !(dpy = XOpenDisplay(NULL)) && i < 6; i++)
		usleep(500000);
	if (!dpy) {
		fprintf(stderr, "g4-lock: can't open the display\n");
		/* No X: the session is over. Unless a lock was in force: then the session
		 * loop tries again, in case the display was only busy. */
		return mode == M_SESSION ? (note_exists() ? 4 : 0) : 1;
	}
	XSetErrorHandler(x_error);
	XSetIOErrorHandler(x_gone);

	if (mode == M_STATUS) {
		char st[32];
		puts(read_state(dpy, XInternAtom(dpy, STATE_ATOM, False), st, sizeof st) ? st : "unlocked");
		return 0;
	}
	if (mode == M_NOW) {
		Window o = XGetSelectionOwner(dpy, XInternAtom(dpy, "_G4_LOCK_S0", False));
		if (o != None)
			return ask_locker(o);
	}

	if (!lock_init(mode == M_SESSION)) {
		if (mode == M_SESSION) {
			say("another locker is running on %s", DisplayString(dpy));
			return 0;
		}
		Window o = XGetSelectionOwner(dpy, XInternAtom(dpy, "_G4_LOCK_S0", False));
		return o != None ? ask_locker(o) : 1;
	}
	state_init();
	settings_load();
	int failures = 0;
	bool relock = state_locked_note(&failures);
	if (mode == M_SESSION)
		idle_init();
	if (relock) {
		lock_restore_failures(failures);
		lock_now(true);
	}
	/* (Once our own cover is up: what a stopped locker left is cleared away.) */
	lock_cleanup_retained();
	if (!relock)
		set_state("unlocked");
	if (mode == M_NOW && !relock && !lock_now(false)) {
		lock_finish();
		fprintf(stderr, "g4-lock: the screen couldn't be locked: another program is holding the keyboard or pointer\n");
		return 1;
	}

	int sfd = signalfd(-1, &sigs, SFD_CLOEXEC | SFD_NONBLOCK);
	int xfd = ConnectionNumber(dpy);
	struct sigaction sa = {.sa_handler = on_alarm, .sa_flags = SA_RESTART};
	sigaction(SIGALRM, &sa, NULL);
	for (;;) {
		alarm(8);
		while (XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			if (XFilterEvent(&e, None))
				continue;
			if (mode == M_SESSION && idle_event(&e))
				continue;
			lock_event(&e);
		}
		double t = now(), next = t + 60;
		lock_timers(t, &next);
		if (mode == M_SESSION)
			idle_timers(t, &next);
		XFlush(dpy);
		if (mode == M_NOW && !locked && !shown) {
			/* Locked by itself, and now unlocked: done. */
			lock_finish();
			return 0;
		}
		if (XPending(dpy))
			continue;

		struct pollfd fds[8] = {{.fd = xfd, .events = POLLIN}, {.fd = sfd, .events = POLLIN}};
		int n = 2 + lock_poll_fds(fds + 2);
		int ifd = mode == M_SESSION ? idle_fd() : -1, iat = n;
		if (ifd >= 0)
			fds[n++] = (struct pollfd){.fd = ifd, .events = POLLIN};
		double wait = next - now();
		int ms = wait <= 0 ? 0 : wait > 60 ? 60000 : (int)(wait * 1000) + 1;
		alarm(0);
		if (poll(fds, n, ms) < 0 && errno != EINTR)
			usleep(10000);
		alarm(8);
		lock_fds_ready(fds + 2, (ifd >= 0 ? iat : n) - 2);
		if (ifd >= 0 && fds[iat].revents)
			idle_fd_ready();

		struct signalfd_siginfo si;
		while (read(sfd, &si, sizeof si) == sizeof si) {
			int s = si.ssi_signo;
			if (s == SIGCHLD) {
				int status;
				pid_t pid;
				while ((pid = waitpid(-1, &status, WNOHANG)) > 0)
					lock_child_exited(pid, status);
			} else if (s == SIGTERM || s == SIGINT) {
				if (locked) {
					say("asked to stop while the screen is locked: staying");
					continue;
				}
				idle_finish();
				lock_finish();
				return 0;
			} else if (s == SIGHUP) {
				settings_load();
			} else if (s == SIGUSR1) {
				say("asked to lock (root)");
				lock_request(30);
			} else if (s == SIGUSR2) {
				settings_changed();
				if (settings.lock_on_lid) {
					say("the lid closed: locking");
					lock_request(30);
				}
			} else if (s == SIGRTMIN + 1) {
				settings_changed();
				if (settings.require_password >= 0) {
					say("going to sleep: locking");
					lock_request(30);
				}
			}
		}
	}
}
