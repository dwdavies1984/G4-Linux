/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * xglass: windows with glass, for scripts/tests/compositor-glass.sh.
 *
 *   xglass wall RRGGBB RRGGBB      a wallpaper: the left half one colour, the right half the
 *                                  other (_XROOTPMAP_ID, as g4-shell sets it); kept while it runs
 *   xglass menu X Y W H [none]     an override-redirect 32-bit window, all of it see-through:
 *                                  grey 240 at half opacity, its glass all of it with corners
 *                                  of radius 6 (_G4_GLASS_REGION; none: said nowhere)
 *   xglass framed X Y W H          a window as g4-wm frames one: a 32-bit frame, its top 28
 *                                  pixels an opaque grey 180 title bar, and in it the program's
 *                                  window (WM_STATE), opaque grey 200 but for a sidebar 150
 *                                  wide, see-through as the menu's, its glass (empty: it says it
 *                                  has none just now, an empty _G4_GLASS_REGION, as a window
 *                                  behind does: so it's opaque, drawn without blending)
 *   xglass integrated X Y W H      the same with no title bar, as g4-wm's integrated frames: the
 *                                  program's window 1 pixel in from the frame's top and sides, its sidebar
 *                                  glass from its very top, the frame's corners rounded (radius
 *                                  8, _G4_FRAME) and its top row see-through over the sidebar
 *   xglass solid RRGGBB X Y W H    an opaque window of that colour
 *   xglass picture FILE.ppm        a wallpaper from a picture the screen's size (binary PPM)
 *   xglass look light|dark         Light or Dark, as g4-settingsd says it (_G4_APPEARANCE)
 *   xglass owner                   say which window holds the compositor's selection (decimal)
 *   xglass cm                      hold the compositor's selection (_NET_WM_CM_S0) as a
 *                                  compositor with no glass would, and draw nothing
 */
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static Display *dpy;
static Window root;
static XVisualInfo argb;
static Colormap cmap;

/* Fill a 32-bit window: opaque grey g, but premultiplied see-through (grey 240 at alpha 128)
 * in the rect gx,gy gw x gh. */
static void paint(Window w, int W, int H, unsigned g, int gx, int gy, int gw, int gh)
{
	char *data = malloc((size_t)W * H * 4);
	XImage *im = XCreateImage(dpy, argb.visual, 32, ZPixmap, 0, data, W, H, 32, 0);
	unsigned see = 120;     /* 240 * 128/255, premultiplied */
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			int in = x >= gx && x < gx + gw && y >= gy && y < gy + gh;
			unsigned long p = in ? (128ul << 24 | see << 16 | see << 8 | see) : (0xfful << 24 | g << 16 | g << 8 | g);
			XPutPixel(im, x, y, p);
		}
	GC gc = XCreateGC(dpy, w, 0, NULL);
	XPutImage(dpy, w, gc, im, 0, 0, 0, 0, W, H);
	XFreeGC(dpy, gc);
	XDestroyImage(im);
}

static Window argb_window(Window parent, int x, int y, int w, int h, int override)
{
	XSetWindowAttributes a = {0};
	a.colormap = cmap;
	a.border_pixel = 0;
	a.background_pixel = 0;
	a.override_redirect = override;
	a.event_mask = ExposureMask;
	return XCreateWindow(dpy, parent, x, y, w, h, 0, 32, InputOutput, argb.visual,
			     CWColormap | CWBorderPixel | CWBackPixel | CWOverrideRedirect | CWEventMask, &a);
}

static void region(Window w, long x, long y, long wd, long ht, long r)
{
	long v[5] = {x, y, wd, ht, r};
	XChangeProperty(dpy, w, XInternAtom(dpy, "_G4_GLASS_REGION", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)v, 5);
}

int main(int argc, char **argv)
{
	if (argc < 2 || !(dpy = XOpenDisplay(NULL))) {
		fprintf(stderr, "xglass wall|menu|framed|solid ...\n");
		return 2;
	}
	int s = DefaultScreen(dpy);
	root = RootWindow(dpy, s);
	if (!XMatchVisualInfo(dpy, s, 32, TrueColor, &argb)) {
		fprintf(stderr, "xglass: no 32-bit visual\n");
		return 2;
	}
	cmap = XCreateColormap(dpy, root, argb.visual, AllocNone);
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (!strcmp(argv[1], "wall") && argc == 4) {
		int W = DisplayWidth(dpy, s), H = DisplayHeight(dpy, s);
		unsigned long a = strtoul(argv[2], NULL, 16), b = strtoul(argv[3], NULL, 16);
		Pixmap pm = XCreatePixmap(dpy, root, W, H, DefaultDepth(dpy, s));
		GC gc = XCreateGC(dpy, pm, 0, NULL);
		XSetForeground(dpy, gc, a); XFillRectangle(dpy, pm, gc, 0, 0, W / 2, H);
		XSetForeground(dpy, gc, b); XFillRectangle(dpy, pm, gc, W / 2, 0, W - W / 2, H);
		XFreeGC(dpy, gc);
		XSetWindowBackgroundPixmap(dpy, root, pm);
		XClearWindow(dpy, root);
		XChangeProperty(dpy, root, XInternAtom(dpy, "_XROOTPMAP_ID", False), XA_PIXMAP, 32, PropModeReplace, (unsigned char *)&pm, 1);
		XSync(dpy, False);
		printf("wall %lx\n", pm);
		for (;;) pause();
	}
	if (!strcmp(argv[1], "owner") && argc == 2) {
		printf("%lu\n", (unsigned long)XGetSelectionOwner(dpy, XInternAtom(dpy, "_NET_WM_CM_S0", False)));
		return 0;
	}
	if (!strcmp(argv[1], "cm") && argc == 2) {
		Window w = XCreateSimpleWindow(dpy, root, 0, 0, 1, 1, 0, 0, 0);
		XSetSelectionOwner(dpy, XInternAtom(dpy, "_NET_WM_CM_S0", False), w, CurrentTime);
		XSync(dpy, False);
		printf("cm %lx\n", w);
		for (;;) pause();
	}
	if (!strcmp(argv[1], "look") && argc == 3) {
		const char *v = !strcmp(argv[2], "dark") ? "dark accent=#0a84ff mode=dark" : "light accent=#007aff mode=light";
		XChangeProperty(dpy, root, XInternAtom(dpy, "_G4_APPEARANCE", False), XA_STRING, 8, PropModeReplace, (const unsigned char *)v, (int)strlen(v));
		XSync(dpy, False);
		return 0;
	}
	if (!strcmp(argv[1], "picture") && argc == 3) {
		FILE *f = fopen(argv[2], "rb");
		int W, H, max;
		if (!f || fscanf(f, "P6 %d %d %d", &W, &H, &max) != 3 || max != 255) {
			fprintf(stderr, "xglass: %s isn't a binary PPM\n", argv[2]);
			return 2;
		}
		fgetc(f);
		unsigned char *rgb = malloc((size_t)W * H * 3);
		if (fread(rgb, 3, (size_t)W * H, f) != (size_t)W * H) return 2;
		Visual *v = DefaultVisual(dpy, s);
		XImage *im = XCreateImage(dpy, v, DefaultDepth(dpy, s), ZPixmap, 0, malloc((size_t)W * H * 4), W, H, 32, 0);
		for (int y = 0; y < H; y++)
			for (int x = 0; x < W; x++) {
				unsigned char *p = rgb + 3 * ((size_t)y * W + x);
				XPutPixel(im, x, y, (unsigned long)p[0] << 16 | p[1] << 8 | p[2]);
			}
		Pixmap pm = XCreatePixmap(dpy, root, W, H, DefaultDepth(dpy, s));
		GC gc = XCreateGC(dpy, pm, 0, NULL);
		XPutImage(dpy, pm, gc, im, 0, 0, 0, 0, W, H);
		XFreeGC(dpy, gc);
		XSetWindowBackgroundPixmap(dpy, root, pm);
		XClearWindow(dpy, root);
		XChangeProperty(dpy, root, XInternAtom(dpy, "_XROOTPMAP_ID", False), XA_PIXMAP, 32, PropModeReplace, (unsigned char *)&pm, 1);
		XSync(dpy, False);
		printf("picture %lx\n", pm);
		for (;;) pause();
	}
	if (!strcmp(argv[1], "solid") && argc == 7) {
		unsigned long c = strtoul(argv[2], NULL, 16);
		Window w = XCreateSimpleWindow(dpy, root, atoi(argv[3]), atoi(argv[4]), atoi(argv[5]), atoi(argv[6]), 0, 0, c);
		XSetWindowAttributes a = {.override_redirect = True};
		XChangeWindowAttributes(dpy, w, CWOverrideRedirect, &a);
		XMapWindow(dpy, w);
		XSync(dpy, False);
		printf("solid %lx\n", w);
		for (;;) pause();
	}
	int x = argc > 5 ? atoi(argv[2]) : 0, y = argc > 5 ? atoi(argv[3]) : 0, W = argc > 5 ? atoi(argv[4]) : 0, H = argc > 5 ? atoi(argv[5]) : 0;
	Window frame = 0, win = 0;
	int menu = !strcmp(argv[1], "menu"), integrated = !strcmp(argv[1], "integrated"), sideW = 150, title = integrated ? 1 : 28;
	if (menu && argc >= 6) {
		win = argb_window(root, x, y, W, H, True);
		if (!(argc > 6 && !strcmp(argv[6], "none")))
			region(win, 0, 0, W, H, 6);
		XMapWindow(dpy, win);
		XSync(dpy, False);
		printf("menu %lx\n", win);
	} else if ((!strcmp(argv[1], "framed") || integrated) && (argc == 6 || argc == 7)) {
		frame = argb_window(root, x, y, W, H, True);
		win = argb_window(frame, integrated, title, W - 2 * integrated, H - title, False);   /* (integrated: a 1-pixel border beside it) */
		long state[2] = {1, 0};
		Atom wm_state = XInternAtom(dpy, "WM_STATE", False);
		XChangeProperty(dpy, win, wm_state, wm_state, 32, PropModeReplace, (unsigned char *)state, 2);
		if (argc == 7 && !strcmp(argv[6], "empty"))
			XChangeProperty(dpy, win, XInternAtom(dpy, "_G4_GLASS_REGION", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)"", 0);
		else
			region(win, 0, 0, sideW, H - title, 0);
		if (integrated) {
			long f[4] = {8, 0, title, 1};      /* (as g4-wm says: top corners' radius, where the program sits, drawn by it) */
			XChangeProperty(dpy, frame, XInternAtom(dpy, "_G4_FRAME", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)f, 4);
		}
		XMapWindow(dpy, win);
		XMapWindow(dpy, frame);
		XSync(dpy, False);
		printf("framed %lx client %lx\n", frame, win);
	} else {
		fprintf(stderr, "xglass: what?\n");
		return 2;
	}
	for (;;) {
		XEvent e;
		XNextEvent(dpy, &e);
		if (e.type != Expose || e.xexpose.count) continue;
		if (menu) paint(win, W, H, 0, 0, 0, W, H);
		else if (e.xexpose.window == frame) paint(frame, W, title, 180, 0, 0, integrated ? sideW : 0, title);
		else paint(win, W - 2 * integrated, H - title, 200, 0, 0, sideW, H - title);
		XFlush(dpy);
	}
}
