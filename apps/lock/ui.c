/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-lock-ui: the lock screen people see, as the login screen looks (g4-login), as
 * Catalina's: the wallpaper frosted and dimmed behind; the time at the top in the
 * middle, the battery and Wi-Fi at the top right; the person's round picture and name
 * in the middle, and the password field (an arrow in it once typing starts, ⇪ when Caps
 * Lock is on; a wrong password shakes it). Light or Dark as the person chose
 * (_G4_APPEARANCE on the root window): Dark dims a little more and darkens the field.
 *
 * The frosted wallpaper is made once for each wallpaper (and screen size) and kept,
 * small, in ~/.cache/g4linux: locking reads that, not the wallpaper, so the lock screen
 * is up at once.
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

#define FACE 84
#define BOX_W 200
#define BOX_H 28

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
static bool dark;                       /* the person's appearance: Dark */
static bool fonts_ok;                   /* Pango may be used: once "ready" is said (or a picture kept had to be made) */
static double battery = -1;
static bool charging;
static int wifi = -1;                   /* -1: no Wi-Fi; 0: not joined; 3: joined */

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
static double face_y(void) { return my + mh * .40; }
static int box_y(void) { return (int)face_y() + FACE / 2 + 44; }
#define STRIP_H 32                      /* the top strip: the time, the battery, Wi-Fi */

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

/* ---- Light or Dark, the battery and Wi-Fi ---- */

/* The person's appearance: _G4_APPEARANCE on the root ("dark accent=... mode=..."),
 * which g4-settingsd sets. None: Light. */
static void read_appearance(void)
{
	Atom type;
	int format;
	unsigned long n, left;
	unsigned char *data = NULL;
	dark = false;
	if (XGetWindowProperty(dpy, DefaultRootWindow(dpy), XInternAtom(dpy, "_G4_APPEARANCE", False), 0, 64, False,
			       AnyPropertyType, &type, &format, &n, &left, &data) == Success && data && format == 8)
		dark = n >= 4 && !strncmp((char *)data, "dark", 4);
	if (data)
		XFree(data);
}

static double number_in(const char *dir, const char *file)
{
	g_autofree char *path = g_build_filename(dir, file, NULL), *s = NULL;
	return g_file_get_contents(path, &s, NULL, NULL) ? g_ascii_strtod(s, NULL) : -1;
}

/* As the menu bar finds them: the battery's charge, and whether Wi-Fi has joined a
 * network (its link up). (G4_LOCK_SAMPLE: some to show, for pictures in tests.) */
static void read_hardware(void)
{
	if (g_getenv("G4_LOCK_SAMPLE")) {
		battery = 84;
		charging = false;
		wifi = 3;
		return;
	}
	battery = -1;
	charging = false;
	g_autoptr(GDir) d = g_dir_open("/sys/class/power_supply", 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));) {
		g_autofree char *dir = g_build_filename("/sys/class/power_supply", n, NULL);
		double full = number_in(dir, "energy_full"), now_e = number_in(dir, "energy_now"), pc = number_in(dir, "capacity");
		if (full > 0 && now_e >= 0)
			battery = CLAMP(100 * now_e / full, 0, 100);
		else if (pc >= 0)
			battery = pc;
		else
			continue;
		g_autofree char *path = g_build_filename(dir, "status", NULL), *st = NULL;
		charging = g_file_get_contents(path, &st, NULL, NULL) && g_str_has_prefix(st, "Charging");
		break;
	}
	wifi = -1;
	g_autoptr(GDir) nd = g_dir_open("/sys/class/net", 0, NULL);
	for (const char *n; nd && (n = g_dir_read_name(nd));) {
		g_autofree char *phy = g_build_filename("/sys/class/net", n, "phy80211", NULL);
		if (!g_file_test(phy, G_FILE_TEST_EXISTS))
			continue;
		g_autofree char *op = g_build_filename("/sys/class/net", n, "operstate", NULL), *st = NULL;
		wifi = g_file_get_contents(op, &st, NULL, NULL) && g_str_has_prefix(st, "up") ? 3 : 0;
		break;
	}
}

/* ---- The frosted wallpaper, kept ---- */

/* ~/.cache/g4linux/lock-frost.png: the wallpaper at a quarter of the screen's size,
 * blurred; lock-frost.key says which wallpaper (its file, size and time) and which
 * screen it was made for. */
static char *cache_file(const char *name)
{
	const char *c = g_getenv("XDG_CACHE_HOME");
	g_autofree char *dir = c && *c == '/' ? g_build_filename(c, "g4linux", NULL)
					      : g_build_filename(g_get_home_dir(), ".cache", "g4linux", NULL);
	g_mkdir_with_parents(dir, 0700);
	return g_build_filename(dir, name, NULL);
}

/* A picture kept in the cache, if its key file says it's this one (and it's the size). */
static cairo_surface_t *kept(const char *name, const char *key, int w, int h)
{
	g_autofree char *png = g_strconcat(name, ".png", NULL), *keyname = g_strconcat(name, ".key", NULL);
	g_autofree char *pf = cache_file(png), *kf = cache_file(keyname), *had = NULL;
	if (!g_file_get_contents(kf, &had, NULL, NULL) || strcmp(had, key))
		return NULL;
	cairo_surface_t *s = cairo_image_surface_create_from_png(pf);
	if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS && cairo_image_surface_get_width(s) == w &&
	    cairo_image_surface_get_height(s) == h)
		return s;
	cairo_surface_destroy(s);
	return NULL;
}

static void keep(cairo_surface_t *s, const char *name, const char *key)
{
	g_autofree char *png = g_strconcat(name, ".png", NULL), *keyname = g_strconcat(name, ".key", NULL);
	g_autofree char *pf = cache_file(png), *kf = cache_file(keyname), *tmp = g_strconcat(pf, ".new", NULL);
	if (cairo_surface_write_to_png(s, tmp) == CAIRO_STATUS_SUCCESS && !rename(tmp, pf))
		g_file_set_contents(kf, key, -1, NULL);
	else
		unlink(tmp);
}

static char *frost_key(const char *wallpaper, int w, int h)
{
	struct stat st;
	if (!wallpaper || stat(wallpaper, &st))
		return g_strdup_printf("1 none %dx%d\n", w, h);
	return g_strdup_printf("1 %s %lld %lld %dx%d\n", wallpaper, (long long)st.st_size, (long long)st.st_mtime, w, h);
}

static cairo_surface_t *frosted_small(int sw, int sh)
{
	g_autofree char *file = wallpaper_path(W, H), *key = frost_key(file, sw, sh);
	cairo_surface_t *had = kept("lock-frost", key, sw, sh);
	if (had)
		return had;
	/* Made afresh: frosted as the login screen's (a box blur, three times), at a
	 * quarter of the size, which a G4 does sixteen times faster. */
	g_autoptr(GdkPixbuf) pic = file ? load_picture(file, sw, sh, TRUE) : NULL;
	cairo_surface_t *small = cover_surface(pic, sw, sh);
	blur(small, 5, 3);
	keep(small, "lock-frost", key);
	return small;
}

/* The picture and the name, kept too (drawn, they need the fonts, which take a G4 a
 * moment to start): so the lock screen shows before any text is laid out. */
#define CARD_W 420
#define CARD_H (FACE + 48)
static cairo_surface_t *face_card(void)
{
	g_autofree char *pic = g_build_filename(g_get_home_dir(), ".face", NULL);
	struct stat st;
	g_autofree char *picture = face && !stat(pic, &st) ? g_strdup_printf("%lld %lld", (long long)st.st_size,
									     (long long)st.st_mtime)
							   : g_strdup("none");
	g_autofree char *key = g_strdup_printf("1 %s|%s|%d\n", name, picture, colour);
	cairo_surface_t *s = kept("lock-card", key, CARD_W, CARD_H);
	if (s)
		return s;
	s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, CARD_W, CARD_H);
	cairo_t *cr = cairo_create(s);
	fonts_ok = true;
	draw_face(cr, CARD_W / 2., 4 + FACE / 2., FACE / 2.);
	text(cr, name, "Inter Semi-Bold 17px", CARD_W / 2., 4 + FACE + 11, 1);
	cairo_destroy(cr);
	keep(s, "lock-card", key);
	return s;
}

/* "Enter Password", kept likewise. */
#define HINT_W 180
#define HINT_H 22
static cairo_surface_t *hint_picture(void)
{
	static cairo_surface_t *s;
	if (s)
		return s;
	const char *key = "1 Enter Password|Inter Medium 13px|.72\n";
	if ((s = kept("lock-hint", key, HINT_W, HINT_H)))
		return s;
	s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, HINT_W, HINT_H);
	cairo_t *cr = cairo_create(s);
	fonts_ok = true;
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *d = pango_font_description_from_string("Inter Medium 13px");
	int tw, th;
	pango_layout_set_font_description(l, d);
	pango_layout_set_text(l, "Enter Password", -1);
	pango_layout_get_pixel_size(l, &tw, &th);
	cairo_set_source_rgba(cr, 1, 1, 1, .72);
	cairo_move_to(cr, 0, (HINT_H - th) / 2.);
	pango_cairo_show_layout(cr, l);
	pango_font_description_free(d);
	g_object_unref(l);
	cairo_destroy(cr);
	keep(s, "lock-hint", key);
	return s;
}

/* What doesn't change while locked: the frosted wallpaper, the picture and the name. */
static void make_background(void)
{
	int sw = (W + 3) / 4, sh = (H + 3) / 4;
	cairo_surface_t *small = frosted_small(sw, sh);
	cairo_surface_t *full = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
	cairo_t *cr = cairo_create(full);
	cairo_scale(cr, (double)W / sw, (double)H / sh);
	cairo_set_source_surface(cr, small, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
	cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	cairo_paint(cr);
	cairo_identity_matrix(cr);
	cairo_surface_destroy(small);
	/* Dimmed (more in Dark), a little more at the bottom, so white words read. */
	double k = dark ? 1.7 : 1;
	cairo_pattern_t *dim = cairo_pattern_create_linear(0, 0, 0, H);
	cairo_pattern_add_color_stop_rgba(dim, 0, 0, 0, .04, .26 * k);
	cairo_pattern_add_color_stop_rgba(dim, .5, 0, 0, .04, .20 * k);
	cairo_pattern_add_color_stop_rgba(dim, 1, 0, 0, .04, MIN(.42 * k, .7));
	cairo_set_source(cr, dim);
	cairo_paint(cr);
	cairo_pattern_destroy(dim);
	cairo_surface_t *card = face_card();
	cairo_set_source_surface(cr, card, floor(cx() - CARD_W / 2.), floor(face_y() - FACE / 2. - 4));
	cairo_paint(cr);
	cairo_surface_destroy(card);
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

/* The top strip: the time in the middle, the battery and Wi-Fi at the right. */
static void draw_status(cairo_t *cr)
{
	if (fonts_ok) {
		g_autoptr(GDateTime) t = g_date_time_new_now_local();
		g_autofree char *when = g_date_time_format(t, "%a %-d %b  %-l:%M %p");
		text(cr, g_strstrip(when), "Inter Semi-Bold 14px", cx(), my + 7, .95);
	}
	double x = mx + mw - 14;
	if (wifi >= 0) {
		double wx = x - 9, wy = my + 21;
		for (int i = 3; i >= 1; i--) {
			cairo_new_path(cr);
			cairo_set_source_rgba(cr, 1, 1, 1, wifi >= i ? .95 : .35);
			if (i == 1) {
				cairo_move_to(cr, wx, wy);
				cairo_arc(cr, wx, wy, 3.6, -G_PI * .75, -G_PI * .25);
				cairo_close_path(cr);
				cairo_fill(cr);
			} else {
				cairo_set_line_width(cr, 2);
				cairo_arc(cr, wx, wy, 4.1 + 4.2 * (i - 1), -G_PI * .75, -G_PI * .25);
				cairo_stroke(cr);
			}
		}
		x -= 30;
	}
	if (battery >= 0) {
		double by = my + 10;
		cairo_new_path(cr);
		cairo_set_source_rgba(cr, 1, 1, 1, .55);
		cairo_set_line_width(cr, 1);
		rounded(cr, x - 24 + .5, by + .5, 21, 10, 3);
		cairo_stroke(cr);
		cairo_arc(cr, x - 24 + 23, by + 5.5, 1.8, -G_PI / 2, G_PI / 2);
		cairo_fill(cr);
		if (charging)
			cairo_set_source_rgb(cr, .18, .72, .32);
		else
			cairo_set_source_rgba(cr, 1, 1, 1, .95);
		rounded(cr, x - 24 + 2, by + 2, MAX(3, 18 * battery / 100), 7, 1.6);
		cairo_fill(cr);
		if (!fonts_ok)
			return;
		g_autofree char *pc = g_strdup_printf("%.0f%%", battery);
		PangoLayout *l = pango_cairo_create_layout(cr);
		PangoFontDescription *d = pango_font_description_from_string("Inter Semi-Bold 14px");
		int tw, th;
		pango_layout_set_font_description(l, d);
		pango_layout_set_text(l, pc, -1);
		pango_layout_get_pixel_size(l, &tw, &th);
		cairo_set_source_rgba(cr, 0, 0, 0, .28);
		cairo_move_to(cr, x - 30 - tw, my + 8);
		pango_cairo_show_layout(cr, l);
		cairo_set_source_rgba(cr, 1, 1, 1, .95);
		cairo_move_to(cr, x - 30 - tw, my + 7);
		pango_cairo_show_layout(cr, l);
		pango_font_description_free(d);
		g_object_unref(l);
	}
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

	draw_status(cr);

	double off = 0;
	if (shake_start >= 0) {
		int i = (int)((now() - shake_start) / .045);
		off = i < (int)G_N_ELEMENTS(SHAKE) ? SHAKE[i] : 0;
	}
	/* The field: Catalina's, a rounded rectangle, frosted (darker in Dark). */
	double bx = floor(cx() - BOX_W / 2.) + off, by = box_y();
	bool waiting = !strcmp(state, "wait"), busy = !strcmp(state, "busy");
	rounded(cr, bx + .5, by + .5, BOX_W - 1, BOX_H - 1, 7);
	if (dark)
		cairo_set_source_rgba(cr, 0, 0, 0, waiting ? .16 : .26);
	else
		cairo_set_source_rgba(cr, 1, 1, 1, waiting ? .14 : .24);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, waiting ? .25 : dark ? .40 : .62);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	/* At its right: a spinner while the password is checked; else an arrow once
	 * there's something typed, and ⇪ while Caps Lock is on. */
	double mark = bx + BOX_W - 16;
	if (busy) {
		spinner(cr, mark, by + BOX_H / 2.);
		mark -= 22;
	} else if (dots > 0) {
		double ax = mark, ay = by + BOX_H / 2.;
		cairo_new_path(cr);
		cairo_set_source_rgba(cr, 1, 1, 1, .92);
		cairo_arc(cr, ax, ay, 8.5, 0, 2 * G_PI);
		cairo_set_line_width(cr, 1.4);
		cairo_stroke(cr);
		cairo_set_line_width(cr, 1.6);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
		cairo_move_to(cr, ax - 4, ay);
		cairo_line_to(cr, ax + 4, ay);
		cairo_move_to(cr, ax + 1, ay - 3);
		cairo_line_to(cr, ax + 4, ay);
		cairo_line_to(cr, ax + 1, ay + 3);
		cairo_stroke(cr);
		mark -= 22;
	}
	if (caps && !busy)
		caps_mark(cr, mark, by + BOX_H / 2.);
	if (dots > 0) {
		/* The dots, from the left, as many as fit before the marks. */
		int room = (int)((mark - 14 - (bx + 12)) / 9), n = MIN(dots, MAX(room, 1));
		cairo_set_source_rgba(cr, 1, 1, 1, busy ? .7 : 1);
		for (int i = 0; i < n; i++) {
			cairo_new_path(cr);
			cairo_arc(cr, bx + 15 + i * 9, by + BOX_H / 2., 3.3, 0, 2 * G_PI);
			cairo_fill(cr);
		}
	} else if (!busy && !waiting) {
		cairo_set_source_surface(cr, hint_picture(), bx + 11, by + (BOX_H - HINT_H) / 2.);
		cairo_paint(cr);
	} else if (!busy) {
		fonts_ok = true;
		PangoLayout *l = pango_cairo_create_layout(cr);
		PangoFontDescription *d = pango_font_description_from_string("Inter Medium 13px");
		int tw, th;
		pango_layout_set_font_description(l, d);
		pango_layout_set_text(l, "Please wait", -1);
		pango_layout_get_pixel_size(l, &tw, &th);
		cairo_set_source_rgba(cr, 1, 1, 1, .72);
		cairo_move_to(cr, bx + 11, by + (BOX_H - th) / 2.);
		pango_cairo_show_layout(cr, l);
		pango_font_description_free(d);
		g_object_unref(l);
	}
	if (*msg) {
		fonts_ok = true;
		text(cr, msg, "Inter Medium 14px", cx(), by + BOX_H + 12, 1);
	}

	cairo_destroy(cr);
	cairo_surface_destroy(xs);
	/* (Set again: an X server may have taken a copy of the background.) */
	XSetWindowBackgroundPixmap(dpy, win, back);
	XClearArea(dpy, win, x, y, w, h, False);
	XFlush(dpy);
}

static void render_all(void) { render(0, 0, W, H); }
static void render_form(void) { render(mx, box_y() - 4, mw, BOX_H + 50); }
static void render_clock(void) { render(mx, my, mw, STRIP_H); }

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
	read_appearance();
	read_hardware();
	make_background();
	render_all();
	XSync(dpy, False);
	printf("ready 0x%lx\n", win);
	fflush(stdout);
	/* Shown: now the time and the battery's words (the fonts started only now). */
	fonts_ok = true;
	render_clock();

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
			if (last_minute >= 0 && showing) {
				read_hardware();
				render_clock();
			}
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
