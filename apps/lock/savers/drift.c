/* SPDX-License-Identifier: GPL-2.0-or-later */
/* drift: G4 Linux's simplest screen saver. The wallpaper, a little larger than the
 * screen, drifts slowly to and fro.
 *
 *   drift --window 0xID       (or G4_SAVER_WINDOW=0xID): what the lock screen runs
 *   drift --window 0xID --test   ends after a few seconds
 *
 * Cheap on a G4: the picture is put on the X server once, and each step is a copy of
 * it to the window (which every graphics chip does itself), a pixel at a time, a few
 * times a second. Its one setting, in ~/.config/g4linux/lock:
 *
 *   drift.speed=1          (G4_SAVER_SPEED) how fast: 0.25 to 4
 *
 * It follows SAVERS.md: it draws only in the window it's given, takes no input, and
 * ends at SIGTERM. */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <cairo-xlib.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../picture.h"

static Display *dpy;
static Window win;
static int W, H, M;                     /* the window's size; the margin it drifts over */
static Pixmap pic;
static GC gc;
static int ox = -1, oy = -1;
static volatile sig_atomic_t stop;

static void on_term(int s) { (void)s; stop = 1; }

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* The wallpaper, a margin bigger than the window all round, on the X server. */
static void prepare(void)
{
	M = (int)(fmax(W, H) * .05 + .5);
	int pw = W + 2 * M, ph = H + 2 * M;
	g_autofree char *file = wallpaper_path(W, H);
	g_autoptr(GdkPixbuf) p = file ? load_picture(file, pw, ph, TRUE) : NULL;
	cairo_surface_t *s = cover_surface(p, pw, ph);
	if (pic)
		XFreePixmap(dpy, pic);
	int scr = DefaultScreen(dpy);
	XWindowAttributes a;
	XGetWindowAttributes(dpy, win, &a);
	pic = XCreatePixmap(dpy, win, pw, ph, a.depth);
	cairo_surface_t *xs = cairo_xlib_surface_create(dpy, pic, a.visual ? a.visual : DefaultVisual(dpy, scr), pw, ph);
	cairo_t *cr = cairo_create(xs);
	cairo_set_source_surface(cr, s, 0, 0);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(xs);
	cairo_surface_destroy(s);
	ox = oy = -1;
}

static void show(int x, int y, bool force)
{
	if (!force && x == ox && y == oy)
		return;
	ox = x;
	oy = y;
	XCopyArea(dpy, pic, win, gc, x, y, W, H, 0, 0);
	XFlush(dpy);
}

static int x_error(Display *d, XErrorEvent *e)
{
	(void)d;
	/* Its window gone: the lock screen has finished with it. */
	if (e->error_code == BadWindow || e->error_code == BadDrawable)
		exit(0);
	return 0;
}

int main(int argc, char **argv)
{
	const char *id = getenv("G4_SAVER_WINDOW");
	bool test = false;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--window") && i + 1 < argc)
			id = argv[++i];
		else if (!strcmp(argv[i], "--test"))
			test = true;
	}
	if (!id || !strtoul(id, NULL, 0)) {
		fprintf(stderr, "drift: a screen saver, run by the lock screen with --window 0xID\n");
		return 2;
	}
	double speed = 1;
	const char *s = getenv("G4_SAVER_SPEED");
	if (s)
		speed = fmin(4, fmax(.25, atof(s) > 0 ? atof(s) : 1));
	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);

	dpy = XOpenDisplay(NULL);
	if (!dpy)
		return 3;
	XSetErrorHandler(x_error);
	win = strtoul(id, NULL, 0);
	XWindowAttributes a;
	if (!XGetWindowAttributes(dpy, win, &a))
		return 3;
	W = a.width;
	H = a.height;
	XSelectInput(dpy, win, ExposureMask | StructureNotifyMask);
	gc = XCreateGC(dpy, win, 0, NULL);
	prepare();

	/* A slow figure of eight: once round in about two minutes. */
	double t0 = now(), phase = (double)(time(NULL) % 97);
	while (!stop) {
		while (XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			if (e.type == ConfigureNotify && (e.xconfigure.width != W || e.xconfigure.height != H)) {
				W = e.xconfigure.width;
				H = e.xconfigure.height;
				prepare();
			} else if (e.type == Expose && e.xexpose.count == 0) {
				show(ox < 0 ? M : ox, oy < 0 ? M : oy, true);
			} else if (e.type == DestroyNotify) {
				return 0;
			}
		}
		double t = (now() - t0) * speed + phase;
		int x = (int)lround(M * (1 + sin(2 * G_PI * t / 127)));
		int y = (int)lround(M * (1 + sin(2 * G_PI * t / 89 + 1)));
		show(x, y, false);
		if (test && now() - t0 > 3)
			break;
		struct pollfd p = {.fd = ConnectionNumber(dpy), .events = POLLIN};
		poll(&p, 1, 120);
	}
	XCloseDisplay(dpy);
	return 0;
}
