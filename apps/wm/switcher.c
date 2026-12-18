/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The switcher, as Catalina's Command-Tab: a rounded panel in the middle of the screen,
 * each program's icon (one per program, as the Dock has them: apps.c), the one most
 * recently used first, the chosen one's name under it.
 *
 *   Command-Tab, Command-Shift-Tab  the next or the one before (the arrows and Command-`
 *     too; or the pointer, over an icon)
 *   let go of Command, or click an icon  that program in front: its windows here brought
 *     forward, the one last used with the keyboard; on another workspace, round to it;
 *     all in the Dock, out of it
 *   Command-Q  quit the chosen program (each of its windows asked to close)
 *   Command-H  hide it (into the Dock)        Escape  none: as it was
 *
 * A quick Command-Tab (let go before it shows) goes straight to the one before. See-
 * through with the compositor, opaque without. The panel is made once and kept; each
 * program's icon is read once, at its size (apps.c), so it shows at once. How long it
 * took to show, and where each icon is, are in _G4_SWITCHER on it (CARDINAL: the
 * number of programs, the one chosen, the microseconds from the key to the panel drawn,
 * then for each: its window most recently used, and its icon's x, y, width and height
 * on the screen). */
#include "wm.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <cairo-xlib.h>
#include <pango/pangocairo.h>
#include <X11/keysym.h>
#include <X11/extensions/shape.h>

#define MAX_APPS 32
#define ICON 96                   /* (Catalina's are 128 on a much bigger screen) */
#define CELL_PAD 12
#define PAD 16
#define LABEL_H 28
#define PANEL_R 18

static struct {
	bool on, shown, drawn;
	Window win;
	bool argb;
	Visual *visual;
	Colormap cmap;
	int depth;
	int n, sel;
	char *key[MAX_APPS];
	Client *rep[MAX_APPS];        /* (its window most recently used: its icon, its name) */
	int icon, cell;
	Rect r;                       /* the panel, on the screen */
	double t0;                    /* when Command-Tab was pressed (ms) */
	long shown_us;
	PangoFontDescription *font;
} swr;

int switcher_icon_size(void)
{
	return ICON;
}

bool switcher_on(void)
{
	return swr.on;
}

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* ---- The programs ---- */

static void clear_list(void)
{
	for (int i = 0; i < swr.n; i++)
		free(swr.key[i]);
	swr.n = 0;
}

/* The programs with windows (any workspace, in the Dock or not), most recently used
 * first. SKIP: a window going, not to count. */
static void build_list(Client *skip)
{
	clear_list();
	unsigned long stamp[MAX_APPS];
	for (Client *c = clients; c; c = c->next) {
		if (c == skip || !app_window(c))
			continue;
		const char *k = app_key(c);
		int i;
		for (i = 0; i < swr.n && strcmp(swr.key[i], k); i++) {
		}
		if (i == swr.n) {
			if (swr.n == MAX_APPS)
				continue;
			swr.key[i] = strdup(k);
			swr.rep[i] = c;
			stamp[i] = c->focus_stamp;
			swr.n++;
		} else if (c->focus_stamp > stamp[i]) {
			swr.rep[i] = c;
			stamp[i] = c->focus_stamp;
		}
	}
	/* (The one in front first, whatever its stamp says.) */
	for (int i = 0; active && i < swr.n; i++)
		if (app_window(active) && !strcmp(swr.key[i], app_key(active)))
			stamp[i] = (unsigned long)-1;
	for (int i = 1; i < swr.n; i++)
		for (int j = i; j > 0 && stamp[j] > stamp[j - 1]; j--) {
			unsigned long t = stamp[j];
			stamp[j] = stamp[j - 1];
			stamp[j - 1] = t;
			char *k = swr.key[j];
			swr.key[j] = swr.key[j - 1];
			swr.key[j - 1] = k;
			Client *c = swr.rep[j];
			swr.rep[j] = swr.rep[j - 1];
			swr.rep[j - 1] = c;
		}
}

static int index_of(const char *key)
{
	for (int i = 0; key && i < swr.n; i++)
		if (!strcmp(swr.key[i], key))
			return i;
	return -1;
}

/* ---- Bringing a program forward ---- */

static int by_stamp_up(const void *a, const void *b)
{
	const Client *x = *(Client *const *)a, *y = *(Client *const *)b;
	return x->focus_stamp < y->focus_stamp ? -1 : x->focus_stamp > y->focus_stamp ? 1 : 0;
}

/* Its windows, oldest used first (at most MAX). */
static int windows_of(const char *key, Client **out, int max)
{
	int n = 0;
	for (Client *c = clients; c && n < max; c = c->next)
		if (app_window(c) && !strcmp(app_key(c), key))
			out[n++] = c;
	qsort(out, n, sizeof *out, by_stamp_up);
	return n;
}

void app_bring_forward(const char *key, Time t)
{
	Client *w[256];
	int n = windows_of(key, w, 256);
	Client *here = NULL, *any = NULL;
	for (int i = 0; i < n; i++) {
		if (w[i]->minimised)
			continue;
		any = w[i];
		if (is_visible_here(w[i]))
			here = w[i];
	}
	if (here || any) {
		Client *best = here ? here : any;
		unsigned long d = best->desktop;
		if (d != ALL_DESKTOPS && d != cur_desktop)
			switch_desktop(d, t);
		/* Its windows on that workspace forward, in the order they were used, the one
		 * last used in front with the keyboard. */
		for (int i = 0; i < n; i++)
			if (!w[i]->minimised && w[i] != best && (w[i]->desktop == d || w[i]->desktop == ALL_DESKTOPS))
				raise_client(w[i]);
		activate(best, t, false);
		return;
	}
	/* All in the Dock (hidden, say): all out of it (their dialogs come with them), the
	 * one last used in front. */
	bool any_main = false;
	for (int i = 0; i < n; i++)
		any_main |= owner_of(w[i]) == NULL;
	for (int i = 0; i < n; i++)
		if (!any_main || owner_of(w[i]) == NULL)
			activate(w[i], t, false);
}

/* Command-H: all its windows here into the Dock. */
void app_hide(Client *c)
{
	char *key = strdup(app_key(c));
	if (!key)
		return;
	bool again = true;
	while (again) {
		again = false;
		for (Client *o = clients; o; o = o->next)
			if (!o->minimised && app_window(o) && !owner_of(o) && is_visible_here(o) && !strcmp(app_key(o), key)) {
				minimise(o);
				again = true;
				break;
			}
	}
	free(key);
}

/* Command-Q: each of its windows asked to close (its dialogs go with them). */
static void app_quit(const char *key, Time t)
{
	Client *w[256];
	int n = windows_of(key, w, 256);
	bool any_main = false;
	for (int i = 0; i < n; i++)
		any_main |= owner_of(w[i]) == NULL;
	for (int i = 0; i < n; i++)
		if (!any_main || owner_of(w[i]) == NULL)
			close_client(w[i], t);
}

/* ---- The panel ---- */

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
	cairo_close_path(cr);
}

static void make_window(bool argb)
{
	if (swr.win && swr.argb == argb)
		return;
	if (swr.win)
		XDestroyWindow(dpy, swr.win);
	if (swr.cmap)
		XFreeColormap(dpy, swr.cmap);
	swr.cmap = None;
	XSetWindowAttributes a;
	memset(&a, 0, sizeof a);
	a.override_redirect = True;
	a.event_mask = ExposureMask | ButtonPressMask | PointerMotionMask;
	unsigned long mask = CWOverrideRedirect | CWEventMask | CWBorderPixel | CWBackPixel;
	XVisualInfo vi;
	if (argb && XMatchVisualInfo(dpy, scr, 32, TrueColor, &vi)) {
		swr.visual = vi.visual;
		swr.depth = 32;
		swr.cmap = XCreateColormap(dpy, root, vi.visual, AllocNone);
		a.colormap = swr.cmap;
		mask |= CWColormap;
	} else {
		argb = false;
		swr.visual = DefaultVisual(dpy, scr);
		swr.depth = DefaultDepth(dpy, scr);
		a.background_pixel = screen_pixel(look.panel_opaque);
		mask |= CWBackPixel;
	}
	swr.argb = argb;
	swr.win = XCreateWindow(dpy, root, 0, 0, 1, 1, 0, swr.depth, InputOutput, swr.visual, mask, &a);
	XStoreName(dpy, swr.win, "g4-wm switcher");
	long type = (long)XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DIALOG", False);
	XChangeProperty(dpy, swr.win, XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False), XA_ATOM, 32, PropModeReplace,
			(unsigned char *)&type, 1);
	if (!swr.font) {
		swr.font = pango_font_description_from_string("Inter");
		pango_font_description_set_absolute_size(swr.font, 13 * PANGO_SCALE);
	}
}

/* Made ready while nothing's happening (after windows open): its window; and (as g4-wm
 * starts) its font found and laid out once: so the first Command-Tab is as quick as any. */
void switcher_prepare(void)
{
	if (!swr.on)
		make_window(compositor_on());
}

void switcher_prepare_font(void)
{
	if (!swr.font) {
		swr.font = pango_font_description_from_string("Inter");
		pango_font_description_set_absolute_size(swr.font, 13 * PANGO_SCALE);
	}
	cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4);
	cairo_t *cr = cairo_create(img);
	PangoLayout *l = pango_cairo_create_layout(cr);
	pango_layout_set_font_description(l, swr.font);
	pango_layout_set_text(l, "Files Terminal", -1);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	cairo_destroy(cr);
	cairo_surface_destroy(img);
}

/* Opaque, its corners cut round (as the frames' are: frame.c). */
static void shape_round(int w, int h)
{
	if (!has_shape || swr.argb)
		return;
	XRectangle rects[2 * PANEL_R + 1];
	int n = 0;
	for (int i = 0; i < PANEL_R; i++) {
		int in = (int)(PANEL_R - sqrtf((float)(PANEL_R * PANEL_R) - (PANEL_R - i - 0.5f) * (PANEL_R - i - 0.5f)) + 0.5f);
		rects[n++] = (XRectangle){(short)in, (short)i, (unsigned short)(w - 2 * in), 1};
		rects[n++] = (XRectangle){(short)in, (short)(h - 1 - i), (unsigned short)(w - 2 * in), 1};
	}
	rects[n++] = (XRectangle){0, PANEL_R, (unsigned short)w, (unsigned short)(h - 2 * PANEL_R)};
	XShapeCombineRectangles(dpy, swr.win, ShapeBounding, 0, 0, rects, n, ShapeSet, Unsorted);
}

static Rect cell_rect(int i)
{
	return (Rect){PAD + i * swr.cell, PAD, swr.cell, swr.cell};
}

static void publish(void)
{
	long v[3 + MAX_APPS * 5];
	int k = 0;
	v[k++] = swr.n;
	v[k++] = swr.sel;
	v[k++] = swr.shown_us;
	for (int i = 0; i < swr.n; i++) {
		Rect c = cell_rect(i);
		v[k++] = (long)swr.rep[i]->win;
		v[k++] = swr.r.x + c.x;
		v[k++] = swr.r.y + c.y;
		v[k++] = c.w;
		v[k++] = c.h;
	}
	XChangeProperty(dpy, swr.win, A(G4_SWITCHER), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)v, k);
}

static void draw(void)
{
	if (!swr.shown)
		return;
	int w = swr.r.w, h = swr.r.h;
	cairo_surface_t *img = cairo_image_surface_create(swr.argb ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, w, h);
	cairo_t *cr = cairo_create(img);
	/* The panel: Catalina's frosted grey, light or dark (more opaque than its own,
	 * which is blurred behind), with a fine edge; in Dark a faint light one inside it. */
	if (swr.argb) {
		cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
		cairo_set_source_rgba(cr, 0, 0, 0, 0);
		cairo_paint(cr);
		cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
		rounded(cr, 0.5, 0.5, w - 1, h - 1, PANEL_R);
		rgba(cr, look.panel, look.panel_alpha);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, look.panel_edge_alpha);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		if (look.panel_shine > 0) {
			rounded(cr, 1.5, 1.5, w - 3, h - 3, PANEL_R - 1);
			cairo_set_source_rgba(cr, 1, 1, 1, look.panel_shine);
			cairo_stroke(cr);
		}
	} else {
		rgb(cr, look.panel_opaque);
		cairo_paint(cr);
		rounded(cr, 0.5, 0.5, w - 1, h - 1, PANEL_R);
		rgb(cr, look.panel_opaque_edge);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	}
	for (int i = 0; i < swr.n; i++) {
		Rect c = cell_rect(i);
		if (i == swr.sel) {
			/* The chosen one: the accent, softly, behind its icon. */
			rounded(cr, c.x + 2, c.y + 2, c.w - 4, c.h - 4, 12);
			rgba(cr, look.accent, look.dark ? 0.42 : 0.30);
			cairo_fill_preserve(cr);
			rgba(cr, look.accent, look.dark ? 0.75 : 0.55);
			cairo_set_line_width(cr, 1.5);
			cairo_stroke(cr);
		}
		cairo_surface_t *ic = app_icon(swr.rep[i], swr.icon);
		cairo_set_source_surface(cr, ic, c.x + (c.w - swr.icon) / 2, c.y + (c.h - swr.icon) / 2);
		cairo_paint(cr);
	}
	/* The chosen one's name, under it (kept inside the panel). */
	if (swr.sel >= 0 && swr.sel < swr.n) {
		PangoLayout *l = pango_cairo_create_layout(cr);
		pango_layout_set_font_description(l, swr.font);
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
		pango_layout_set_width(l, (w - 2 * PAD) * PANGO_SCALE);
		pango_layout_set_text(l, app_name(swr.rep[swr.sel]), -1);
		int tw, th;
		pango_layout_get_pixel_size(l, &tw, &th);
		Rect c = cell_rect(swr.sel);
		int x = c.x + c.w / 2 - tw / 2;
		x = MAX(PAD, MIN(x, w - PAD - tw));
		cairo_move_to(cr, x, c.y + c.h + (LABEL_H - th) / 2);
		rgba(cr, look.panel_text, 0.85);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	cairo_destroy(cr);
	/* (One picture to the server.) */
	cairo_surface_t *s = cairo_xlib_surface_create(dpy, swr.win, swr.visual, w, h);
	cr = cairo_create(s);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_surface(cr, img, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_flush(s);
	cairo_surface_destroy(s);
	cairo_surface_destroy(img);
	if (!swr.drawn) {
		swr.drawn = true;
		XSync(dpy, False);
		swr.shown_us = (long)((now_ms() - swr.t0) * 1000);
		debug("switcher: %d program(s), shown in %.1f ms", swr.n, swr.shown_us / 1000.0);
	}
	publish();
}

/* The screen it shows on: the one with the window in front, else the pointer's. */
static Rect screen(void)
{
	if (active && active->visible)
		return monitor_of(active);
	Window r, ch;
	int x = 0, y = 0, wx, wy;
	unsigned mask;
	XQueryPointer(dpy, root, &r, &ch, &x, &y, &wx, &wy, &mask);
	return monitor_at(x, y);
}

/* Its size and place, for the programs it has. */
static void layout(void)
{
	Rect m = screen();
	swr.icon = ICON;
	swr.cell = ICON + 2 * CELL_PAD;
	/* Too many for the screen: smaller icons; still too many, the least recently used
	 * left out. */
	int room = m.w - 40 - 2 * PAD;
	if (swr.n * swr.cell > room) {
		swr.cell = MAX(56, room / swr.n);
		swr.icon = swr.cell - 2 * CELL_PAD;
		while (swr.n * swr.cell > room && swr.n > 1) {
			free(swr.key[--swr.n]);
			if (swr.sel >= swr.n)
				swr.sel = swr.n - 1;
		}
	}
	int w = 2 * PAD + swr.n * swr.cell, h = PAD + swr.cell + LABEL_H + PAD / 2;
	swr.r = (Rect){m.x + (m.w - w) / 2, m.y + (m.h - h) / 2, w, h};
	XMoveResizeWindow(dpy, swr.win, swr.r.x, swr.r.y, w, h);
	shape_round(w, h);
}

static void show(void)
{
	make_window(compositor_on());
	layout();
	XMapRaised(dpy, swr.win);
	swr.shown = true;
	swr.drawn = false;
}

static void finish(void)
{
	if (!swr.on)
		return;
	swr.on = false;
	if (swr.shown) {
		XUnmapWindow(dpy, swr.win);
		XDeleteProperty(dpy, swr.win, A(G4_SWITCHER));
	}
	swr.shown = false;
	XUngrabKeyboard(dpy, CurrentTime);
	clear_list();
}

static void pick(Time t)
{
	char *key = swr.sel >= 0 && swr.sel < swr.n ? strdup(swr.key[swr.sel]) : NULL;
	finish();
	if (key) {
		debug("switcher: %s", key);
		app_bring_forward(key, t);
		free(key);
	}
}

static void move(int dir)
{
	if (swr.n < 1)
		return;
	swr.sel = (swr.sel + dir + swr.n) % swr.n;
	draw();
}

/* Command-Tab (dir 1) or Command-Shift-Tab (-1). */
void switcher_start(int dir, Time t)
{
	if (swr.on) {
		move(dir);
		return;
	}
	swr.t0 = now_ms();
	build_list(NULL);
	if (swr.n == 0)
		return;
	swr.sel = swr.n == 1 ? 0 : dir > 0 ? 1 : swr.n - 1;
	if (XGrabKeyboard(dpy, root, True, GrabModeAsync, GrabModeAsync, t) != GrabSuccess) {
		/* (Something else holds the keyboard: straight there.) */
		char *key = strdup(swr.key[swr.sel]);
		clear_list();
		app_bring_forward(key, t);
		free(key);
		return;
	}
	swr.on = true;
	/* Command let go already (a quick press): that's the choice, no panel. */
	if (!mod4_held()) {
		pick(t);
		return;
	}
	show();
}

void switcher_key(XKeyEvent *e)
{
	KeySym k = XLookupKeysym(e, 0);
	bool shift = e->state & ShiftMask;
	switch (k) {
	case XK_Tab: move(shift ? -1 : 1); break;
	case XK_ISO_Left_Tab: move(-1); break;
	case XK_Right: move(1); break;
	case XK_Left: move(-1); break;
	case XK_grave: move(shift ? 1 : -1); break;
	case XK_Escape: finish(); break;
	case XK_Return: case XK_KP_Enter: pick(e->time); break;
	case XK_q:
		if (swr.sel >= 0 && swr.sel < swr.n) {
			debug("switcher: quitting %s", swr.key[swr.sel]);
			app_quit(swr.key[swr.sel], e->time);
		}
		break;
	case XK_h:
		if (swr.sel >= 0 && swr.sel < swr.n) {
			app_hide(swr.rep[swr.sel]);
			draw();
		}
		break;
	default:
		break;
	}
}

/* A key let go while it's up: Command, and that's the choice. */
void switcher_release(XKeyEvent *e)
{
	if (is_mod4_key(e->keycode))
		pick(e->time);
}

bool switcher_event(XEvent *e)
{
	if (!swr.win || e->xany.window != swr.win)
		return false;
	switch (e->type) {
	case Expose:
		if (e->xexpose.count == 0)
			draw();
		break;
	case MotionNotify:
		for (int i = 0; i < swr.n; i++) {
			Rect c = cell_rect(i);
			if (e->xmotion.x >= c.x && e->xmotion.x < c.x + c.w && e->xmotion.y >= c.y &&
			    e->xmotion.y < c.y + c.h && i != swr.sel) {
				swr.sel = i;
				draw();
			}
		}
		break;
	case ButtonPress:
		if (e->xbutton.button == Button1)
			for (int i = 0; i < swr.n; i++) {
				Rect c = cell_rect(i);
				if (e->xbutton.x >= c.x && e->xbutton.x < c.x + c.w && e->xbutton.y >= c.y &&
				    e->xbutton.y < c.y + c.h) {
					swr.sel = i;
					pick(e->xbutton.time);
					break;
				}
			}
		break;
	}
	return true;
}

/* A window gone while it's up: the programs counted again (one with none left goes). */
void switcher_forget(Client *c)
{
	if (!swr.on)
		return;
	char *key = swr.sel >= 0 && swr.sel < swr.n ? strdup(swr.key[swr.sel]) : NULL;
	int old = swr.sel;
	build_list(c);
	int i = index_of(key);
	swr.sel = i >= 0 ? i : MIN(old, swr.n - 1);
	free(key);
	if (swr.n == 0) {
		finish();
		return;
	}
	if (swr.shown) {
		layout();               /* (its size changed) */
		draw();
	}
}

/* Light or Dark changed: its opaque background, and itself if it's up. */
void switcher_restyle(void)
{
	if (swr.win && !swr.argb)
		XSetWindowBackground(dpy, swr.win, screen_pixel(look.panel_opaque));
	if (swr.shown)
		draw();
}

/* Kept above everything while it's up (restack() puts windows in their places). */
void switcher_raise(void)
{
	if (swr.shown)
		XRaiseWindow(dpy, swr.win);
}
