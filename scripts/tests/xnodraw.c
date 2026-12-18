/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * xnodraw: a program that opens a window and never draws in it (no background either),
 * for scripts/tests/compositor-firstframe.sh: it must still be shown, after a moment,
 * and never as the wallpaper.
 *   xnodraw SECONDS
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	Display *d = XOpenDisplay(NULL);
	if (!d) return 2;
	XSetWindowAttributes a = {0};
	a.background_pixmap = None;
	a.event_mask = ExposureMask;
	Window w = XCreateWindow(d, DefaultRootWindow(d), 200, 150, 500, 360, 0, CopyFromParent, InputOutput,
				 CopyFromParent, CWBackPixmap | CWEventMask, &a);
	XClassHint ch = {"xnodraw", "XNoDraw"};
	XSetClassHint(d, w, &ch);
	XStoreName(d, w, "Never drawn");
	XMapWindow(d, w);
	XFlush(d);
	sleep(argc > 1 ? atoi(argv[1]) : 10);
	return 0;
}
