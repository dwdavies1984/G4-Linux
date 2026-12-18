/* SPDX-License-Identifier: GPL-2.0-or-later */
/* screentruth: is what the compositor shows each window's real picture? For SECONDS it
 * reads, again and again, the screen where a window is (the root window's contents:
 * with Composite, only the compositor draws there, so this is what's on the screen)
 * and the window's own picture (its frame, from X), and compares them inside the frame
 * (clear of its rounded corners), leaving out what other windows above it cover and,
 * in a see-through (32-bit) window such as the Dock, what isn't opaque. A
 * difference counts only when the window's picture was the same before and after the
 * screen was read (so a redraw caught half-way isn't one). Between reading the window
 * and the screen it waits SCREENTRUTH_WAIT_MS (150): longer than the compositor takes
 * to show a change, or a change just made reads as wrong.
 *
 *   screentruth SECONDS CLASS        one window: e.g. screentruth 20 g4-activity
 *   screentruth SECONDS all          every window on the screen (not menus)
 *
 * Prints each wrong reading (which window, how many pixels, where) and the counts;
 * exits 1 if any was wrong, and 3 if the pictures changed fewer than three times in
 * all (then nothing much was tested; SCREENTRUTH_MIN_CHANGES sets how many, 0 for a
 * check just after something was done to a window). Made for the black-then-grey Activity Monitor
 * of g4-compositor-4 (17 December): it runs on the PowerBook itself (no ImageMagick
 * there) and in the VM (scripts/tests/compositor-truth.sh). */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define INSET 12        /* clear of rounded corners */
#define MARGIN 24       /* round windows above: their shadows */
#define MAXW 64

static Display *dpy;
static Window root;

static int has_class(Window w, const char *cls)
{
	XClassHint h = {0};
	int yes = XGetClassHint(dpy, w, &h) && ((h.res_class && !strcasecmp(h.res_class, cls)) ||
						(h.res_name && !strcasecmp(h.res_name, cls)));
	if (h.res_name) XFree(h.res_name);
	if (h.res_class) XFree(h.res_class);
	return yes;
}

/* A window with that class anywhere under w. */
static Window find_class(Window w, const char *cls)
{
	if (has_class(w, cls)) return w;
	Window r, p, *kids = NULL;
	unsigned n = 0;
	Window found = 0;
	if (XQueryTree(dpy, w, &r, &p, &kids, &n))
		for (unsigned i = 0; i < n && !found; i++) found = find_class(kids[i], cls);
	if (kids) XFree(kids);
	return found;
}

/* The top-level windows on the screen (viewable, not menus) holding one of that class
 * (any, for "all"): not the unmapped "client leader" GTK makes with the same class. */
static int find_shown(const char *cls, Window *out)
{
	Window r, p, *kids = NULL;
	unsigned n = 0;
	int found = 0;
	if (XQueryTree(dpy, root, &r, &p, &kids, &n))
		for (unsigned i = n; i-- > 0 && found < MAXW;) {          /* (front first) */
			XWindowAttributes a;
			if (!XGetWindowAttributes(dpy, kids[i], &a) || a.map_state != IsViewable || a.class != InputOutput ||
			    a.override_redirect || a.width < 48 || a.height < 48)
				continue;
			if (!strcmp(cls, "all") || find_class(kids[i], cls)) out[found++] = kids[i];
		}
	if (kids) XFree(kids);
	return found;
}

/* (A window can go between being listed and being read: an X error, not a reason to stop.) */
static int x_errors;
static int on_x_error(Display *d, XErrorEvent *e) { (void)d; (void)e; x_errors++; return 0; }

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static unsigned long last_sum[MAXW];
static Window last_win[MAXW];
static int checked, wrong, moving, changes;
static int wait_ms = 150;       /* SCREENTRUTH_WAIT_MS */

/* One reading of one window: compared with the screen where it shows. */
static void check(Window frame, int slot, double t)
{
	XWindowAttributes a;
	if (!XGetWindowAttributes(dpy, frame, &a) || a.map_state != IsViewable) return;
	int fx = a.x, fy = a.y, w = a.width - 2 * INSET, h = a.height - 2 * INSET;
	int sw = DisplayWidth(dpy, DefaultScreen(dpy)), sh = DisplayHeight(dpy, DefaultScreen(dpy));
	/* (Only what's on the screen.) */
	int x0 = INSET, y0 = INSET;
	if (fx + x0 < 0) { w += fx + x0; x0 = -fx; }
	if (fy + y0 < 0) { h += fy + y0; y0 = -fy; }
	if (fx + x0 + w > sw) w = sw - fx - x0;
	if (fy + y0 + h > sh) h = sh - fy - y0;
	if (w < 16 || h < 16) return;
	/* What's above it covers part: left out. */
	unsigned char *skip = calloc((size_t)w * h, 1);
	Window r, p, *kids = NULL;
	unsigned n = 0;
	if (XQueryTree(dpy, root, &r, &p, &kids, &n)) {
		int above = 0;
		for (unsigned i = 0; i < n; i++) {
			if (kids[i] == frame) { above = 1; continue; }
			if (!above) continue;
			XWindowAttributes b;
			if (!XGetWindowAttributes(dpy, kids[i], &b) || b.map_state != IsViewable || b.class == InputOnly) continue;
			int bx0 = b.x - MARGIN - (fx + x0), by0 = b.y - MARGIN - (fy + y0);
			int bx1 = b.x + b.width + 2 * b.border_width + MARGIN - (fx + x0);
			int by1 = b.y + b.height + 2 * b.border_width + MARGIN - (fy + y0);
			for (int y = by0 < 0 ? 0 : by0; y < by1 && y < h; y++)
				for (int x = bx0 < 0 ? 0 : bx0; x < bx1 && x < w; x++) skip[y * w + x] = 1;
		}
	}
	if (kids) XFree(kids);
	XImage *w1 = XGetImage(dpy, frame, x0, y0, w, h, AllPlanes, ZPixmap);
	usleep(wait_ms * 1000);      /* (a frame or more for the compositor: longer than its frames' pacing) */
	XImage *s = XGetImage(dpy, root, fx + x0, fy + y0, w, h, AllPlanes, ZPixmap);
	XImage *w2 = XGetImage(dpy, frame, x0, y0, w, h, AllPlanes, ZPixmap);
	if (w1 && s && w2) {
		int stable = 1;
		for (int y = 0; y < h && stable; y++)
			for (int x = 0; x < w; x++)
				if ((XGetPixel(w1, x, y) & 0xffffff) != (XGetPixel(w2, x, y) & 0xffffff)) { stable = 0; break; }
		if (!stable) moving++;
		else {
			/* (How often its picture changed between readings: a test of nothing, if never.) */
			unsigned long sum = 0;
			for (int y = 0; y < h; y += 3)
				for (int x = 0; x < w; x += 3) sum = sum * 31 + (XGetPixel(w1, x, y) & 0xffffff);
			if (last_win[slot] == frame && sum != last_sum[slot]) changes++;
			last_win[slot] = frame;
			last_sum[slot] = sum;
			long diff = 0;
			int xa = w, ya = h, xb = 0, yb = 0;
			for (int y = 0; y < h; y++)
				for (int x = 0; x < w; x++) {
					if (skip[y * w + x]) continue;
					unsigned long a1 = XGetPixel(w1, x, y), b1 = XGetPixel(s, x, y);
					/* (A see-through window, as the Dock: only where it's opaque; elsewhere
					 * the screen rightly shows what's behind it.) */
					if (a.depth == 32 && ((a1 >> 24) & 255) != 255) continue;
					int dr = abs((int)((a1 >> 16) & 255) - (int)((b1 >> 16) & 255));
					int dg = abs((int)((a1 >> 8) & 255) - (int)((b1 >> 8) & 255));
					int db = abs((int)(a1 & 255) - (int)(b1 & 255));
					if (dr > 6 || dg > 6 || db > 6) {
						diff++;
						if (x < xa) xa = x;
						if (y < ya) ya = y;
						if (x > xb) xb = x;
						if (y > yb) yb = y;
					}
				}
			checked++;
			if (getenv("SCREENTRUTH_DEBUG"))
				fprintf(stderr, "  0x%lx %dx%d+%d+%d: region %dx%d at %d,%d; first pixels window %06lx screen %06lx; %ld differ\n",
					frame, a.width, a.height, a.x, a.y, w, h, x0, y0, XGetPixel(w1, w / 2, h / 2) & 0xffffff,
					XGetPixel(s, w / 2, h / 2) & 0xffffff, diff);
			if (diff > 0) {
				wrong++;
				printf("  %.1f s: 0x%lx (%dx%d+%d+%d): %ld pixels wrong, %d,%d to %d,%d of it\n", t, frame,
				       a.width, a.height, a.x, a.y, diff, xa + x0, ya + y0, xb + x0, yb + y0);
				fflush(stdout);
			}
		}
	}
	if (w1) XDestroyImage(w1);
	if (s) XDestroyImage(s);
	if (w2) XDestroyImage(w2);
	free(skip);
}

int main(int argc, char **argv)
{
	if (argc < 3) { fprintf(stderr, "usage: screentruth SECONDS CLASS|all\n"); return 2; }
	double secs = atof(argv[1]);
	if (!(dpy = XOpenDisplay(NULL))) { fprintf(stderr, "no display\n"); return 2; }
	root = DefaultRootWindow(dpy);
	XSetErrorHandler(on_x_error);
	if (getenv("SCREENTRUTH_WAIT_MS")) wait_ms = atoi(getenv("SCREENTRUTH_WAIT_MS"));
	Window wins[MAXW];
	int n = find_shown(argv[2], wins);
	if (!n) { fprintf(stderr, "no window of class %s on the screen\n", argv[2]); return 2; }
	if (strcmp(argv[2], "all")) n = 1;      /* (the one in front) */
	double t0 = now();
	while (now() - t0 < secs) {
		for (int i = 0; i < n; i++) check(wins[i], i, now() - t0);
		usleep(150000);
	}
	printf("%s (%d window%s): read %d times (%d more while redrawing), the pictures changed %d times; the screen wrong %d times\n",
	       argv[2], n, n == 1 ? "" : "s", checked, moving, changes, wrong);
	int least = getenv("SCREENTRUTH_MIN_CHANGES") ? atoi(getenv("SCREENTRUTH_MIN_CHANGES")) : 3;
	return wrong ? 1 : checked && changes >= least ? 0 : 3;     /* (3: they hardly changed: nothing tested) */
}
