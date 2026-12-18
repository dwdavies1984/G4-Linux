/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * xpaced: a window that paces its motion by the compositor's frames, as g4-shell's Dock
 * does. It asks (_G4_FRAME_WANTED), draws a step,
 * and draws the next when told that one is on the screen (_G4_FRAME_DRAWN), or after
 * 100 ms with no word. After SECONDS it says how many steps were told and how many went
 * by the clock.
 *
 *   xpaced X Y SECONDS [none]     (none: doesn't ask; nothing should be told)
 * compositor-fade.sh runs it with none, as a window under the fading one whose picture
 * keeps changing.
 */
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
	if (argc < 4) { fprintf(stderr, "xpaced X Y SECONDS [none]\n"); return 2; }
	Display *dpy = XOpenDisplay(NULL);
	if (!dpy) return 2;
	int ask = !(argc > 4 && !strcmp(argv[4], "none"));
	Window root = DefaultRootWindow(dpy);
	Window w = XCreateSimpleWindow(dpy, root, atoi(argv[1]), atoi(argv[2]), 200, 100, 0, 0, 0x808080);
	XClassHint ch = {"xpaced", "Xpaced"};
	XSetClassHint(dpy, w, &ch);
	XSizeHints sh = {.flags = USPosition | PPosition, .x = atoi(argv[1]), .y = atoi(argv[2])};
	XSetWMNormalHints(dpy, w, &sh);
	Atom drawn = XInternAtom(dpy, "_G4_FRAME_DRAWN", False);
	if (ask) {
		long yes = 1;
		XChangeProperty(dpy, w, XInternAtom(dpy, "_G4_FRAME_WANTED", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&yes, 1);
	}
	XSelectInput(dpy, w, ExposureMask);
	XMapWindow(dpy, w);
	GC gc = XCreateGC(dpy, w, 0, NULL);
	int step = 0, told = 0, clock = 0;
	double t0 = 0, last = 0, end = 0;
	int fd = ConnectionNumber(dpy);
	for (;;) {
		int draw = 0;
		while (XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			if (e.type == Expose && !t0) { t0 = now(); end = t0 + atof(argv[3]); draw = 1; }
			else if (e.type == ClientMessage && e.xclient.message_type == drawn) { told++; draw = 1; }
		}
		double t = now();
		if (t0 && t >= end) break;
		if (t0 && !draw && t - last >= 0.1) { clock++; draw = 1; }
		if (draw) {
			/* A bar moving across: a 20-pixel step each frame. */
			XSetForeground(dpy, gc, 0x808080);
			XFillRectangle(dpy, w, gc, 0, 0, 200, 100);
			XSetForeground(dpy, gc, 0x2060c0);
			XFillRectangle(dpy, w, gc, (step++ * 20) % 180, 0, 20, 100);
			XFlush(dpy);
			last = t;
		}
		fd_set r;
		FD_ZERO(&r);
		FD_SET(fd, &r);
		struct timeval tv = {0, 10000};
		select(fd + 1, &r, NULL, NULL, &tv);
	}
	printf("%d steps in %.1f s: %d told, %d by the clock\n", step, now() - t0, told, clock);
	return 0;
}
