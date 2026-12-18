/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * xclicks: a window that says each click it's given (for scripts/tests/compositor-cube.sh).
 *
 *   xclicks desktop X Y W H     a desktop window (_NET_WM_WINDOW_TYPE_DESKTOP, the whole
 *                               screen) with one icon at X,Y W x H, as Files' desktop says
 *                               where its icons are (_G4_DESKTOP_ICONS)
 *   xclicks window CLASS X Y W H  an ordinary window of that class
 *
 * Each button press: "press X,Y control|plain" (the screen's coordinates) on stdout.
 */
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
	int desk = argc == 6 && !strcmp(argv[1], "desktop");
	if (!desk && !(argc == 7 && !strcmp(argv[1], "window"))) {
		fprintf(stderr, "xclicks desktop X Y W H | xclicks window CLASS X Y W H\n");
		return 2;
	}
	Display *dpy = XOpenDisplay(NULL);
	if (!dpy) return 2;
	setvbuf(stdout, NULL, _IOLBF, 0);
	int s = DefaultScreen(dpy);
	Window root = RootWindow(dpy, s);
	long g[4];
	for (int i = 0; i < 4; i++) g[i] = atol(argv[argc - 4 + i]);
	int x = desk ? 0 : (int)g[0], y = desk ? 0 : (int)g[1];
	unsigned int w = desk ? (unsigned)DisplayWidth(dpy, s) : (unsigned)g[2], h = desk ? (unsigned)DisplayHeight(dpy, s) : (unsigned)g[3];
	Window win = XCreateSimpleWindow(dpy, root, x, y, w, h, 0, 0, desk ? 0x3a5a80 : 0xe0e0e0);
	XSelectInput(dpy, win, ButtonPressMask | ExposureMask);
	XClassHint ch = {desk ? "xclicks-desktop" : argv[2], desk ? "XclicksDesktop" : argv[2]};
	XSetClassHint(dpy, win, &ch);
	XSizeHints sh = {.flags = USPosition | PPosition, .x = x, .y = y};
	XSetWMNormalHints(dpy, win, &sh);
	if (desk) {
		Atom type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DESKTOP", False);
		XChangeProperty(dpy, win, XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False), XA_ATOM, 32, PropModeReplace, (unsigned char *)&type, 1);
		XChangeProperty(dpy, win, XInternAtom(dpy, "_G4_DESKTOP_ICONS", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)g, 4);
	}
	XMapWindow(dpy, win);
	GC gc = XCreateGC(dpy, win, 0, NULL);
	for (;;) {
		XEvent e;
		XNextEvent(dpy, &e);
		if (e.type == Expose && desk) {
			XSetForeground(dpy, gc, 0xf0c040);   /* the icon */
			XFillRectangle(dpy, win, gc, (int)g[0], (int)g[1], (unsigned)g[2], (unsigned)g[3]);
		} else if (e.type == ButtonPress) {
			printf("press %d,%d %s\n", e.xbutton.x_root, e.xbutton.y_root,
			       (e.xbutton.state & Mod1Mask) && (e.xbutton.state & ControlMask) ? "control-option"
			       : e.xbutton.state & ControlMask ? "control" : e.xbutton.state & Mod1Mask ? "option" : "plain");
		}
	}
}
