/* SPDX-License-Identifier: GPL-2.0-or-later */
/* dockbench: what a frame of the Dock's magnification costs g4-shell and the X server,
 * drawn the way g4-shell draws it, and other ways, into a 32-bit X pixmap off the
 * screen (nothing appears, nothing of the desktop is touched):
 *
 *   now        as g4-shell: the span cleared, the glass, its rims, each icon scaled
 *              from 192 pixels (GOOD at rest, BILINEAR magnified), the triangles
 *   bilinear   the same, every icon BILINEAR
 *   cached     each icon kept on the X server at each size it's drawn (whole
 *              pixels), so a frame is only copies
 *   modern     the Dock as it's drawn since the Modern look (kept icons): the glass
 *              clipped to a bar with its top corners rounded (a path: X fills it on
 *              the processor, as trapezoids), one divider, a round dot under every
 *              third icon (arcs, the same)
 *   +corners   the glass through a plain rectangle, its two rounded corners through
 *              small masks kept on the X server
 *   +dots      the dots one small picture kept on the X server
 *   +both      both
 *   +gtk       modern, drawn as GTK paints a window: into a new pixmap of the span,
 *              copied to the window
 *   both+gtk   both kept, as GTK paints;  both+own: both kept, into a back buffer of
 *              the window's size kept from frame to frame, its span copied
 *
 * For each, a sweep of the pointer along 15 icons (37 pixels, magnifying to 75), 90
 * frames, each finished (XSync) before the next; the time a frame takes, on average
 * and at most, and the X server's share of the processor.
 *
 *   dockbench [ICON MAG]          (default 37 75) */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/extensions/Xrender.h>
#include <cairo-xlib-xrender.h>
#include <cairo-xlib.h>
#include <dirent.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define N 15
#define SRC 192
#define GAP 1
#define PAD 6

static int icon = 37, mag = 75;
static Display *dpy;
static cairo_surface_t *icons[N];

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* The X server's processor time so far (seconds), from /proc. */
static double x_cpu(void)
{
	DIR *d = opendir("/proc");
	struct dirent *e;
	double t = 0;
	while (d && (e = readdir(d))) {
		char path[300], buf[1024];
		snprintf(path, sizeof path, "/proc/%s/stat", e->d_name);
		FILE *f = fopen(path, "r");
		if (!f)
			continue;
		size_t n = fread(buf, 1, sizeof buf - 1, f);
		fclose(f);
		buf[n] = 0;
		if (!strstr(buf, "(Xorg)") && !strstr(buf, "(X)") && !strstr(buf, "(Xvfb)"))
			continue;
		char *p = strrchr(buf, ')');
		unsigned long long ut = 0, st = 0;
		if (p && sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) == 2)
			t = (ut + st) / (double)sysconf(_SC_CLK_TCK);
	}
	if (d)
		closedir(d);
	return t;
}

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
	cairo_close_path(cr);
}

/* Icons like real ones: a soft-edged rounded shape with a gradient and a highlight. */
static void make_icons(void)
{
	for (int i = 0; i < N; i++) {
		icons[i] = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, SRC, SRC);
		cairo_t *cr = cairo_create(icons[i]);
		cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, SRC);
		cairo_pattern_add_color_stop_rgb(g, 0, .3 + .04 * i, .5, .9 - .05 * i);
		cairo_pattern_add_color_stop_rgb(g, 1, .1, .2 + .03 * i, .4);
		rounded(cr, 16, 16, SRC - 32, SRC - 32, 36);
		cairo_set_source(cr, g);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
		cairo_arc(cr, SRC / 2.0, SRC / 2.0, 40 + i, 0, 2 * M_PI);
		cairo_set_source_rgba(cr, 1, 1, 1, .6);
		cairo_fill(cr);
		cairo_destroy(cr);
	}
}

/* Sizes and places for the pointer at px (g4-shell's dock_geometry, as it is). */
static void geometry(double px, double *x, double *size)
{
	double grow = mag - icon, reach = fmax(icon * 3.5, mag * 1.6);
	double base[N];
	for (int i = 0; i < N; i++) {
		base[i] = PAD + 2 + i * (icon + GAP);
		double d = fabs(px - (base[i] + icon / 2.0));
		size[i] = icon + (d < reach ? grow * (cos(M_PI * d / reach) + 1) / 2 : 0);
	}
	double at = base[0];
	for (int i = 0; i < N; i++) {
		if (i)
			at += GAP;
		x[i] = at;
		at += size[i];
	}
	int k = 0;
	while (k + 1 < N && px >= base[k + 1])
		k++;
	double t = fmin(fmax((px - base[k]) / icon, 0), 1), shift = px - (x[k] + t * size[k]);
	for (int i = 0; i < N; i++)
		x[i] += shift;
}

enum { NOW, BILINEAR, CACHED };

/* Icons kept on the X server at each whole size. */
static cairo_surface_t *cache[N][256];

static cairo_surface_t *sized(cairo_surface_t *target, int i, int s)
{
	if (!cache[i][s]) {
		cache[i][s] = cairo_surface_create_similar(target, CAIRO_CONTENT_COLOR_ALPHA, s, s);
		/* Made small on the processor, once, with the good filter. */
		cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, s, s);
		cairo_t *c = cairo_create(img);
		cairo_scale(c, (double)s / SRC, (double)s / SRC);
		cairo_set_source_surface(c, icons[i], 0, 0);
		cairo_pattern_set_filter(cairo_get_source(c), CAIRO_FILTER_GOOD);
		cairo_paint(c);
		cairo_destroy(c);
		c = cairo_create(cache[i][s]);
		cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
		cairo_set_source_surface(c, img, 0, 0);
		cairo_paint(c);
		cairo_destroy(c);
		cairo_surface_destroy(img);
	}
	return cache[i][s];
}

enum { MODERN = 3, M_CORNERS, M_DOTS, M_BOTH, M_GTK, M_BOTH_GTK, M_BOTH_OWN };
static cairo_surface_t *own_back;      /* (M_BOTH_OWN: a back buffer kept, as big as the window) */
static cairo_surface_t *corner_mask[2], *dot_pic;

/* A top corner of radius r, as a mask (left: 0, right: 1), kept on the X server. */
static cairo_surface_t *corner(cairo_surface_t *like, int right, int rad)
{
	if (corner_mask[right]) return corner_mask[right];
	cairo_surface_t *m = cairo_surface_create_similar(like, CAIRO_CONTENT_ALPHA, rad, rad);
	cairo_t *c = cairo_create(m);
	cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(c, 0, 0, 0, 0);
	cairo_paint(c);
	cairo_set_source_rgba(c, 0, 0, 0, 1);
	cairo_arc(c, right ? 0 : rad, rad, rad, 0, 2 * M_PI);
	cairo_fill(c);
	cairo_destroy(c);
	return corner_mask[right] = m;
}

static cairo_surface_t *dot(cairo_surface_t *like)
{
	if (dot_pic) return dot_pic;
	dot_pic = cairo_surface_create_similar(like, CAIRO_CONTENT_COLOR_ALPHA, 5, 5);
	cairo_t *c = cairo_create(dot_pic);
	cairo_arc(c, 2.5, 2.5, 1.6, 0, 2 * M_PI);
	cairo_set_source_rgba(c, 0, 0, 0, .85);
	cairo_fill(c);
	cairo_destroy(c);
	return dot_pic;
}

/* The Modern Dock's frame, on cr (bar coordinates), as the mode says. */
static void modern(cairo_t *cr, cairo_surface_t *target, cairo_surface_t *glass, int bx, double l, double r, double *x, double *size, int mode)
{
	int dh = icon + 2 * PAD, rad = 7;
	int keep_corners = mode == M_CORNERS || mode == M_BOTH, keep_dots = mode == M_DOTS || mode == M_BOTH;
	if (!keep_corners) {
		cairo_save(cr);
		cairo_new_path(cr);
		cairo_move_to(cr, l, dh);
		cairo_line_to(cr, l, rad);
		cairo_arc(cr, l + rad, rad, rad, M_PI, 1.5 * M_PI);
		cairo_line_to(cr, r - rad, 0);
		cairo_arc(cr, r - rad, rad, rad, 1.5 * M_PI, 2 * M_PI);
		cairo_line_to(cr, r, dh);
		cairo_close_path(cr);
		cairo_clip(cr);
		cairo_set_source_surface(cr, glass, -bx, 0);
		cairo_paint(cr);
		cairo_restore(cr);
	} else {
		int il = (int)floor(l), ir = (int)ceil(r);
		cairo_save(cr);
		cairo_rectangle(cr, il + rad, 0, ir - il - 2 * rad, dh);
		cairo_rectangle(cr, il, rad, rad, dh - rad);
		cairo_rectangle(cr, ir - rad, rad, rad, dh - rad);
		cairo_clip(cr);
		cairo_set_source_surface(cr, glass, -bx, 0);
		cairo_paint(cr);
		cairo_restore(cr);
		cairo_set_source_surface(cr, glass, -bx, 0);
		cairo_mask_surface(cr, corner(target, 0, rad), il, 0);
		cairo_set_source_surface(cr, glass, -bx, 0);
		cairo_mask_surface(cr, corner(target, 1, rad), ir - rad, 0);
	}
	cairo_set_source_rgba(cr, 0, 0, 0, .42);
	cairo_rectangle(cr, x[N - 3] - 5.5, 6, 1, dh - 12);
	cairo_fill(cr);
	for (int i = 0; i < N; i++) {
		double y = PAD - 1 + icon - size[i];
		int sz = size[i] > icon + .5 ? icon + 2 * (int)lround((size[i] - icon) / 2) : (int)lround(size[i]);
		cairo_set_source_surface(cr, sized(target, i, sz), round(x[i]), round(y + icon - sz + (size[i] - icon)));
		cairo_paint(cr);
		if (i % 3 == 0) {
			double cx = x[i] + size[i] / 2;
			if (keep_dots) {
				cairo_set_source_surface(cr, dot(target), round(cx - 2.5), round(dh - 2.75 - 2.5));
				cairo_paint(cr);
			} else {
				cairo_arc(cr, cx, dh - 2.75, 1.6, 0, 2 * M_PI);
				cairo_set_source_rgba(cr, 0, 0, 0, .85);
				cairo_fill(cr);
			}
		}
	}
}

static void frame(cairo_surface_t *s, cairo_surface_t *glass, int W, int H, int bx, int head, double px, int mode)
{
	if (mode >= MODERN) {
		double x[N], size[N];
		geometry(px, x, size);
		double l = x[0] - PAD - 2, r = x[N - 1] + size[N - 1] + PAD + 2;
		int x0 = (int)floor(bx + l) - 2, x1 = (int)ceil(bx + r) + 2;
		cairo_surface_t *into = s;
		int gtk = mode == M_GTK || mode == M_BOTH_GTK, own = mode == M_BOTH_OWN;
		if (gtk)       /* (GTK: a new pixmap of the span, then copied) */
			into = cairo_surface_create_similar(s, CAIRO_CONTENT_COLOR_ALPHA, x1 - x0, H);
		if (own) {
			if (!own_back) own_back = cairo_surface_create_similar(s, CAIRO_CONTENT_COLOR_ALPHA, W, H);
			into = own_back;
		}
		cairo_t *cr = cairo_create(into);
		if (gtk) cairo_translate(cr, -x0, 0);
		else { cairo_rectangle(cr, x0, 0, x1 - x0, H); cairo_clip(cr); }
		cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
		cairo_paint(cr);
		cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
		cairo_translate(cr, bx, head);
		modern(cr, s, glass, bx, l, r, x, size, mode == M_GTK ? MODERN : mode == M_BOTH_GTK || mode == M_BOTH_OWN ? M_BOTH : mode);
		cairo_destroy(cr);
		if (gtk || own) {
			cairo_t *c = cairo_create(s);
			cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
			cairo_set_source_surface(c, into, gtk ? x0 : 0, 0);
			cairo_rectangle(c, x0, 0, x1 - x0, H);
			cairo_fill(c);
			cairo_destroy(c);
			if (gtk) cairo_surface_destroy(into);
		}
		(void)W;
		return;
	}
	double x[N], size[N];
	geometry(px, x, size);
	int dh = icon + 2 * PAD;
	cairo_t *cr = cairo_create(s);
	/* (g4-shell redraws the span the bar covers, now and last time: all of it, here.) */
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_translate(cr, bx, head);
	double l = x[0] - PAD - 2, r = x[N - 1] + size[N - 1] + PAD + 2;
	cairo_save(cr);
	rounded(cr, l, 0, r - l, dh, 6);
	cairo_clip(cr);
	cairo_set_source_surface(cr, glass, -bx, 0);
	cairo_paint(cr);
	cairo_restore(cr);
	cairo_set_line_width(cr, 1);
	rounded(cr, l + .5, .5, r - l - 1, dh - 1, 5.5);
	cairo_set_source_rgba(cr, 0, 0, 0, .45);
	cairo_stroke(cr);
	rounded(cr, l + 1.5, 1.5, r - l - 3, dh - 3, 4.5);
	cairo_set_source_rgba(cr, 1, 1, 1, .22);
	cairo_stroke(cr);
	for (int i = 0; i < N; i++) {
		double y = PAD - 1 + icon - size[i];
		if (mode == CACHED) {
			/* (as g4-shell keeps them: whole pixels, in twos when magnified) */
			int sz = size[i] > icon + .5 ? icon + 2 * (int)lround((size[i] - icon) / 2) : (int)lround(size[i]);
			cairo_set_source_surface(cr, sized(s, i, sz), round(x[i]), round(y + icon - sz + (size[i] - icon)));
			cairo_paint(cr);
		} else {
			double k = size[i] / SRC;
			cairo_save(cr);
			cairo_translate(cr, x[i], y);
			cairo_scale(cr, k, k);
			cairo_set_source_surface(cr, icons[i], 0, 0);
			cairo_pattern_set_filter(cairo_get_source(cr), mode == BILINEAR || size[i] > icon + .5 ? CAIRO_FILTER_BILINEAR
													      : CAIRO_FILTER_GOOD);
			cairo_paint(cr);
			cairo_restore(cr);
		}
		if (i % 3 == 0) {
			double cx = x[i] + size[i] / 2;
			cairo_move_to(cr, cx - 3.5, dh - 1.5);
			cairo_line_to(cr, cx + 3.5, dh - 1.5);
			cairo_line_to(cr, cx, dh - 5.5);
			cairo_close_path(cr);
			cairo_set_source_rgba(cr, 1, 1, 1, .85);
			cairo_fill(cr);
		}
	}
	cairo_destroy(cr);
	(void)W;
	(void)H;
}

int main(int argc, char **argv)
{
	if (argc > 2)
		icon = atoi(argv[1]), mag = atoi(argv[2]);
	dpy = XOpenDisplay(NULL);
	if (!dpy)
		return 2;
	int scr = DefaultScreen(dpy);
	int bar = PAD + 2 + N * (icon + GAP) - GAP + PAD + 2;
	int bx = (int)((mag - icon) * 3.4), head = mag - icon + 4;
	int W = bar + 2 * bx, H = icon + 2 * PAD + head;
	XRenderPictFormat *argb = XRenderFindStandardFormat(dpy, PictStandardARGB32);
	Pixmap pm = XCreatePixmap(dpy, RootWindow(dpy, scr), W, H, 32);
	cairo_surface_t *s = cairo_xlib_surface_create_with_xrender_format(dpy, pm, ScreenOfDisplay(dpy, scr), argb, W, H);
	cairo_surface_t *glass = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, icon + 2 * PAD);
	cairo_t *g = cairo_create(glass);
	cairo_set_source_rgb(g, .2, .22, .28);
	cairo_paint(g);
	cairo_destroy(g);
	make_icons();
	printf("a Dock of %d icons, %d pixels magnifying to %d; its window %dx%d\n", N, icon, mag, W, H);
	static const char *names[] = {"classic, icons scaled", "classic, every icon bilinear", "classic, icons kept",
				      "modern (as the Dock now)", "modern, corners kept", "modern, dots kept", "modern, both kept",
				      "modern, as GTK paints it", "both kept, as GTK paints it", "both kept, its own back buffer"};
	for (int mode = getenv("DOCKBENCH_ALL") ? NOW : MODERN; mode <= M_BOTH_OWN; mode++) {
		/* Once through untimed (icons to the server, sizes made), then timed. */
		for (int pass = 0; pass < 2; pass++) {
			double most = 0, sum = 0, x0 = x_cpu(), t0 = now();
			for (int f = 0; f < 90; f++) {
				double px = PAD + (bar - 2 * PAD) * (f / 89.0);
				double a = now();
				frame(s, glass, W, H, bx, head, px, mode);
				cairo_surface_flush(s);
				XSync(dpy, False);
				double d = now() - a;
				sum += d;
				most = fmax(most, d);
			}
			if (pass)
				printf("%-28s %6.1f ms a frame (at most %5.1f); the X server %4.0f%% of the time\n", names[mode],
				       sum / 90 * 1e3, most * 1e3, (x_cpu() - x0) / (now() - t0) * 100);
		}
	}
	return 0;
}
