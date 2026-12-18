/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * xpointer: drive the pointer and keyboard of a running X desktop through XTEST, for
 * tests, screenshots and films on a G4 (no xdotool there). Steps run in order:
 *
 *   move X Y                 move the pointer
 *   click [BUTTON]           press and release (1 = left)
 *   down BUTTON / up BUTTON  press, release
 *   drag X Y SECONDS [MOD]   move smoothly from where it is to X Y with button 1 held,
 *                            and MOD held too if given (ctrl, shift, alt, super)
 *   key KEYSYM [MOD]         press and release a key (names as XStringToKeysym: Escape,
 *                            Right, space, a...), with MOD held if given
 *   keydown KEY / keyup KEY  press, release a key (a MOD name, or a keysym): held over
 *                            the steps between (keydown ctrl keydown alt drag ... keyup alt keyup ctrl)
 *   activate CLASS           ask the window manager to bring the first window of that
 *                            class (WM_CLASS) to the front, from the Dock if minimised
 *   sleep MILLISECONDS
 *
 *   xpointer move 900 12 click sleep 800 move 900 60
 *   (DISPLAY and XAUTHORITY as the desktop's)
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static Display *dpy;

static void nap(double s)
{
	struct timespec t = {(time_t)s, (long)((s - (time_t)s) * 1e9)};
	nanosleep(&t, NULL);
}

static KeyCode modifier(const char *m)
{
	KeySym k = !strcmp(m, "ctrl") ? XK_Control_L : !strcmp(m, "shift") ? XK_Shift_L
		 : !strcmp(m, "alt") ? XK_Alt_L : !strcmp(m, "super") ? XK_Super_L : NoSymbol;
	return k == NoSymbol ? 0 : XKeysymToKeycode(dpy, k);
}

static void where(int *x, int *y)
{
	Window r, c; int wx, wy; unsigned int m;
	XQueryPointer(dpy, DefaultRootWindow(dpy), &r, &c, x, y, &wx, &wy, &m);
}

/* The first top-level window (or its child, the program's own) of class `want`. */
static Window find_class(Window w, const char *want, int depth)
{
	XClassHint h;
	if (XGetClassHint(dpy, w, &h)) {
		int yes = (h.res_class && !strcmp(h.res_class, want)) || (h.res_name && !strcmp(h.res_name, want));
		if (h.res_name) XFree(h.res_name);
		if (h.res_class) XFree(h.res_class);
		/* (One that shows: not the unmapped "client leader" a GTK program makes.) */
		XWindowAttributes a;
		if (yes && XGetWindowAttributes(dpy, w, &a) && a.map_state == IsViewable) return w;
	}
	Window r, p, *kids = NULL;
	unsigned n = 0;
	Window found = None;
	if (depth < 2 && XQueryTree(dpy, w, &r, &p, &kids, &n))
		for (unsigned i = 0; i < n && !found; i++)
			found = find_class(kids[i], want, depth + 1);
	if (kids) XFree(kids);
	return found;
}

int main(int argc, char **argv)
{
	if (!(dpy = XOpenDisplay(NULL))) { fprintf(stderr, "xpointer: no display\n"); return 1; }
	int ev, er, maj, min;
	if (!XTestQueryExtension(dpy, &ev, &er, &maj, &min)) { fprintf(stderr, "xpointer: no XTEST\n"); return 1; }
	for (int i = 1; i < argc; i++) {
		const char *s = argv[i];
		if (!strcmp(s, "move") && i + 2 < argc) {
			XTestFakeMotionEvent(dpy, -1, atoi(argv[i + 1]), atoi(argv[i + 2]), 0); i += 2;
		} else if (!strcmp(s, "click")) {
			int b = i + 1 < argc && atoi(argv[i + 1]) > 0 ? atoi(argv[++i]) : 1;
			XTestFakeButtonEvent(dpy, b, True, 0); XFlush(dpy); nap(0.05);
			XTestFakeButtonEvent(dpy, b, False, 0);
		} else if ((!strcmp(s, "down") || !strcmp(s, "up")) && i + 1 < argc) {
			XTestFakeButtonEvent(dpy, atoi(argv[i + 1]), !strcmp(s, "down"), 0); i++;
		} else if (!strcmp(s, "drag") && i + 3 < argc) {
			int x1 = atoi(argv[i + 1]), y1 = atoi(argv[i + 2]), x0, y0;
			double secs = atof(argv[i + 3]);
			KeyCode mod = i + 4 < argc ? modifier(argv[i + 4]) : 0;
			i += mod ? 4 : 3;
			where(&x0, &y0);
			if (mod) { XTestFakeKeyEvent(dpy, mod, True, 0); XFlush(dpy); nap(0.05); }
			XTestFakeButtonEvent(dpy, 1, True, 0); XFlush(dpy);
			int steps = (int)(secs * 60) + 1;
			for (int k = 1; k <= steps; k++) {
				double t = (double)k / steps, e = t < .5 ? 2 * t * t : 1 - pow(-2 * t + 2, 2) / 2;
				XTestFakeMotionEvent(dpy, -1, (int)lround(x0 + (x1 - x0) * e), (int)lround(y0 + (y1 - y0) * e), 0);
				XFlush(dpy); nap(secs / steps);
			}
			XTestFakeButtonEvent(dpy, 1, False, 0);
			if (mod) { XFlush(dpy); nap(0.05); XTestFakeKeyEvent(dpy, mod, False, 0); }
		} else if ((!strcmp(s, "keydown") || !strcmp(s, "keyup")) && i + 1 < argc) {
			KeyCode k = modifier(argv[i + 1]);
			if (!k) k = XKeysymToKeycode(dpy, XStringToKeysym(argv[i + 1]));
			if (k) XTestFakeKeyEvent(dpy, k, !strcmp(s, "keydown"), 0);
			XFlush(dpy); i++;
		} else if (!strcmp(s, "key") && i + 1 < argc) {
			KeyCode k = XKeysymToKeycode(dpy, XStringToKeysym(argv[i + 1]));
			KeyCode mod = i + 2 < argc ? modifier(argv[i + 2]) : 0;
			i += mod ? 2 : 1;
			if (mod) XTestFakeKeyEvent(dpy, mod, True, 0);
			if (k) { XTestFakeKeyEvent(dpy, k, True, 0); XTestFakeKeyEvent(dpy, k, False, 0); }
			if (mod) XTestFakeKeyEvent(dpy, mod, False, 0);
		} else if (!strcmp(s, "desktop") && i + 1 < argc) {
			/* To desktop N (from 0), as a pager asks the window manager. */
			XEvent e = {.xclient = {.type = ClientMessage, .window = DefaultRootWindow(dpy), .format = 32,
						.message_type = XInternAtom(dpy, "_NET_CURRENT_DESKTOP", False)}};
			e.xclient.data.l[0] = atol(argv[++i]);
			e.xclient.data.l[1] = CurrentTime;
			XSendEvent(dpy, DefaultRootWindow(dpy), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
			XFlush(dpy);
		} else if (!strcmp(s, "size") && i + 1 < argc) {
			/* The window's size, as "W H" (to put it back after resize). */
			Window w = find_class(DefaultRootWindow(dpy), argv[++i], 0);
			XWindowAttributes a;
			if (w && XGetWindowAttributes(dpy, w, &a)) printf("%d %d\n", a.width, a.height);
			fflush(stdout);
		} else if (!strcmp(s, "resize") && i + 3 < argc) {
			/* Asked of the window manager, as a program asks: ConfigureRequest. */
			Window w = find_class(DefaultRootWindow(dpy), argv[i + 1], 0);
			if (w) XResizeWindow(dpy, w, (unsigned)atoi(argv[i + 2]), (unsigned)atoi(argv[i + 3]));
			else fprintf(stderr, "xpointer: no window of class %s\n", argv[i + 1]);
			XFlush(dpy);
			i += 3;
		} else if (!strcmp(s, "activate") && i + 1 < argc) {
			Window w = find_class(DefaultRootWindow(dpy), argv[++i], 0);
			if (!w) { fprintf(stderr, "xpointer: no window of class %s\n", argv[i]); continue; }
			XEvent e = {.xclient = {.type = ClientMessage, .window = w, .format = 32,
						.message_type = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False)}};
			e.xclient.data.l[0] = 2;        /* (from a pager: the user asked) */
			XSendEvent(dpy, DefaultRootWindow(dpy), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
		} else if (!strcmp(s, "sleep") && i + 1 < argc) {
			XFlush(dpy); nap(atoi(argv[++i]) / 1000.0);
		} else {
			fprintf(stderr, "xpointer: what is \"%s\"?\n", s); return 2;
		}
		XFlush(dpy);
	}
	XCloseDisplay(dpy);
	return 0;
}
