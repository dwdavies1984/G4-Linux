/* g4-lock-ui: the lock screen people see, as the login screen looks (g4-login): the
 * wallpaper frosted behind, the day and the time, the person's picture and name, and
 * the password field.
 *
 *   g4-lock-ui --window 0xID     started by the locker (g4-lock), never by hand
 *
 * It makes its window inside the locker's cover (0xID) and draws there; the locker
 * shows and hides it. It gets no keys: the locker reads them and tells it, on
 * standard input, what to show:
 *
 *   locked 0|1, view password|saver, dots N, caps 0|1, state idle|busy|wait,
 *   msg TEXT, wrong (shake), ping N (answered "pong N")
 *
 * and on standard output it says "ready 0xWINDOW" once its window is drawn. It never
 * sees the password itself. If the locker goes, its pipe closes and this ends.
 *
 * The window's background is the drawing itself, so the X server repaints it even if
 * this is slow to answer. */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#include <cairo-xlib.h>
#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "picture.h"

#define FACE 92
#define BOX_W 214
#define BOX_H 30

static Display *dpy;
static Window parent, win;
static Visual *visual;
static int depth, W, H;
static int mx, my, mw, mh;              /* the main screen, where the lock screen is centred */
static Pixmap bg, back;                 /* the frosted wallpaper, name and picture; and all of it, drawn */

static int dots, caps, locked = 1;
static char state[8] = "idle", msg[256];
static double shake_start = -1, spin;
static bool showing = true;

static char *name;
static int colour;
static cairo_surface_t *face;

static const double COLOURS[6][6] = {     /* g4-login's circles: top and bottom colours */
	{.45, .82, .98, .05, .46, .93}, {.99, .72, .40, .93, .37, .16}, {.60, .88, .45, .18, .62, .30},
	{.86, .56, .90, .52, .22, .62}, {.99, .55, .58, .86, .16, .30}, {.99, .85, .42, .96, .62, .10}};
static const int SHAKE[] = {-12, 12, -10, 10, -6, 6, -3, 0};

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* ---- Who ---- */

/* Their name, and the colour g4-login gives them: by their place among the people
 * it lists (IDs 1000 to 59999, with a shell). */
static void find_person(void)
{
	struct passwd *me = getpwuid(getuid());
	g_auto(GStrv) gecos = g_strsplit(me && me->pw_gecos ? me->pw_gecos : "", ",", 2);
	name = g_strdup(gecos[0] && *gecos[0] ? gecos[0] : me ? me->pw_name : "");
	struct passwd *p;
	int i = 0;
	setpwent();
	while ((p = getpwent()) && i < 5) {
		if (p->pw_uid < 1000 || p->pw_uid >= 60000 || !p->pw_shell || strstr(p->pw_shell, "nologin") || strstr(p->pw_shell, "/false"))
			continue;
		if (p->pw_uid == getuid()) {
			colour = i;
			break;
		}
		i++;
	}
	endpwent();
	/* Their picture, if they have one (~/.face), round. */
	g_autofree char *file = g_build_filename(g_get_home_dir(), ".face", NULL);
	g_autoptr(GdkPixbuf) pic = load_picture(file, FACE, FACE, TRUE);
	if (pic)
		face = cover_surface(pic, FACE, FACE);
}

/* ---- Drawing ---- */

static void text(cairo_t *cr, const char *s, const char *font, double x, double y, double alpha)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *d = pango_font_description_from_string(font);
	int w, h;
	pango_layout_set_font_description(l, d);
	pango_layout_set_text(l, s, -1);
	pango_layout_get_pixel_size(l, &w, &h);
	cairo_set_source_rgba(cr, 0, 0, 0, .30 * alpha);
	cairo_move_to(cr, floor(x - w / 2.), y + 1);
	pango_cairo_show_layout(cr, l);
	cairo_set_source_rgba(cr, 1, 1, 1, alpha);
	cairo_move_to(cr, floor(x - w / 2.), y);
	pango_cairo_show_layout(cr, l);
	pango_font_description_free(d);
	g_object_unref(l);
}

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

static double cx(void) { return mx + mw / 2.; }
static double face_y(void) { return my + mh * .575; }
static int box_y(void) { return (int)face_y() + FACE / 2 + 42; }

/* The picture: theirs, or a circle with their initial, as at the login screen. */
static void draw_face(cairo_t *cr, double x, double y, double r)
{
	cairo_arc(cr, x, y + 1.5, r + 1, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 0, 0, 0, .22);
	cairo_fill(cr);
	if (face) {
		cairo_save(cr);
		cairo_arc(cr, x, y, r, 0, 2 * G_PI);
		cairo_clip(cr);
		cairo_set_source_surface(cr, face, x - r, y - r);
		cairo_paint(cr);
		cairo_restore(cr);
	} else {
		const double *c = COLOURS[colour % 6];
		cairo_pattern_t *g = cairo_pattern_create_linear(0, y - r, 0, y + r);
		cairo_pattern_add_color_stop_rgb(g, 0, c[0], c[1], c[2]);
		cairo_pattern_add_color_stop_rgb(g, 1, c[3], c[4], c[5]);
		cairo_arc(cr, x, y, r, 0, 2 * G_PI);
		cairo_set_source(cr, g);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
	}
	cairo_arc(cr, x, y, r - .75, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 1, 1, 1, .55);
	cairo_set_line_width(cr, 1.5);
	cairo_stroke(cr);
	if (!face) {
		gunichar first = g_unichar_toupper(*name && g_utf8_validate(name, -1, NULL) ? g_utf8_get_char(name) : '?');
		char letter[8] = {0};
		g_unichar_to_utf8(first ? first : '?', letter);
		g_autofree char *font = g_strdup_printf("Inter Semi-Bold %dpx", (int)(r * .95));
		text(cr, letter, font, x, y - r * .60, 1);
	}
}

/* What doesn't change while locked: the frosted wallpaper, the picture and the name. */
static void make_background(void)
{
	/* Frosted as the login screen's (a box blur, three times), but at a quarter of
	 * the size, which a G4 does sixteen times faster, then scaled up smooth. */
	int sw = (W + 3) / 4, sh = (H + 3) / 4;
	g_autofree char *file = wallpaper_path(W, H);
	g_autoptr(GdkPixbuf) pic = file ? load_picture(file, sw, sh, TRUE) : NULL;
	cairo_surface_t *small = cover_surface(pic, sw, sh);
	blur(small, 5, 3);
	cairo_surface_t *full = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
	cairo_t *cr = cairo_create(full);
	cairo_scale(cr, (double)W / sw, (double)H / sh);
	cairo_set_source_surface(cr, small, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
	cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	cairo_paint(cr);
	cairo_identity_matrix(cr);
	cairo_surface_destroy(small);
	cairo_pattern_t *dim = cairo_pattern_create_linear(0, 0, 0, H);
	cairo_pattern_add_color_stop_rgba(dim, 0, 0, 0, .04, .22);
	cairo_pattern_add_color_stop_rgba(dim, .5, 0, 0, .04, .16);
	cairo_pattern_add_color_stop_rgba(dim, 1, 0, 0, .04, .42);
	cairo_set_source(cr, dim);
	cairo_paint(cr);
	cairo_pattern_destroy(dim);
	double y = face_y();
	draw_face(cr, cx(), y, FACE / 2.);
	text(cr, name, "Inter Semi-Bold 17px", cx(), y + FACE / 2 + 11, 1);
	cairo_destroy(cr);

	if (bg)
		XFreePixmap(dpy, bg);
	bg = XCreatePixmap(dpy, win, W, H, depth);
	cairo_surface_t *xs = cairo_xlib_surface_create(dpy, bg, visual, W, H);
	cr = cairo_create(xs);
	cairo_set_source_surface(cr, full, 0, 0);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(xs);
	cairo_surface_destroy(full);
	if (back)
		XFreePixmap(dpy, back);
	back = XCreatePixmap(dpy, win, W, H, depth);
}

static void spinner(cairo_t *cr, double x, double y)
{
	for (int i = 0; i < 12; i++) {
		double a = 2 * G_PI * i / 12 + spin;
		cairo_set_source_rgba(cr, 1, 1, 1, .2 + .8 * i / 11.);
		cairo_set_line_width(cr, 1.8);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		cairo_move_to(cr, x + cos(a) * 3.5, y + sin(a) * 3.5);
		cairo_line_to(cr, x + cos(a) * 7, y + sin(a) * 7);
		cairo_stroke(cr);
	}
}

/* Caps Lock: an arrow over a bar, as the Mac shows it in the field. */
static void caps_mark(cairo_t *cr, double x, double y)
{
	cairo_set_source_rgba(cr, 1, 1, 1, .85);
	cairo_move_to(cr, x, y - 6);
	cairo_line_to(cr, x + 6, y);
	cairo_line_to(cr, x + 3, y);
	cairo_line_to(cr, x + 3, y + 3);
	cairo_line_to(cr, x - 3, y + 3);
	cairo_line_to(cr, x - 3, y);
	cairo_line_to(cr, x - 6, y);
	cairo_close_path(cr);
	cairo_fill(cr);
	cairo_rectangle(cr, x - 3, y + 4.5, 6, 1.8);
	cairo_fill(cr);
}

/* Draw a part of the screen (or all of it) into the window's background. */
static void render(int x, int y, int w, int h)
{
	if (!back)
		return;
	GC gc = DefaultGC(dpy, DefaultScreen(dpy));
	XCopyArea(dpy, bg, back, gc, x, y, w, h, x, y);
	cairo_surface_t *xs = cairo_xlib_surface_create(dpy, back, visual, W, H);
	cairo_t *cr = cairo_create(xs);
	cairo_rectangle(cr, x, y, w, h);
	cairo_clip(cr);

	g_autoptr(GDateTime) t = g_date_time_new_now_local();
	g_autofree char *day = g_date_time_format(t, "%A %-d %B"), *hour = g_date_time_format(t, "%-I:%M");
	text(cr, day, "Inter Semi-Bold 21px", cx(), my + mh * .105, .88);
	text(cr, hour, "Inter Bold 96px", cx(), my + mh * .125, .88);

	double off = 0;
	if (shake_start >= 0) {
		int i = (int)((now() - shake_start) / .045);
		off = i < (int)G_N_ELEMENTS(SHAKE) ? SHAKE[i] : 0;
	}
	double bx = floor(cx() - BOX_W / 2.) + off, by = box_y();
	bool waiting = !strcmp(state, "wait"), busy = !strcmp(state, "busy");
	rounded(cr, bx + .5, by + .5, BOX_W - 1, BOX_H - 1, BOX_H / 2.);
	cairo_set_source_rgba(cr, 1, 1, 1, waiting ? .14 : .22);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, waiting ? .38 : .75);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	if (dots > 0) {
		int room = (BOX_W - 44) / 11, n = MIN(dots, room);
		double x0 = bx + BOX_W / 2. - (n - 1) * 11 / 2.;
		cairo_set_source_rgba(cr, 1, 1, 1, busy ? .7 : 1);
		for (int i = 0; i < n; i++) {
			cairo_arc(cr, x0 + i * 11, by + BOX_H / 2., 3.6, 0, 2 * G_PI);
			cairo_fill(cr);
		}
	} else if (!busy) {
		PangoLayout *l = pango_cairo_create_layout(cr);
		PangoFontDescription *d = pango_font_description_from_string("Inter Medium 14px");
		int tw, th;
		pango_layout_set_font_description(l, d);
		pango_layout_set_text(l, waiting ? "Please wait" : "Enter Password", -1);
		pango_layout_get_pixel_size(l, &tw, &th);
		cairo_set_source_rgba(cr, 1, 1, 1, .62);
		cairo_move_to(cr, floor(bx + (BOX_W - tw) / 2.), by + (BOX_H - th) / 2.);
		pango_cairo_show_layout(cr, l);
		pango_font_description_free(d);
		g_object_unref(l);
	}
	if (busy)
		spinner(cr, bx + BOX_W - 17, by + BOX_H / 2.);
	else if (caps)
		caps_mark(cr, bx + BOX_W - 17, by + BOX_H / 2.);
	if (*msg)
		text(cr, msg, "Inter Medium 14px", cx(), by + BOX_H + 12, 1);
	else if (caps)
		text(cr, "Caps Lock is on", "Inter Medium 13px", cx(), by + BOX_H + 12, .8);

	cairo_destroy(cr);
	cairo_surface_destroy(xs);
	/* (Set again: an X server may have taken a copy of the background.) */
	XSetWindowBackgroundPixmap(dpy, win, back);
	XClearArea(dpy, win, x, y, w, h, False);
	XFlush(dpy);
}

static void render_all(void) { render(0, 0, W, H); }
static void render_form(void) { render(mx, box_y() - 4, mw, BOX_H + 50); }
static void render_clock(void) { render(mx, my, mw, (int)(mh * .125) + 130); }

/* The main screen: the primary output's, else the first lit one's, else all of it. */
static void find_main_screen(void)
{
	mx = my = 0;
	mw = W;
	mh = H;
	int ev, err;
	if (!XRRQueryExtension(dpy, &ev, &err))
		return;
	Window root = DefaultRootWindow(dpy);
	XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, root);
	if (!res)
		return;
	RROutput primary = XRRGetOutputPrimary(dpy, root);
	RRCrtc use = None;
	for (int i = 0; i < res->noutput && !use; i++) {
		if (res->outputs[i] != primary)
			continue;
		XRROutputInfo *o = XRRGetOutputInfo(dpy, res, res->outputs[i]);
		if (o && o->crtc)
			use = o->crtc;
		if (o)
			XRRFreeOutputInfo(o);
	}
	for (int i = 0; i < res->ncrtc && !use; i++) {
		XRRCrtcInfo *c = XRRGetCrtcInfo(dpy, res, res->crtcs[i]);
		if (c && c->mode && c->width && c->height)
			use = res->crtcs[i];
		if (c)
			XRRFreeCrtcInfo(c);
	}
	if (use) {
		XRRCrtcInfo *c = XRRGetCrtcInfo(dpy, res, use);
		if (c && c->width > 0 && c->height > 0 && c->x + (int)c->width <= W && c->y + (int)c->height <= H) {
			mx = c->x;
			my = c->y;
			mw = c->width;
			mh = c->height;
		}
		if (c)
			XRRFreeCrtcInfo(c);
	}
	XRRFreeScreenResources(res);
}

/* ---- The locker's word ---- */

static void command(char *line)
{
	char *arg = strchr(line, ' ');
	if (arg)
		*arg++ = 0;
	else
		arg = "";
	if (!strcmp(line, "ping")) {
		printf("pong %s\n", arg);
		fflush(stdout);
	} else if (!strcmp(line, "dots")) {
		int n = atoi(arg);
		if (n != dots) {
			dots = n;
			render_form();
		}
	} else if (!strcmp(line, "caps")) {
		caps = atoi(arg);
		render_form();
	} else if (!strcmp(line, "state")) {
		snprintf(state, sizeof state, "%s", arg);
		render_form();
	} else if (!strcmp(line, "msg")) {
		/* Typewriter apostrophes, curled. */
		GString *m = g_string_new(NULL);
		for (const char *c = arg; *c && m->len < sizeof msg - 4; c++)
			if (*c == '\'')
				g_string_append(m, "’");
			else
				g_string_append_c(m, *c);
		if (strcmp(m->str, msg) && g_utf8_validate(m->str, -1, NULL)) {
			snprintf(msg, sizeof msg, "%s", m->str);
			render_form();
		}
		g_string_free(m, TRUE);
	} else if (!strcmp(line, "wrong")) {
		shake_start = now();
		render_form();
	} else if (!strcmp(line, "view")) {
		bool was = showing;
		showing = !strcmp(arg, "password");
		if (showing && !was)
			render_all();   /* (the time may have moved on) */
	} else if (!strcmp(line, "locked")) {
		locked = atoi(arg);
	} else if (!strcmp(line, "quit")) {
		exit(0);
	}
}

static int x_error(Display *d, XErrorEvent *e)
{
	(void)d; (void)e;
	return 0;
}

int main(int argc, char **argv)
{
	unsigned long id = 0;
	for (int i = 1; i + 1 < argc; i++)
		if (!strcmp(argv[i], "--window"))
			id = strtoul(argv[i + 1], NULL, 0);
	if (!id) {
		fprintf(stderr, "g4-lock-ui is started by the lock screen (g4-lock), not by hand\n");
		return 2;
	}
	signal(SIGPIPE, SIG_DFL);
	dpy = XOpenDisplay(NULL);
	if (!dpy)
		return 1;
	XSetErrorHandler(x_error);
	parent = id;
	Window root;
	int x, y;
	unsigned int w, h, bw, d;
	if (!XGetGeometry(dpy, parent, &root, &x, &y, &w, &h, &bw, &d))
		return 1;
	W = w;
	H = h;
	int scr = DefaultScreen(dpy);
	visual = DefaultVisual(dpy, scr);
	depth = DefaultDepth(dpy, scr);
	XSetWindowAttributes a = {.background_pixel = BlackPixel(dpy, scr), .backing_store = NotUseful};
	win = XCreateWindow(dpy, parent, 0, 0, W, H, 0, depth, InputOutput, visual, CWBackPixel | CWBackingStore, &a);
	/* The cover's size: a screen plugged in while locked makes it bigger. */
	XSelectInput(dpy, parent, StructureNotifyMask);

	find_person();
	find_main_screen();
	make_background();
	render_all();
	XSync(dpy, False);
	printf("ready 0x%lx\n", win);
	fflush(stdout);

	fcntl(0, F_SETFL, O_NONBLOCK);
	char buf[1024];
	size_t len = 0;
	int last_minute = -1;
	for (;;) {
		while (XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			if (e.type == ConfigureNotify && e.xconfigure.window == parent &&
			    (e.xconfigure.width != W || e.xconfigure.height != H)) {
				W = e.xconfigure.width;
				H = e.xconfigure.height;
				XResizeWindow(dpy, win, W, H);
				find_main_screen();
				make_background();
				render_all();
			} else if (e.type == DestroyNotify && e.xdestroywindow.window == parent) {
				return 0;
			}
		}
		/* Animations: the shake, the spinner; and the clock each minute. */
		double t = now();
		int timeout = 1000;
		if (shake_start >= 0) {
			if (t - shake_start > .045 * G_N_ELEMENTS(SHAKE))
				shake_start = -1;
			render_form();
			timeout = 45;
		}
		if (!strcmp(state, "busy")) {
			spin += G_PI / 6;
			render_form();
			timeout = MIN(timeout, 90);
		}
		time_t wall = time(NULL);
		struct tm lt;
		localtime_r(&wall, &lt);
		if (lt.tm_min != last_minute) {
			if (last_minute >= 0 && showing)
				render_clock();
			last_minute = lt.tm_min;
		}
		timeout = MIN(timeout, (60 - lt.tm_sec) * 1000);

		struct pollfd p[2] = {{.fd = 0, .events = POLLIN}, {.fd = ConnectionNumber(dpy), .events = POLLIN}};
		if (poll(p, 2, timeout) < 0 && errno != EINTR)
			return 1;
		if (p[0].revents) {
			ssize_t n = read(0, buf + len, sizeof buf - 1 - len);
			if (n == 0 || (n < 0 && errno != EAGAIN))
				return 0;       /* the locker has gone */
			if (n > 0) {
				len += n;
				buf[len] = 0;
				char *nl;
				while ((nl = memchr(buf, '\n', len))) {
					*nl = 0;
					command(buf);
					len -= nl + 1 - buf;
					memmove(buf, nl + 1, len);
					buf[len] = 0;
				}
				if (len >= sizeof buf - 1)
					len = 0;
			}
		}
	}
}
