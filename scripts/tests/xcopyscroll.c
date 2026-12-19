/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * xcopyscroll STEPS MS [ARCS]: a window scrolled as GTK scrolls a list with copying on: each
 * step, in one flush, the view copied up 40 px, then the new strip rendered offscreen (ARCS
 * arcs, 3000 by default: X kept busy, as by GTK's text) and copied in. A step every MS ms;
 * "scrolling" on standard output as the steps begin. */
#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
int main(int argc, char **argv)
{
	int steps = argc > 1 ? atoi(argv[1]) : 100, ms = argc > 2 ? atoi(argv[2]) : 80, arcs = argc > 3 ? atoi(argv[3]) : 3000;
	Display *d = XOpenDisplay(NULL);
	if (!d) return 1;
	int W = 600, H = 400;
	Window w = XCreateSimpleWindow(d, DefaultRootWindow(d), 100, 100, W, H, 0, 0, 0xffffff);
	XStoreName(d, w, "xcopyscroll");
	XMapWindow(d, w);
	GC g = XCreateGC(d, w, 0, NULL);
	Pixmap strip = XCreatePixmap(d, w, W, 40, DefaultDepth(d, DefaultScreen(d)));
	XSync(d, False); usleep(1500000);
	puts("scrolling"); fflush(stdout);
	for (int i = 0; i < steps; i++) {
		XCopyArea(d, w, w, g, 0, 40, W, H - 40, 0, 0);
		XSetForeground(d, g, 0xffffff); XFillRectangle(d, strip, g, 0, 0, W, 40);
		XSetForeground(d, g, (i * 2654435761u) & 0xffffff);
		for (int k = 0; k < arcs; k++) XFillArc(d, strip, g, (k * 7) % (W - 8), (k * 3) % 32, 8, 8, 0, 360 * 64);
		XCopyArea(d, strip, w, g, 0, 0, W, 40, 0, H - 40);
		XFlush(d);
		usleep(ms * 1000);
	}
	XSync(d, False);
	return 0;
}
