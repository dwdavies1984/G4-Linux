/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * firstframes: does a new window ever show the wallpaper inside it? (for
 * scripts/tests/compositor-firstframe.sh). The wallpaper is one colour (magenta); the
 * screen is read every 10 ms or so from when a new window is managed (it has WM_STATE),
 * and in each picture its frame is looked at: its top-left corner (70 by 20 pixels: the
 * title bar's start, or the corner with the lights of an "integrated" frame, which has no
 * title bar) and all of it below the top 20 pixels. Shown: that corner isn't the wallpaper.
 * (A window opening grows from 92% of its size as it fades in: for the first 0.3 s from
 * when it shows, only its middle counts, 6% in from each side, not the ring round it that
 * the growing window hasn't reached yet.) The wallpaper inside: shown, and more
 * than 2% of the rest is exactly the wallpaper's colour (a window fading in over it is
 * blended, so only the wallpaper itself is that colour exactly). Done: shown, and less
 * than 0.5% of it.
 *
 *   firstframes SECONDS [RRGGBB]     (default ff00ff)
 *   firstframes SECONDS behind       any wallpaper (a real desktop: nothing changed on it):
 *                                    the screen is read first, before the program starts, and
 *                                    "the wallpaper inside" is the frame showing exactly what
 *                                    was there before (X fills a new window from what's behind),
 *                                    over 25% of it (a program's own drawing may match some)
 *   FF_SAVE=NAME                     (to see what matched) NAME-before.ppm, NAME-first.ppm and
 *                                    NAME-last.ppm: the frame's place as it was before, when it
 *                                    first showed, and at the end
 *   firstframes --wallpaper RRGGBB   the wallpaper that colour, as g4-shell puts one up
 *                                    (a pixmap on the root window, _XROOTPMAP_ID)
 *   firstframes --wallpaper FILE.ppm the wallpaper that picture (binary PPM, P6), at its size
 * Prints: "shown at T ms, done at T ms, N of M pictures with the wallpaper inside (at
 * most P%)" and exits 0 if none had it, 1 if any did, 2 if no window came or it never
 * showed.
 */
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int quiet(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }

/* Part of a picture of the screen (or all of it) as a PPM file: x0, y0 within the image. */
static void save_ppm(XImage *im, int x0, int y0, int w, int h, const char *name, const char *what)
{
	char path[512];
	snprintf(path, sizeof path, "%s-%s.ppm", name, what);
	FILE *f = fopen(path, "wb");
	if (!f) return;
	fprintf(f, "P6\n%d %d\n255\n", w, h);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			unsigned long v = XGetPixel(im, x0 + x, y0 + y);
			unsigned char c[3] = {(unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v};
			fwrite(c, 1, 3, f);
		}
	fclose(f);
}

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static Atom wm_state;

static int has_state(Display *d, Window w)
{
	Atom type; int fmt; unsigned long n, after; unsigned char *data = NULL;
	int ok = XGetWindowProperty(d, w, wm_state, 0, 2, False, AnyPropertyType, &type, &fmt, &n, &after, &data) == Success && type != None;
	if (data) XFree(data);
	return ok;
}

static int is_shown_now(long title, long title_n) { return title_n && title * 2 < title_n; }

/* The window's top-level ancestor: its frame, once g4-wm has put it in one. (Caught just as
 * it was being reparented, a program's own window looks like a top-level of its own.) */
static Window toplevel_of(Display *d, Window w)
{
	Window root = DefaultRootWindow(d);
	for (int i = 0; i < 8; i++) {
		Window r, p, *kids = NULL; unsigned int n = 0;
		if (!XQueryTree(d, w, &r, &p, &kids, &n)) return 0;
		if (kids) XFree(kids);
		if (p == root || p == 0) return w;
		w = p;
	}
	return w;
}

/* A top-level window (a frame) with a managed program's window in it, mapped. */
static int managed_frame(Display *d, Window top)
{
	XWindowAttributes a;
	if (!XGetWindowAttributes(d, top, &a) || a.map_state != IsViewable || a.width < 80 || a.height < 60 || a.override_redirect)
		return 0;
	if (has_state(d, top)) return 1;
	Window r, p, *kids = NULL; unsigned int n = 0;
	int found = 0;
	if (XQueryTree(d, top, &r, &p, &kids, &n))
		for (unsigned int i = 0; i < n && !found; i++)
			found = has_state(d, kids[i]);
	if (kids) XFree(kids);
	return found;
}

static int set_wallpaper(unsigned long rgb, const char *ppm)
{
	Display *d = XOpenDisplay(NULL);
	if (!d) return 2;
	int scr = DefaultScreen(d);
	Window root = RootWindow(d, scr);
	int w = DisplayWidth(d, scr), h = DisplayHeight(d, scr);
	Pixmap pm = XCreatePixmap(d, root, w, h, DefaultDepth(d, scr));
	GC gc = XCreateGC(d, pm, 0, NULL);
	XSetForeground(d, gc, rgb);
	XFillRectangle(d, pm, gc, 0, 0, w, h);
	FILE *f = ppm ? fopen(ppm, "rb") : NULL;
	int pw = 0, ph = 0, max = 0;
	if (f && fscanf(f, "P6 %d %d %d", &pw, &ph, &max) == 3 && max == 255 && fgetc(f) != EOF) {
		XImage *im = XCreateImage(d, DefaultVisual(d, scr), DefaultDepth(d, scr), ZPixmap, 0, NULL, pw, ph, 32, 0);
		im->data = malloc((size_t)im->bytes_per_line * ph);
		for (int y = 0; y < ph; y++)
			for (int x = 0; x < pw; x++) {
				int r = fgetc(f), g = fgetc(f), b = fgetc(f);
				XPutPixel(im, x, y, (unsigned long)r << 16 | (unsigned long)g << 8 | (unsigned long)b);
			}
		XPutImage(d, pm, gc, im, 0, 0, 0, 0, pw < w ? pw : w, ph < h ? ph : h);
		XDestroyImage(im);
	}
	if (f) fclose(f);
	XSetWindowBackgroundPixmap(d, root, pm);
	XClearWindow(d, root);
	Atom a = XInternAtom(d, "_XROOTPMAP_ID", False), e = XInternAtom(d, "ESETROOT_PMAP_ID", False);
	XChangeProperty(d, root, a, XA_PIXMAP, 32, PropModeReplace, (unsigned char *)&pm, 1);
	XChangeProperty(d, root, e, XA_PIXMAP, 32, PropModeReplace, (unsigned char *)&pm, 1);
	XSetCloseDownMode(d, RetainPermanent);     /* (the pixmap outlives this program) */
	XCloseDisplay(d);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc > 2 && !strcmp(argv[1], "--wallpaper")) {
		size_t n = strlen(argv[2]);
		int file = n > 4 && !strcmp(argv[2] + n - 4, ".ppm");
		return set_wallpaper(file ? 0 : strtoul(argv[2], NULL, 16), file ? argv[2] : NULL);
	}
	double limit = argc > 1 ? atof(argv[1]) : 10;
	int behind = argc > 2 && !strcmp(argv[2], "behind");
	unsigned long want = argc > 2 && !behind ? strtoul(argv[2], NULL, 16) : 0xff00ff;
	double threshold = behind ? 25 : 2;
	Display *d = XOpenDisplay(NULL);
	if (!d) return 2;
	XSetErrorHandler(quiet);          /* (a window gone between asking and looking) */
	wm_state = XInternAtom(d, "WM_STATE", False);
	Window root = DefaultRootWindow(d);
	int sw = DisplayWidth(d, DefaultScreen(d)), sh = DisplayHeight(d, DefaultScreen(d));
	/* (The screen as it was, before the program started.) */
	XImage *before_im = behind ? XGetImage(d, root, 0, 0, sw, sh, AllPlanes, ZPixmap) : NULL;
	if (behind && !before_im) return 2;
	/* The windows there already. */
	Window r, p, *kids = NULL; unsigned int n0 = 0;
	XQueryTree(d, root, &r, &p, &kids, &n0);
	Window *before = malloc(sizeof(Window) * (n0 + 1));
	if (kids) { memcpy(before, kids, sizeof(Window) * n0); XFree(kids); }
	double start = now(), seen = 0, shown = 0, done = 0;
	Window frame = 0, lost = 0;
	const char *save = getenv("FF_SAVE");
	XImage *last_im = NULL;
	int saved_first = 0, lx0 = 0, ly0 = 0, lw = 0, lh = 0;
	int fx = 0, fy = 0, fw = 0, fh = 0, pictures = 0, bad = 0;
	double worst = 0;
	while (now() - start < limit) {
		if (!frame) {
			unsigned int n = 0;
			kids = NULL;
			XQueryTree(d, root, &r, &p, &kids, &n);
			for (unsigned int i = 0; i < n && !frame; i++) {
				int old = 0;
				for (unsigned int j = 0; j < n0 && !old; j++) old = kids[i] == before[j];
				if (!old && kids[i] != lost && managed_frame(d, kids[i])) {
					XWindowAttributes a;
					XGetWindowAttributes(d, kids[i], &a);
					frame = kids[i]; fx = a.x; fy = a.y; fw = a.width + 2 * a.border_width; fh = a.height + 2 * a.border_width;
					if (getenv("FF_DEBUG")) fprintf(stderr, "found %lx at %d,%d %dx%d\n", frame, fx, fy, fw, fh);
				}
			}
			if (kids) XFree(kids);
			if (!frame) { usleep(5000); continue; }
			if (!seen) seen = now();
		}
		/* (Where it is now: g4-wm may place it again after it first appears; and if it's
		 * gone, a window framed afresh, looked for again.) */
		{
			XWindowAttributes a;
			double q0 = now();
			Window top = toplevel_of(d, frame);
			if (getenv("FF_DEBUG") && now() - q0 > 0.1) fprintf(stderr, "%.0f ms: the tree took %.0f ms\n", (now() - start) * 1000, (now() - q0) * 1000);
			if (!top) { if (getenv("FF_DEBUG")) fprintf(stderr, "%.0f ms: lost %lx (no tree)\n", (now() - start) * 1000, frame); lost = frame; frame = 0; continue; }
			frame = top;
			if (!XGetWindowAttributes(d, frame, &a)) { if (getenv("FF_DEBUG")) fprintf(stderr, "lost %lx (attributes)\n", frame); lost = frame; frame = 0; continue; }
			if (a.map_state != IsViewable) {
				if (getenv("FF_DEBUG")) fprintf(stderr, "%.0f ms: %lx not viewable (top of %lx)\n", (now() - start) * 1000, top, frame);
				usleep(5000); continue;
			}
			fx = a.x; fy = a.y; fw = a.width + 2 * a.border_width; fh = a.height + 2 * a.border_width;
		}
		/* (Inside the screen only.) */
		int x0 = fx < 0 ? 0 : fx, y0 = fy < 0 ? 0 : fy, x1 = fx + fw > sw ? sw : fx + fw, y1 = fy + fh > sh ? sh : fy + fh;
		if (x1 - x0 < 10 || y1 - y0 < 30) break;
		XImage *im = XGetImage(d, root, x0, y0, x1 - x0, y1 - y0, AllPlanes, ZPixmap);
		double t = now();
		if (!im) break;
		long title = 0, title_n = 0, rest = 0, rest_n = 0;
		int W = x1 - x0, H = y1 - y0, mx = W * 6 / 100, my = H * 6 / 100;
		int growing = !shown || t - shown < 0.3;
		for (int y = 0; y < H; y += 2)
			for (int x = 0; x < W; x += 2) {
				unsigned long v = XGetPixel(im, x, y) & 0xffffff;
				int wp = behind ? v == (XGetPixel(before_im, x0 + x, y0 + y) & 0xffffff) : v == want;
				if (y < 20) { if (x < 70) { title += wp; title_n++; } continue; }
				if (growing && (x < mx || x >= W - mx || y < 20 + my || y >= H - my)) continue;
				rest += wp; rest_n++;
			}
		if (save && is_shown_now(title, title_n) && !saved_first) {
			save_ppm(im, 0, 0, x1 - x0, y1 - y0, save, "first");
			if (before_im) save_ppm(before_im, x0, y0, x1 - x0, y1 - y0, save, "before");
			saved_first = 1;
		}
		if (save) {
			if (last_im) XDestroyImage(last_im);
			last_im = im; lx0 = x0; ly0 = y0; lw = x1 - x0; lh = y1 - y0;
		} else {
			XDestroyImage(im);
		}
		pictures++;
		if (getenv("FF_DEBUG") && pictures % 20 == 1)
			fprintf(stderr, "%.0f ms: picture %d of %lx at %d,%d\n", (now() - start) * 1000, pictures, frame, fx, fy);
		int is_shown = title_n && title * 2 < title_n;
		double inside = rest_n ? 100.0 * rest / rest_n : 0;
		if (is_shown) {
			if (!shown) shown = t;
			if (inside > threshold) {
				bad++;
				if (inside > worst) worst = inside;
				printf("   %6.0f ms: the wallpaper inside (%.0f%%)\n", (t - seen) * 1000, inside);
			}
			if (inside < 0.5 && !done) done = t;
			if (done && t - done > 0.6) break;
		}
		usleep(8000);
	}
	if (save && last_im) { save_ppm(last_im, 0, 0, lw, lh, save, "last"); (void)lx0; (void)ly0; }
	if (!seen) { printf("no new window in %.0f s\n", limit); return 2; }
	if (!shown) {
		printf("a window came but never showed in %.0f s (frame %lx at %d,%d %dx%d; %d pictures)\n", limit, frame,
		       fx, fy, fw, fh, pictures);
		return 2;
	}
	printf("shown at %.0f ms, done at %.0f ms, %d of %d pictures with the wallpaper inside (at most %.0f%%)\n",
	       (shown - seen) * 1000, done ? (done - seen) * 1000 : -1.0, bad, pictures, worst);
	return bad ? 1 : 0;
}
