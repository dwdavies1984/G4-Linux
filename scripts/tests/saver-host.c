/* SPDX-License-Identifier: GPL-2.0-or-later */
/* saver-host: a stand-in for the lock screen (apps/lock/saver.c), to try a screen
 * saver the way g4-lock runs it. It makes a black window, runs the saver with
 * --window 0xID and G4_SAVER_WINDOW, checks it draws, makes the window smaller (as a
 * screen unplugged would), checks again, then stops it as g4-lock does: SIGSTOP, the
 * window destroyed, SIGTERM and SIGCONT; it must be gone within a second. With
 * --vanish, the window is just destroyed, with no signals: the saver must notice.
 *
 *   saver-host [--vanish] [--seconds N] PROGRAM [ARGS...]
 *
 * Says PASS or FAIL for each step; exits 0 only if all pass.
 *
 *   saver-host --cover SECONDS PROGRAM [ARGS...]
 *
 * runs it as the lock screen does instead, for the costs: a black window over the
 * whole screen, override-redirect and asking the compositor to stand aside
 * (_NET_WM_BYPASS_COMPOSITOR), as g4-lock's cover; the saver in a process group of its
 * own at the lowest priority (SCHED_IDLE, nice 19), its output passed through; then,
 * after SECONDS, stopped as g4-lock stops it. */
#define _GNU_SOURCE
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int failures;

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void check(bool ok, const char *what)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	fflush(stdout);
	if (!ok)
		failures++;
}

/* The share of the window's pixels that aren't black. */
static double lit(Display *d, Window w, int width, int height)
{
	XSync(d, False);
	XImage *im = XGetImage(d, w, 0, 0, width, height, AllPlanes, ZPixmap);
	if (!im)
		return -1;
	long n = 0, total = 0;
	for (int y = 0; y < height; y += 4)
		for (int x = 0; x < width; x += 4, total++)
			if (XGetPixel(im, x, y) & 0xf0f0f0)
				n++;
	XDestroyImage(im);
	return (double)n / total;
}

/* Wait up to `secs` for the child; its status, or -1 if it's still going. */
static int reap(pid_t pid, double secs, double *took)
{
	double t0 = now();
	for (;;) {
		int st;
		pid_t r = waitpid(pid, &st, WNOHANG);
		if (r == pid) {
			*took = now() - t0;
			return st;
		}
		if (now() - t0 > secs)
			return -1;
		usleep(10000);
	}
}

static int pump(Display *d, double secs)
{
	double t0 = now();
	while (now() - t0 < secs) {
		while (XPending(d)) {
			XEvent e;
			XNextEvent(d, &e);
		}
		usleep(20000);
	}
	return 0;
}

/* As the lock screen: a cover over the whole screen, the saver at the lowest priority. */
static int cover(double seconds, char **args)
{
	Display *d = XOpenDisplay(NULL);
	if (!d)
		return 2;
	int scr = DefaultScreen(d), W = DisplayWidth(d, scr), H = DisplayHeight(d, scr);
	XSetWindowAttributes a = {.background_pixel = BlackPixel(d, scr), .override_redirect = True};
	Window w = XCreateWindow(d, RootWindow(d, scr), 0, 0, W, H, 0, CopyFromParent, InputOutput, CopyFromParent,
				 CWBackPixel | CWOverrideRedirect, &a);
	long one = 1;
	XChangeProperty(d, w, XInternAtom(d, "_NET_WM_BYPASS_COMPOSITOR", False), XA_CARDINAL, 32, PropModeReplace,
			(unsigned char *)&one, 1);
	XMapRaised(d, w);
	XSync(d, False);
	char hex[32];
	snprintf(hex, sizeof hex, "0x%lx", w);
	char *argv2[64];
	int n = 0;
	argv2[n++] = args[0];
	argv2[n++] = "--window";
	argv2[n++] = hex;
	for (int k = 1; args[k] && n < 62; k++)
		argv2[n++] = args[k];
	argv2[n] = NULL;
	setenv("G4_SAVER_WINDOW", hex, 1);
	pid_t pid = fork();
	if (pid == 0) {
		setpgid(0, 0);
		struct sched_param sp = {0};
		sched_setscheduler(0, SCHED_IDLE, &sp);
		setpriority(PRIO_PROCESS, 0, 19);
		int fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
		if (fd >= 0) {
			if (write(fd, "1000", 4) < 0) {}
			close(fd);
		}
		execvp(argv2[0], argv2);
		_exit(127);
	}
	setpgid(pid, pid);
	pump(d, seconds);
	kill(-pid, SIGSTOP);
	XDestroyWindow(d, w);
	XSync(d, False);
	kill(-pid, SIGTERM);
	kill(-pid, SIGCONT);
	double took = 0;
	int st = reap(pid, 1, &took);
	if (st == -1) {
		kill(-pid, SIGKILL);
		waitpid(pid, &st, 0);
		printf("cover: it didn't stop within a second: killed\n");
	} else
		printf("cover: %.0f s under a cover, as the lock screen runs it; stopped in %.0f ms\n", seconds, took * 1000);
	XCloseDisplay(d);
	return 0;
}

int main(int argc, char **argv)
{
	bool vanish = false;
	double seconds = 4;
	int i = 1;
	if (argc > 3 && !strcmp(argv[1], "--cover"))
		return cover(atof(argv[2]), argv + 3);
	for (; i < argc && argv[i][0] == '-'; i++) {
		if (!strcmp(argv[i], "--vanish"))
			vanish = true;
		else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
			seconds = atof(argv[++i]);
	}
	if (i >= argc) {
		fprintf(stderr, "usage: saver-host [--vanish] [--seconds N] PROGRAM [ARGS...]\n");
		return 2;
	}
	Display *d = XOpenDisplay(NULL);
	if (!d)
		return 2;
	int scr = DefaultScreen(d), W = 1024, H = 768;
	XSetWindowAttributes a = {.background_pixel = BlackPixel(d, scr)};
	Window w = XCreateWindow(d, RootWindow(d, scr), 0, 0, W, H, 0, CopyFromParent, InputOutput, CopyFromParent,
				 CWBackPixel, &a);
	XMapRaised(d, w);
	XSync(d, False);
	char hex[32];
	snprintf(hex, sizeof hex, "0x%lx", w);
	char *args[64];
	int n = 0;
	args[n++] = argv[i];
	args[n++] = "--window";
	args[n++] = hex;
	for (int k = i + 1; k < argc && n < 62; k++)
		args[n++] = argv[k];
	args[n] = NULL;
	setenv("G4_SAVER_WINDOW", hex, 1);
	pid_t pid = fork();
	if (pid == 0) {
		setpgid(0, 0);
		execvp(args[0], args);
		_exit(127);
	}
	setpgid(pid, pid);
	pump(d, seconds);
	double took = 0;
	int st = reap(pid, 0, &took);
	check(st == -1, "it's still running after the first seconds");
	double l = lit(d, w, W, H);
	printf("      %.0f%% of the window lit\n", l * 100);
	check(l > .02, "it draws in the window it was given");

	/* Smaller, as when an external screen is unplugged. */
	W = 800;
	H = 600;
	XResizeWindow(d, w, W, H);
	pump(d, 1.5);
	l = lit(d, w, W, H);
	check(reap(pid, 0, &took) == -1, "it's still running after the window shrank");
	printf("      %.0f%% of the smaller window lit\n", l * 100);
	check(l > .02, "it draws after the window shrank");

	if (vanish) {
		XDestroyWindow(d, w);
		XSync(d, False);
		st = reap(pid, 2, &took);
		check(st != -1, "it ends by itself when its window goes");
	} else {
		/* As g4-lock's saver_stop(): frozen, window gone, asked to stop, woken. */
		kill(-pid, SIGSTOP);
		XDestroyWindow(d, w);
		XSync(d, False);
		kill(-pid, SIGTERM);
		kill(-pid, SIGCONT);
		st = reap(pid, 1, &took);
		check(st != -1, "it stops within a second, as the lock screen asks");
	}
	if (st == -1) {
		kill(-pid, SIGKILL);
		waitpid(pid, &st, 0);
	} else {
		printf("      gone in %.0f ms, %s %d\n", took * 1000, WIFSIGNALED(st) ? "signal" : "status",
		       WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
		check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "it ends cleanly (status 0, so it isn't restarted)");
	}
	XCloseDisplay(d);
	return failures ? 1 : 0;
}
