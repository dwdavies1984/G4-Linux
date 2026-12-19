/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-shell: G4 Linux's desktop: the menu bar, the Dock and the wallpaper.
 *
 * g4-wm moves the windows; this draws everything around them. The
 * "frosted glass" is the wallpaper, blurred once when it is chosen, so the G4
 * needs no compositor for it and redraws cost one copy.
 *
 *   g4-shell                  run the desktop
 *   g4-shell --wallpaper FILE change the wallpaper of the one that is running
 *   g4-shell --about          show "About This PowerBook" (or iMac, Power Mac...)
 *   g4-shell --open WINDOW    open update, about, wallpaper, activity, search, screenshot,
 *                             record, launchpad or wifi in the one that is running; or have it read
 *                             again what System Settings changed: dock (the Dock's size),
 *                             clock (the clock's options, the time zone), menubar (the menu
 *                             bar's battery and processor items), shortcuts (the keys) or
 *                             hotcorners
 *
 * G4 Linux 27 adds the Mac's screenshots and screen recording (capture.h: Command-Shift-3,
 * 4 and 5), Search (search.h: Command-Space) and folders in the Dock (stacks.h).
 *
 * Settings: ~/.config/g4linux/{wallpaper,dock.conf,menu.conf,screenshot}; the defaults
 * are in /usr/share/g4linux/shell.
 */
#define _GNU_SOURCE
#include <sys/wait.h>
#include <gtk/gtk.h>
#include <gio/gdesktopappinfo.h>
#include <gdk/gdkx.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/XF86keysym.h>
#include <X11/extensions/Xrandr.h>
#include <cairo-xlib.h>
#include <alsa/asoundlib.h>
#include "volume.h"
#include <glib/gstdio.h>
#include <glib-unix.h>
#include <unistd.h>
#include <errno.h>
#include <glob.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#define DATA "/usr/share/g4linux"
#define BAR 22                /* height of the menu bar (the Mac's) */
#define ICON icon_px          /* a Dock icon, with the margins the Mac's own have (37 at first) */
#define ICON_SRC 192          /* icons are drawn this big, and scaled: sharp when magnified */
#define GAP 1                 /* between icons */
#define PAD 6                 /* around them */
#define DOCK_H (ICON + 2 * PAD)
#define TAG_ROOM 34            /* above the magnified icons, for the name of the one under the pointer */
#define DOCK_UP (dock_classic ? 5 : 0)   /* Classic floats this far above the screen's edge; Modern sits on it */
/* The Dock's look (~/.config/g4linux/dock-style, Style=classic or modern): classic, the
 * default, is the flatter bar of Mac OS X's early years, with nearly square corners,
 * darker glass and a small triangle under each open program; modern is today's
 * rounded, lighter one. */
static gboolean dock_classic = FALSE;   /* the modern Dock (Modern) by default; Classic in System Settings */
static int dock_shade = 20;   /* the glass, 0 (light, frosted white) to 100 (dark, smoky): Shade= in dock-style */
static gboolean dock_shade_chosen;   /* (Shade= set: else Dark starts the glass smoky) */
#define RADIUS (dock_classic ? 6 : 7)   /* Modern: the top corners only */

/* The main display: the one with the menu bar and the Dock (RandR's primary output, or
 * the one at the screen's top left), MX, MY its place and SW, SH its size; RW, RH the
 * whole screen, every display of it. With one display they're the same. */
static int SW, SH, MX, MY, RW, RH;
static int screen_home_w, screen_home_h;   /* the screen's size at login (screen_settled) */            /* the screen */
/* The Dock's size and magnification (Dock Preferences: ~/.config/g4linux/dock-size).
 * At first a small Dock that magnifies the icon under the pointer to 75. */
static int icon_px = 37, mag_px = 75;
static int dock_bx, dock_head;         /* the room either side and above the bar, for magnifying */
static double dock_px = -1, dock_last = -1, mag_amount; /* the pointer along the bar (and where it last was); how far magnified (0..1) */
static gboolean dock_still;
static int drop_hi = -1;                  /* the icon a drag would drop on: darkened (stacks.h) */   /* no magnifying (Launchpad's up, with a hole for the bar only) */
static Display *dpy;
static Window root;
static gboolean hardware_test; /* G4_SHELL_TEST: sample battery, Wi-Fi and volume */

/* ------------------------------------------------------------------ X11 -- */

static Atom atom(const char *name) { return XInternAtom(dpy, name, False); }

/* A window property that is a list of 32-bit values. Free with XFree. */
static unsigned long *prop(Window w, const char *name, unsigned long *n)
{
	Atom type;
	int format;
	unsigned long left;
	unsigned char *data = NULL;
	*n = 0;
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	if (XGetWindowProperty(dpy, w, atom(name), 0, 1 << 20, False, AnyPropertyType, &type,
			       &format, n, &left, &data) != Success || format != 32) {
		if (data)
			XFree(data);
		data = NULL;
		*n = 0;
	}
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
	return (unsigned long *)data;
}

/* ---- Light or Dark, and the accent ----
 * g4-settingsd sets _G4_APPEARANCE on the root window ("dark accent=#0a84ff mode=auto") when the look
 * changes, and only then: the root's property changes come here already (on_root_event), so reading it
 * costs nothing. What GTK draws (menus, pop-ups, the theme's colour names in CSS) follows by itself; what the
 * shell draws itself (the bar's and the Dock's glass, Stacks, Search, notifications) reads this. */
static gboolean look_dark;
static double accent_rgb[3] = {.04, .47, .94};   /* G4 Linux's blue, until told otherwise */

/* TRUE if it changed */
static gboolean read_look(void)
{
	Atom type;
	int format;
	unsigned long n = 0, left;
	unsigned char *data = NULL;
	gboolean dark = FALSE;
	double acc[3] = {.04, .47, .94};
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	if (XGetWindowProperty(dpy, root, atom("_G4_APPEARANCE"), 0, 64, False, AnyPropertyType, &type, &format, &n,
			       &left, &data) == Success && data && format == 8) {
		g_autofree char *look = g_strndup((const char *)data, n);
		dark = g_str_has_prefix(look, "dark");
		const char *a = strstr(look, "accent=#");
		unsigned int c;
		if (a && sscanf(a + 8, "%6x", &c) == 1) {
			acc[0] = (c >> 16 & 255) / 255.0;
			acc[1] = (c >> 8 & 255) / 255.0;
			acc[2] = (c & 255) / 255.0;
		}
	}
	if (data)
		XFree(data);
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
	gboolean changed = dark != look_dark || memcmp(acc, accent_rgb, sizeof acc);
	look_dark = dark;
	memcpy(accent_rgb, acc, sizeof acc);
	return changed;
}

/* the accent, at alpha A */
static void set_accent(cairo_t *cr, double a)
{
	cairo_set_source_rgba(cr, accent_rgb[0], accent_rgb[1], accent_rgb[2], a);
}

/* LIGHT or DARK (0xrrggbb, as the look is), at alpha A */
static void set_look(cairo_t *cr, guint32 light, guint32 dark, double a)
{
	guint32 c = look_dark ? dark : light;
	cairo_set_source_rgba(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, a);
}

static gboolean has_atom(Window w, const char *name, const char *value)
{
	unsigned long n;
	unsigned long *v = prop(w, name, &n);
	gboolean yes = FALSE;
	for (unsigned long i = 0; v && i < n; i++)
		yes |= v[i] == atom(value);
	if (v)
		XFree(v);
	return yes;
}

static Window active_window(void)
{
	unsigned long n, *v = prop(root, "_NET_ACTIVE_WINDOW", &n);
	Window w = v && n ? v[0] : None;
	if (v)
		XFree(v);
	return w;
}

static char *window_title(Window w)
{
	Atom type;
	int format;
	unsigned long n, left;
	unsigned char *data = NULL;
	char *t = NULL;
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	if (XGetWindowProperty(dpy, w, atom("_NET_WM_NAME"), 0, 1024, False, atom("UTF8_STRING"),
			       &type, &format, &n, &left, &data) == Success && data && n)
		t = g_strndup((char *)data, n);
	if (data)
		XFree(data);
	if (!t) {
		char *name = NULL;
		if (XFetchName(dpy, w, &name) && name) {
			t = g_locale_to_utf8(name, -1, NULL, NULL, NULL);
			XFree(name);
		}
	}
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
	return t ? t : g_strdup("Window");
}

static void window_class(Window w, char **name, char **class)
{
	XClassHint h = {0};
	*name = *class = NULL;
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	if (XGetClassHint(dpy, w, &h)) {
		*name = g_strdup(h.res_name);
		*class = g_strdup(h.res_class);
		XFree(h.res_name);
		XFree(h.res_class);
	}
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
}

static void tell(Window w, const char *what, long a, long b, long c)
{
	XEvent e = {.xclient = {.type = ClientMessage, .window = w, .message_type = atom(what), .format = 32}};
	e.xclient.data.l[0] = a;
	e.xclient.data.l[1] = b;
	e.xclient.data.l[2] = c;
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	XSendEvent(dpy, root, False, SubstructureNotifyMask | SubstructureRedirectMask, &e);
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
}
static void activate(Window w) { tell(w, "_NET_ACTIVE_WINDOW", 2, gtk_get_current_event_time(), 0); }
static void close_window(Window w) { tell(w, "_NET_CLOSE_WINDOW", gtk_get_current_event_time(), 2, 0); }

/* A UTF-8 property of a window, or NULL. */
static char *utf8_prop(Window w, const char *name)
{
	Atom type;
	int format;
	unsigned long n, left;
	unsigned char *data = NULL;
	char *t = NULL;
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	if (XGetWindowProperty(dpy, w, atom(name), 0, 256, False, atom("UTF8_STRING"), &type, &format, &n, &left, &data) == Success
	    && data && n)
		t = g_strndup((char *)data, n);
	if (data)
		XFree(data);
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
	return t;
}

/* The session bus (the one GLib shares: the badges' too). */
static GDBusConnection *session_bus(void)
{
	static GDBusConnection *c;
	if (!c)
		c = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	return c;
}
static void minimise(Window w)
{
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	XIconifyWindow(dpy, w, DefaultScreen(dpy));
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
}

/* Is this a window a person opened, rather than a panel? */
static gboolean ordinary(Window w)
{
	return !has_atom(w, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DOCK")
		&& !has_atom(w, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DESKTOP")
		&& !has_atom(w, "_NET_WM_STATE", "_NET_WM_STATE_SKIP_TASKBAR");
}

/* Is the window still open? */
static gboolean still_open(Window w)
{
	unsigned long n, *v = prop(root, "_NET_CLIENT_LIST", &n);
	gboolean yes = FALSE;
	for (unsigned long i = 0; v && i < n; i++)
		yes |= v[i] == w;
	if (v)
		XFree(v);
	return yes;
}

static void reserve(GtkWidget *w, long top, long bottom)
{
	/* (A strut counts from the whole screen's edge, along a range of it: on two displays
	 * the main one's top or foot can be inside the screen, so the room reaches in that
	 * much further, and along the main display only.) */
	long t = top ? MY + top : 0, b = bottom ? RH - (MY + SH) + bottom : 0;
	long s[12] = {0, 0, t, b, 0, 0, 0, 0, top ? MX : 0, top ? MX + SW - 1 : 0, bottom ? MX : 0, bottom ? MX + SW - 1 : 0};
	Window x = GDK_WINDOW_XID(gtk_widget_get_window(w));
	XChangeProperty(dpy, x, atom("_NET_WM_STRUT"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)s, 4);
	XChangeProperty(dpy, x, atom("_NET_WM_STRUT_PARTIAL"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)s, 12);
}

/* ------------------------------------------------------------- Programs -- */

static void run(const char *cmd)
{
	if (g_str_has_prefix(cmd, "g4-shell --open ") && !strpbrk(cmd + 16, " ;|&")) {
		/* One of g4-shell's own (Launchpad, from the Dock, Search or the Programs menu):
		 * asked of itself, as another program would, without starting a second g4-shell
		 * to ask (a fifth of a second on a G4). */
		const char *what = cmd + strlen("g4-shell --open ");
		XChangeProperty(dpy, root, atom("_G4_OPEN"), XA_STRING, 8, PropModeReplace, (const unsigned char *)what, strlen(what));
		return;
	}
	char *argv[] = {"/bin/sh", "-c", (char *)cmd, NULL};
	g_spawn_async(g_get_home_dir(), argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
		      NULL, NULL, NULL, NULL);
}

static char *settings_file(const char *name) { return g_build_filename(g_get_user_config_dir(), "g4linux", name, NULL); }

/* A settings file: the person's own, or ours. */
static GKeyFile *settings(const char *name)
{
	GKeyFile *k = g_key_file_new();
	g_autofree char *own = settings_file(name);
	g_autofree char *ours = g_build_filename(DATA "/shell", name, NULL);
	if (!g_key_file_load_from_file(k, own, G_KEY_FILE_NONE, NULL))
		g_key_file_load_from_file(k, ours, G_KEY_FILE_NONE, NULL);
	return k;
}

/* ------------------------------------------------- Wallpaper and glass -- */

#include "glass.h"
#include "g4glass.h"

static char *wall_file;

/* The wallpaper as the root window's background too, for programs that draw
 * on it. The picture is made on a connection of its own that the X server
 * keeps after it closes, as wallpaper setters agree (Esetroot's convention):
 * whoever changes the wallpaper next frees it by killing its owner, as
 * Window Maker's wmsetbg did. Made on the shell's own connection, the owner
 * killed would be the shell. (g4-wm sets no wallpaper of its own.) */
/* The picture at a size of its own: another display's wallpaper (the main one's is wall). */
static cairo_surface_t *picture_at(const char *file, int w, int h)
{
	g_autofree char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
	g_autofree char *large = g_build_filename(dir, "large", base, NULL);
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file((w > 1024 || h > 768) && g_file_test(large, G_FILE_TEST_EXISTS) ? large : file, NULL);
	if (!p || w <= 0 || h <= 0)
		return NULL;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cairo_t *cr = cairo_create(s);
	double pw = gdk_pixbuf_get_width(p), ph = gdk_pixbuf_get_height(p), k = MAX(w / pw, h / ph);
	cairo_translate(cr, (w - pw * k) / 2, (h - ph * k) / 2);
	cairo_scale(cr, k, k);
	gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	return s;
}

static void put_on_root(void)
{
	Display *own = XOpenDisplay(DisplayString(dpy));
	if (!own)
		return;
	int scr = DefaultScreen(own);
	Window r = DefaultRootWindow(own);
	Atom xroot = XInternAtom(own, "_XROOTPMAP_ID", False), eroot = XInternAtom(own, "ESETROOT_PMAP_ID", False);
	XSetCloseDownMode(own, RetainPermanent);
	Pixmap pm = XCreatePixmap(own, r, RW, RH, DefaultDepth(own, scr));
	cairo_surface_t *xs = cairo_xlib_surface_create(own, pm, DefaultVisual(own, scr), RW, RH);
	cairo_t *cr = cairo_create(xs);
	/* Each display its own picture of the wallpaper, as the Mac has it; black between
	 * displays of different sizes, where nothing shows. */
	if (RW != SW || RH != SH) {
		cairo_set_source_rgb(cr, 0, 0, 0);
		cairo_paint(cr);
		GdkDisplay *d = gdk_display_get_default();
		for (int i = 0, n = gdk_display_get_n_monitors(d); i < n && wall_file; i++) {
			GdkRectangle g;
			gdk_monitor_get_geometry(gdk_display_get_monitor(d, i), &g);
			if (g.x == MX && g.y == MY && g.width == SW && g.height == SH)
				continue;           /* (the main one, and its mirrors: below) */
			cairo_surface_t *s = picture_at(wall_file, g.width, g.height);
			if (s) {
				cairo_set_source_surface(cr, s, g.x, g.y);
				cairo_paint(cr);
				cairo_surface_destroy(s);
			}
		}
	}
	cairo_set_source_surface(cr, wall, MX, MY);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_flush(xs);
	cairo_surface_destroy(xs);

	/* The picture before, if it was left the same way (both properties name it), is freed. */
	Atom type;
	int format;
	unsigned long n, after;
	unsigned char *a = NULL, *b = NULL;
	if (XGetWindowProperty(own, r, xroot, 0, 1, False, XA_PIXMAP, &type, &format, &n, &after, &a) == Success && a && n == 1 &&
	    XGetWindowProperty(own, r, eroot, 0, 1, False, XA_PIXMAP, &type, &format, &n, &after, &b) == Success && b && n == 1 &&
	    *(Pixmap *)a == *(Pixmap *)b && *(Pixmap *)a != pm)
		XKillClient(own, *(Pixmap *)a);
	if (a)
		XFree(a);
	if (b)
		XFree(b);

	XSetWindowBackgroundPixmap(own, r, pm);
	XChangeProperty(own, r, xroot, XA_PIXMAP, 32, PropModeReplace, (unsigned char *)&pm, 1);
	XChangeProperty(own, r, eroot, XA_PIXMAP, 32, PropModeReplace, (unsigned char *)&pm, 1);
	XClearWindow(own, r);
	XCloseDisplay(own);
}

/* ----------------------------------------------------------------- Dock -- */

typedef struct Stack Stack;   /* a folder in the Dock (stacks.h) */
typedef struct {
	char *name, *cmd, **match;
	gboolean pinned, trash;
	cairo_surface_t *icon;
	GArray *wins;           /* Window */
	char *bus, *path;       /* a GTK program's place on the session bus, while it runs (item_note_bus) */
	guint watch;
	int x;                  /* its left edge in the Dock */
	int hop;                /* frames left of its launch hop */
	Stack *stack;           /* a folder's, on the Dock's right */
} Item;

static void stack_open(Item *it);
static void stack_menu(Item *it, GtkWidget *menu);
static void stack_free(Stack *s);
static void stacks_draw_drop(cairo_t *cr, double *x, double *size);
static void badge_draw(cairo_t *cr, Item *it, double x, double y, double size);
static guint right_start(void);

static GtkWidget *dock;
static cairo_surface_t *dock_glass;
static GPtrArray *items;
static int dock_w, hover = -1, pressed = -1;

static cairo_surface_t *icon_from_pixbuf(GdkPixbuf *p)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ICON_SRC, ICON_SRC);
	cairo_t *cr = cairo_create(s);
	double w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), k = ICON_SRC / MAX(w, h);
	if (k * 52.0 / ICON_SRC > 1.25)
		k = 1.25 * ICON_SRC / 52.0;   /* a small picture isn't blown up past 1.25 at the Dock's own size */
	cairo_translate(cr, (ICON_SRC - w * k) / 2, (ICON_SRC - h * k) / 2);
	cairo_scale(cr, k, k);
	gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
	cairo_paint(cr);
	cairo_destroy(cr);
	return s;
}

static cairo_surface_t *launchpad_icon(void);

static cairo_surface_t *icon_named(const char *name)
{
	/* The Mac's own picture if this system has it (a personal build), then the
	 * Mac-style one (g4linux/icons, from WhiteSur), then G4 Linux's, then the icon
	 * theme's. Launchpad (and the Dock, for a program running that it doesn't keep) asks
	 * by the program's own icon name, g4-files or g4-store: the Dock's picture of it,
	 * files or store, comes first then, so each program has one picture everywhere. */
	/* A menu's program that has no launcher is asked for by what it runs (search.h): those
	 * whose picture goes by another name. */
	static const char *const alias[][2] = {
		{"g4-text", "g4-editor"}, {"g4-archive", "g4-archives"},
		{"g4-help", "help-browser"}, {"g4-passwords", "dialog-password"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(alias); i++)
		if (!strcmp(name, alias[i][0])) {
			name = alias[i][1];
			break;
		}
	g_autofree char *mac = g_strconcat(DATA "/icons/mac/", name, ".png", NULL);
	g_autofree char *dock = g_strconcat(DATA "/icons/dock/", name, ".png", NULL);
	g_autofree char *ours = g_strconcat(DATA "/icons/apps/", name, ".png", NULL);
	gboolean g4 = g_str_has_prefix(name, "g4-") && name[3];
	g_autofree char *mac_short = g4 ? g_strconcat(DATA "/icons/mac/", name + 3, ".png", NULL) : NULL;
	g_autofree char *dock_short = g4 ? g_strconcat(DATA "/icons/dock/", name + 3, ".png", NULL) : NULL;
	g_autoptr(GdkPixbuf) p = NULL;
	if (name[0] == '/')
		p = gdk_pixbuf_new_from_file(name, NULL);
	else if (g_file_test(mac, G_FILE_TEST_EXISTS))
		p = gdk_pixbuf_new_from_file(mac, NULL);
	else if (g_file_test(dock, G_FILE_TEST_EXISTS))
		p = gdk_pixbuf_new_from_file(dock, NULL);
	else if (mac_short && g_file_test(mac_short, G_FILE_TEST_EXISTS))
		p = gdk_pixbuf_new_from_file(mac_short, NULL);
	else if (dock_short && g_file_test(dock_short, G_FILE_TEST_EXISTS))
		p = gdk_pixbuf_new_from_file(dock_short, NULL);
	else if (g_file_test(ours, G_FILE_TEST_EXISTS))
		p = gdk_pixbuf_new_from_file(ours, NULL);
	else
		p = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), name, 128, GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
	if (!p && !strcmp(name, "launchpad"))
		return launchpad_icon();          /* (drawn, when the icon set hasn't one: launchpad.h) */
	return p ? icon_from_pixbuf(p) : NULL;
}

/* The picture a program gives its own window. */
static cairo_surface_t *icon_of_window(Window w)
{
	unsigned long n, *v = prop(w, "_NET_WM_ICON", &n);
	unsigned long *best = NULL;
	for (unsigned long i = 0; v && i + 2 < n && v[i] && v[i + 1];) {
		unsigned long size = v[i] * v[i + 1];
		if (i + 2 + size > n)
			break;
		if (!best || (v[i] > best[0] && best[0] < 64) || (v[i] < best[0] && v[i] >= 48))
			best = v + i;
		i += 2 + size;
	}
	cairo_surface_t *out = NULL;
	if (best) {
		int W = best[0], H = best[1];
		g_autoptr(GdkPixbuf) p = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, W, H);
		guchar *px = gdk_pixbuf_get_pixels(p);
		int stride = gdk_pixbuf_get_rowstride(p);
		for (int y = 0; y < H; y++)
			for (int x = 0; x < W; x++) {
				unsigned long c = best[2 + y * W + x];
				guchar *q = px + y * stride + x * 4;
				q[0] = c >> 16; q[1] = c >> 8; q[2] = c; q[3] = c >> 24;
			}
		out = icon_from_pixbuf(p);
	}
	if (v)
		XFree(v);
	return out;
}

/* The launchers in /Applications, by the program each runs: the names and
 * icons to show for windows the Dock has no item of its own for. */
typedef struct { char *name, *icon; } Known;
static GHashTable *known;

static char *program_of(const char *exec)
{
	g_auto(GStrv) argv = NULL;
	if (!exec || !g_shell_parse_argv(exec, NULL, &argv, NULL))
		return NULL;
	int i = 0;
	if (argv[i] && g_str_has_suffix(argv[i], "g4-run"))
		i += 2;                               /* g4-run SET PROGRAM ... */
	while (argv[i] && strchr(argv[i], '=') && argv[i][0] != '-')
		i++;                                  /* VAR=value PROGRAM */
	return argv[i] ? g_path_get_basename(argv[i]) : NULL;
}

static void known_free(Known *k)
{
	g_free(k->name);
	g_free(k->icon);
	g_free(k);
}

/* The Applications folder, as the Mac's: G4 Linux's own launchers, and one for each
 * program installed (g4-applications-sync keeps it), system tools in Utilities.
 * (G4_APPLICATIONS: another, for the tests.) */
static const char *applications_dir(void)
{
	const char *d = g_getenv("G4_APPLICATIONS");
	return d && *d ? d : "/Applications";
}

static void each_launcher(void (*fn)(const char *path, GKeyFile *k))
{
	g_autofree char *util = g_build_filename(applications_dir(), "Utilities", NULL);
	const char *dirs[] = {applications_dir(), util};
	for (guint d = 0; d < G_N_ELEMENTS(dirs); d++) {
		GDir *dir = g_dir_open(dirs[d], 0, NULL);
		const char *n;
		while (dir && (n = g_dir_read_name(dir))) {
			if (!g_str_has_suffix(n, ".desktop"))
				continue;
			g_autofree char *path = g_build_filename(dirs[d], n, NULL);
			g_autoptr(GKeyFile) k = g_key_file_new();
			if (g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL))
				fn(path, k);
		}
		if (dir)
			g_dir_close(dir);
	}
}

static void learn(const char *path, GKeyFile *k)
{
	(void)path;
	g_autofree char *exec = g_key_file_get_string(k, "Desktop Entry", "Exec", NULL);
	char *prog = program_of(exec);
	if (!prog || !strcmp(prog, "g4-terminal") || !strcmp(prog, "xfce4-terminal") || g_hash_table_contains(known, prog)) {
		g_free(prog);
		return;
	}
	Known *it = g_new0(Known, 1);
	it->name = g_key_file_get_locale_string(k, "Desktop Entry", "Name", NULL, NULL);
	it->icon = g_key_file_get_string(k, "Desktop Entry", "Icon", NULL);
	g_hash_table_insert(known, prog, it);
}

static Known *known_for(const char *name, const char *class)
{
	if (!known) {
		known = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)known_free);
		each_launcher(learn);
	}
	const char *by[] = {name, class};
	for (guint i = 0; i < G_N_ELEMENTS(by); i++) {
		if (!by[i])
			continue;
		/* "org.xfce.mousepad" is mousepad: programs named the reverse-DNS way. */
		g_autofree char *low = g_ascii_strdown(by[i], -1);
		const char *dot = strrchr(low, '.');
		Known *k = g_hash_table_lookup(known, low);
		if (!k && dot && dot[1])
			k = g_hash_table_lookup(known, dot + 1);
		if (k)
			return k;
	}
	return NULL;
}

/* The file browser shows a launcher's name, and runs it without asking, once
 * it has recorded the launcher's checksum. Those in /Applications are the
 * system's own, so record them for this person. */
/* Running from the disc (g4linux.live on the kernel's command line, or
 * G4_LIVE in the environment, for tests)? */
static gboolean live;
static void live_welcome(void);

/* The first time someone logs in: g4-welcome. From the disc, the window that
 * offers to install instead: the greeting is for after installing, as the
 * Mac's own was. */
static gboolean welcome_once(gpointer u)
{
	(void)u;
	g_autofree char *done = settings_file(live ? "live-welcomed" : "welcomed"), *dir = g_path_get_dirname(done);
	if (g_file_test(done, G_FILE_TEST_EXISTS) || (!live && !g_find_program_in_path("g4-welcome")))
		return FALSE;
	g_mkdir_with_parents(dir, 0755);
	g_file_set_contents(done, "", 0, NULL);
	if (live)
		live_welcome();
	else
		run("exec g4-welcome");
	return FALSE;
}

static int untrusted;
static void trust(const char *path, GKeyFile *k)
{
	(void)k;
	g_autofree char *data = NULL;
	gsize len;
	if (!g_file_get_contents(path, &data, &len, NULL))
		return;
	g_autofree char *sum = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (guchar *)data, len);
	g_autoptr(GFile) f = g_file_new_for_path(path);
	g_autoptr(GFileInfo) info = g_file_query_info(f, "metadata::xfce-exe-checksum", G_FILE_QUERY_INFO_NONE, NULL, NULL);
	const char *have = info ? g_file_info_get_attribute_string(info, "metadata::xfce-exe-checksum") : NULL;
	if (!g_strcmp0(have, sum))
		return;
	g_autoptr(GError) err = NULL;
	if (!g_file_set_attribute_string(f, "metadata::xfce-exe-checksum", sum, G_FILE_QUERY_INFO_NONE, NULL, &err)) {
		untrusted++;
		g_printerr("g4-shell: could not mark %s as trusted: %s\n", path, err->message);
	}
}
static gboolean trust_applications(gpointer tries)
{
	untrusted = 0;
	each_launcher(trust);
	/* GVfs may still be starting: try again shortly, a few times. */
	if (untrusted && GPOINTER_TO_INT(tries) < 5)
		g_timeout_add_seconds(3, trust_applications, GINT_TO_POINTER(GPOINTER_TO_INT(tries) + 1));
	return FALSE;
}

static Item *item_new(const char *name, const char *cmd, char **match, cairo_surface_t *icon, gboolean pinned)
{
	Item *it = g_new0(Item, 1);
	it->name = g_strdup(name);
	it->cmd = g_strdup(cmd);
	it->match = match;
	it->icon = icon ? icon : icon_named("program");
	it->pinned = pinned;
	it->wins = g_array_new(FALSE, FALSE, sizeof(Window));
	return it;
}

static void item_forget_bus(Item *it);
static void item_free(Item *it)
{
	item_forget_bus(it);
	g_free(it->name);
	g_free(it->cmd);
	g_strfreev(it->match);
	if (it->icon)
		cairo_surface_destroy(it->icon);
	g_array_free(it->wins, TRUE);
	stack_free(it->stack);
	g_free(it);
}

/* Running: a window open, or a GTK program still on the bus without one (item_note_bus). */
static gboolean item_running(Item *it) { return it->wins->len || it->bus; }

static gboolean item_matches(Item *it, const char *s)
{
	for (char **m = it->match; s && m && *m; m++)
		if (!g_ascii_strcasecmp(*m, s))
			return TRUE;
	return FALSE;
}

/* WM_WINDOW_ROLE: how one terminal (--role=claude) differs from another. */
static char *window_role(Window w)
{
	Atom type;
	int format;
	unsigned long n, left;
	unsigned char *data = NULL;
	char *role = NULL;
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	if (XGetWindowProperty(dpy, w, atom("WM_WINDOW_ROLE"), 0, 256, False, XA_STRING, &type, &format, &n, &left,
			       &data) == Success && data && n)
		role = g_strndup((char *)data, n);
	if (data)
		XFree(data);
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
	return role;
}

/* What the Dock and the menu bar need to know of a window, read once when it's first met
 * and dropped when it leaves the client list: its type, whether it's in the Dock, its role
 * and class, its GTK program's bus name, and the icon geometry last written to it. None of
 * it changes in a window's life, so a desktop switch or a click reads nothing again (the X
 * trace had every window's properties read, and _NET_WM_ICON_GEOMETRY written, each time). */
typedef struct {
	gboolean ordinary;        /* one a person opened, in the Dock (ordinary()'s test) */
	gboolean dock;            /* a panel: the menu bar names a program for any window but these,
				   * helper windows included, as the Mac's; the desktop too (Files
				   * draws it, so with it in front the bar says Files, as Finder) */
	char *role, *name, *class, *bus, *path;
	long geom[4];             /* (all 0: not written yet) */
} WinFacts;

static GHashTable *win_facts;   /* Window -> WinFacts* */

static void win_facts_free(gpointer p)
{
	WinFacts *f = p;
	g_free(f->role);
	g_free(f->name);
	g_free(f->class);
	g_free(f->bus);
	g_free(f->path);
	g_free(f);
}

static WinFacts *facts_for(Window w)
{
	if (!win_facts)
		win_facts = g_hash_table_new_full(NULL, NULL, NULL, win_facts_free);
	WinFacts *f = g_hash_table_lookup(win_facts, GSIZE_TO_POINTER(w));
	if (f)
		return f;
	f = g_new0(WinFacts, 1);
	f->dock = has_atom(w, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DOCK");
	f->ordinary = !f->dock && !has_atom(w, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DESKTOP")
		      && !has_atom(w, "_NET_WM_STATE", "_NET_WM_STATE_SKIP_TASKBAR");
	f->role = window_role(w);
	window_class(w, &f->name, &f->class);
	f->bus = utf8_prop(w, "_GTK_UNIQUE_BUS_NAME");
	f->path = utf8_prop(w, "_GTK_APPLICATION_OBJECT_PATH");
	g_hash_table_insert(win_facts, GSIZE_TO_POINTER(w), f);
	return f;
}

/* Those no longer in the client list forgotten (an X window's id may come round again). */
static void facts_keep_only(const unsigned long *v, unsigned long n)
{
	if (!win_facts)
		return;
	GHashTable *now = g_hash_table_new(NULL, NULL);
	for (unsigned long i = 0; v && i < n; i++)
		g_hash_table_add(now, GSIZE_TO_POINTER(v[i]));
	GHashTableIter it;
	gpointer k;
	g_hash_table_iter_init(&it, win_facts);
	while (g_hash_table_iter_next(&it, &k, NULL))
		if (!g_hash_table_contains(now, k))
			g_hash_table_iter_remove(&it);
	g_hash_table_unref(now);
}

/* The Dock's item for a window: by its role, then its name, then its class. */
static Item *item_for(Window w)
{
	WinFacts *f = facts_for(w);
	const char *by[] = {f->role, f->name, f->class};
	for (guint k = 0; k < G_N_ELEMENTS(by); k++)
		for (guint i = 0; by[k] && i < items->len; i++)
			if (item_matches(items->pdata[i], by[k]))
				return items->pdata[i];
	return NULL;
}

/* The Dock window: the bar's width plus room each side, its height plus room above. */
/* The Dock's window is as wide as the screen (or as the Dock, if that's wider), the bar in
 * the middle of it: a program's icon coming or going changes what's drawn in it, never its
 * size. (Resized, X gives a window a new picture, and the compositor must take it up as
 * an effect plays: a window closing on the 12-inch PowerBook lost a frame to it, 81 ms.) */
static int dock_win_x(void) { return MX + (dock_w > SW ? (SW - dock_w) / 2 : 0); }
static int dock_win_y(void) { return MY + SH - DOCK_H - DOCK_UP - dock_head; }
static int dock_win_w(void) { return dock_w > SW ? dock_w : SW; }
static int dock_win_h(void) { return DOCK_H + dock_head; }

static cairo_surface_t *dock_back;   /* the wallpaper behind the whole Dock window */
static double dock_light;

/* The frosted glass, the screen's width (so the Dock growing or shrinking by an icon
 * needn't blur it again: that cost the 12-inch a stall each time a program opened or
 * closed); the bar's outline is cut from it as drawn. Made again only when its height
 * or the wallpaper changes. */
static void paint_dock_glass(void)
{
	int x = 0, y = SH - DOCK_H - DOCK_UP, w = SW;
	/* The Mac blurs much harder: no detail left, just the colour behind (made once). */
	cairo_surface_t *f = frost(x, y, w, DOCK_H, dock_classic ? 13 : 28, &dock_light);
	if (dock_glass)
		cairo_surface_destroy(dock_glass);
	dock_glass = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, DOCK_H);
	cairo_t *cr = cairo_create(dock_glass);
	cairo_set_source_surface(cr, f, 0, 0);
	cairo_paint(cr);
	/* The glass's shade, as chosen: dark smoke at one end, white frost at the other. (In Dark, where no shade
	 * was chosen, smoky, as the Mac's Dock is.) */
	double dark = (look_dark && !dock_shade_chosen ? 85 : dock_shade) / 100.0;
	if (dark > .5) {
		cairo_set_source_rgba(cr, 0.05, 0.06, 0.09, (dark - .5) * 2 * (dock_light < .35 ? .62 : .78));
		cairo_paint(cr);
	} else {
		cairo_set_source_rgba(cr, 1, 1, 1, (.5 - dark) * 2 * (dock_classic ? (dock_light < .35 ? .34 : .50) : (dock_light < .35 ? .45 : .45)));
		cairo_paint(cr);
	}
	if (!dock_classic) {
		/* The Mac's vibrancy: the wallpaper's colour comes up through the frost, so
		 * the glass is tinted by what's behind it, not a white panel. Made once. */
		cairo_surface_flush(dock_glass);
		unsigned char *px = cairo_image_surface_get_data(dock_glass);
		int stride = cairo_image_surface_get_stride(dock_glass);
		for (int yy = 0; yy < DOCK_H; yy++) {
			guint32 *row = (guint32 *)(px + yy * stride);
			for (int xx = 0; xx < w; xx++) {
				guint32 c = row[xx];
				double rr = (c >> 16) & 255, gg = (c >> 8) & 255, bb = c & 255, l = .299 * rr + .587 * gg + .114 * bb;
				rr = CLAMP(l + (rr - l) * 1.45, 0, 255); gg = CLAMP(l + (gg - l) * 1.45, 0, 255); bb = CLAMP(l + (bb - l) * 1.45, 0, 255);
				row[xx] = (guint32)rr << 16 | (guint32)gg << 8 | (guint32)bb;
			}
		}
		cairo_surface_mark_dirty(dock_glass);
	}
	if (dock_classic) {
		/* A little lighter along its top, as the early Dock's. */
		cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, DOCK_H);
		cairo_pattern_add_color_stop_rgba(g, 0, 1, 1, 1, .16);
		cairo_pattern_add_color_stop_rgba(g, .5, 1, 1, 1, .05);
		cairo_pattern_add_color_stop_rgba(g, 1, 1, 1, 1, 0);
		cairo_set_source(cr, g);
		cairo_paint(cr);
		cairo_pattern_destroy(g);
	}
	cairo_destroy(cr);
	cairo_surface_destroy(f);
	if (dock_back)
		cairo_surface_destroy(dock_back);
	dock_back = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, dock_win_h());
	cr = cairo_create(dock_back);
	if (wall) {
		cairo_set_source_surface(cr, wall, 0, -dock_win_y());
		cairo_paint(cr);
	}
	cairo_destroy(cr);
}

/* Where each icon is, and how big, with the pointer at dock_px (bar coordinates):
 * the icons near it grow to mag_px, the ones either side make way, and the one under
 * the pointer stays under it. Also the bar's ends. */
static void dock_geometry(double *x, double *size, double *left, double *right)
{
	guint n = items->len;
	double grow = mag_px > ICON ? (mag_px - ICON) * mag_amount : 0;
	/* The wave reaches about three icons either side, as the Mac's does: wider the
	 * bigger the magnification, so neighbours step down smoothly. */
	double reach = MAX(ICON * 3.5, mag_px * 1.6), px = dock_px >= 0 ? dock_px : dock_last;
	for (guint i = 0; i < n; i++) {
		Item *it = items->pdata[i];
		double d = grow > 0 && px >= 0 ? fabs(px - (it->x + ICON / 2.0)) : reach;
		size[i] = ICON + (d < reach ? grow * (cos(G_PI * d / reach) + 1) / 2 : 0);
	}
	/* Laid out left to right keeping the rests' spacing (and the rules between groups). */
	double at = n ? ((Item *)items->pdata[0])->x : 0;
	for (guint i = 0; i < n; i++) {
		Item *it = items->pdata[i];
		if (i) at += it->x - ((Item *)items->pdata[i - 1])->x - ICON;   /* the gap, or a rule's */
		x[i] = at;
		at += size[i];
	}
	/* The point under the pointer stays put. */
	double shift = 0;
	if (grow > 0 && px >= 0 && n) {
		guint k = 0;
		while (k + 1 < n && px >= ((Item *)items->pdata[k + 1])->x) k++;
		Item *it = items->pdata[k];
		double t = CLAMP((px - it->x) / ICON, 0, 1);
		shift = px - (x[k] + t * size[k]);
	}
	for (guint i = 0; i < n; i++) x[i] += shift;
	*left = n ? x[0] - (((Item *)items->pdata[0])->x) : 0;
	*right = n ? x[n - 1] + size[n - 1] + (dock_w - ((Item *)items->pdata[n - 1])->x - ICON) : dock_w;
	if (*left < -dock_bx) *left = -dock_bx;
	if (*right > dock_w + dock_bx) *right = dock_w + dock_bx;
}

/* With a compositor and a window that has an alpha channel, the Dock is drawn
 * see-through; without one, it is cut to shape. */
static gboolean dock_rgba;
static gboolean dock_see_through(void)
{
	return dock_rgba && gdk_screen_is_composited(gdk_screen_get_default());
}

/* The name over the icon under the pointer: drawn in the Dock window itself, each
 * name made once (with Pango) and kept on the X server, so pointing along the Dock
 * moves no window. (A window of its own, given new text, size and shape for each
 * icon, cost the 12-inch frames on the first pass along the Dock.) The window has
 * TAG_ROOM above the magnified icons for it. */
typedef struct {
	cairo_surface_t *img, *kept;    /* made here; on the X server */
	int w, h;
} Tag;
static GHashTable *tags;        /* by name */
static int tag_item = -1;       /* whose name is shown (-1: none) */

static void tag_free(gpointer p)
{
	Tag *t = p;
	if (t->img) cairo_surface_destroy(t->img);
	if (t->kept) cairo_surface_destroy(t->kept);
	g_free(t);
}

static Tag *tag_get(const char *name)
{
	if (!tags)
		tags = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, tag_free);
	Tag *t = g_hash_table_lookup(tags, name ? name : "");
	if (t)
		return t;
	/* As the menus' look: light, a grey edge, rounded; Inter 13 px, medium. */
	PangoLayout *pl = gtk_widget_create_pango_layout(dock, name ? name : "");
	PangoFontDescription *fd = pango_font_description_from_string("Inter Medium");
	pango_font_description_set_absolute_size(fd, 13 * PANGO_SCALE);
	pango_layout_set_font_description(pl, fd);
	pango_font_description_free(fd);
	int tw = 0, th = 0;
	pango_layout_get_pixel_size(pl, &tw, &th);
	t = g_new0(Tag, 1);
	t->w = tw + 24;
	t->h = th + 9;
	t->img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, t->w, t->h);
	cairo_t *c = cairo_create(t->img);
	rounded(c, .5, .5, t->w - 1, t->h - 1, 7);
	cairo_set_source_rgb(c, 246 / 255., 246 / 255., 248 / 255.);
	cairo_fill_preserve(c);
	cairo_set_source_rgb(c, 0xb9 / 255., 0xb9 / 255., 0xbe / 255.);
	cairo_set_line_width(c, 1);
	cairo_stroke(c);
	cairo_move_to(c, 12, 4);
	cairo_set_source_rgb(c, 0x1d / 255., 0x1d / 255., 0x1f / 255.);
	pango_cairo_show_layout(c, pl);
	cairo_destroy(c);
	g_object_unref(pl);
	g_hash_table_insert(tags, g_strdup(name ? name : ""), t);
	return t;
}

/* The name copied to the X server, like (a surface of) the Dock window. */
static void tag_keep(Tag *t, cairo_surface_t *like)
{
	t->kept = cairo_surface_create_similar(like, CAIRO_CONTENT_COLOR_ALPHA, t->w, t->h);
	cairo_t *c = cairo_create(t->kept);
	cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_surface(c, t->img, 0, 0);
	cairo_paint(c);
	cairo_destroy(c);
}

/* Where item i's name goes (Dock window, bar coordinates as drawn), size[] and x[]
 * as dock_geometry gives them. */
static void tag_place(Tag *t, int i, const double *x, const double *size, int *tx, int *ty)
{
	*tx = (int)lround(x[i] + size[i] / 2 - t->w / 2.);
	/* (Kept on the screen, and in the window.) */
	int lo = MAX(4 - dock_win_x(), 0) - dock_bx, hi = MIN(SW - 4 - dock_win_x(), dock_win_w()) - dock_bx - t->w;
	if (*tx > hi) *tx = hi;
	if (*tx < lo) *tx = lo;
	*ty = -(int)(size[i] - ICON) - 7 - t->h;   /* (where its window of its own went) */
}

/* Redraw only the span the bar and its icons cover, now and last time: the window
 * is far wider than that, to have room to magnify. */
static void redraw_dock(void)
{
	static double last_l = -1e9, last_r = 1e9;
	guint n = items->len;
	double x[n ? n : 1], size[n ? n : 1], l, r;
	dock_geometry(x, size, &l, &r);
	double a = MIN(l, last_l), b = MAX(r, last_r);
	last_l = l; last_r = r;
	/* (And the name over the icon under the pointer, where it is and where it was: at
	 * either end it can reach past the bar.) */
	static int tag_l = 1 << 30, tag_r = -(1 << 30);
	int now_l = 1 << 30, now_r = -(1 << 30);
	if (tag_item >= 0 && tag_item < (int)n) {
		Tag *t = tag_get(((Item *)items->pdata[tag_item])->name);
		int tx, ty;
		tag_place(t, tag_item, x, size, &tx, &ty);
		now_l = tx; now_r = tx + t->w;
	}
	a = MIN(a, MIN(tag_l, now_l));
	b = MAX(b, MAX(tag_r, now_r));
	tag_l = now_l; tag_r = now_r;
	int x0 = MAX(0, dock_bx + (int)floor(a) - 2), x1 = MIN(dock_win_w(), dock_bx + (int)ceil(b) + 2);
	if (x1 > x0)
		gtk_widget_queue_draw_area(dock, x0, 0, x1 - x0, dock_win_h());
}

static void shape_dock(void);
static void prewarm_icons(void);
static void on_composited_changed(GdkScreen *s, gpointer u)
{
	(void)s; (void)u;
	shape_dock();
	gtk_widget_queue_draw(dock);
}

/* The Dock window is cut to the bar and the magnified icons above it. */
static void shape_dock(void)
{
	if (!gtk_widget_get_realized(dock))
		return;
	guint n = items->len;
	double x[n ? n : 1], size[n ? n : 1], l, r;
	dock_geometry(x, size, &l, &r);
	cairo_region_t *reg = cairo_region_create();
	int bw = (int)(r - l), h = DOCK_H, rad = RADIUS;
	for (int y = 0; y < h; y++) {
		double dy = y < rad ? rad - y - .5 : y >= h - rad && dock_classic ? y - (h - rad) + .5 : 0;
		int in = dy > 0 ? (int)floor(rad - sqrt(rad * rad - dy * dy)) : 0;
		cairo_rectangle_int_t q = {dock_bx + (int)l + in, dock_head + y, bw - 2 * in, 1};
		cairo_region_union_rectangle(reg, &q);
	}
	for (guint i = 0; i < n; i++)
		if (size[i] > ICON + 0.5) {
			cairo_rectangle_int_t q = {dock_bx + (int)x[i], dock_head + PAD - 1 + ICON - (int)size[i], (int)ceil(size[i]), (int)size[i] - ICON + PAD};
			cairo_region_union_rectangle(reg, &q);
		}
	/* Cut to shape (without a compositor), the name over the icon under the pointer
	 * is in the shape too; clicks are taken only on the bar and icons (reg). */
	gboolean through = dock_see_through();
	cairo_region_t *vis = cairo_region_copy(reg);
	if (tag_item >= 0 && tag_item < (int)n && !through) {
		Tag *t = tag_get(((Item *)items->pdata[tag_item])->name);
		int tx, ty;
		tag_place(t, tag_item, x, size, &tx, &ty);
		cairo_rectangle_int_t q = {dock_bx + tx, dock_head + ty, t->w, t->h};
		cairo_region_union_rectangle(vis, &q);
	}
	/* (Sent to the X server only when it's changed.) */
	static cairo_region_t *last, *last_vis;
	static gboolean last_through;
	if (last && through == last_through && cairo_region_equal(reg, last) && cairo_region_equal(vis, last_vis)) {
		cairo_region_destroy(reg);
		cairo_region_destroy(vis);
		return;
	}
	if (last) {
		cairo_region_destroy(last);
		cairo_region_destroy(last_vis);
	}
	last = cairo_region_copy(reg);
	last_vis = cairo_region_copy(vis);
	last_through = through;
	GdkWindow *gw = gtk_widget_get_window(dock);
	if (through) {
		/* Drawn see-through and blended by the compositor: the window keeps its
		 * shape (none), and only where it takes clicks follows the icons. */
		gdk_window_shape_combine_region(gw, NULL, 0, 0);
		gdk_window_input_shape_combine_region(gw, reg, 0, 0);
	} else {
		gdk_window_shape_combine_region(gw, vis, 0, 0);
		gdk_window_input_shape_combine_region(gw, cairo_region_equal(reg, vis) ? NULL : reg, 0, 0);
	}
	cairo_region_destroy(reg);
	cairo_region_destroy(vis);
}

static void layout_dock(void)
{
	int x = PAD + 2, rules = 0;
	for (guint i = 0; i < items->len; i++) {
		Item *it = items->pdata[i], *before = i ? items->pdata[i - 1] : NULL;
		/* A rule sets off the programs that are only visiting, and the right-hand end:
		 * the folders and the Trash. */
		gboolean right = it->stack || it->trash, was_right = before && (before->stack || before->trash);
		if (before && ((!right && it->pinned != before->pinned) || (right && !was_right)))
			rules = 1, x += 9;
		it->x = x;
		x += ICON + GAP;
	}
	(void)rules;
	int w = x - GAP + PAD + 2;
	/* (The room either side, for magnifying and the names: the rest of the screen's width.) */
	int bx = w > SW ? 0 : (SW - w) / 2, head = (mag_px > ICON ? mag_px - ICON + 4 : 0) + TAG_ROOM;
	gboolean resized = w != dock_w || bx != dock_bx || head != dock_head;
	dock_w = w; dock_bx = bx; dock_head = head;
	if (!dock_glass || !dock_back || cairo_image_surface_get_width(dock_glass) != SW ||
	    cairo_image_surface_get_height(dock_glass) != DOCK_H || cairo_image_surface_get_height(dock_back) != dock_win_h())
		paint_dock_glass();
	if (resized) {
		gtk_widget_set_size_request(dock, dock_win_w(), dock_win_h());
		gtk_window_resize(GTK_WINDOW(dock), dock_win_w(), dock_win_h());
		gtk_window_move(GTK_WINDOW(dock), dock_win_x(), dock_win_y());
		if (gtk_widget_get_realized(dock))
			gdk_window_move_resize(gtk_widget_get_window(dock), dock_win_x(), dock_win_y(), dock_win_w(), dock_win_h());
	}
	shape_dock();
	gtk_widget_queue_draw(dock);
	prewarm_icons();
}

/* An icon at the size it's drawn, kept on the X server. Scaling a 192-pixel icon in
 * each frame cost the 12-inch PowerBook some 50 ms a frame of magnification (cairo
 * does it on the processor, back and forth through X); copying a kept one, under 10
 * (scripts/tests/dockbench.c). Magnified sizes go in steps of two pixels, to keep few.
 * They're kept with the icon itself (its user data), so they go when it does. */
#define KEPT_SIZES 160
static cairo_user_data_key_t kept_key;

static void free_kept(void *p)
{
	cairo_surface_t **k = p;
	for (int i = 0; i < KEPT_SIZES; i++)
		if (k[i])
			cairo_surface_destroy(k[i]);
	g_free(k);
}

static cairo_surface_t *icon_kept(cairo_surface_t *icon, cairo_surface_t *like, int px)
{
	if (px < 1 || px >= KEPT_SIZES)
		return NULL;
	cairo_surface_t **k = cairo_surface_get_user_data(icon, &kept_key);
	if (!k) {
		k = g_new0(cairo_surface_t *, KEPT_SIZES);
		cairo_surface_set_user_data(icon, &kept_key, k, free_kept);
	}
	if (!k[px]) {
		/* Made small here once, with the good filter; then sent to the X server. */
		cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
		cairo_t *c = cairo_create(img);
		cairo_scale(c, (double)px / ICON_SRC, (double)px / ICON_SRC);
		cairo_set_source_surface(c, icon, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(c), CAIRO_FILTER_GOOD);
		cairo_paint(c);
		cairo_destroy(c);
		k[px] = cairo_surface_create_similar(like, CAIRO_CONTENT_COLOR_ALPHA, px, px);
		c = cairo_create(k[px]);
		cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
		cairo_set_source_surface(c, img, 0, 0);
		cairo_paint(c);
		cairo_destroy(c);
		cairo_surface_destroy(img);
	}
	return k[px];
}

/* The kept sizes made ahead, so the first sweep along the Dock finds them ready
 * (making them as it went cost it frames: up to 113 ms on the 12-inch). Gently: a
 * second and a half after the Dock last changed (not while a window is opening), one
 * size every 40 ms, and none while it's magnifying. */
static guint prewarm_id;

static gboolean prewarm_step(gpointer u)
{
	(void)u;
	GdkWindow *gw = gtk_widget_get_realized(dock) ? gtk_widget_get_window(dock) : NULL;
	if (!gw) {
		prewarm_id = 0;
		return FALSE;
	}
	if (mag_amount > 0)
		return TRUE;
	cairo_surface_t *like = gdk_window_create_similar_surface(gw, CAIRO_CONTENT_COLOR_ALPHA, 1, 1);
	/* The names first (one a step), then the icons' sizes. */
	for (guint i = 0; i < items->len; i++) {
		Tag *t = tag_get(((Item *)items->pdata[i])->name);
		if (!t->kept) {
			tag_keep(t, like);
			cairo_surface_destroy(like);
			return TRUE;
		}
	}
	int made = 0, top = mag_px > ICON ? ICON + 2 * (int)lround((mag_px - ICON) / 2.0) : ICON;
	for (guint i = 0; i < items->len && made < 1; i++) {
		Item *it = items->pdata[i];
		if (!it->icon)
			continue;
		for (int px = ICON; px <= top && px < KEPT_SIZES && made < 1; px += 2) {
			cairo_surface_t **k = cairo_surface_get_user_data(it->icon, &kept_key);
			if (!k || !k[px]) {
				icon_kept(it->icon, like, px);
				made++;
			}
		}
	}
	cairo_surface_destroy(like);
	if (!made)
		prewarm_id = 0;
	return made > 0;
}

static gboolean prewarm_begin(gpointer u)
{
	(void)u;
	prewarm_id = g_timeout_add(40, prewarm_step, NULL);
	return FALSE;
}

static void prewarm_icons(void)
{
	if (prewarm_id)
		g_source_remove(prewarm_id);
	prewarm_id = g_timeout_add(1500, prewarm_begin, NULL);
}

/* Kept on the X server, so a frame of the Dock is only copies: the rounded top corners of
 * the Modern bar's glass, as masks, and the dot under a running program. Drawn each
 * frame as paths (a clip round the bar, an arc for each dot), they were filled by the
 * X server on the processor, and one such fill in a frame moved the Dock's pixmap out
 * of video memory and back: on the 12-inch PowerBook a frame of magnification cost
 * 8.3 ms, at most 27; kept, 4.3, at most 6.3 (scripts/tests/dockbench.c). */
static cairo_surface_t *dock_corner[2], *dock_dot[2];

static cairo_surface_t *dock_corner_mask(cairo_surface_t *like, int right)
{
	if (dock_corner[right])
		return dock_corner[right];
	int rad = RADIUS;
	cairo_surface_t *m = cairo_surface_create_similar(like, CAIRO_CONTENT_ALPHA, rad, rad);
	cairo_t *c = cairo_create(m);
	cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(c, 0, 0, 0, 0);
	cairo_paint(c);
	cairo_set_source_rgba(c, 0, 0, 0, 1);
	cairo_arc(c, right ? 0 : rad, rad, rad, 0, 2 * G_PI);
	cairo_fill(c);
	cairo_destroy(c);
	return dock_corner[right] = m;
}

/* The dot under a running program (5 pixels square, its middle at 2.5, 2.5): dark, or
 * light in Dark. */
static cairo_surface_t *dock_dot_pic(cairo_surface_t *like)
{
	int k = look_dark ? 1 : 0;
	if (dock_dot[k])
		return dock_dot[k];
	cairo_surface_t *s = cairo_surface_create_similar(like, CAIRO_CONTENT_COLOR_ALPHA, 5, 5);
	cairo_t *c = cairo_create(s);
	cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(c, 0, 0, 0, 0);
	cairo_paint(c);
	cairo_set_operator(c, CAIRO_OPERATOR_OVER);
	cairo_arc(c, 2.5, 2.5, 1.6, 0, 2 * G_PI);
	set_look(c, 0x000000, 0xffffff, look_dark ? .75 : .85);
	cairo_fill(c);
	cairo_destroy(c);
	return dock_dot[k] = s;
}

static gboolean on_dock_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	guint n = items->len;
	double x[n ? n : 1], size[n ? n : 1], l, r;
	dock_geometry(x, size, &l, &r);
	if (dock_see_through()) {
		cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
		cairo_paint(cr);
		cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	} else if (dock_back) {
		cairo_set_source_surface(cr, dock_back, -dock_win_x(), 0);
		cairo_paint(cr);
	}
	cairo_translate(cr, dock_bx, dock_head);
	/* The bar: frosted glass, a dark rim, and a lit edge inside it. */
	if (dock_classic) {
		cairo_save(cr);
		rounded(cr, l, 0, r - l, DOCK_H, RADIUS);
		cairo_clip(cr);
		cairo_set_source_surface(cr, dock_glass, -dock_win_x() - dock_bx, 0);
		cairo_paint(cr);
		cairo_restore(cr);
	} else {
		/* On the screen's edge, the top corners rounded, no rim: the glass through
		 * rectangles on whole pixels, and through the kept corner masks. */
		int il = (int)floor(l), ir = (int)ceil(r), rr = RADIUS;
		cairo_save(cr);
		cairo_rectangle(cr, il + rr, 0, ir - il - 2 * rr, DOCK_H);
		cairo_rectangle(cr, il, rr, rr, DOCK_H - rr);
		cairo_rectangle(cr, ir - rr, rr, rr, DOCK_H - rr);
		cairo_clip(cr);
		cairo_set_source_surface(cr, dock_glass, -dock_win_x() - dock_bx, 0);
		cairo_paint(cr);
		cairo_restore(cr);
		cairo_set_source_surface(cr, dock_glass, -dock_win_x() - dock_bx, 0);
		cairo_mask_surface(cr, dock_corner_mask(cairo_get_target(cr), 0), il, 0);
		cairo_set_source_surface(cr, dock_glass, -dock_win_x() - dock_bx, 0);
		cairo_mask_surface(cr, dock_corner_mask(cairo_get_target(cr), 1), ir - rr, 0);
	}
	if (dock_classic) {
		cairo_set_line_width(cr, 1);
		rounded(cr, l + .5, .5, r - l - 1, DOCK_H - 1, RADIUS - .5);
		cairo_set_source_rgba(cr, 0, 0, 0, .45);
		cairo_stroke(cr);
		rounded(cr, l + 1.5, 1.5, r - l - 3, DOCK_H - 3, RADIUS - 1.5);
		cairo_set_source_rgba(cr, 1, 1, 1, .22);
		cairo_stroke(cr);
	}
	for (guint i = 0; i < n; i++) {
		Item *it = items->pdata[i];
		double y = PAD - 1 + ICON - size[i];
		if (it->hop > 0)
			y -= 7 * fabs(sin(it->hop * G_PI / 13.5)) * size[i] / ICON;
		if (i > 0 && it->x - ((Item *)items->pdata[i - 1])->x > ICON + GAP) {
			double rx = x[i] - (it->x - ((Item *)items->pdata[i - 1])->x - ICON) / 2;
			if (dock_classic) {
				set_look(cr, 0x000000, 0xffffff, look_dark ? .16 : .18);
				cairo_rectangle(cr, rx - 1, 12, 1, DOCK_H - 24);
				cairo_fill(cr);
				set_look(cr, 0xffffff, 0x000000, look_dark ? .30 : .25);
				cairo_rectangle(cr, rx, 12, 1, DOCK_H - 24);
				cairo_fill(cr);
			} else {   /* The Mac's: one thin line, most of the Dock's height (dark; light in Dark) */
				set_look(cr, 0x000000, 0xffffff, look_dark ? .30 : .42);
				cairo_rectangle(cr, floor(rx), 6, 1, DOCK_H - 12);   /* (whole pixels: a plain fill) */
				cairo_fill(cr);
			}
		}
		/* Whole pixels (in twos when magnified), its foot where it was: a plain copy of
		 * a kept icon. (Pressed, darkened: drawn scaled, as before.) */
		int px = size[i] > ICON + .5 ? ICON + 2 * (int)lround((size[i] - ICON) / 2) : (int)lround(size[i]);
		cairo_surface_t *kept = it->icon && (int)i != pressed ? icon_kept(it->icon, cairo_get_target(cr), px) : NULL;
		if (kept) {
			cairo_set_source_surface(cr, kept, round(x[i] + (size[i] - px) / 2), round(y + size[i] - px));
			cairo_paint(cr);
			if ((int)i == drop_hi) {        /* it will take what's dragged over it (stacks.h) */
				cairo_set_source_rgba(cr, 0, 0, 0, .35);
				cairo_mask_surface(cr, kept, round(x[i] + (size[i] - px) / 2), round(y + size[i] - px));
			}
		} else if (it->icon) {
			double k = size[i] / ICON_SRC;
			cairo_save(cr);
			cairo_translate(cr, x[i], y);
			cairo_scale(cr, k, k);
			cairo_set_source_surface(cr, it->icon, 0, 0);
			cairo_pattern_set_filter(cairo_get_source(cr), size[i] > ICON + 0.5 ? CAIRO_FILTER_BILINEAR : CAIRO_FILTER_GOOD);
			cairo_paint(cr);
			if ((int)i == pressed || (int)i == drop_hi) {
				cairo_set_source_rgba(cr, 0, 0, 0, .35);
				cairo_mask_surface(cr, it->icon, 0, 0);
			}
			cairo_restore(cr);
		}
		badge_draw(cr, it, x[i], y, size[i]);   /* a program's count, as Mail's unread (badges.h) */
		if (item_running(it) && dock_classic) {
			/* A small triangle under an open program, pointing up at it. */
			double cx = x[i] + size[i] / 2.;
			cairo_move_to(cr, cx - 3.5, DOCK_H - 1.5);
			cairo_line_to(cr, cx + 3.5, DOCK_H - 1.5);
			cairo_line_to(cr, cx, DOCK_H - 5.5);
			cairo_close_path(cr);
			cairo_set_source_rgba(cr, 1, 1, 1, .85);
			cairo_fill(cr);
		} else if (item_running(it)) {
			/* Small, dark, low (light in Dark): the kept dot, on whole pixels. */
			cairo_set_source_surface(cr, dock_dot_pic(cairo_get_target(cr)), round(x[i] + size[i] / 2. - 2.5), round(DOCK_H - 2.75 - 2.5));
			cairo_paint(cr);
		}
	}
	if (n)
		stacks_draw_drop(cr, x, size);
	if (tag_item >= 0 && tag_item < (int)n) {
		Tag *t = tag_get(((Item *)items->pdata[tag_item])->name);
		if (!t->kept)
			tag_keep(t, cairo_get_target(cr));
		int tx, ty;
		tag_place(t, tag_item, x, size, &tx, &ty);
		cairo_set_source_surface(cr, t->kept, tx, ty);
		cairo_paint(cr);
	}
	return TRUE;
}

/* The item at x across the Dock window, as it's drawn now. */
static int item_at(double wx)
{
	guint n = items->len;
	double x[n ? n : 1], size[n ? n : 1], l, r, bx = wx - dock_bx;
	dock_geometry(x, size, &l, &r);
	for (guint i = 0; i < n; i++)
		if (bx >= x[i] - GAP / 2. && bx < x[i] + size[i] + GAP / 2.)
			return i;
	return -1;
}

static void show_tag(int i)
{
	if (i == tag_item)
		return;
	tag_item = i;
	shape_dock();           /* (only does anything when cut to shape) */
	redraw_dock();
}

static gboolean hop(gpointer u)
{
	(void)u;
	gboolean more = FALSE;
	for (guint i = 0; i < items->len; i++) {
		Item *it = items->pdata[i];
		if (it->hop > 0) {
			it->hop--;
			more |= it->hop > 0;
			redraw_dock();
		}
	}
	return more;
}

static void launchpad_hide(void);

static void launch(Item *it)
{
	if (!it->cmd)
		return;
	if (g_str_has_prefix(it->cmd, "g4-shell --open ")) {
		run(it->cmd);                   /* one of g4-shell's own (Launchpad): no hop */
		return;
	}
	run(it->cmd);
	it->hop = 54;                           /* (1.8 s, a hop every 0.45 s, at 30 a second) */
	g_timeout_add(33, hop, NULL);
}

static void click_item(Item *it)
{
	/* Anything else in the Dock clicked while Launchpad's up puts Launchpad away. */
	if (!it->cmd || !strstr(it->cmd, "--open launchpad"))
		launchpad_hide();
	if (it->stack) {
		stack_open(it);
		return;
	}
	if (!it->wins->len && it->bus && session_bus()) {
		/* Running with no window (it stays a while after its last): a new one from it,
		 * at once, rather than through its command, a second start that hands over. */
		g_dbus_connection_call(session_bus(), it->bus, it->path, "org.gtk.Application", "Activate",
				       g_variant_new("(a{sv})", NULL), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
		return;
	}
	if (!it->wins->len) {
		launch(it);
		return;
	}
	Window a = active_window();
	for (guint i = 0; i < it->wins->len; i++)
		if (g_array_index(it->wins, Window, i) == a) {
			/* Its window is at the front: the next one, or away. */
			if (it->wins->len > 1)
				activate(g_array_index(it->wins, Window, (i + 1) % it->wins->len));
			else
				minimise(a);
			return;
		}
	for (guint i = 0; i < it->wins->len; i++)
		activate(g_array_index(it->wins, Window, i));
}

/* Magnification eases in as the pointer arrives and out as it leaves. The Dock is
 * redrawn thirty times a second at most, as the compositor shows it: pointer motion
 * comes far faster, and each redraw is work for g4-shell, the X server and the
 * compositor. */
static guint mag_timer, motion_timer;
static double redrawn_at;

static void dock_frame(void)
{
	redrawn_at = g_get_monotonic_time() / 1e6;
	tag_item = hover;
	shape_dock();
	redraw_dock();
}

static gboolean mag_step(gpointer u)
{
	(void)u;
	double want = dock_px >= 0 ? 1 : 0;
	mag_amount += (want - mag_amount) * 0.58;
	if (fabs(want - mag_amount) < 0.02) mag_amount = want;
	dock_frame();
	if (mag_amount == want) { mag_timer = 0; return FALSE; }
	return TRUE;
}

static gboolean motion_step(gpointer u)
{
	(void)u;
	motion_timer = 0;
	if (!mag_timer)
		dock_frame();
	return FALSE;
}

/* The pointer, or something dragged, at x over the Dock: the icons magnified about it
 * (the same kept sizes either way), its name over the one under it. */
static void dock_follow(double ex)
{
	gboolean magnify = mag_px > ICON && !dock_still;
	if (magnify)
		dock_px = dock_last = ex - dock_bx;   /* (first: what's under it is then as it's drawn) */
	int i = item_at(ex);
	gboolean changed = i != hover;
	hover = i;
	if (changed && hardware_test)          /* (the tests: what's under the pointer, as drawn) */
		g_printerr("dock: over %s\n", i >= 0 && ((Item *)items->pdata[i])->name ? ((Item *)items->pdata[i])->name : "nothing");
	if (magnify) {
		if (!mag_timer && mag_amount < 1) mag_timer = g_timeout_add(33, mag_step, NULL);
		if (!mag_timer && !motion_timer) {
			double since = g_get_monotonic_time() / 1e6 - redrawn_at;
			if (since >= 1 / 30.0)
				dock_frame();
			else
				motion_timer = g_timeout_add(MAX(1, (int)((1 / 30.0 - since) * 1000)), motion_step, NULL);
		}
	} else if (changed) {
		show_tag(i);
	}
}

static gboolean on_dock_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)w; (void)u;
	dock_follow(e->x);
	return FALSE;
}

/* Gone from the Dock (the pointer, or a drag that left or was dropped). */
static void dock_unfollow(void)
{
	hover = -1;
	show_tag(-1);
	if (mag_px > ICON && dock_px >= 0) {
		/* Shrinks back about the last point (dock_last), not jumping to the middle. */
		dock_px = -1;
		if (!mag_timer) mag_timer = g_timeout_add(33, mag_step, NULL);
	}
}

static gboolean on_dock_leave(GtkWidget *w, GdkEventCrossing *e, gpointer u)
{
	(void)w; (void)u;
	if (e->detail == GDK_NOTIFY_INFERIOR) return FALSE;
	dock_unfollow();
	return FALSE;
}

static GtkWidget *menu_add(GtkWidget *menu, const char *label, GCallback cb, gpointer data);
static GtkWidget *menu_line(GtkWidget *menu);
static void style_menu(GtkWidget *menu);

/* A GTK program says where it is on the session bus (_GTK_UNIQUE_BUS_NAME and
 * _GTK_APPLICATION_OBJECT_PATH on its windows). Remembered while it runs, the Dock can
 * quit it properly, by its own Quit (app.quit), and keep its dot while it runs with no
 * window, as a Mac's programs do: G4 Linux's Calculator, Notes, Stickies and Text stay
 * five minutes after their last window closes. The dot goes when it leaves the bus. */
static void update_windows(void);
static void item_forget_bus(Item *it)
{
	if (it->watch)
		g_bus_unwatch_name(it->watch);
	it->watch = 0;
	g_clear_pointer(&it->bus, g_free);
	g_clear_pointer(&it->path, g_free);
}

static void item_bus_vanished(GDBusConnection *c, const char *name, gpointer u)
{
	(void)c; (void)name;
	item_forget_bus(u);
	update_windows();       /* (one not kept in the Dock goes from it now) */
	if (dock)
		gtk_widget_queue_draw(dock);
}

static void item_note_bus(Item *it, Window w)
{
	WinFacts *f = facts_for(w);
	if (!f->bus || !f->path || !g_strcmp0(f->bus, it->bus) || !session_bus())
		return;
	item_forget_bus(it);
	it->bus = g_strdup(f->bus);
	it->path = g_strdup(f->path);
	it->watch = g_bus_watch_name_on_connection(session_bus(), it->bus, G_BUS_NAME_WATCHER_FLAGS_NONE, NULL,
						   item_bus_vanished, it, NULL);
}

/* Its own Quit refused (no app.quit): its windows closed, as before. */
static void item_quit_done(GObject *c, GAsyncResult *r, gpointer wins)
{
	g_autoptr(GError) e = NULL;
	g_autoptr(GVariant) v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(c), r, &e);
	for (guint i = 0; !v && i < ((GArray *)wins)->len; i++)
		close_window(g_array_index((GArray *)wins, Window, i));
	g_array_unref(wins);
}

/* Quit a program: a GTK program by its own Quit, which ends it (closing its windows
 * may leave it running a while); any other by closing its windows. */
static void item_quit(Item *it)
{
	if (it->bus && session_bus()) {
		GArray *wins = g_array_copy(it->wins);
		g_dbus_connection_call(session_bus(), it->bus, it->path, "org.gtk.Actions", "Activate",
				       g_variant_new("(sava{sv})", "quit", NULL, NULL), NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
				       item_quit_done, wins);
		return;
	}
	for (guint i = 0; i < it->wins->len; i++)
		close_window(g_array_index(it->wins, Window, i));
}

static void on_activate_window(GtkMenuItem *m, gpointer w) { (void)m; activate(GPOINTER_TO_SIZE(w)); }
static void on_new_window(GtkMenuItem *m, Item *it) { (void)m; launch(it); }
static void on_quit_item(GtkMenuItem *m, Item *it)
{
	(void)m;
	item_quit(it);
}
static void on_empty_trash(GtkMenuItem *m, gpointer u) { (void)m; (void)u; run("gio trash --empty"); }

static void menu_over_dock(GtkMenu *menu, gint *x, gint *y, gboolean *push, gpointer data)
{
	Item *it = data;
	GtkRequisition r;
	gtk_widget_get_preferred_size(GTK_WIDGET(menu), NULL, &r);
	*x = MX + CLAMP((SW - dock_w) / 2 + it->x + ICON / 2 - r.width / 2, 4, SW - r.width - 4);
	*y = MY + SH - DOCK_H - DOCK_UP - (mag_px > ICON ? (int)((mag_px - ICON) * mag_amount) : 0) - r.height - 6;
	*push = FALSE;
}

static void item_menu(Item *it, GdkEventButton *e)
{
	GtkWidget *menu = gtk_menu_new();
	for (guint i = 0; i < it->wins->len; i++) {
		Window w = g_array_index(it->wins, Window, i);
		g_autofree char *t = window_title(w);
		GtkWidget *m = menu_add(menu, t, G_CALLBACK(on_activate_window), GSIZE_TO_POINTER(w));
		GtkWidget *l = gtk_bin_get_child(GTK_BIN(m));
		gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
		gtk_label_set_max_width_chars(GTK_LABEL(l), 34);
	}
	if (it->wins->len)
		menu_line(menu);
	if (it->trash)
		menu_add(menu, "Empty Trash", G_CALLBACK(on_empty_trash), NULL);
	if (it->stack)
		stack_menu(it, menu);
	if (it->cmd)
		menu_add(menu, it->wins->len ? "New Window" : "Open", G_CALLBACK(on_new_window), it);
	if (item_running(it))
		menu_add(menu, "Quit", G_CALLBACK(on_quit_item), it);
	style_menu(menu);
	G_GNUC_BEGIN_IGNORE_DEPRECATIONS
	gtk_menu_popup(GTK_MENU(menu), NULL, NULL, menu_over_dock, it, e->button, e->time);
	G_GNUC_END_IGNORE_DEPRECATIONS
}

static void dock_menu(GdkEventButton *e);

static gboolean on_dock_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	int i = item_at(e->x);
	if (e->type == GDK_BUTTON_PRESS && i < 0 && e->button == 3 && e->x >= dock_bx && e->x < dock_bx + dock_w) {
		dock_menu(e);                     /* (between the icons: the Dock's own menu) */
		return TRUE;
	}
	if (e->type != GDK_BUTTON_PRESS || i < 0)
		return FALSE;
	show_tag(-1);
	if (e->button == 3 || (e->state & GDK_CONTROL_MASK)) {
		item_menu(items->pdata[i], e);
	} else if (e->button == 1) {
		pressed = i;
		gtk_widget_queue_draw(dock);
	}
	return TRUE;
}
static gboolean on_dock_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	int i = item_at(e->x), was = pressed;
	pressed = -1;
	gtk_widget_queue_draw(dock);
	if (e->button == 1 && was >= 0 && i == was)
		click_item(items->pdata[i]);
	return TRUE;
}

static gboolean trash_full(void)
{
	g_autofree char *dir = g_build_filename(g_get_user_data_dir(), "Trash", "files", NULL);
	GDir *d = g_dir_open(dir, 0, NULL);
	gboolean full = d && g_dir_read_name(d);
	if (d)
		g_dir_close(d);
	return full;
}

/* Show the Trash full or empty, as it is. */
static void update_trash(void)
{
	static int was = -1;
	int full = trash_full();
	if (full == was || !items)
		return;
	was = full;
	for (guint i = 0; i < items->len; i++) {
		Item *it = items->pdata[i];
		cairo_surface_t *pic = it->trash ? icon_named(full ? "trash-full" : "trash") : NULL;
		if (pic) {
			if (it->icon)
				cairo_surface_destroy(it->icon);
			it->icon = pic;
		}
	}
	if (dock)
		gtk_widget_queue_draw(dock);
}

/* ------------------------------------------------------------- Menu bar -- */

static GtkWidget *bar, *app_item, *app_label, *clock_label, *window_menu, *battery_item, *wifi_item, *sound_item,
	*help_item, *help_area;
static char *help_status;       /* a help session's state, while one runs (g4-help-agent) */
static GtkWidget *battery_area, *battery_label, *wifi_area, *sound_area;
static gboolean bar_battery = TRUE, bar_percentage, bar_processor;   /* (the menu bar's options: load_menubar) */
static gboolean bar_bluetooth = TRUE;   /* Bluetooth's item, on a Mac with Bluetooth (bluetooth.h) */
static gboolean gm_programs_wanted;   /* (Programs in the menu bar: globalmenu.h) */
static void gm_rest(void);
static cairo_surface_t *bar_glass;
static gboolean bar_dark;
static double battery = -1, volume = -1;
static gboolean charging, muted;
static int wifi = -1;         /* -1 no card, 0 not connected, 1-3 bars */
static Window last_active;    /* the window that was in front */

static GtkWidget *menu_add(GtkWidget *menu, const char *label, GCallback cb, gpointer data)
{
	GtkWidget *m = gtk_menu_item_new_with_label(label);
	if (cb)
		g_signal_connect(m, "activate", cb, data);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), m);
	return m;
}
static GtkWidget *menu_line(GtkWidget *menu)
{
	GtkWidget *m = gtk_separator_menu_item_new();
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), m);
	return m;
}

/* An item with something dim at its right: its keys (as the Mac writes them, ⌥⌘⎋), or
 * a note ("1 update"). */
static GtkWidget *menu_add_keys(GtkWidget *menu, const char *label, const char *keys, GCallback cb, gpointer data)
{
	GtkWidget *m = gtk_menu_item_new(), *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
	GtkWidget *l = gtk_label_new(label), *k = gtk_label_new(keys);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(k), "g4-keys");
	gtk_box_pack_start(GTK_BOX(row), l, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(row), k, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(m), row);
	if (cb)
		g_signal_connect(m, "activate", cb, data);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), m);
	return m;
}

/* Rounded corners for a menu. With a compositor its own transparency does it. */
static void on_menu_size(GtkWidget *menu, GdkRectangle *a, gpointer u)
{
	(void)u;
	GtkWidget *top = gtk_widget_get_toplevel(menu);
	if (gtk_widget_get_realized(top) && !gdk_screen_is_composited(gtk_widget_get_screen(menu)))
		cut(gtk_widget_get_window(top), a->width, a->height, 7);
}
static void style_menu(GtkWidget *menu)
{
	gtk_menu_set_reserve_toggle_size(GTK_MENU(menu), FALSE);
	/* A window with transparency (32-bit), so that with the compositor running the
	 * rounded corners show what's behind them. GTK gives menus made before the
	 * compositor starts (the menu bar's, at login) an opaque one, which drew the
	 * corners black. (Without a compositor, on_menu_size cuts the corners instead.) */
	GdkVisual *rgba = gdk_screen_get_rgba_visual(gtk_widget_get_screen(menu));
	GtkWidget *top = gtk_widget_get_toplevel(menu);
	if (rgba && GTK_IS_WINDOW(top) && !gtk_widget_get_realized(top))
		gtk_widget_set_visual(top, rgba);
	g_signal_connect(menu, "size-allocate", G_CALLBACK(on_menu_size), NULL);
	gtk_widget_show_all(menu);
}

static void on_run(GtkMenuItem *m, const char *cmd) { (void)m; run(cmd); }

static gboolean confirm(const char *question, const char *detail, const char *yes)
{
	GtkWidget *d = gtk_message_dialog_new(NULL, 0, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s", question);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
	gtk_dialog_add_button(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL);
	GtkWidget *b = gtk_dialog_add_button(GTK_DIALOG(d), yes, GTK_RESPONSE_OK);
	gtk_style_context_add_class(gtk_widget_get_style_context(b), "suggested-action");
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	gtk_window_set_position(GTK_WINDOW(d), GTK_WIN_POS_CENTER);
	gtk_window_set_keep_above(GTK_WINDOW(d), TRUE);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(d), TRUE);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	return r == GTK_RESPONSE_OK;
}
static const char *machine_kind(void);
static char *about_label(void);
static void on_restart(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	g_autofree char *q = g_strdup_printf("Restart the %s now?", machine_kind());
	if (confirm(q, "Save your work first: programs that are open will close.", "Restart"))
		run("loginctl reboot");
}
static void on_shutdown(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	g_autofree char *q = g_strdup_printf("Shut down the %s now?", machine_kind());
	if (confirm(q, "Save your work first: programs that are open will close.", "Shut Down"))
		run("loginctl poweroff");
}
static void on_logout(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	if (confirm("Log out now?", "Save your work first: programs that are open will close.", "Log Out"))
		run("pkill -TERM -u \"$(id -u)\" -x g4-wm");
}

/* ---- About This PowerBook ---- */

static char *command_output(const char *cmd)
{
	char *out = NULL;
	char *argv[] = {"/bin/sh", "-c", (char *)cmd, NULL};
	g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL, NULL, NULL);
	if (!out)
		return g_strdup("");
	return g_strstrip(out);
}

/* "G4 Linux 2026.12.2, update 1": the release, and the update Software Update last
 * installed (none on a fresh CD). Shown wherever the system's version is. */
static char *os_version(void)
{
	return command_output("/usr/libexec/g4linux/fetch-info system || "
			      "(. /etc/os-release; echo \"$PRETTY_NAME\")");
}

static void about_row(GtkWidget *grid, int row, const char *key, const char *value)
{
	GtkWidget *k = gtk_label_new(key), *v = gtk_label_new(value);
	gtk_label_set_xalign(GTK_LABEL(k), 1);
	gtk_label_set_xalign(GTK_LABEL(v), 0);
	gtk_label_set_selectable(GTK_LABEL(v), TRUE);
	gtk_widget_set_can_focus(v, FALSE);
	gtk_style_context_add_class(gtk_widget_get_style_context(k), "g4-key");
	gtk_grid_attach(GTK_GRID(grid), k, 0, row, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), v, 1, row, 1, 1);
}

static void on_more_info(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	/* System Information; fastfetch in a Terminal where it isn't installed (held open,
	 * quietly: g4-terminal has no "the child process exited" bar). */
	g_autofree char *title = about_label(), *quoted = g_shell_quote(title);
	g_autofree char *cmd = g_strdup_printf("g4-sysinfo || g4-terminal --title=%s --geometry=98x26 --hold -x fastfetch", quoted);
	run(cmd);
}

/* Which G4 this is, from Open Firmware and models.txt. */
typedef struct { char *id, *icon, *name, *detail; } Machine;
static Machine machine;

static void find_machine(void)
{
	g_autofree char *id = NULL, *table = NULL;
	if (hardware_test)
		id = g_strdup("PowerBook6,2");          /* the preview shows the 12-inch */
	else if (g_file_get_contents("/proc/device-tree/model", &id, NULL, NULL))
		g_strstrip(id);
	machine.id = g_strdup(id ? id : "");
	if (g_file_get_contents(DATA "/models.txt", &table, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(table, "\n", -1);
		for (char **l = lines; *l && !machine.name; l++) {
			g_auto(GStrv) f = g_strsplit(*l, "|", 4);
			if (g_strv_length(f) == 4 && !strcmp(f[0], machine.id)) {
				machine.icon = g_strdup(f[1]);
				machine.name = g_strdup(f[2]);
				machine.detail = g_strdup(f[3]);
			}
		}
	}
	if (!machine.name) {
		machine.icon = g_strdup("computer");
		machine.name = g_strdup("G4 Linux");
		machine.detail = g_strdup(machine.id);
	}
	/* The 12- and 14-inch iBook G4 share their model names: the panel's own
	 * size tells them apart (about 246 mm across, or 285). */
	if (g_str_has_prefix(machine.name, "iBook")) {
		GdkMonitor *mon = gdk_display_get_monitor(gdk_display_get_default(), 0);
		int mm = mon ? gdk_monitor_get_width_mm(mon) : 0;
		if (mm > 0) {
			gboolean big = mm > 265;
			char *detail = g_strdup_printf("%s, %s", big ? "14-inch" : "12-inch", machine.detail);
			g_free(machine.detail);
			machine.detail = detail;
			g_free(machine.icon);
			machine.icon = g_strdup(big ? "ibook-g4-14" : "ibook-g4-12");
		}
	}
}

/* "PowerBook", "iBook", "iMac", "eMac", "Power Mac", "Cube", "Mac mini", "Xserve": what to
 * call this Mac in a sentence, from models.txt's name less its G4 (the Cube before the
 * Power Mac it's named after); "Mac" for one models.txt doesn't know. The installer and the
 * Setup Assistant say it the same way (apps/setup's sui_machine). */
static const char *machine_kind(void)
{
	static const char *const kinds[][2] = {
		{"PowerBook", "PowerBook"}, {"iBook", "iBook"}, {"iMac", "iMac"}, {"eMac", "eMac"},
		{"Power Mac G4 Cube", "Cube"}, {"Power Mac", "Power Mac"}, {"Mac mini", "Mac mini"}, {"Xserve", "Xserve"},
	};
	for (guint i = 0; machine.name && i < G_N_ELEMENTS(kinds); i++)
		if (g_str_has_prefix(machine.name, kinds[i][0]))
			return kinds[i][1];
	return "Mac";
}

/* "About This PowerBook", "About This iMac", "About This Mac" */
static char *about_label(void)
{
	return g_strdup_printf("About This %s", machine_kind());
}

static GtkWidget *machine_picture(void)
{
	g_autofree char *file = g_strdup_printf(DATA "/icons/models/%s.png", machine.icon);
	GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(file, 168, 168, TRUE, NULL);
	/* No picture of this model: a PowerBook for a laptop; a desktop Mac (the Mac mini)
	 * gets the icon theme's computer below. */
	if (!p && !g_str_has_prefix(machine.id ? machine.id : "", "PowerMac"))
		p = gdk_pixbuf_new_from_file_at_scale(DATA "/icons/powerbook.png", 168, 168, TRUE, NULL);
	/* No picture of this model: a laptop from the icon theme (a monitor, "computer",
	 * looks wrong for a PowerBook); a desktop's is the computer below. */
	if (!p && !g_str_has_prefix(machine.id ? machine.id : "", "PowerMac"))
		p = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), "computer-laptop", 168, 0, NULL);
	if (!p)
		p = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), "computer", 128, 0, NULL);
	GtkWidget *img = p ? gtk_image_new_from_pixbuf(p) : gtk_image_new();
	if (p)
		g_object_unref(p);
	return img;
}

static void about(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	static GtkWidget *win;
	if (win) {
		gtk_window_present(GTK_WINDOW(win));
		return;
	}
	g_autofree char *title = about_label();
	win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(win), title);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(win), TRUE);
	gtk_window_set_resizable(GTK_WINDOW(win), FALSE);
	gtk_window_set_position(GTK_WINDOW(win), GTK_WIN_POS_CENTER);
	gtk_window_set_type_hint(GTK_WINDOW(win), GDK_WINDOW_TYPE_HINT_DIALOG);
	gtk_style_context_add_class(gtk_widget_get_style_context(win), "g4-about");
	g_signal_connect(win, "destroy", G_CALLBACK(gtk_widget_destroyed), &win);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_set_border_width(GTK_CONTAINER(box), 24);
	gtk_container_add(GTK_CONTAINER(win), box);
	gtk_box_pack_start(GTK_BOX(box), machine_picture(), FALSE, FALSE, 0);

	GtkWidget *name = gtk_label_new(NULL), *sub = gtk_label_new(machine.detail);
	g_autofree char *markup = g_markup_printf_escaped("<span size='21000' weight='600'>%s</span>", machine.name);
	gtk_label_set_markup(GTK_LABEL(name), markup);
	gtk_style_context_add_class(gtk_widget_get_style_context(sub), "g4-key");
	gtk_box_pack_start(GTK_BOX(box), name, FALSE, FALSE, 8);
	gtk_box_pack_start(GTK_BOX(box), sub, FALSE, FALSE, 0);

	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 5);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
	gtk_widget_set_halign(grid, GTK_ALIGN_CENTER);
	/* In the preview (emulation on the iMac) the hardware's are sample values. */
	g_autofree char *cpu = hardware_test ? g_strdup("PowerPC G4, 1 GHz + AltiVec")
		: command_output("/usr/libexec/g4linux/fetch-info cpu");
	g_autofree char *mem = hardware_test ? g_strdup("1.25 GB")
		: command_output("awk '/^MemTotal/ { g = $2 / 1048576; printf \"%.2f GB\", int(g * 4 + .9) / 4 }' /proc/meminfo");
	g_autofree char *gpu = hardware_test ? g_strdup("NVIDIA GeForce FX Go5200, 64 MB")
		: command_output("lspci 2>/dev/null | sed -n 's/.*VGA compatible controller: //p' | head -1 | cut -c1-46");
	g_autofree char *os = os_version();
	g_autofree char *kern = command_output(hardware_test ? "echo \"Linux $(cat " DATA "/preview-kernel 2>/dev/null || ls /lib/modules | head -1)\"" : "uname -sr");
	about_row(grid, 0, "Processor", cpu);
	about_row(grid, 1, "Memory", mem);
	if (*gpu)
		about_row(grid, 2, "Graphics", gpu);
	about_row(grid, 3, "System", os);
	about_row(grid, 4, "Kernel", kern);
	about_row(grid, 5, "Orchestrated by", "Dylan Davies with Claude, in Aotearoa New Zealand");
	gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 18);
	GtkWidget *more = gtk_button_new_with_label("More Info…");
	gtk_widget_set_halign(more, GTK_ALIGN_CENTER);
	g_signal_connect(more, "clicked", G_CALLBACK(on_more_info), NULL);
	gtk_box_pack_start(GTK_BOX(box), more, FALSE, FALSE, 0);
	gtk_widget_show_all(win);
	gtk_widget_grab_focus(more);
}

/* ---- Choosing the wallpaper ---- */

static void set_wallpaper(const char *file, gboolean remember);
/* "10.5-Leopard.jpg" -> "10.5 Leopard" */
static char *picture_name(const char *file)
{
	g_autofree char *base = g_path_get_basename(file);
	char *dot = strrchr(base, '.');
	if (dot)
		*dot = 0;
	gboolean first = TRUE;
	for (char *c = base; *c; c++) {
		if (*c == '-' || *c == '_') {
			*c = ' ';
			first = TRUE;
		} else {
			if (first)
				*c = g_ascii_toupper(*c);
			first = FALSE;
		}
	}
	return g_steal_pointer(&base);
}

#define THUMB_W 148
#define THUMB_H 111

/* A small picture of a wallpaper, with rounded corners: made when the system
 * was built, or now for a person's own. */
static GtkWidget *thumbnail(const char *file)
{
	g_autofree char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
	g_autofree char *small = g_build_filename(dir, "thumbs", base, NULL);
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file(small, NULL);
	if (!p)
		p = gdk_pixbuf_new_from_file_at_scale(file, THUMB_W, THUMB_H, TRUE, NULL);
	cairo_surface_t *c = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, THUMB_W, THUMB_H);
	cairo_t *cr = cairo_create(c);
	rounded(cr, 0, 0, THUMB_W, THUMB_H, 7);
	cairo_clip(cr);
	set_look(cr, 0xccccd1, 0x3d3d40, 1);
	cairo_paint(cr);
	if (p) {
		gdk_cairo_set_source_pixbuf(cr, p, (THUMB_W - gdk_pixbuf_get_width(p)) / 2, (THUMB_H - gdk_pixbuf_get_height(p)) / 2);
		cairo_paint(cr);
	}
	cairo_destroy(cr);
	GtkWidget *image = gtk_image_new_from_surface(c);
	cairo_surface_destroy(c);
	return image;
}

static int by_version(gconstpointer a, gconstpointer b) { return strverscmp(*(char **)a, *(char **)b); }

/* Every wallpaper there is: the system's, then the person's own. */
static GPtrArray *all_wallpapers(void)
{
	GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
	g_autofree char *own = g_build_filename(g_get_home_dir(), "Pictures", "Wallpapers", NULL);
	/* Wallpapers the system keeps out of the chooser (a personal build shows
	 * the Mac's instead of G4 Linux's abstract ones): one file name a line. */
	g_autofree char *hide_text = NULL;
	g_auto(GStrv) hidden = g_file_get_contents(DATA "/wallpapers/hidden.list", &hide_text, NULL, NULL)
		? g_strsplit(hide_text, "\n", -1) : NULL;
	const char *dirs[] = {DATA "/wallpapers", own};
	for (int d = 0; d < 2; d++) {
		GDir *dir = g_dir_open(dirs[d], 0, NULL);
		const char *n;
		guint from = files->len;
		while (dir && (n = g_dir_read_name(dir))) {
			if (!(g_str_has_suffix(n, ".jpg") || g_str_has_suffix(n, ".png") || g_str_has_suffix(n, ".jpeg")) ||
			    (d == 0 && hidden && g_strv_contains((const char *const *)hidden, n)))
				continue;
			char *path = g_build_filename(dirs[d], n, NULL);
			/* (a system picture's old name, a link to it: listed once, by its own name) */
			if (d == 0 && g_file_test(path, G_FILE_TEST_IS_SYMLINK))
				g_free(path);
			else
				g_ptr_array_add(files, path);
		}
		if (dir)
			g_dir_close(dir);
		if (files->len > from)
			qsort(files->pdata + from, files->len - from, sizeof(gpointer), by_version);
	}
	return files;
}

static void on_pick(GtkFlowBox *f, GtkFlowBoxChild *c, gpointer u)
{
	(void)f; (void)u;
	const char *file = g_object_get_data(G_OBJECT(c), "file");
	if (file && g_strcmp0(file, wall_file))
		set_wallpaper(file, TRUE);
}

static GtkWidget *add_tile(GtkWidget *flow, const char *file)
{
	g_autofree char *name = picture_name(file);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4), *label = gtk_label_new(name);
	gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(label), 18);
	gtk_box_pack_start(GTK_BOX(box), thumbnail(file), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
	GtkWidget *child = gtk_flow_box_child_new();
	gtk_container_add(GTK_CONTAINER(child), box);
	g_object_set_data_full(G_OBJECT(child), "file", g_strdup(file), g_free);
	gtk_container_add(GTK_CONTAINER(flow), child);
	if (!g_strcmp0(file, wall_file))
		gtk_flow_box_select_child(GTK_FLOW_BOX(flow), GTK_FLOW_BOX_CHILD(child));
	return child;
}

static void wallpapers(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	static GtkWidget *win;
	if (win) {
		gtk_window_present(GTK_WINDOW(win));
		return;
	}
	win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(win), "Wallpaper");
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(win), TRUE);
	gtk_window_set_default_size(GTK_WINDOW(win), 4 * (THUMB_W + 26) + 34, 486);
	gtk_window_set_position(GTK_WINDOW(win), GTK_WIN_POS_CENTER);
	gtk_style_context_add_class(gtk_widget_get_style_context(win), "g4-walls");
	g_signal_connect(win, "destroy", G_CALLBACK(gtk_widget_destroyed), &win);
	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL), *flow = gtk_flow_box_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(flow), TRUE);
	gtk_flow_box_set_activate_on_single_click(GTK_FLOW_BOX(flow), TRUE);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(flow), 5);
	gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(flow), 2);
	g_signal_connect(flow, "child-activated", G_CALLBACK(on_pick), NULL);
	gtk_container_add(GTK_CONTAINER(scroll), flow);
	gtk_container_set_focus_vadjustment(GTK_CONTAINER(flow), gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll)));
	gtk_box_pack_start(GTK_BOX(outer), scroll, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(win), outer);
	g_autoptr(GPtrArray) files = all_wallpapers();
	GtkWidget *now = NULL;
	for (guint i = 0; i < files->len; i++) {
		GtkWidget *tile = add_tile(flow, files->pdata[i]);
		if (!g_strcmp0(files->pdata[i], wall_file))
			now = tile;
	}

	gtk_widget_show_all(win);
	if (now) {
		gtk_flow_box_select_child(GTK_FLOW_BOX(flow), GTK_FLOW_BOX_CHILD(now));
		gtk_widget_grab_focus(now);
	} else {
		gtk_flow_box_unselect_all(GTK_FLOW_BOX(flow));
	}
}

/* ---- Wi-Fi: the networks iwd sees, joined from the menu bar ----
 * iwd's D-Bus API (net.connman.iwd): the station's networks, strongest first;
 * Network.Connect to join; and an agent of ours that iwd asks for passwords.
 * G4_IWD_BUS=session talks to a stand-in iwd on the session bus (tests). */
#define IWD "net.connman.iwd"
#define AGENT_PATH "/org/g4linux/WifiAgent"
static GDBusConnection *iwd_bus;

static GDBusConnection *iwd_connection(void)
{
	if (!iwd_bus)
		iwd_bus = g_bus_get_sync(g_strcmp0(g_getenv("G4_IWD_BUS"), "session") ? G_BUS_TYPE_SYSTEM : G_BUS_TYPE_SESSION, NULL, NULL);
	return iwd_bus;
}

static void notice(const char *title, const char *detail)
{
	GtkWidget *d = gtk_message_dialog_new(NULL, 0, GTK_MESSAGE_INFO, GTK_BUTTONS_OK, "%s", title);
	if (detail)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
	gtk_window_set_position(GTK_WINDOW(d), GTK_WIN_POS_CENTER);
	gtk_window_set_keep_above(GTK_WINDOW(d), TRUE);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(d), TRUE);
	g_signal_connect(d, "response", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_widget_show_all(d);
}

typedef struct { char *path, *name, *type; gboolean connected; int signal; } Net;
static void net_free(Net *n)
{
	g_free(n->path);
	g_free(n->name);
	g_free(n->type);
	g_free(n);
}

/* The station (the Wi-Fi card iwd drives) and the networks it sees, strongest first. */
static GPtrArray *wifi_networks(char **station_out)
{
	GPtrArray *nets = g_ptr_array_new_with_free_func((GDestroyNotify)net_free);
	GDBusConnection *c = iwd_connection();
	if (!c)
		return nets;
	g_autoptr(GVariant) objs = g_dbus_connection_call_sync(c, IWD, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
							       NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"), G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
	if (!objs)
		return nets;
	g_autoptr(GVariant) dict = g_variant_get_child_value(objs, 0);
	g_autofree char *station = NULL;
	GVariantIter it;
	const char *path;
	GVariant *ifaces;
	g_variant_iter_init(&it, dict);
	while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
		g_autoptr(GVariant) st = g_variant_lookup_value(ifaces, "net.connman.iwd.Station", G_VARIANT_TYPE("a{sv}"));
		if (st && !station)
			station = g_strdup(path);
		g_variant_unref(ifaces);
	}
	if (!station)
		return nets;
	g_autoptr(GVariant) ordered = g_dbus_connection_call_sync(c, IWD, station, "net.connman.iwd.Station", "GetOrderedNetworks",
								  NULL, G_VARIANT_TYPE("(a(on))"), G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
	if (ordered) {
		g_autoptr(GVariant) list = g_variant_get_child_value(ordered, 0);
		GVariantIter li;
		const char *np;
		gint16 signal;
		g_variant_iter_init(&li, list);
		while (g_variant_iter_next(&li, "(&on)", &np, &signal)) {
			g_autoptr(GVariant) ifs = g_variant_lookup_value(dict, np, G_VARIANT_TYPE("a{sa{sv}}"));
			g_autoptr(GVariant) props = ifs ? g_variant_lookup_value(ifs, "net.connman.iwd.Network", G_VARIANT_TYPE("a{sv}")) : NULL;
			if (!props)
				continue;
			Net *n = g_new0(Net, 1);
			n->path = g_strdup(np);
			n->signal = signal;
			if (!g_variant_lookup(props, "Name", "s", &n->name))
				n->name = g_strdup("(no name)");
			if (!g_variant_lookup(props, "Type", "s", &n->type))
				n->type = g_strdup("psk");
			g_variant_lookup(props, "Connected", "b", &n->connected);
			g_ptr_array_add(nets, n);
		}
	}
	if (station_out)
		*station_out = g_steal_pointer(&station);
	return nets;
}

static void on_joined(GObject *src, GAsyncResult *res, gpointer name)
{
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (err) {
		g_autofree char *remote = g_dbus_error_get_remote_error(err);
		/* Cancelled at the password, or replaced by another join: nothing to say. */
		if (g_strcmp0(remote, "net.connman.iwd.Aborted") && g_strcmp0(remote, "net.connman.iwd.Agent.Error.Canceled")
		    && g_strcmp0(remote, "net.connman.iwd.InProgress")) {
			g_autofree char *title = g_strdup_printf("Couldn't join “%s”", (char *)name);
			notice(title, !g_strcmp0(remote, "net.connman.iwd.Failed") || !g_strcmp0(remote, "net.connman.iwd.InvalidFormat")
				? "Check the password and try again." : "The network didn't answer. Move closer to it, or try again.");
		}
	}
	g_free(name);
}

static void on_join(GtkMenuItem *m, gpointer u)
{
	(void)u;
	const char *path = g_object_get_data(G_OBJECT(m), "path");
	const char *name = g_object_get_data(G_OBJECT(m), "name");
	if (!path || !iwd_connection())
		return;
	g_dbus_connection_call(iwd_connection(), IWD, path, "net.connman.iwd.Network", "Connect", NULL, NULL,
			       G_DBUS_CALL_FLAGS_NONE, 120000, NULL, on_joined, g_strdup(name));
}

/* ---- The agent: iwd asks it for a network's password ---- */
static GDBusMethodInvocation *asking;
static GtkWidget *ask_win, *ask_entry;

static void ask_answer(gboolean join)
{
	GDBusMethodInvocation *inv = g_steal_pointer(&asking);
	if (inv) {
		if (join)
			g_dbus_method_invocation_return_value(inv, g_variant_new("(s)", gtk_entry_get_text(GTK_ENTRY(ask_entry))));
		else
			g_dbus_method_invocation_return_dbus_error(inv, "net.connman.iwd.Agent.Error.Canceled", "Cancelled");
	}
	if (ask_win)
		gtk_widget_destroy(ask_win);
}
static void on_ask_join(GtkWidget *w, gpointer u) { (void)w; (void)u; ask_answer(TRUE); }
static void on_ask_cancel(GtkWidget *w, gpointer u) { (void)w; (void)u; ask_answer(FALSE); }
static void on_ask_closed(GtkWidget *w, gpointer u) { (void)w; (void)u; ask_win = NULL; ask_answer(FALSE); }
static void on_ask_show(GtkToggleButton *b, gpointer u) { (void)u; gtk_entry_set_visibility(GTK_ENTRY(ask_entry), gtk_toggle_button_get_active(b)); }

static void ask_password(GDBusMethodInvocation *inv, const char *network)
{
	if (asking)
		ask_answer(FALSE);        /* one question at a time */
	asking = inv;
	g_autoptr(GVariant) v = g_dbus_connection_call_sync(iwd_connection(), IWD, network, "org.freedesktop.DBus.Properties", "Get",
							    g_variant_new("(ss)", "net.connman.iwd.Network", "Name"),
							    G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
	g_autoptr(GVariant) inner = v ? g_variant_get_child_value(v, 0) : NULL;
	g_autoptr(GVariant) name = inner ? g_variant_get_variant(inner) : NULL;

	ask_win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(ask_win), "Wi-Fi");
	gtk_window_set_resizable(GTK_WINDOW(ask_win), FALSE);
	gtk_window_set_position(GTK_WINDOW(ask_win), GTK_WIN_POS_CENTER);
	gtk_window_set_keep_above(GTK_WINDOW(ask_win), TRUE);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(ask_win), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(ask_win), "g4-about");
	g_signal_connect(ask_win, "destroy", G_CALLBACK(on_ask_closed), NULL);

	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16), *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(row), 20);
	gtk_container_add(GTK_CONTAINER(ask_win), row);
	GtkWidget *img = gtk_image_new_from_icon_name("network-wireless", GTK_ICON_SIZE_DIALOG);
	gtk_widget_set_valign(img, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(row), img, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), col, TRUE, TRUE, 0);
	g_autofree char *title = g_strdup_printf("The Wi-Fi network “%s” needs a password.",
						 name && g_variant_is_of_type(name, G_VARIANT_TYPE_STRING) ? g_variant_get_string(name, NULL) : "");
	GtkWidget *t = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_label_set_line_wrap(GTK_LABEL(t), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(t), 40);
	gtk_style_context_add_class(gtk_widget_get_style_context(t), "g4-update-title");
	gtk_box_pack_start(GTK_BOX(col), t, FALSE, FALSE, 0);
	ask_entry = gtk_entry_new();
	gtk_entry_set_visibility(GTK_ENTRY(ask_entry), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(ask_entry), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_placeholder_text(GTK_ENTRY(ask_entry), "Password");
	gtk_entry_set_width_chars(GTK_ENTRY(ask_entry), 32);
	g_signal_connect(ask_entry, "activate", G_CALLBACK(on_ask_join), NULL);
	gtk_box_pack_start(GTK_BOX(col), ask_entry, FALSE, FALSE, 0);
	GtkWidget *show = gtk_check_button_new_with_label("Show password");
	g_signal_connect(show, "toggled", G_CALLBACK(on_ask_show), NULL);
	gtk_box_pack_start(GTK_BOX(col), show, FALSE, FALSE, 0);
	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_halign(buttons, GTK_ALIGN_END);
	gtk_widget_set_margin_top(buttons, 8);
	GtkWidget *cancel = gtk_button_new_with_label("Cancel"), *join = gtk_button_new_with_label("Join");
	gtk_style_context_add_class(gtk_widget_get_style_context(join), "suggested-action");
	g_signal_connect(cancel, "clicked", G_CALLBACK(on_ask_cancel), NULL);
	g_signal_connect(join, "clicked", G_CALLBACK(on_ask_join), NULL);
	gtk_box_pack_start(GTK_BOX(buttons), cancel, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(buttons), join, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), buttons, FALSE, FALSE, 0);
	gtk_widget_show_all(ask_win);
	gtk_window_present(GTK_WINDOW(ask_win));
	gtk_widget_grab_focus(ask_entry);
}

static void on_agent_call(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *method,
			  GVariant *args, GDBusMethodInvocation *inv, gpointer u)
{
	(void)c; (void)sender; (void)path; (void)iface; (void)u;
	if (!strcmp(method, "RequestPassphrase")) {
		const char *network;
		g_variant_get(args, "(&o)", &network);
		ask_password(inv, network);
	} else if (!strcmp(method, "Cancel")) {
		if (ask_win)
			gtk_widget_destroy(ask_win);       /* iwd gave up waiting */
		g_dbus_method_invocation_return_value(inv, NULL);
	} else if (!strcmp(method, "Release")) {
		g_dbus_method_invocation_return_value(inv, NULL);
	} else {
		/* Enterprise (802.1X) networks: iwctl in Terminal handles those. */
		g_dbus_method_invocation_return_dbus_error(inv, "net.connman.iwd.Agent.Error.Canceled", "Not supported here");
	}
}

static const char agent_xml[] =
	"<node><interface name='net.connman.iwd.Agent'>"
	"<method name='Release'/>"
	"<method name='RequestPassphrase'><arg type='o' direction='in'/><arg type='s' direction='out'/></method>"
	"<method name='RequestPrivateKeyPassphrase'><arg type='o' direction='in'/><arg type='s' direction='out'/></method>"
	"<method name='RequestUserNameAndPassword'><arg type='o' direction='in'/><arg type='s' direction='out'/><arg type='s' direction='out'/></method>"
	"<method name='RequestUserPassword'><arg type='o' direction='in'/><arg type='s' direction='in'/><arg type='s' direction='out'/></method>"
	"<method name='Cancel'><arg type='s' direction='in'/></method>"
	"</interface></node>";

/* Whenever iwd starts (or is there already), hand it our agent. */
static void on_iwd_appeared(GDBusConnection *c, const char *name, const char *owner, gpointer u)
{
	(void)name; (void)owner; (void)u;
	static guint registered;
	if (!registered) {
		static const GDBusInterfaceVTable vtable = {on_agent_call, NULL, NULL, {0}};
		GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(agent_xml, NULL);
		if (info) {
			registered = g_dbus_connection_register_object(c, AGENT_PATH, info->interfaces[0], &vtable, NULL, NULL, NULL);
			g_dbus_node_info_unref(info);
		}
	}
	g_dbus_connection_call(c, IWD, "/net/connman/iwd", "net.connman.iwd.AgentManager", "RegisterAgent",
			       g_variant_new("(o)", AGENT_PATH), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

static void wifi_start(void)
{
	GDBusConnection *c = iwd_connection();
	if (c)
		g_bus_watch_name_on_connection(c, IWD, G_BUS_NAME_WATCHER_FLAGS_NONE, on_iwd_appeared, NULL, NULL, NULL);
}

/* ---- Wi-Fi Settings: a window, not iwctl in Terminal ----
 * Wi-Fi on or off (iwd's Device.Powered); the networks this Mac has joined (iwd's
 * KnownNetworks), each to join by itself or forget; Join Other Network… for a hidden
 * one (Station.ConnectHiddenNetwork: the agent above asks its password); and
 * Advanced… (iwctl in Terminal) for what this doesn't cover, such as 802.1X. */
static GtkWidget *ws_win, *ws_list, *ws_power;
static char *ws_device;

/* iwd's objects: { path: { interface: { property: value } } }, or NULL. */
static GVariant *iwd_managed(void)
{
	GDBusConnection *c = iwd_connection();
	if (!c)
		return NULL;
	g_autoptr(GVariant) objs = g_dbus_connection_call_sync(c, IWD, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
							       NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"), G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
	return objs ? g_variant_get_child_value(objs, 0) : NULL;
}

/* The first object with the interface, and (if asked) its properties. */
static char *iwd_first(GVariant *dict, const char *iface, GVariant **props)
{
	GVariantIter it;
	const char *path;
	GVariant *ifaces;
	g_variant_iter_init(&it, dict);
	while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
		GVariant *p = g_variant_lookup_value(ifaces, iface, G_VARIANT_TYPE("a{sv}"));
		g_variant_unref(ifaces);
		if (p) {
			if (props)
				*props = p;
			else
				g_variant_unref(p);
			return g_strdup(path);
		}
	}
	return NULL;
}

typedef struct { char *path, *name, *type, *last; gboolean autoconnect; } WifiKnown;
static void wifi_known_free(WifiKnown *k)
{
	g_free(k->path);
	g_free(k->name);
	g_free(k->type);
	g_free(k->last);
	g_free(k);
}
static gint wifi_known_newest_first(gconstpointer a, gconstpointer b)
{
	return g_strcmp0((*(WifiKnown **)b)->last, (*(WifiKnown **)a)->last);
}

static void ws_set(const char *path, const char *iface, const char *prop, gboolean value)
{
	if (path && iwd_connection())
		g_dbus_connection_call(iwd_connection(), IWD, path, "org.freedesktop.DBus.Properties", "Set",
				       g_variant_new("(ssv)", iface, prop, g_variant_new_boolean(value)),
				       NULL, G_DBUS_CALL_FLAGS_NONE, 10000, NULL, NULL, NULL);
}

static gboolean on_ws_power(GtkSwitch *s, gboolean state, gpointer u)
{
	(void)s; (void)u;
	ws_set(ws_device, "net.connman.iwd.Device", "Powered", state);
	return FALSE;
}

static void on_ws_auto(GtkToggleButton *b, gpointer u)
{
	(void)u;
	ws_set(g_object_get_data(G_OBJECT(b), "path"), "net.connman.iwd.KnownNetwork", "AutoConnect",
	       gtk_toggle_button_get_active(b));
}

static void ws_fill(void);
static void on_ws_forgotten(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	ws_fill();
}

static void on_ws_forget(GtkButton *b, gpointer u)
{
	(void)u;
	const char *path = g_object_get_data(G_OBJECT(b), "path");
	const char *name = g_object_get_data(G_OBJECT(b), "name");
	g_autofree char *q = g_strdup_printf("Forget the Wi-Fi network “%s”?", name ? name : "");
	if (!path || !confirm(q, "This Mac won't join it by itself any more, and you'll need its password to join it again.", "Forget"))
		return;
	g_dbus_connection_call(iwd_connection(), IWD, path, "net.connman.iwd.KnownNetwork", "Forget", NULL, NULL,
			       G_DBUS_CALL_FLAGS_NONE, 10000, NULL, on_ws_forgotten, NULL);
}

static void ws_fill(void)
{
	if (!ws_win)
		return;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(ws_list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_autoptr(GVariant) dict = iwd_managed();
	g_clear_pointer(&ws_device, g_free);
	gboolean powered = FALSE;
	g_autoptr(GPtrArray) known = g_ptr_array_new_with_free_func((GDestroyNotify)wifi_known_free);
	if (dict) {
		GVariant *dp = NULL;
		ws_device = iwd_first(dict, "net.connman.iwd.Device", &dp);
		if (dp) {
			g_variant_lookup(dp, "Powered", "b", &powered);
			g_variant_unref(dp);
		}
		GVariantIter it;
		const char *path;
		GVariant *ifaces;
		g_variant_iter_init(&it, dict);
		while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
			g_autoptr(GVariant) p = g_variant_lookup_value(ifaces, "net.connman.iwd.KnownNetwork", G_VARIANT_TYPE("a{sv}"));
			g_variant_unref(ifaces);
			if (!p)
				continue;
			WifiKnown *k = g_new0(WifiKnown, 1);
			k->path = g_strdup(path);
			if (!g_variant_lookup(p, "Name", "s", &k->name))
				k->name = g_strdup("(no name)");
			if (!g_variant_lookup(p, "Type", "s", &k->type))
				k->type = g_strdup("psk");
			g_variant_lookup(p, "LastConnectedTime", "s", &k->last);
			k->autoconnect = TRUE;
			g_variant_lookup(p, "AutoConnect", "b", &k->autoconnect);
			g_ptr_array_add(known, k);
		}
	}
	g_ptr_array_sort(known, wifi_known_newest_first);

	g_signal_handlers_block_by_func(ws_power, on_ws_power, NULL);
	gtk_switch_set_active(GTK_SWITCH(ws_power), powered);
	g_signal_handlers_unblock_by_func(ws_power, on_ws_power, NULL);
	gtk_widget_set_sensitive(ws_power, ws_device != NULL);

	if (!known->len) {
		GtkWidget *l = gtk_label_new(ws_device ? "No networks yet: choose one from the Wi-Fi menu in the menu bar, and this Mac remembers it."
						       : "This Mac has no Wi-Fi card that iwd can use.");
		gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
		gtk_label_set_max_width_chars(GTK_LABEL(l), 44);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
		gtk_box_pack_start(GTK_BOX(ws_list), l, FALSE, FALSE, 6);
	}
	for (guint i = 0; i < known->len; i++) {
		WifiKnown *k = known->pdata[i];
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
		g_autofree char *label = g_strdup_printf("%s%s", k->name, !strcmp(k->type, "open") ? "  (open)" : "");
		GtkWidget *name = gtk_label_new(label);
		gtk_label_set_xalign(GTK_LABEL(name), 0);
		gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
		gtk_box_pack_start(GTK_BOX(row), name, TRUE, TRUE, 0);
		GtkWidget *autoj = gtk_check_button_new_with_label("Join automatically");
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(autoj), k->autoconnect);
		g_object_set_data_full(G_OBJECT(autoj), "path", g_strdup(k->path), g_free);
		g_signal_connect(autoj, "toggled", G_CALLBACK(on_ws_auto), NULL);
		gtk_box_pack_start(GTK_BOX(row), autoj, FALSE, FALSE, 0);
		GtkWidget *forget = gtk_button_new_with_label("Forget");
		g_object_set_data_full(G_OBJECT(forget), "path", g_strdup(k->path), g_free);
		g_object_set_data_full(G_OBJECT(forget), "name", g_strdup(k->name), g_free);
		g_signal_connect(forget, "clicked", G_CALLBACK(on_ws_forget), NULL);
		gtk_box_pack_start(GTK_BOX(row), forget, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(ws_list), row, FALSE, FALSE, 0);
	}
	gtk_widget_show_all(ws_list);
}

static void on_ws_hidden_join(GtkWidget *w, gpointer entry)
{
	const char *name = gtk_entry_get_text(GTK_ENTRY(entry));
	if (!*name)
		return;
	g_autoptr(GVariant) dict = iwd_managed();
	g_autofree char *station = dict ? iwd_first(dict, "net.connman.iwd.Station", NULL) : NULL;
	if (!station) {
		notice("Wi-Fi is off", "Turn Wi-Fi on in Wi-Fi Settings, then try again.");
		return;
	}
	g_dbus_connection_call(iwd_connection(), IWD, station, "net.connman.iwd.Station", "ConnectHiddenNetwork",
			       g_variant_new("(s)", name), NULL, G_DBUS_CALL_FLAGS_NONE, 120000, NULL, on_joined, g_strdup(name));
	gtk_widget_destroy(gtk_widget_get_toplevel(w));
}

static void on_ws_cancel_window(GtkWidget *w, gpointer u) { (void)u; gtk_widget_destroy(gtk_widget_get_toplevel(w)); }

static void on_ws_other(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	GtkWidget *w = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(w), "Join Other Network");
	gtk_window_set_resizable(GTK_WINDOW(w), FALSE);
	gtk_window_set_position(GTK_WINDOW(w), GTK_WIN_POS_CENTER);
	gtk_window_set_keep_above(GTK_WINDOW(w), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(w), "g4-about");
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(col), 20);
	gtk_container_add(GTK_CONTAINER(w), col);
	GtkWidget *t = gtk_label_new("Join a Wi-Fi network that doesn't show its name.");
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(t), "g4-update-title");
	gtk_box_pack_start(GTK_BOX(col), t, FALSE, FALSE, 0);
	GtkWidget *entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Network name");
	gtk_entry_set_width_chars(GTK_ENTRY(entry), 32);
	g_signal_connect(entry, "activate", G_CALLBACK(on_ws_hidden_join), entry);
	gtk_box_pack_start(GTK_BOX(col), entry, FALSE, FALSE, 0);
	GtkWidget *note = gtk_label_new("If it has a password, you'll be asked for it next.");
	gtk_label_set_xalign(GTK_LABEL(note), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
	gtk_box_pack_start(GTK_BOX(col), note, FALSE, FALSE, 0);
	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_halign(buttons, GTK_ALIGN_END);
	gtk_widget_set_margin_top(buttons, 8);
	GtkWidget *cancel = gtk_button_new_with_label("Cancel"), *join = gtk_button_new_with_label("Join");
	gtk_style_context_add_class(gtk_widget_get_style_context(join), "suggested-action");
	g_signal_connect(cancel, "clicked", G_CALLBACK(on_ws_cancel_window), NULL);
	g_signal_connect(join, "clicked", G_CALLBACK(on_ws_hidden_join), entry);
	gtk_box_pack_start(GTK_BOX(buttons), cancel, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(buttons), join, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), buttons, FALSE, FALSE, 0);
	gtk_widget_show_all(w);
	gtk_window_present(GTK_WINDOW(w));
}

static void on_ws_advanced(GtkButton *b, gpointer u) { (void)b; (void)u; run("g4-terminal --title='Wi-Fi' -x iwctl"); }
static void on_ws_closed(GtkWidget *w, gpointer u) { (void)w; (void)u; ws_win = NULL; }

static void on_wifi_settings(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	if (ws_win) {
		ws_fill();
		gtk_window_present(GTK_WINDOW(ws_win));
		return;
	}
	ws_win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(ws_win), "Wi-Fi");
	gtk_window_set_default_size(GTK_WINDOW(ws_win), 520, -1);
	gtk_window_set_position(GTK_WINDOW(ws_win), GTK_WIN_POS_CENTER);
	gtk_style_context_add_class(gtk_widget_get_style_context(ws_win), "g4-about");
	g_signal_connect(ws_win, "destroy", G_CALLBACK(on_ws_closed), NULL);
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_container_set_border_width(GTK_CONTAINER(col), 20);
	gtk_container_add(GTK_CONTAINER(ws_win), col);

	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_box_pack_start(GTK_BOX(top), gtk_image_new_from_icon_name("network-wireless", GTK_ICON_SIZE_DIALOG), FALSE, FALSE, 0);
	GtkWidget *title = gtk_label_new("Wi-Fi");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(title), "g4-update-title");
	gtk_box_pack_start(GTK_BOX(top), title, TRUE, TRUE, 0);
	ws_power = gtk_switch_new();
	gtk_widget_set_valign(ws_power, GTK_ALIGN_CENTER);
	g_signal_connect(ws_power, "state-set", G_CALLBACK(on_ws_power), NULL);
	gtk_box_pack_start(GTK_BOX(top), ws_power, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), top, FALSE, FALSE, 0);

	GtkWidget *head = gtk_label_new("Networks this Mac has joined");
	gtk_label_set_xalign(GTK_LABEL(head), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(head), "dim-label");
	gtk_box_pack_start(GTK_BOX(col), head, FALSE, FALSE, 0);
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 150);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 320);
	ws_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_container_add(GTK_CONTAINER(scroll), ws_list);
	gtk_box_pack_start(GTK_BOX(col), scroll, TRUE, TRUE, 0);

	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *other = gtk_button_new_with_label("Join Other Network…"), *adv = gtk_button_new_with_label("Advanced…"),
		  *done = gtk_button_new_with_label("Done");
	gtk_style_context_add_class(gtk_widget_get_style_context(done), "suggested-action");
	g_signal_connect(other, "clicked", G_CALLBACK(on_ws_other), NULL);
	g_signal_connect(adv, "clicked", G_CALLBACK(on_ws_advanced), NULL);
	g_signal_connect(done, "clicked", G_CALLBACK(on_ws_cancel_window), NULL);
	gtk_box_pack_start(GTK_BOX(buttons), other, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(buttons), adv, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(buttons), done, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), buttons, FALSE, FALSE, 0);
	ws_fill();
	gtk_widget_show_all(ws_win);
	gtk_window_present(GTK_WINDOW(ws_win));
}

/* The Wi-Fi menu: "Get Wi-Fi Firmware" while the AirPort has none, then the
 * networks in reach, strongest first. */
static void on_wifi_menu(GtkWidget *menu, gpointer u)
{
	(void)u;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(menu));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	int needed = 1;
	char *check[] = {"g4-wifi-firmware", "--check", NULL};
	if (g_spawn_sync(NULL, check, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
			 NULL, NULL, NULL, NULL, &needed, NULL) && g_spawn_check_wait_status(needed, NULL)) {
		gboolean carried = g_file_test(DATA "/wifi-firmware/b43", G_FILE_TEST_IS_DIR);
		menu_add(menu, carried ? "Turn On Wi-Fi…" : "Get Wi-Fi Firmware…", G_CALLBACK(on_run),
			 "g4-terminal --title='Wi-Fi' --hold -x g4-wifi-firmware");
		menu_line(menu);
	}
	g_autofree char *station = NULL;
	g_autoptr(GPtrArray) nets = wifi_networks(&station);
	if (station) {
		/* A fresh look around, for the next time the menu opens. */
		g_dbus_connection_call(iwd_connection(), IWD, station, "net.connman.iwd.Station", "Scan", NULL, NULL,
				       G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
		GtkWidget *head = menu_add(menu, nets->len ? "Wi-Fi Networks" : "Looking for networks…", NULL, NULL);
		gtk_widget_set_sensitive(head, FALSE);
		for (guint i = 0; i < nets->len && i < 14; i++) {
			Net *n = nets->pdata[i];
			g_autofree char *esc = g_markup_escape_text(n->name, -1);
			/* -60 dBm and up is a strong signal; iwd counts in hundredths. */
			const char *bars = n->signal >= -6000 ? "▂▄▆█" : n->signal >= -7000 ? "▂▄▆" : n->signal >= -8000 ? "▂▄" : "▂";
			g_autofree char *markup = g_strdup_printf("%s%s%s   <span alpha='45%%' font_family='JetBrains Mono' size='small'>%s</span>",
								  n->connected ? "✓ " : "", esc,
								  !strcmp(n->type, "open") ? " <span alpha='55%'>(open)</span>" : "", bars);
			GtkWidget *item = menu_add(menu, "", n->connected ? NULL : G_CALLBACK(on_join), NULL);
			gtk_label_set_markup(GTK_LABEL(gtk_bin_get_child(GTK_BIN(item))), markup);
			g_object_set_data_full(G_OBJECT(item), "path", g_strdup(n->path), g_free);
			g_object_set_data_full(G_OBJECT(item), "name", g_strdup(n->name), g_free);
		}
		menu_line(menu);
	}
	menu_add(menu, "Wi-Fi Settings…", G_CALLBACK(on_wifi_settings), NULL);
	gtk_widget_show_all(menu);
}

static void on_shadows(GtkMenuItem *m, gpointer want)
{
	(void)m;
	g_autofree char *off = settings_file("no-shadows");
	if (GPOINTER_TO_INT(want)) {
		g_unlink(off);
		run("pgrep -x picom >/dev/null || exec picom --config " DATA "/shell/picom.conf");
	} else {
		g_file_set_contents(off, "", 0, NULL);
		run("pkill -x picom");
	}
}

/* A newer release, found by g4-update --check: its version, or NULL. */
static char *update_ready;
static void on_update_checked(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autofree char *out = NULL;
	GSubprocess *p = G_SUBPROCESS(src);
	if (!g_subprocess_communicate_utf8_finish(p, res, &out, NULL, NULL))
		return;
	g_clear_pointer(&update_ready, g_free);
	/* "G4 Linux 2027.01 is available. (...)" when there is one. */
	if (g_subprocess_get_if_exited(p) && g_subprocess_get_exit_status(p) == 0 && out && g_str_has_prefix(out, "G4 Linux ")) {
		g_auto(GStrv) w = g_strsplit(out, " ", 4);
		if (g_strv_length(w) >= 3)
			update_ready = g_strdup(w[2]);
	}
}
static gboolean check_updates(gpointer u);
static gboolean check_updates_once(gpointer u)
{
	check_updates(u);
	return FALSE;
}
static gboolean check_updates(gpointer u)
{
	(void)u;
	GSubprocess *p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL,
					  "g4-update", "--check", NULL);
	if (p) {
		g_subprocess_communicate_utf8_async(p, NULL, NULL, on_update_checked, NULL);
		g_object_unref(p);
	}
	return TRUE;
}

/* ---- Software Update: a window, as the Mac has ---- */

/* What the window is showing. */
enum { UPD_CHECKING, UPD_CURRENT, UPD_AVAILABLE, UPD_UPDATING, UPD_DONE, UPD_FAILED };
static struct {
	GtkWidget *win, *title, *detail, *notes, *bar, *button;
	int state;
	guint pulse;
	gboolean restart;
	gboolean running;        /* g4-update is running, its output coming through a pipe */
	char *last;              /* the update's last line, for when it fails */
	char *ready;             /* a year's release downloaded, to install at a restart: its name */
} upd;
/* A reload (on_reload) asked for while an update runs: done once it has ended. */
static gboolean reload_pending;
static gboolean reload_idle(gpointer u);
static void reload_after(GtkWidget *w, gpointer u) { (void)w; g_idle_add(reload_idle, u); }

static void upd_show(int state, const char *title, const char *detail, const char *button)
{
	upd.state = state;
	gtk_label_set_text(GTK_LABEL(upd.title), title);
	gtk_label_set_text(GTK_LABEL(upd.detail), detail ? detail : "");
	gtk_widget_set_visible(upd.button, button != NULL);
	if (button)
		gtk_button_set_label(GTK_BUTTON(upd.button), button);
	gboolean busy = state == UPD_CHECKING || state == UPD_UPDATING;
	gtk_widget_set_visible(upd.bar, busy);
	if (!busy && upd.pulse) {
		g_source_remove(upd.pulse);
		upd.pulse = 0;
	}
}

static gboolean upd_pulse(gpointer u)
{
	(void)u;
	gtk_progress_bar_pulse(GTK_PROGRESS_BAR(upd.bar));
	return TRUE;
}

static void upd_busy(void)
{
	if (!upd.pulse)
		upd.pulse = g_timeout_add(120, upd_pulse, NULL);
}

static void upd_check(void);

/* g4-update --check: exit 0 and "G4 Linux X is available. (This is Y.)" then
 * the release's notes; 1 when up to date; 2 when offline; 3 when unsigned. */
static void upd_checked(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	GSubprocess *p = G_SUBPROCESS(src);
	g_autofree char *out = NULL, *err = NULL;
	g_subprocess_communicate_utf8_finish(p, res, &out, &err, NULL);
	if (!upd.win)
		return;
	int code = g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : 2;
	g_autofree char *first = NULL;
	const char *rest = "";
	if (out) {
		char *nl = strchr(out, '\n');
		first = nl ? g_strndup(out, nl - out) : g_strdup(out);
		rest = nl ? nl + 1 : "";
	}
	g_strstrip(first ? first : (first = g_strdup("")));
	if (code == 0 && strstr(first, " is ready to install")) {
		/* A year's release, downloaded and checked: it installs at a restart. */
		gtk_widget_hide(upd.notes);
		upd.restart = TRUE;
		upd_show(UPD_DONE, first, "Restart to install it: your Mac restarts twice on the way. Your files stay as they are.",
			 "Restart…");
	} else if (code == 0) {
		g_auto(GStrv) w = g_strsplit(first, " ", 4);
		g_free(update_ready);
		update_ready = g_strdup(g_strv_length(w) >= 3 ? w[2] : "");
		g_autofree char *title = g_strdup_printf("G4 Linux %s is available", update_ready);
		g_autofree char *notes = g_strstrip(g_strdup(rest));
		gtk_label_set_text(GTK_LABEL(upd.notes), notes);
		gtk_widget_set_visible(upd.notes, *notes != 0);
		upd_show(UPD_AVAILABLE, title, "It downloads only what has changed. Your files and settings stay as they are.", "Update Now");
	} else if (code == 1) {
		g_clear_pointer(&update_ready, g_free);
		g_autofree char *os = os_version();
		g_autofree char *detail = g_strdup_printf("%s is the newest release.", os);
		gtk_widget_hide(upd.notes);
		upd_show(UPD_CURRENT, "G4 Linux is up to date", detail, "Done");
	} else if (code == 3) {
		gtk_widget_hide(upd.notes);
		upd_show(UPD_FAILED, "The newest release isn't signed by G4 Linux",
			 "Software Update only installs releases signed with G4 Linux's key, so it left this one alone.", "Check Again");
	} else {
		gtk_widget_hide(upd.notes);
		upd_show(UPD_FAILED, "Software Update couldn't reach G4 Linux's releases",
			 "Connect to the internet (Wi-Fi, Ethernet, or a phone's USB tethering), then check again.", "Check Again");
	}
}

static void upd_check(void)
{
	gtk_widget_hide(upd.notes);
	upd_show(UPD_CHECKING, "Checking for updates…", NULL, NULL);
	upd_busy();
	GSubprocess *p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, NULL,
					  "g4-update", "--check", NULL);
	if (!p) {
		upd_show(UPD_FAILED, "Software Update is missing", "g4-update was not found.", NULL);
		return;
	}
	g_subprocess_communicate_utf8_async(p, NULL, NULL, upd_checked, NULL);
	g_object_unref(p);
}

/* The update's output, a line at a time: emerge counts its packages. */
static void upd_line(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	GDataInputStream *in = G_DATA_INPUT_STREAM(src);
	g_autofree char *line = g_data_input_stream_read_line_finish_utf8(in, res, NULL, NULL);
	if (!line) {
		g_object_unref(in);
		return;
	}
	if (upd.win) {
		const char *p = strstr(line, ">>> Installing (");
		int a, b;
		if (p && sscanf(p, ">>> Installing (%d of %d)", &a, &b) == 2 && b > 0) {
			if (upd.pulse) {
				g_source_remove(upd.pulse);
				upd.pulse = 0;
			}
			gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(upd.bar), (double)a / b);
			const char *name = strchr(p, ')');
			g_autofree char *pkg = name ? g_strdup(name + 2) : g_strdup("");
			char *colons = strstr(pkg, "::");
			if (colons)
				*colons = 0;
			g_autofree char *detail = g_strdup_printf("Installing %d of %d: %s", a, b, pkg);
			gtk_label_set_text(GTK_LABEL(upd.detail), detail);
		} else if (g_str_has_prefix(line, "Fetching") || g_str_has_prefix(line, "Updating") || g_str_has_prefix(line, "G4 Linux is now")) {
			gtk_label_set_text(GTK_LABEL(upd.detail), line);
		}
		if (strstr(line, "A new kernel"))
			upd.restart = TRUE;
		if (g_str_has_prefix(line, "Restart to finish: ")) {
			g_free(upd.ready);
			upd.ready = g_strdup(line + strlen("Restart to finish: "));
		} else if (g_str_has_prefix(line, "Downloading") || g_str_has_prefix(line, "Checking")) {
			gtk_label_set_text(GTK_LABEL(upd.detail), line);
		}
		if (*g_strstrip(line)) {
			g_free(upd.last);
			upd.last = g_strdup(line);
		}
	}
	g_data_input_stream_read_line_async(in, G_PRIORITY_DEFAULT, NULL, upd_line, NULL);
}

static void upd_in_terminal(void)
{
	run("g4-terminal --title='Software Update' --geometry=90x26 --hold -x sudo g4-update");
}

static void upd_done(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	GSubprocess *p = G_SUBPROCESS(src);
	g_subprocess_wait_finish(p, res, NULL);
	int code = g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : 1;
	upd.running = FALSE;
	if (reload_pending) {
		/* After the window, so its news is read first (or now, if it was closed). */
		if (upd.win)
			g_signal_connect(upd.win, "destroy", G_CALLBACK(reload_after), NULL);
		else
			g_idle_add(reload_idle, NULL);
	}
	if (!upd.win)
		return;
	if (code == 0 && upd.ready) {
		g_autofree char *title = g_strdup_printf("%s is ready to install", upd.ready);
		upd.restart = TRUE;
		upd_show(UPD_DONE, title, "Restart to install it: your Mac restarts twice on the way. Your files stay as they are.",
			 "Restart…");
	} else if (code == 0) {
		g_clear_pointer(&update_ready, g_free);
		g_autofree char *os = os_version();
		g_autofree char *detail = g_strdup_printf("This Mac now has %s.%s", os,
							  upd.restart ? " Restart to start its new kernel." : "");
		upd_show(UPD_DONE, "G4 Linux is up to date", detail, upd.restart ? "Restart…" : "Done");
	} else if (code == 126) {      /* the password was not given */
		upd_show(UPD_AVAILABLE, "The update needs an administrator's password",
			 "Software Update asks for it before it changes the system.", "Update Now");
	} else if (code == 127) {      /* no password dialog: do it in a terminal */
		upd_show(UPD_AVAILABLE, "Software Update opened in a Terminal window", NULL, "Update Now");
		upd_in_terminal();
	} else {
		upd_show(UPD_FAILED, "The update didn't finish", upd.last ? upd.last : NULL, "Try Again");
	}
}

static void upd_start(void)
{
	upd.restart = FALSE;
	g_clear_pointer(&upd.last, g_free);
	g_clear_pointer(&upd.ready, g_free);
	g_autofree char *title = g_strdup_printf("Updating to G4 Linux %s…", update_ready ? update_ready : "");
	upd_show(UPD_UPDATING, title, "Asking for an administrator's password…", NULL);
	upd_busy();
	g_autoptr(GError) err = NULL;
	GSubprocess *p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, &err,
					  "pkexec", "/usr/bin/g4-update", "--yes", NULL);
	if (!p) {
		upd_show(UPD_AVAILABLE, "Software Update opened in a Terminal window", NULL, "Update Now");
		upd_in_terminal();
		return;
	}
	upd.running = TRUE;
	GDataInputStream *in = g_data_input_stream_new(g_subprocess_get_stdout_pipe(p));
	g_data_input_stream_read_line_async(in, G_PRIORITY_DEFAULT, NULL, upd_line, NULL);
	g_subprocess_wait_async(p, NULL, upd_done, NULL);
	g_object_unref(p);
}

static void on_upd_button(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	switch (upd.state) {
	case UPD_AVAILABLE: upd_start(); break;
	case UPD_FAILED: upd_check(); break;
	case UPD_DONE:
		if (upd.restart) {
			on_restart(NULL, NULL);
			break;
		}
		/* fall through */
	default: gtk_widget_destroy(upd.win);
	}
}

static gboolean on_upd_close(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	return upd.state == UPD_UPDATING;    /* never close it mid-update */
}

static void software_update(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	if (upd.win) {
		gtk_window_present(GTK_WINDOW(upd.win));
		return;
	}
	upd.win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(upd.win), "Software Update");
	gtk_window_set_resizable(GTK_WINDOW(upd.win), FALSE);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(upd.win), TRUE);
	gtk_window_set_position(GTK_WINDOW(upd.win), GTK_WIN_POS_CENTER);
	gtk_window_set_default_size(GTK_WINDOW(upd.win), 460, -1);
	gtk_style_context_add_class(gtk_widget_get_style_context(upd.win), "g4-about");
	g_signal_connect(upd.win, "destroy", G_CALLBACK(gtk_widget_destroyed), &upd.win);
	g_signal_connect(upd.win, "delete-event", G_CALLBACK(on_upd_close), NULL);

	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16), *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_container_set_border_width(GTK_CONTAINER(row), 20);
	gtk_container_add(GTK_CONTAINER(upd.win), row);
	cairo_surface_t *pic = icon_named("update");
	GtkWidget *img = pic ? gtk_image_new_from_surface(pic) : gtk_image_new();
	if (pic)
		cairo_surface_destroy(pic);
	gtk_widget_set_valign(img, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(row), img, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), col, TRUE, TRUE, 0);

	upd.title = gtk_label_new(NULL);
	upd.detail = gtk_label_new(NULL);
	upd.notes = gtk_label_new(NULL);
	GtkWidget *labels[] = {upd.title, upd.detail, upd.notes};
	for (int i = 0; i < 3; i++) {
		gtk_label_set_xalign(GTK_LABEL(labels[i]), 0);
		gtk_label_set_line_wrap(GTK_LABEL(labels[i]), TRUE);
		gtk_label_set_max_width_chars(GTK_LABEL(labels[i]), 48);
		gtk_box_pack_start(GTK_BOX(col), labels[i], FALSE, FALSE, 0);
	}
	gtk_style_context_add_class(gtk_widget_get_style_context(upd.title), "g4-update-title");
	gtk_style_context_add_class(gtk_widget_get_style_context(upd.detail), "g4-key");
	upd.bar = gtk_progress_bar_new();
	gtk_widget_set_margin_top(upd.bar, 6);
	gtk_box_pack_start(GTK_BOX(col), upd.bar, FALSE, FALSE, 0);
	upd.button = gtk_button_new_with_label("Update Now");
	gtk_widget_set_halign(upd.button, GTK_ALIGN_END);
	gtk_widget_set_margin_top(upd.button, 10);
	g_signal_connect(upd.button, "clicked", G_CALLBACK(on_upd_button), NULL);
	gtk_box_pack_start(GTK_BOX(col), upd.button, FALSE, FALSE, 0);
	gtk_widget_show_all(upd.win);
	upd_check();
}

/* ---- Desktop effects (g4-compositor) and the Dock's size ---- */

/* ~/.config/g4linux/effects: key=1 or key=0 lines, read by g4-compositor (SIGUSR1). */
static int effect_on(const char *key, int fallback)
{
	g_autofree char *f = settings_file("effects"), *text = NULL;
	if (!g_file_get_contents(f, &text, NULL, NULL))
		return fallback;
	g_autofree char *want = g_strconcat(key, "=", NULL);
	for (char *l = text; l && *l;) {
		if (g_str_has_prefix(l, want))
			return atoi(l + strlen(want));
		l = strchr(l, '\n');
		if (l) l++;
	}
	return fallback;
}

static void set_effect(const char *key, int on)
{
	static const char *keys[] = {"shadows", "fade", "genie", "cube", "wobbly"};
	static const int dflt[] = {1, 1, 1, 1, 0};
	GString *out = g_string_new("");
	for (guint i = 0; i < G_N_ELEMENTS(keys); i++)
		g_string_append_printf(out, "%s=%d\n", keys[i], !strcmp(keys[i], key) ? on : effect_on(keys[i], dflt[i]));
	g_autofree char *f = settings_file("effects"), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_file_set_contents(f, out->str, -1, NULL);
	g_string_free(out, TRUE);
	run("pkill -USR1 -x g4-compositor");
}

static void on_effect(GtkCheckMenuItem *m, gpointer key)
{
	set_effect(key, gtk_check_menu_item_get_active(m));
}

/* Smooth effects: the compositor, on now and at each login, or off. */
static void on_effects(GtkCheckMenuItem *m, gpointer u)
{
	(void)u;
	/* Kept both ways: no-effects when turned off; effects-on when turned on, which is
	 * what starts it at login on a chip G4 Linux hasn't proven it on (g4-session). */
	g_autofree char *off = settings_file("no-effects"), *on = settings_file("effects-on");
	g_autofree char *dir = g_path_get_dirname(off);
	g_mkdir_with_parents(dir, 0755);
	if (gtk_check_menu_item_get_active(m)) {
		g_unlink(off);
		g_file_set_contents(on, "", 0, NULL);
		run("pgrep -x g4-compositor >/dev/null || exec g4-compositor");
	} else {
		g_unlink(on);
		g_file_set_contents(off, "", 0, NULL);
		run("pkill -x g4-compositor");
	}
}

static GtkWidget *menu_check(GtkWidget *menu, const char *label, gboolean on, GCallback cb, gpointer data)
{
	GtkWidget *m = gtk_check_menu_item_new_with_label(label);
	gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(m), on);
	g_signal_connect(m, "toggled", cb, data);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), m);
	gtk_widget_show(m);
	return m;
}

static void place_icons(void);

/* The Dock's size and magnification, kept in ~/.config/g4linux/dock-size. */
static void load_dock_style(void)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *f = settings_file("dock-style");
	if (g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL)) {
		g_autofree char *style = g_key_file_get_string(k, "Dock", "Style", NULL);
		if (style) dock_classic = g_strcmp0(style, "classic") == 0;
		/* (Modern's own default is lighter: frosted, as today's.) */
		dock_shade = dock_classic ? 80 : 20;
		GError *e = NULL;
		int shade = g_key_file_get_integer(k, "Dock", "Shade", &e);
		if (!e) dock_shade = CLAMP(shade, 0, 100);
		dock_shade_chosen = !e;
		g_clear_error(&e);
	}
}

static void load_dock_size(void)
{
	load_dock_style();
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *f = settings_file("dock-size");
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
		return;
	int size = g_key_file_get_integer(k, "Dock", "Size", NULL), mag = g_key_file_get_integer(k, "Dock", "Magnify", NULL);
	if (size >= 28 && size <= 96) icon_px = size;
	mag_px = mag > icon_px ? MIN(mag, ICON_SRC) : 0;
}

static void save_dock_size(void)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_set_integer(k, "Dock", "Size", icon_px);
	g_key_file_set_integer(k, "Dock", "Magnify", mag_px);
	g_autofree char *f = settings_file("dock-size"), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_key_file_save_to_file(k, f, NULL);
}

static GtkWidget *dock_prefs, *mag_check, *mag_scale;
static int mag_wanted = 128;

static void dock_resized(void)
{
	if (mag_px && mag_px <= icon_px) mag_px = MIN(icon_px + 16, ICON_SRC);
	layout_dock();
	reserve(dock, 0, DOCK_H + DOCK_UP + 3);
	place_icons();
	save_dock_size();
}
static void on_dock_size(GtkRange *r, gpointer u) { (void)u; icon_px = (int)gtk_range_get_value(r); dock_resized(); }
static void on_dock_mag(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	gboolean on = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(mag_check));
	mag_wanted = (int)gtk_range_get_value(GTK_RANGE(mag_scale));
	gtk_widget_set_sensitive(mag_scale, on);
	mag_px = on ? MAX(mag_wanted, icon_px + 8) : 0;
	dock_resized();
}

static GtkWidget *scale_row(GtkWidget *grid, int row, const char *label, const char *lo, const char *hi, int min, int max, int value)
{
	GtkWidget *l = gtk_label_new(label);
	gtk_widget_set_halign(l, GTK_ALIGN_END);
	GtkWidget *sc = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min, max, 1);
	gtk_scale_set_draw_value(GTK_SCALE(sc), FALSE);
	gtk_range_set_value(GTK_RANGE(sc), value);
	gtk_widget_set_size_request(sc, 260, -1);
	GtkWidget *a = gtk_label_new(lo), *b = gtk_label_new(hi);
	gtk_style_context_add_class(gtk_widget_get_style_context(a), "dim-label");
	gtk_style_context_add_class(gtk_widget_get_style_context(b), "dim-label");
	gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), sc, 1, row, 2, 1);
	gtk_widget_set_halign(a, GTK_ALIGN_START);
	gtk_widget_set_halign(b, GTK_ALIGN_END);
	gtk_grid_attach(GTK_GRID(grid), a, 1, row + 1, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), b, 2, row + 1, 1, 1);
	return sc;
}

static void on_dock_prefs(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	if (dock_prefs) {
		gtk_window_present(GTK_WINDOW(dock_prefs));
		return;
	}
	dock_prefs = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(dock_prefs), "Dock");
	gtk_window_set_resizable(GTK_WINDOW(dock_prefs), FALSE);
	gtk_window_set_position(GTK_WINDOW(dock_prefs), GTK_WIN_POS_CENTER);
	g_signal_connect(dock_prefs, "destroy", G_CALLBACK(gtk_widget_destroyed), &dock_prefs);
	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
	g_object_set(grid, "margin", 20, NULL);
	GtkWidget *size = scale_row(grid, 0, "Size:", "Small", "Large", 28, 96, icon_px);
	g_signal_connect(size, "value-changed", G_CALLBACK(on_dock_size), NULL);
	mag_check = gtk_check_button_new_with_label("Magnification:");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(mag_check), mag_px > 0);
	if (mag_px) mag_wanted = mag_px;
	mag_scale = scale_row(grid, 2, "", "Min", "Ludicrous", 40, ICON_SRC, mag_wanted);
	GtkWidget *empty = gtk_grid_get_child_at(GTK_GRID(grid), 0, 2);
	gtk_container_remove(GTK_CONTAINER(grid), empty);
	gtk_grid_attach(GTK_GRID(grid), mag_check, 0, 2, 1, 1);
	gtk_widget_set_sensitive(mag_scale, mag_px > 0);
	g_signal_connect(mag_check, "toggled", G_CALLBACK(on_dock_mag), NULL);
	g_signal_connect(mag_scale, "value-changed", G_CALLBACK(on_dock_mag), NULL);
	gtk_container_add(GTK_CONTAINER(dock_prefs), grid);
	gtk_widget_show_all(dock_prefs);
}

/* The Dock's own menu (a right click between its icons, as on the divider of the Mac's):
 * the desktop's effects one by one, and Dock Preferences. (These were in the G4 menu,
 * which is the Mac's Apple menu now; System Settings has them too.) */
static int dock_menu_x;
static void menu_at_pointer_over_dock(GtkMenu *menu, gint *x, gint *y, gboolean *push, gpointer data)
{
	(void)data;
	GtkRequisition r;
	gtk_widget_get_preferred_size(GTK_WIDGET(menu), NULL, &r);
	*x = CLAMP(dock_menu_x - r.width / 2, MX + 4, MX + SW - r.width - 4);   /* (dock_menu_x: the screen's) */
	*y = MY + SH - DOCK_H - DOCK_UP - r.height - 6;
	*push = FALSE;
}
static void dock_menu(GdkEventButton *e)
{
	GtkWidget *menu = gtk_menu_new();
	g_autofree char *compositor = g_find_program_in_path("g4-compositor");
	if (compositor) {
		gboolean running = gdk_screen_is_composited(gdk_screen_get_default());
		menu_check(menu, "Smooth Effects", running, G_CALLBACK(on_effects), NULL);
		GtkWidget *e5[5];
		e5[0] = menu_check(menu, "Window Shadows", effect_on("shadows", 1), G_CALLBACK(on_effect), "shadows");
		e5[1] = menu_check(menu, "Fade Windows In and Out", effect_on("fade", 1), G_CALLBACK(on_effect), "fade");
		e5[2] = menu_check(menu, "Genie into the Dock", effect_on("genie", 1), G_CALLBACK(on_effect), "genie");
		e5[3] = menu_check(menu, "Cube Between Workspaces", effect_on("cube", 1), G_CALLBACK(on_effect), "cube");
		e5[4] = menu_check(menu, "Wobbly Windows", effect_on("wobbly", 0), G_CALLBACK(on_effect), "wobbly");
		for (int i = 0; i < 5; i++)
			gtk_widget_set_sensitive(e5[i], running);
		menu_line(menu);
	} else {
		g_autofree char *picom = g_find_program_in_path("picom");
		if (picom) {
			gboolean on = gdk_screen_is_composited(gdk_screen_get_default());
			menu_add(menu, on ? "Turn Window Shadows Off" : "Turn Window Shadows On", G_CALLBACK(on_shadows), GINT_TO_POINTER(!on));
			menu_line(menu);
		}
	}
	menu_add(menu, "Dock Preferences…", G_CALLBACK(on_dock_prefs), NULL);
	style_menu(menu);
	dock_menu_x = (int)e->x_root;
	G_GNUC_BEGIN_IGNORE_DEPRECATIONS
	gtk_menu_popup(GTK_MENU(menu), NULL, NULL, menu_at_pointer_over_dock, NULL, e->button, e->time);
	G_GNUC_END_IGNORE_DEPRECATIONS
}

/* ---- The live disc: trying G4 Linux, and installing it ---- */

static Item *item_named(const char *name);
static void click_item(Item *it);

/* The installer: the Dock's, which also brings its window forward if it is open. */
static void install_now(void)
{
	Item *it = item_named("Install G4 Linux");
	if (it)
		click_item(it);
	else
		run("g4-terminal --title='Install G4 Linux' --role=g4-install --geometry=96x30 -x sudo g4-install");
}
static void on_install(GtkMenuItem *m, gpointer u) { (void)m; (void)u; install_now(); }

static GtkWidget *live_win;
static void on_live_try(GtkButton *b, gpointer u) { (void)b; (void)u; gtk_widget_destroy(live_win); }
static void on_live_install(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	gtk_widget_destroy(live_win);
	install_now();
}

static void live_welcome(void)
{
	if (live_win) {
		gtk_window_present(GTK_WINDOW(live_win));
		return;
	}
	const char *kind = machine_kind();
	live_win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(live_win), "Welcome to G4 Linux");
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(live_win), TRUE);
	gtk_window_set_resizable(GTK_WINDOW(live_win), FALSE);
	gtk_window_set_position(GTK_WINDOW(live_win), GTK_WIN_POS_CENTER);
	gtk_window_set_type_hint(GTK_WINDOW(live_win), GDK_WINDOW_TYPE_HINT_DIALOG);
	gtk_style_context_add_class(gtk_widget_get_style_context(live_win), "g4-about");
	g_signal_connect(live_win, "destroy", G_CALLBACK(gtk_widget_destroyed), &live_win);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_set_border_width(GTK_CONTAINER(box), 26);
	gtk_container_add(GTK_CONTAINER(live_win), box);
	gtk_box_pack_start(GTK_BOX(box), machine_picture(), FALSE, FALSE, 0);

	GtkWidget *title = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(title), "<span size='21000' weight='600'>Welcome to G4 Linux</span>");
	gtk_box_pack_start(GTK_BOX(box), title, FALSE, FALSE, 10);

	g_autofree char *says = g_strdup_printf("G4 Linux is running from the disc, so nothing on this %s has changed. "
						"Try it for as long as you like, and when you're ready, install it "
						"on the %s's own disk.", kind, kind);
	GtkWidget *body = gtk_label_new(says), *hint = gtk_label_new("The installer is also first in the Dock, and in the G4 menu.");
	GtkWidget *labels[] = {body, hint};
	for (int i = 0; i < 2; i++) {
		gtk_label_set_line_wrap(GTK_LABEL(labels[i]), TRUE);
		gtk_label_set_max_width_chars(GTK_LABEL(labels[i]), 46);
		gtk_label_set_justify(GTK_LABEL(labels[i]), GTK_JUSTIFY_CENTER);
		gtk_box_pack_start(GTK_BOX(box), labels[i], FALSE, FALSE, i ? 8 : 0);
	}
	gtk_style_context_add_class(gtk_widget_get_style_context(hint), "g4-key");

	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_widget_set_halign(row, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(row, 16);
	GtkWidget *try = gtk_button_new_with_label("Try G4 Linux"), *install = gtk_button_new_with_label("Install G4 Linux…");
	gtk_style_context_add_class(gtk_widget_get_style_context(install), "suggested-action");
	g_signal_connect(try, "clicked", G_CALLBACK(on_live_try), NULL);
	g_signal_connect(install, "clicked", G_CALLBACK(on_live_install), NULL);
	gtk_box_pack_start(GTK_BOX(row), try, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), install, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
	gtk_widget_set_can_default(install, TRUE);
	gtk_window_set_default(GTK_WINDOW(live_win), install);
	gtk_widget_show_all(live_win);
	gtk_widget_grab_focus(install);
	gtk_window_present(GTK_WINDOW(live_win));
}

/* Recent Items: the documents opened lately (GTK's own list, recently-used.xbel, which
 * the programs keep), the newest first, and Clear Menu. */
static void on_recent(GtkMenuItem *m, gpointer u)
{
	(void)u;
	const char *uri = g_object_get_data(G_OBJECT(m), "uri");
	if (uri && !g_app_info_launch_default_for_uri(uri, NULL, NULL)) {
		g_autofree char *q = g_shell_quote(uri);
		g_autofree char *cmd = g_strdup_printf("exec g4-files %s", q);
		run(cmd);
	}
}
static void on_recent_clear(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	gtk_recent_manager_purge_items(gtk_recent_manager_get_default(), NULL);
}
static gint recent_newest(gconstpointer a, gconstpointer b)
{
	time_t x = gtk_recent_info_get_modified((GtkRecentInfo *)a), y = gtk_recent_info_get_modified((GtkRecentInfo *)b);
	return x < y ? 1 : x > y ? -1 : 0;
}
static GtkWidget *recent_menu(void)
{
	GtkWidget *menu = gtk_menu_new();
	GList *all = g_list_sort(gtk_recent_manager_get_items(gtk_recent_manager_get_default()), recent_newest);
	gtk_widget_set_sensitive(menu_add(menu, "Documents", NULL, NULL), FALSE);
	int n = 0;
	for (GList *l = all; l && n < 10; l = l->next) {
		GtkRecentInfo *r = l->data;
		if (!gtk_recent_info_exists(r))
			continue;
		GtkWidget *m = menu_add(menu, gtk_recent_info_get_display_name(r), G_CALLBACK(on_recent), NULL);
		g_object_set_data_full(G_OBJECT(m), "uri", g_strdup(gtk_recent_info_get_uri(r)), g_free);
		n++;
	}
	g_list_free_full(all, (GDestroyNotify)gtk_recent_info_unref);
	if (!n)
		gtk_widget_set_sensitive(menu_add(menu, "None", NULL, NULL), FALSE);
	menu_line(menu);
	gtk_widget_set_sensitive(menu_add(menu, "Clear Menu", G_CALLBACK(on_recent_clear), NULL), n > 0);
	style_menu(menu);
	return menu;
}

/* Force Quit…: g4-wm's own sheet (as Option-Command-Escape opens it), asked for with a
 * message on the root window. */
static void on_force_quit(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	XEvent e = {0};
	e.xclient.type = ClientMessage;
	e.xclient.window = root;
	e.xclient.message_type = atom("_G4_FORCE_QUIT");
	e.xclient.format = 32;
	e.xclient.data.l[0] = CurrentTime;
	XSendEvent(dpy, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
	XFlush(dpy);
}

/* Whether this Mac can sleep: the kernel offers the PMU's own sleep ("deep"), as
 * g4-sleep and elogind (20-g4linux-sleep.conf) require, and Energy Saver doesn't say
 * SLEEP=no. Without "deep", sleep would be s2idle, which hangs a G4: Sleep is greyed. */
static gboolean mac_can_sleep(void)
{
	g_autofree char *modes = NULL, *conf = NULL;
	if (!g_file_get_contents("/sys/power/mem_sleep", &modes, NULL, NULL))
		return FALSE;
	g_auto(GStrv) w = g_strsplit_set(g_strstrip(modes), " []", -1);
	gboolean deep = FALSE;
	for (char **i = w; *i; i++)
		if (!strcmp(*i, "deep"))
			deep = TRUE;
	if (deep && g_file_get_contents("/etc/g4linux/power.conf", &conf, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(conf, "\n", -1);
		for (char **l = lines; *l; l++)
			if (!strcmp(g_strstrip(*l), "SLEEP=no"))
				deep = FALSE;
	}
	return deep;
}
static void on_g4_menu(GtkWidget *menu, gpointer u)
{
	(void)u;
	/* Made fresh each time it opens, so it is always right. */
	GList *kids = gtk_container_get_children(GTK_CONTAINER(menu));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_autofree char *about_this = about_label();
	if (live) {
		menu_add(menu, "Install G4 Linux…", G_CALLBACK(on_install), NULL);
		menu_line(menu);
	}
	/* As the Mac's Apple menu: the wallpaper, the Dock, the effects and Software Update
	 * are in System Settings, which says when an update is ready. */
	menu_add(menu, about_this, G_CALLBACK(about), NULL);
	/* The welcome film again, whenever someone wants it (first login plays it by itself). */
	if (g_find_program_in_path("g4-welcome"))
		menu_add(menu, "Welcome to G4 Linux", G_CALLBACK(on_run), "g4-welcome --replay");
	menu_line(menu);
	if (update_ready && !live)
		menu_add_keys(menu, "System Settings…", "1 update", G_CALLBACK(on_run), "g4-settings update");
	else
		menu_add(menu, "System Settings…", G_CALLBACK(on_run), "g4-settings");
	if (!live)                 /* (installing on a system that runs from the disc would be lost) */
		menu_add(menu, "App Store…", G_CALLBACK(on_run), "g4-store");
	menu_line(menu);
	GtkWidget *recent = menu_add(menu, "Recent Items", NULL, NULL);
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(recent), recent_menu());
	menu_line(menu);
	menu_add_keys(menu, "Force Quit…", "⌥⌘⎋", G_CALLBACK(on_force_quit), NULL);
	menu_line(menu);
	gtk_widget_set_sensitive(menu_add(menu, "Sleep", G_CALLBACK(on_run), "loginctl suspend"), mac_can_sleep());
	menu_add(menu, "Restart…", G_CALLBACK(on_restart), NULL);
	menu_add(menu, "Shut Down…", G_CALLBACK(on_shutdown), NULL);
	menu_line(menu);
	menu_add_keys(menu, "Lock Screen", "⌃⌘Q", G_CALLBACK(on_run), "g4-lock --now");
	const char *real = g_get_real_name();
	g_autofree char *out = g_strdup_printf("Log Out %s…", real && *real && strcmp(real, "Unknown") ? real : g_get_user_name());
	menu_add_keys(menu, out, "⇧⌘Q", G_CALLBACK(on_logout), NULL);
	gtk_widget_show_all(menu);
}

/* ---- The other menus ---- */

/* menu.conf: [Programs] is the menu itself, every other group a submenu. */
/* Programs that packages add (the App Store's, say): DATA/menu.d/NAME.conf, in the
 * same form as menu.conf, merged into it. */
static void add_menu_d(GKeyFile *k)
{
	g_autoptr(GDir) d = g_dir_open(DATA "/menu.d", 0, NULL);
	g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
	const char *n;
	while (d && (n = g_dir_read_name(d)))
		if (g_str_has_suffix(n, ".conf"))
			g_ptr_array_add(names, g_strdup(n));
	g_ptr_array_sort(names, (GCompareFunc)g_strcmp0);
	for (guint i = 0; i < names->len; i++) {
		g_autofree char *f = g_build_filename(DATA "/menu.d", names->pdata[i], NULL);
		g_autoptr(GKeyFile) more = g_key_file_new();
		if (!g_key_file_load_from_file(more, f, G_KEY_FILE_NONE, NULL))
			continue;
		g_auto(GStrv) groups = g_key_file_get_groups(more, NULL);
		for (char **g = groups; *g; g++) {
			g_auto(GStrv) keys = g_key_file_get_keys(more, *g, NULL, NULL);
			for (char **key = keys; key && *key; key++) {
				g_autofree char *v = g_key_file_get_string(more, *g, *key, NULL);
				if (v)
					g_key_file_set_string(k, *g, *key, v);
			}
		}
	}
}

/* A menu name without its note: "Geany (code)" is the App Store's "Geany". */
static char *plain_name(const char *name)
{
	const char *p = strstr(name, " (");
	return p ? g_strndup(name, p - name) : g_strdup(name);
}

/* Whether the menu already starts this program: by its name, or by a command
 * that runs it ("g4-run apps audacious" for the App Store's "audacious"). */
static gboolean in_menu(GKeyFile *k, const char *name, const char *open)
{
	g_autofree char *mid = g_strconcat(" ", open, " ", NULL);
	g_autofree char *end = g_strconcat(" ", open, NULL);
	g_auto(GStrv) groups = g_key_file_get_groups(k, NULL);
	for (char **g = groups; g && *g; g++) {
		g_auto(GStrv) keys = g_key_file_get_keys(k, *g, NULL, NULL);
		for (char **n = keys; n && *n; n++) {
			g_autofree char *bare = plain_name(*n);
			g_autofree char *cmd = g_key_file_get_string(k, *g, *n, NULL);
			if (!g_ascii_strcasecmp(bare, name) ||
			    (cmd && (!strcmp(cmd, open) || strstr(cmd, mid) || g_str_has_suffix(cmd, end))))
				return TRUE;
		}
	}
	return FALSE;
}

/* What the App Store installed, under its shelf's name (Games, Writing and
 * Pictures...): its list as the App Store last fetched it, else the system's copy. */
static void add_store_apps(GKeyFile *k)
{
	g_autoptr(GKeyFile) store = g_key_file_new();
	g_autofree char *cached = g_build_filename(g_get_user_cache_dir(), "g4linux", "store.conf", NULL);
	if (!g_key_file_load_from_file(store, cached, G_KEY_FILE_NONE, NULL) &&
	    !g_key_file_load_from_file(store, DATA "/shell/store.conf", G_KEY_FILE_NONE, NULL))
		return;
	g_auto(GStrv) groups = g_key_file_get_groups(store, NULL);
	for (char **g = groups; g && *g; g++) {
		g_autofree char *package = g_key_file_get_string(store, *g, "package", NULL);
		g_autofree char *open = g_key_file_get_string(store, *g, "open", NULL);
		g_autofree char *shelf = g_key_file_get_string(store, *g, "category", NULL);
		if (!package || !open || !*open || !shelf || !g_ascii_strcasecmp(shelf, "featured"))
			continue;
		g_autofree char *pattern = g_strdup_printf("/var/db/pkg/%s-[0-9]*", package);
		glob_t found;
		gboolean have = glob(pattern, GLOB_NOSORT, NULL, &found) == 0 && found.gl_pathc > 0;
		globfree(&found);
		if (have && !in_menu(k, *g, open))
			g_key_file_set_string(k, shelf, *g, open);
	}
}

/* The Applications folder's launchers (or its Utilities'), by name: read again only
 * when the folder has changed (a program installed or removed). */
typedef struct { char *name, *path, *prog; } AppLauncher;
static GPtrArray *app_lists[2];
static gint64 app_lists_mtime[2];

static void app_launcher_free(gpointer p)
{
	AppLauncher *a = p;
	g_free(a->name);
	g_free(a->path);
	g_free(a->prog);
	g_free(a);
}

static gint app_launcher_order(gconstpointer pa, gconstpointer pb)
{
	const AppLauncher *a = *(AppLauncher *const *)pa, *b = *(AppLauncher *const *)pb;
	g_autofree char *x = g_utf8_casefold(a->name, -1), *y = g_utf8_casefold(b->name, -1);
	return g_utf8_collate(x, y);
}

static GPtrArray *app_folder(int utilities)
{
	g_autofree char *dir = utilities ? g_build_filename(applications_dir(), "Utilities", NULL) : g_strdup(applications_dir());
	GStatBuf st;
	gint64 mtime = g_stat(dir, &st) == 0 ? (gint64)st.st_mtime : -1;
	if (app_lists[utilities] && mtime == app_lists_mtime[utilities])
		return app_lists[utilities];
	if (app_lists[utilities])
		g_ptr_array_unref(app_lists[utilities]);
	GPtrArray *list = app_lists[utilities] = g_ptr_array_new_with_free_func(app_launcher_free);
	app_lists_mtime[utilities] = mtime;
	g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
	const char *n;
	while (d && (n = g_dir_read_name(d))) {
		if (!g_str_has_suffix(n, ".desktop"))
			continue;
		g_autofree char *path = g_build_filename(dir, n, NULL);
		g_autoptr(GKeyFile) k = g_key_file_new();
		const char *g = "Desktop Entry";
		if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL) || g_key_file_get_boolean(k, g, "NoDisplay", NULL) ||
		    g_key_file_get_boolean(k, g, "Hidden", NULL))
			continue;
		g_autofree char *name = g_key_file_get_locale_string(k, g, "Name", NULL, NULL);
		g_autofree char *exec = g_key_file_get_string(k, g, "Exec", NULL);
		if (!name || !exec)
			continue;
		AppLauncher *a = g_new0(AppLauncher, 1);
		a->name = g_steal_pointer(&name);
		a->path = g_steal_pointer(&path);
		a->prog = program_of(exec);
		g_ptr_array_add(list, a);
	}
	g_ptr_array_sort(list, app_launcher_order);
	return list;
}

static void on_launcher(GtkMenuItem *m, gpointer u)
{
	(void)u;
	const char *path = g_object_get_data(G_OBJECT(m), "path");
	g_autoptr(GDesktopAppInfo) info = path ? g_desktop_app_info_new_from_filename(path) : NULL;
	if (info)
		g_app_info_launch(G_APP_INFO(info), NULL, NULL, NULL);
}

static void add_launchers(GtkWidget *menu, GPtrArray *list, GHashTable *seen)
{
	for (guint i = 0; i < list->len; i++) {
		AppLauncher *a = list->pdata[i];
		GtkWidget *m = menu_add(menu, a->name, G_CALLBACK(on_launcher), NULL);
		g_object_set_data_full(G_OBJECT(m), "path", g_strdup(a->path), g_free);
		g_hash_table_add(seen, g_strdup(a->name));
		if (a->prog)
			g_hash_table_add(seen, g_strdup(a->prog));
	}
}

/* The Programs menu, as the Mac's Applications folder: Launchpad, then every program
 * there by name and Utilities' in a submenu, so what's installed shows up at once.
 * Then menu.conf's shelves (and what packages and the App Store added to it) for G4
 * Linux's own programs that aren't in the folder. Without the folder, menu.conf's. */
static void fill_programs(GtkWidget *menu, gpointer u)
{
	(void)u;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(menu));
	for (GList *c = kids; c; c = c->next)
		gtk_widget_destroy(c->data);
	g_list_free(kids);
	g_autoptr(GKeyFile) k = settings("menu.conf");
	add_menu_d(k);
	add_store_apps(k);
	/* Launchpad first: every program, as a grid (launchpad.h). */
	menu_add(menu, "Launchpad", G_CALLBACK(on_run), "g4-shell --open launchpad");
	menu_line(menu);
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GPtrArray *apps = app_folder(0), *utils = app_folder(1);
	add_launchers(menu, apps, seen);
	if (utils->len) {
		GtkWidget *sub = gtk_menu_new();
		add_launchers(sub, utils, seen);
		style_menu(sub);
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(menu_add(menu, "Utilities", NULL, NULL)), sub);
	}
	if (apps->len || utils->len)
		menu_line(menu);
	/* The shelves in their order, System last (a shelf new to the menu, Games say,
	 * would otherwise come after it); each without what the folder has. */
	g_auto(GStrv) all = g_key_file_get_groups(k, NULL);
	g_autoptr(GPtrArray) order = g_ptr_array_new();
	for (char **g = all; g && *g; g++)
		if (g_strcmp0(*g, "System"))
			g_ptr_array_add(order, *g);
	if (g_key_file_has_group(k, "System"))
		g_ptr_array_add(order, "System");
	g_ptr_array_add(order, NULL);
	for (char **g = (char **)order->pdata; *g; g++) {
		GtkWidget *into = menu;
		if (g_strcmp0(*g, "Programs"))
			into = gtk_menu_new();
		int added = 0;
		g_auto(GStrv) keys = g_key_file_get_keys(k, *g, NULL, NULL);
		for (char **n = keys; n && *n; n++) {
			char *cmd = g_key_file_get_string(k, *g, *n, NULL);
			g_autofree char *prog = program_of(cmd), *bare = plain_name(*n);
			if (g_hash_table_contains(seen, bare) || (prog && g_hash_table_contains(seen, prog))) {
				g_free(cmd);
				continue;               /* (in the Applications folder) */
			}
			menu_add(into, *n, G_CALLBACK(on_run), cmd);
			added++;
		}
		if (into == menu) {
			if (added)
				menu_line(menu);
		} else if (added) {
			style_menu(into);
			gtk_menu_item_set_submenu(GTK_MENU_ITEM(menu_add(menu, *g, NULL, NULL)), into);
		} else
			g_object_ref_sink(into), g_object_unref(into);
	}
	style_menu(menu);
	gtk_widget_show_all(menu);
}

static GtkWidget *programs_menu(void)
{
	GtkWidget *menu = gtk_menu_new();
	fill_programs(menu, NULL);
	g_signal_connect(menu, "show", G_CALLBACK(fill_programs), NULL);
	return menu;
}

static void on_go(GtkMenuItem *m, const char *where)
{
	(void)m;
	g_autofree char *q = g_shell_quote(where);
	g_autofree char *cmd = g_strconcat("g4-files ", q, NULL);
	run(cmd);
}
static GtkWidget *go_menu(void)
{
	GtkWidget *menu = gtk_menu_new();
	const char *home = g_get_home_dir();
	menu_add(menu, "Applications", G_CALLBACK(on_go), (gpointer)applications_dir());
	menu_add(menu, "Home", G_CALLBACK(on_go), (gpointer)home);
	menu_line(menu);
	struct { const char *name; GUserDirectory d; } at[] = {
		{"Documents", G_USER_DIRECTORY_DOCUMENTS}, {"Downloads", G_USER_DIRECTORY_DOWNLOAD},
		{"Music", G_USER_DIRECTORY_MUSIC}, {"Pictures", G_USER_DIRECTORY_PICTURES}, {"Videos", G_USER_DIRECTORY_VIDEOS}};
	for (guint i = 0; i < G_N_ELEMENTS(at); i++) {
		const char *d = g_get_user_special_dir(at[i].d);
		menu_add(menu, at[i].name, G_CALLBACK(on_go), d ? (gpointer)d : g_build_filename(home, at[i].name, NULL));
	}
	menu_line(menu);
	menu_add(menu, "Discs and Drives", G_CALLBACK(on_go), "computer:///");
	menu_add(menu, "Trash", G_CALLBACK(on_go), "trash:///");
	style_menu(menu);
	return menu;
}

static Item *item_named(const char *name)
{
	for (guint i = 0; name && items && i < items->len; i++)
		if (!g_strcmp0(((Item *)items->pdata[i])->name, name))
			return items->pdata[i];
	return NULL;
}
/* Menu items keep the program's name, not the Dock's item, which may be gone by the time they're chosen. */
static Item *chosen_item(GtkMenuItem *m) { return item_named(g_object_get_data(G_OBJECT(m), "app")); }
static void on_app_new(GtkMenuItem *m, gpointer u) { (void)u; Item *it = chosen_item(m); if (it) launch(it); }
static void on_app_hide(GtkMenuItem *m, gpointer u)
{
	(void)u;
	Item *it = chosen_item(m);
	for (guint i = 0; it && i < it->wins->len; i++)
		minimise(g_array_index(it->wins, Window, i));
}
static void on_app_hide_others(GtkMenuItem *m, gpointer u)
{
	(void)u;
	Item *keep = chosen_item(m);
	for (guint i = 0; keep && i < items->len; i++) {
		Item *it = items->pdata[i];
		for (guint j = 0; it != keep && j < it->wins->len; j++)
			minimise(g_array_index(it->wins, Window, j));
	}
}
static void on_app_show_all(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	for (guint i = 0; i < items->len; i++) {
		Item *it = items->pdata[i];
		for (guint j = 0; j < it->wins->len; j++)
			activate(g_array_index(it->wins, Window, j));
	}
}
static void on_app_quit(GtkMenuItem *m, gpointer u)
{
	(void)u;
	Item *it = chosen_item(m);
	if (it)
		item_quit(it);
}
static GtkWidget *app_add(GtkWidget *menu, const char *label, GCallback cb, const char *app)
{
	GtkWidget *m = menu_add(menu, label, cb, NULL);
	g_object_set_data_full(G_OBJECT(m), "app", g_strdup(app), g_free);
	return m;
}

/* The program's .desktop file, by its windows' class (StartupWMClass, else its name).
 * Found once for each class (every launcher is read to find it: too slow on a G4 to do
 * each time the menu opens), then kept, found or not. */
static GHashTable *app_infos;
static void app_info_unref(gpointer p) { if (p) g_object_unref(p); }

static GDesktopAppInfo *app_info_find(const char *rname, const char *class);
static GDesktopAppInfo *app_info_for(Window w)
{
	g_autofree char *rname = NULL, *class = NULL;
	window_class(w, &rname, &class);
	if (!class && !rname)
		return NULL;
	if (!app_infos)
		app_infos = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, app_info_unref);
	g_autofree char *key = g_strconcat(class ? class : "", "\n", rname ? rname : "", NULL);
	gpointer found;
	if (!g_hash_table_lookup_extended(app_infos, key, NULL, &found)) {
		found = app_info_find(rname, class);
		g_hash_table_insert(app_infos, g_strdup(key), found);
	}
	return found ? g_object_ref(found) : NULL;
}

static GDesktopAppInfo *app_info_find(const char *rname, const char *class)
{
	GList *all = g_app_info_get_all();
	GDesktopAppInfo *found = NULL;
	for (GList *l = all; l && !found; l = l->next) {
		if (!G_IS_DESKTOP_APP_INFO(l->data))
			continue;
		GDesktopAppInfo *d = l->data;
		const char *wm = g_desktop_app_info_get_startup_wm_class(d);
		if (wm && ((class && !g_ascii_strcasecmp(wm, class)) || (rname && !g_ascii_strcasecmp(wm, rname))))
			found = g_object_ref(d);
	}
	g_list_free_full(all, g_object_unref);
	return found;
}

static void on_app_prefs(GtkMenuItem *m, gpointer u)
{
	(void)u;
	GDesktopAppInfo *d = g_object_get_data(G_OBJECT(m), "info");
	if (d)
		g_desktop_app_info_launch_action(d, "preferences", NULL);
}

static void on_app_menu(GtkWidget *menu, gpointer u)
{
	(void)u;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(menu));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	Item *it = last_active ? item_for(last_active) : NULL;
	if (it) {
		g_autofree char *hide = g_strdup_printf("Hide %s", it->name), *quit = g_strdup_printf("Quit %s", it->name);
		if (it->cmd) {
			app_add(menu, "New Window", G_CALLBACK(on_app_new), it->name);
			menu_line(menu);
		}
		/* Preferences…, when the program's .desktop file offers them ([Desktop Action
		 * preferences]: Files, Mail…), as the Mac's application menu has. */
		GDesktopAppInfo *info = last_active ? app_info_for(last_active) : NULL;
		gboolean prefs = FALSE;
		const char *const *acts = info ? g_desktop_app_info_list_actions(info) : NULL;
		for (int i = 0; acts && acts[i]; i++)
			prefs |= !strcmp(acts[i], "preferences");
		if (prefs) {
			GtkWidget *pm = menu_add(menu, "Preferences…", G_CALLBACK(on_app_prefs), NULL);
			g_object_set_data_full(G_OBJECT(pm), "info", g_object_ref(info), g_object_unref);
			menu_line(menu);
		}
		g_clear_object(&info);
		app_add(menu, hide, G_CALLBACK(on_app_hide), it->name);
		app_add(menu, "Hide Others", G_CALLBACK(on_app_hide_others), it->name);
		menu_add(menu, "Show All", G_CALLBACK(on_app_show_all), NULL);
		menu_line(menu);
		app_add(menu, quit, G_CALLBACK(on_app_quit), it->name);
	}
	gtk_widget_show_all(menu);
}

static void on_minimise_active(GtkMenuItem *m, gpointer u) { (void)m; (void)u; minimise(last_active); }
static void on_close_active(GtkMenuItem *m, gpointer u) { (void)m; (void)u; close_window(last_active); }
static void on_zoom_active(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	tell(last_active, "_NET_WM_STATE", 2, atom("_NET_WM_STATE_MAXIMIZED_VERT"), atom("_NET_WM_STATE_MAXIMIZED_HORZ"));
}
static void on_desktop(GtkMenuItem *m, gpointer n) { (void)m; tell(root, "_NET_CURRENT_DESKTOP", GPOINTER_TO_INT(n), 0, 0); }

static void on_window_menu(GtkWidget *menu, gpointer u)
{
	(void)u;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(menu));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	Window a = last_active;
	gboolean any = a && still_open(a);
	gtk_widget_set_sensitive(menu_add(menu, "Minimise", G_CALLBACK(on_minimise_active), NULL), any);
	gtk_widget_set_sensitive(menu_add(menu, "Zoom", G_CALLBACK(on_zoom_active), NULL), any);
	gtk_widget_set_sensitive(menu_add(menu, "Close", G_CALLBACK(on_close_active), NULL), any);
	menu_line(menu);
	unsigned long n, *v = prop(root, "_NET_CLIENT_LIST", &n);
	for (unsigned long i = 0; v && i < n; i++) {
		if (!ordinary(v[i]))
			continue;
		g_autofree char *t = window_title(v[i]);
		GtkWidget *m = gtk_check_menu_item_new_with_label(t);
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(m), v[i] == a);
		GtkWidget *l = gtk_bin_get_child(GTK_BIN(m));
		gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
		gtk_label_set_max_width_chars(GTK_LABEL(l), 40);
		g_signal_connect(m, "activate", G_CALLBACK(on_activate_window), GSIZE_TO_POINTER(v[i]));
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), m);
	}
	if (v)
		XFree(v);
	menu_line(menu);
	unsigned long *c = prop(root, "_NET_CURRENT_DESKTOP", &n);
	unsigned long now = c && n ? c[0] : 0;
	if (c)
		XFree(c);
	for (int i = 0; i < 4; i++) {
		g_autofree char *t = g_strdup_printf("Desktop %d", i + 1);
		GtkWidget *m = gtk_check_menu_item_new_with_label(t);
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(m), (unsigned long)i == now);
		g_signal_connect(m, "activate", G_CALLBACK(on_desktop), GINT_TO_POINTER(i));
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), m);
	}
	gtk_widget_show_all(menu);
}

/* ---- Battery, Wi-Fi, sound ---- */

static double number_in(const char *dir, const char *file)
{
	g_autofree char *path = g_build_filename(dir, file, NULL), *s = NULL;
	return g_file_get_contents(path, &s, NULL, NULL) ? g_ascii_strtod(s, NULL) : -1;
}

static void read_battery(void)
{
	battery = -1;
	charging = FALSE;
	GDir *d = g_dir_open("/sys/class/power_supply", 0, NULL);
	const char *n;
	while (d && (n = g_dir_read_name(d))) {
		g_autofree char *dir = g_build_filename("/sys/class/power_supply", n, NULL);
		double full = number_in(dir, "energy_full"), now = number_in(dir, "energy_avg"), pc = number_in(dir, "capacity");
		if (now < 0)
			now = number_in(dir, "energy_now");
		if (full > 0 && now >= 0)
			battery = CLAMP(100 * now / full, 0, 100);
		else if (pc >= 0)
			battery = pc;
		else
			continue;
		g_autofree char *path = g_build_filename(dir, "status", NULL), *s = NULL;
		charging = g_file_get_contents(path, &s, NULL, NULL) && g_str_has_prefix(s, "Charging");
		break;
	}
	if (d)
		g_dir_close(d);
}

static void read_wifi(void)
{
	/* A Wi-Fi card: a network interface the kernel's Wi-Fi layer drives. */
	wifi = -1;
	g_autoptr(GDir) d = g_dir_open("/sys/class/net", 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));) {
		g_autofree char *phy = g_build_filename("/sys/class/net", n, "phy80211", NULL);
		if (g_file_test(phy, G_FILE_TEST_EXISTS)) {
			wifi = 0;
			break;
		}
	}
	if (wifi < 0)
		return;
	/* Its signal, once it has joined a network: from iwd, which drives it (the
	 * kernel's older /proc/net/wireless is going, and warns whoever reads it). */
	g_autoptr(GPtrArray) nets = wifi_networks(NULL);
	for (guint i = 0; i < nets->len; i++) {
		Net *n = nets->pdata[i];
		if (n->connected) {
			double level = n->signal / 100.0;      /* iwd counts in hundredths of a dBm */
			wifi = level > -60 ? 3 : level > -72 ? 2 : 1;
			break;
		}
	}
}

static gboolean tas3004_drc;    /* the TAS3004's compressor (its DRC Range runs 0-239) */
static snd_mixer_t *mixer;
static gboolean mixer_tried;
static snd_mixer_elem_t *mixer_el;
/* The sound output changed (~/.asoundrc: a USB card, Bluetooth headphones): the default
 * mixer is taken again when it's next needed. */
static void mixer_forget(void)
{
	if (mixer)
		snd_mixer_close(mixer);
	mixer = NULL;
	mixer_el = NULL;
	mixer_tried = FALSE;
}
static snd_mixer_elem_t *mixer_elem(void)
{
	snd_mixer_elem_t *elem = mixer_el;
	gboolean tried = mixer_tried;
	if (!tried) {
		mixer_tried = TRUE;
		if (snd_mixer_open(&mixer, 0) < 0) {
			mixer = NULL;
			return NULL;
		}
		if (snd_mixer_attach(mixer, "default") < 0 || snd_mixer_selem_register(mixer, NULL, NULL) < 0 || snd_mixer_load(mixer) < 0)
			return NULL;
		tas3004_drc = volume_has_tas3004_drc(mixer);
		elem = mixer_el = volume_elem(mixer);
	}
	if (elem)
		snd_mixer_handle_events(mixer);
	return elem;
}
static void read_sound(void)
{
	snd_mixer_elem_t *e = mixer_elem();
	volume = -1;
	muted = FALSE;
	if (!e)
		return;
	long lo, hi, v;
	snd_mixer_selem_get_playback_volume_range(e, &lo, &hi);
	if (hi <= lo || snd_mixer_selem_get_playback_volume(e, 0, &v) < 0)
		return;
	hi = volume_top(e, lo, hi, tas3004_drc);
	volume = MIN(1.0, (double)(v - lo) / (hi - lo));
	int on = 1;
	if (snd_mixer_selem_has_playback_switch(e))
		snd_mixer_selem_get_playback_switch(e, 0, &on);
	muted = !on || volume <= 0;
}
static void set_sound(double v, int mute)
{
	snd_mixer_elem_t *e = mixer_elem();
	if (e) {
		long lo, hi;
		snd_mixer_selem_get_playback_volume_range(e, &lo, &hi);
		hi = volume_top(e, lo, hi, tas3004_drc);
		if (v >= 0)
			snd_mixer_selem_set_playback_volume_all(e, lo + CLAMP(v, 0, 1) * (hi - lo));
		if (snd_mixer_selem_has_playback_switch(e))
			snd_mixer_selem_set_playback_switch_all(e, !mute);
	}
	read_sound();
	gtk_widget_queue_draw(sound_area);
}

/* ---- The volume keys, and the picture they bring up ---- */

/* As on the Mac: a dark rounded square low in the middle of the screen, a
 * speaker and sixteen blocks for the level, gone a moment after the last
 * press. With the compositor's glass, the frosted desktop under it, darkened;
 * without, what is under it is copied as it appears, and darkened. */
#define BEZEL 200
static GtkWidget *bezel;
static cairo_surface_t *bezel_under;
static guint bezel_timer;

static gboolean bezel_hide(gpointer u)
{
	(void)u;
	bezel_timer = 0;
	gtk_widget_hide(bezel);
	g_clear_pointer(&bezel_under, cairo_surface_destroy);
	return G_SOURCE_REMOVE;
}

/* A speaker facing right, and as many sound waves as it is loud. */
static void speaker(cairo_t *cr, double cx, double cy, int waves)
{
	cairo_move_to(cr, cx - 34, cy - 11);
	cairo_line_to(cr, cx - 22, cy - 11);
	cairo_line_to(cr, cx - 4, cy - 28);
	cairo_line_to(cr, cx - 4, cy + 28);
	cairo_line_to(cr, cx - 22, cy + 11);
	cairo_line_to(cr, cx - 34, cy + 11);
	cairo_close_path(cr);
	cairo_fill(cr);
	cairo_set_line_width(cr, 5);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	for (int i = 0; i < waves; i++) {
		cairo_new_sub_path(cr);
		cairo_arc(cr, cx - 2, cy, 13 + i * 11, -G_PI / 4, G_PI / 4);
		cairo_stroke(cr);
	}
}

static gboolean on_bezel_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	gboolean glass = g4_glass_on(w);
	if (glass) {
		cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
		cairo_set_source_rgba(cr, 0, 0, 0, 0);
		cairo_paint(cr);
		cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	} else if (bezel_under) {
		cairo_set_source_surface(cr, bezel_under, 0, 0);
		cairo_paint(cr);
	}
	rounded(cr, 0, 0, BEZEL, BEZEL, 22);
	cairo_set_source_rgba(cr, 0, 0, 0, glass ? .45 : .5);
	cairo_fill(cr);
	double level = muted ? 0 : CLAMP(volume, 0, 1);
	int waves = level <= 0 ? 0 : level < .34 ? 1 : level < .67 ? 2 : 3;
	cairo_set_source_rgba(cr, 1, 1, 1, .92);
	speaker(cr, BEZEL / 2.0 - 2, 86, waves);
	int lit = (int)lround(level * 16);
	for (int i = 0; i < 16; i++) {
		cairo_rectangle(cr, 21 + i * 10, 160, 8, 8);
		cairo_set_source_rgba(cr, 1, 1, 1, i < lit ? .92 : .22);
		cairo_fill(cr);
	}
	return TRUE;
}

static void show_bezel(void)
{
	int x = MX + (SW - BEZEL) / 2, y = MY + SH * 7 / 10 - BEZEL / 2;
	if (!bezel) {
		bezel = gtk_window_new(GTK_WINDOW_POPUP);
		gtk_window_set_default_size(GTK_WINDOW(bezel), BEZEL, BEZEL);
		gtk_widget_set_app_paintable(bezel, TRUE);
		g4_glass_whole(bezel, 22);      /* (glass: the frosted desktop under it, corners of 22) */
		g_signal_connect(bezel, "draw", G_CALLBACK(on_bezel_draw), NULL);
		gtk_window_move(GTK_WINDOW(bezel), x, y);
		gtk_widget_realize(bezel);
		cut(gtk_widget_get_window(bezel), BEZEL, BEZEL, 22);
	}
	if (!gtk_widget_get_visible(bezel)) {
		GdkPixbuf *under = g4_glass_on(bezel) ? NULL : gdk_pixbuf_get_from_window(gdk_get_default_root_window(), x, y, BEZEL, BEZEL);
		if (under) {
			bezel_under = gdk_cairo_surface_create_from_pixbuf(under, 1, NULL);
			g_object_unref(under);
		}
		gtk_window_move(GTK_WINDOW(bezel), x, y);
		gtk_widget_show(bezel);
	}
	gtk_widget_queue_draw(bezel);
	if (bezel_timer)
		g_source_remove(bezel_timer);
	bezel_timer = g_timeout_add(1500, bezel_hide, NULL);
}

/* The keys (on the PowerBook, F3 to F5): down and up in sixteenths, either
 * bringing the sound back if it was off, and mute. */
static KeyCode key_up, key_down, key_mute;
static void volume_key(KeyCode k)
{
	static double before = .5;           /* for a control with no on/off switch */
	if (hardware_test) {                 /* the preview: no sound card */
		if (k == key_mute)
			muted = !muted;
		else {
			volume = CLAMP(round(volume * 16 + (k == key_up ? 1 : -1)) / 16, 0, 1);
			muted = FALSE;
		}
		gtk_widget_queue_draw(sound_area);
		show_bezel();
		return;
	}
	snd_mixer_elem_t *e = mixer_elem();
	read_sound();
	if (!e || volume < 0)
		return;
	if (k != key_mute)
		set_sound(round(volume * 16 + (k == key_up ? 1 : -1)) / 16, FALSE);
	else if (snd_mixer_selem_has_playback_switch(e))
		set_sound(-1, !muted);
	else if (volume > 0) {
		before = volume;
		set_sound(0, FALSE);
	} else
		set_sound(before, FALSE);
	show_bezel();
}

static void grab_volume_keys(void)
{
	key_up = XKeysymToKeycode(dpy, XF86XK_AudioRaiseVolume);
	key_down = XKeysymToKeycode(dpy, XF86XK_AudioLowerVolume);
	key_mute = XKeysymToKeycode(dpy, XF86XK_AudioMute);
	KeyCode keys[] = {key_up, key_down, key_mute};
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	for (int i = 0; i < 3; i++)
		if (keys[i])
			XGrabKey(dpy, keys[i], AnyModifier, root, False, GrabModeAsync, GrabModeAsync);
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
}

static void read_hardware(void)
{
	if (hardware_test) {
		battery = 84; charging = FALSE; wifi = 3; volume = .7;
	} else {
		read_battery();
		read_wifi();
		read_sound();
	}
	gtk_widget_set_visible(battery_item, battery >= 0 && bar_battery);
	gtk_widget_set_visible(wifi_item, wifi >= 0);
	gtk_widget_set_visible(sound_item, volume >= 0);
	gtk_widget_set_visible(battery_label, bar_percentage);
	if (battery >= 0 && bar_percentage) {
		g_autofree char *t = g_strdup_printf("%.0f%%", battery);
		gtk_label_set_text(GTK_LABEL(battery_label), t);
	}
	gtk_widget_queue_draw(bar);
}

static void ink(GtkWidget *w, cairo_t *cr, double alpha)
{
	/* The color of the text beside it: white on a blue menu title. */
	GtkWidget *item = gtk_widget_get_ancestor(w, GTK_TYPE_MENU_ITEM);
	GdkRGBA c;
	GtkStyleContext *s = gtk_widget_get_style_context(item);
	gtk_style_context_get_color(s, gtk_style_context_get_state(s), &c);
	cairo_set_source_rgba(cr, c.red, c.green, c.blue, c.alpha * alpha);
}
static gboolean draw_battery(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	/* As the Mac's: 24 by 12 with the nub at the right, the charge inside (red when
	 * it's low), and a bolt over it while charging. */
	double y = floor((gtk_widget_get_allocated_height(w) - 12) / 2.);
	cairo_set_line_width(cr, 1);
	ink(w, cr, .8);                         /* (a firm outline, as the Mac's: on whole pixels) */
	rounded(cr, .5, y + .5, 21, 11, 3.2);
	cairo_stroke(cr);
	rounded(cr, 22.5, y + 4, 1.8, 4, .9);
	cairo_fill(cr);
	if (battery <= 10 && !charging)
		cairo_set_source_rgb(cr, .93, .22, .2);
	else
		ink(w, cr, charging ? .5 : 1);
	rounded(cr, 2, y + 2, MAX(2.5, 18 * CLAMP(battery, 0, 100) / 100), 8, 1.8);
	cairo_fill(cr);
	if (charging) {
		double cx = 11, cy = y + 6;
		cairo_move_to(cr, cx + 1.6, cy - 5.6);
		cairo_line_to(cr, cx - 3.4, cy + .8);
		cairo_line_to(cr, cx - .2, cy + .8);
		cairo_line_to(cr, cx - 1.6, cy + 5.6);
		cairo_line_to(cr, cx + 3.4, cy - .8);
		cairo_line_to(cr, cx + .2, cy - .8);
		cairo_close_path(cr);
		ink(w, cr, 1);
		cairo_fill(cr);
	}
	return TRUE;
}
static gboolean draw_wifi(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	/* The Mac's size: 20 across, 14 high (a quarter circle, its point at the bottom). */
	double x = gtk_widget_get_allocated_width(w) / 2., y = gtk_widget_get_allocated_height(w) / 2. + 7;
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
	for (int i = 3; i >= 1; i--) {
		ink(w, cr, wifi >= i ? 1 : .28);
		if (i == 1) {
			cairo_move_to(cr, x, y);
			cairo_arc(cr, x, y, 4.6, -G_PI * .75, -G_PI * .25);
			cairo_close_path(cr);
			cairo_fill(cr);
		} else {
			cairo_set_line_width(cr, 2.1);
			cairo_arc(cr, x, y, i == 2 ? 8.6 : 12.9, -G_PI * .75, -G_PI * .25);
			cairo_stroke(cr);
		}
	}
	return TRUE;
}
static gboolean draw_sound(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	/* The Mac's: a speaker 6 high on whole pixels, and three waves, 18 across. */
	double y = floor(gtk_widget_get_allocated_height(w) / 2.);
	ink(w, cr, 1);
	cairo_move_to(cr, 0, y - 3);
	cairo_line_to(cr, 3, y - 3);
	cairo_line_to(cr, 8, y - 7);
	cairo_line_to(cr, 8, y + 7);
	cairo_line_to(cr, 3, y + 3);
	cairo_line_to(cr, 0, y + 3);
	cairo_close_path(cr);
	cairo_fill(cr);
	cairo_set_line_width(cr, 1.7);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	for (int i = 0; i < 3; i++) {
		ink(w, cr, !muted && volume > i * .33 ? 1 : .25);
		cairo_arc(cr, 8, y, 3.4 + 3.1 * i, -.85, .85);
		cairo_stroke(cr);
	}
	return TRUE;
}

static gboolean on_sound_scroll(GtkWidget *w, GdkEventScroll *e, gpointer u)
{
	(void)w; (void)u;
	set_sound(volume + (e->direction == GDK_SCROLL_UP ? .06 : -.06), FALSE);
	return TRUE;
}
/* A help session: the G4 Linux team working on this Mac (g4-help-agent). Its sign
 * stays in the menu bar while it runs, so its owner always knows. */
static void read_help(void)
{
	g_autofree char *state = NULL, *pid = NULL;
	char *status = NULL;
	if (g_file_get_contents("/var/lib/g4-help/state", &state, NULL, NULL) &&
	    g_file_get_contents("/var/lib/g4-help/agent.pid", &pid, NULL, NULL)) {
		long n = strtol(pid, NULL, 10);
		if (n > 0 && (kill(n, 0) == 0 || errno == EPERM)) {
			char *at = strstr(state, "status=");
			if (at == state || (at && at[-1] == '\n'))
				status = g_strndup(at + 7, strcspn(at + 7, "\n"));
		}
	}
	gboolean was = help_status != NULL;
	g_free(help_status);
	help_status = status;
	gtk_widget_set_visible(help_item, status != NULL);
	if (was || status)
		gtk_widget_queue_draw(help_area);
}

static gboolean draw_help(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double cx = gtk_widget_get_allocated_width(w) / 2.0, cy = BAR / 2.0, r = 6.2;
	gboolean away = help_status && (!strcmp(help_status, "reconnecting") || !strcmp(help_status, "paused"));
	ink(w, cr, away ? .45 : 1);
	cairo_set_line_width(cr, 3.2);
	/* A lifebuoy: a ring in four bands. */
	for (int i = 0; i < 4; i++) {
		cairo_new_sub_path(cr);
		cairo_arc(cr, cx, cy, r, i * G_PI / 2 + .18, i * G_PI / 2 + G_PI / 2 - .18);
		cairo_stroke(cr);
	}
	cairo_set_line_width(cr, 1);
	cairo_arc(cr, cx, cy, r + 2.1, 0, 2 * G_PI);
	cairo_stroke(cr);
	if (help_status && !strcmp(help_status, "working")) {   /* the team is here */
		cairo_arc(cr, cx + 6.5, cy - 6, 2.6, 0, 2 * G_PI);
		cairo_set_source_rgb(cr, .2, .75, .3);
		cairo_fill(cr);
	}
	return TRUE;
}

static void on_help_menu(GtkWidget *menu, gpointer u)
{
	(void)u;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(menu));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	const char *s = help_status ? help_status : "";
	const char *say = !strcmp(s, "working") ? "Help Session: the G4 Linux team is working"
		: !strcmp(s, "reconnecting") ? "Help Session: reconnecting…"
		: !strcmp(s, "paused") ? "Help Session: carrying on shortly…"
		: "Help Session: waiting for the G4 Linux team";
	gtk_widget_set_sensitive(menu_add(menu, say, NULL, NULL), FALSE);
	menu_line(menu);
	menu_add(menu, "Show Help Improve G4 Linux…", G_CALLBACK(on_run), "g4-help");
	menu_add(menu, "Stop Session", G_CALLBACK(on_run), "pkexec /usr/libexec/g4linux/g4-help-stop");
	gtk_widget_show_all(menu);
}

/* ~/.config/g4linux's KEY=VALUE files (System Settings writes them, as kv.c): a key's
 * value (NULL when it isn't there), or a yes or no (`fallback` when it isn't). */
static char *conf_get(const char *text, const char *key)
{
	size_t n = strlen(key);
	for (const char *l = text; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
		while (*l == ' ' || *l == '\t')
			l++;
		if (!strncmp(l, key, n) && l[n] == '=') {
			const char *v = l + n + 1, *end = strchr(v, '\n');
			return g_strstrip(g_strndup(v, end ? (gsize)(end - v) : strlen(v)));
		}
	}
	return NULL;
}

static gboolean conf_bool(const char *text, const char *key, gboolean fallback)
{
	g_autofree char *v = conf_get(text, key);
	if (!v)
		return fallback;
	return !g_ascii_strcasecmp(v, "yes") || !strcmp(v, "1") || !g_ascii_strcasecmp(v, "true");
}

/* One key of such a file set, the rest kept as they were. */
static void conf_set(const char *name, const char *key, const char *value)
{
	g_autofree char *f = settings_file(name), *text = NULL, *dir = g_path_get_dirname(f);
	g_file_get_contents(f, &text, NULL, NULL);
	g_auto(GStrv) lines = g_strsplit(text ? text : "", "\n", -1);
	GString *out = g_string_new(NULL);
	gboolean set = FALSE;
	size_t n = strlen(key);
	for (char **l = lines; *l; l++) {
		if (!**l && !l[1])
			break;                          /* (after the last line's newline) */
		const char *k = *l + strspn(*l, " \t");
		if (!strncmp(k, key, n) && k[n] == '=') {
			if (!set)
				g_string_append_printf(out, "%s=%s\n", key, value);
			set = TRUE;
		} else
			g_string_append_printf(out, "%s\n", *l);
	}
	if (!set)
		g_string_append_printf(out, "%s=%s\n", key, value);
	g_mkdir_with_parents(dir, 0700);
	g_file_set_contents(f, out->str, out->len, NULL);
	g_string_free(out, TRUE);
}

/* The clock, as the Mac's Date & Time > Clock (~/.config/g4linux/clock, from System
 * Settings): "Thu 9:46 AM" unless told otherwise.
 *   24-hour=no  show-weekday=yes  show-date=no  flash-separators=no  show-clock=yes
 * In this Mac's time zone (/etc/timezone, read again when System Settings changes it:
 * GLib keeps the zone it first read for the life of the program). Its figures are all
 * as wide (Inter's tabular figures), so it doesn't move as the minutes go by. Flashing,
 * a timer each second takes the colon away and puts it back; without, the 5-second tick
 * keeps it. */
static gboolean clock_24, clock_weekday = TRUE, clock_date, clock_flash, clock_shown = TRUE;
static GTimeZone *clock_zone;
static guint clock_flasher;
static GtkWidget *clock_item;
static void clock_update(void);
static gboolean clock_flash_tick(gpointer u);

static void load_clock(void)
{
	g_autofree char *f = settings_file("clock"), *text = NULL, *zone = NULL;
	g_file_get_contents(f, &text, NULL, NULL);
	clock_24 = conf_bool(text, "24-hour", FALSE);
	clock_weekday = conf_bool(text, "show-weekday", TRUE);
	clock_date = conf_bool(text, "show-date", FALSE);
	clock_flash = conf_bool(text, "flash-separators", FALSE);
	clock_shown = conf_bool(text, "show-clock", TRUE);
	g_clear_pointer(&clock_zone, g_time_zone_unref);
	if (g_file_get_contents("/etc/timezone", &zone, NULL, NULL) && *g_strstrip(zone))
		clock_zone = g_time_zone_new_identifier(zone);
	if (clock_item)
		gtk_widget_set_visible(clock_item, clock_shown);
	if (clock_flash && clock_shown && !clock_flasher) {
		/* From the next second on (so the colon goes with the seconds). */
		gint64 us = g_get_real_time() % G_USEC_PER_SEC;
		clock_flasher = g_timeout_add((guint)((G_USEC_PER_SEC - us) / 1000) + 1, clock_flash_tick, GINT_TO_POINTER(1));
	} else if ((!clock_flash || !clock_shown) && clock_flasher) {
		g_source_remove(clock_flasher);
		clock_flasher = 0;
	}
}

static void clock_update(void)
{
	if (!clock_label || !clock_shown)
		return;
	g_autoptr(GDateTime) t = clock_zone ? g_date_time_new_now(clock_zone) : g_date_time_new_now_local();
	g_autofree char *fmt = g_strconcat(clock_weekday ? "%a " : "", clock_date ? "%-d %b " : "",
					   clock_24 ? "%H:%M" : "%-I:%M %p", NULL);
	g_autofree char *text = g_date_time_format(t, fmt);
	if (clock_flash && g_date_time_get_second(t) % 2) {
		/* The colon gone for this second: there, but clear, so nothing moves. */
		g_autofree char *safe = g_markup_escape_text(text, -1);
		g_auto(GStrv) parts = g_strsplit(safe, ":", 2);
		g_autofree char *m = g_strjoinv("<span alpha=\"1\">:</span>", parts);
		gtk_label_set_markup(GTK_LABEL(clock_label), m);
	} else
		gtk_label_set_text(GTK_LABEL(clock_label), text);
}

static gboolean clock_flash_tick(gpointer u)
{
	clock_update();
	if (u) {                                    /* the first, on the second: then each second */
		clock_flasher = g_timeout_add(1000, clock_flash_tick, NULL);
		return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

/* The menu bar's other options (~/.config/g4linux/menubar: System Settings' Energy Saver
 * and Desktop & Dock, and the battery's own menu):
 *   battery=yes               the battery's item (on a Mac with one)
 *   battery-percentage=no     its charge in figures beside it
 *   bluetooth=yes             Bluetooth's item (on a Mac with Bluetooth: System Settings' Bluetooth)
 *   processor=no              the processor's load and temperature, with Activity
 *                             Monitor and System Information in its window */
static GtkWidget *stats_item;
static guint stats_timer;
static void read_hardware(void);
static void bt_show(void);
static gboolean stats_tick(gpointer u);

static void load_menubar(void)
{
	g_autofree char *f = settings_file("menubar"), *text = NULL;
	g_file_get_contents(f, &text, NULL, NULL);
	bar_battery = conf_bool(text, "battery", TRUE);
	bar_percentage = conf_bool(text, "battery-percentage", FALSE);
	bar_processor = conf_bool(text, "processor", FALSE);
	bar_bluetooth = conf_bool(text, "bluetooth", TRUE);
	bt_show();
	gm_programs_wanted = conf_bool(text, "programs", FALSE);
	gm_rest();
	if (stats_item) {
		gtk_widget_set_visible(stats_item, bar_processor);
		/* Looked at only while it's there to be seen: nothing every 2 s otherwise. */
		if (bar_processor && !stats_timer) {
			stats_tick(NULL);               /* (a first look, and its width) */
			stats_timer = g_timeout_add_seconds(2, stats_tick, NULL);
		} else if (!bar_processor && stats_timer) {
			g_source_remove(stats_timer);
			stats_timer = 0;
		}
	}
	if (battery_item)
		read_hardware();
}

static gboolean tick(gpointer u)
{
	(void)u;
	update_trash();
	read_help();
	clock_update();
	static int n;
	if (n++ % 6 == 0)
		read_hardware();
	return TRUE;
}

/* ---- Little windows under the menu bar: the calendar, the volume ---- */

static gboolean on_pop_click(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	GtkAllocation a;
	gtk_widget_get_allocation(w, &a);
	int x, y;
	gdk_window_get_origin(gtk_widget_get_window(w), &x, &y);
	if (e->x_root < x || e->y_root < y || e->x_root >= x + a.width || e->y_root >= y + a.height) {
		gtk_grab_remove(w);
		gdk_seat_ungrab(gdk_display_get_default_seat(gdk_display_get_default()));
		gtk_widget_hide(w);
		return TRUE;
	}
	return FALSE;
}
static GtkWidget *pop_new(GtkWidget *child)
{
	GtkWidget *w = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_style_context_add_class(gtk_widget_get_style_context(w), "g4-pop");
	gtk_container_add(GTK_CONTAINER(w), child);
	gtk_widget_add_events(w, GDK_BUTTON_PRESS_MASK);
	g_signal_connect(w, "button-press-event", G_CALLBACK(on_pop_click), NULL);
	gtk_widget_show_all(child);
	return w;
}
static void pop_show(GtkWidget *w, int middle)
{
	GtkRequisition r;
	gtk_widget_get_preferred_size(w, NULL, &r);
	gtk_window_move(GTK_WINDOW(w), CLAMP(middle - r.width / 2, MX + 6, MX + SW - r.width - 6), MY + BAR + 4);
	gtk_widget_show(w);
	cut(gtk_widget_get_window(w), r.width, r.height, 9);
	gdk_seat_grab(gdk_display_get_default_seat(gdk_display_get_default()), gtk_widget_get_window(w),
		      GDK_SEAT_CAPABILITY_ALL_POINTING, TRUE, NULL, NULL, NULL, NULL);
	gtk_grab_add(w);
}
static int middle_of(GtkWidget *w)
{
	GtkAllocation a;
	gtk_widget_get_allocation(w, &a);
	int x = 0, y = 0;
	gdk_window_get_origin(gtk_widget_get_window(w), &x, &y);
	return x + a.x + a.width / 2;
}

static gboolean on_clock(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)e; (void)u;
	static GtkWidget *pop, *cal;
	if (!pop) {
		cal = gtk_calendar_new();
		pop = pop_new(cal);
	}
	g_autoptr(GDateTime) t = g_date_time_new_now_local();
	gtk_calendar_select_month(GTK_CALENDAR(cal), g_date_time_get_month(t) - 1, g_date_time_get_year(t));
	gtk_calendar_select_day(GTK_CALENDAR(cal), g_date_time_get_day_of_month(t));
	pop_show(pop, middle_of(w));
	return TRUE;
}

static void on_slide(GtkRange *r, gpointer u)
{
	(void)u;
	double v = gtk_range_get_value(r);
	if (fabs(v - volume) > .004)
		set_sound(v, FALSE);
}
static gboolean on_sound(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	static GtkWidget *pop, *slide;
	if (e->button != 1) {
		set_sound(-1, !muted);     /* any other button: mute */
		return TRUE;
	}
	if (!pop) {
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
		gtk_container_set_border_width(GTK_CONTAINER(box), 10);
		GtkWidget *l = gtk_label_new("Sound");
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_style_context_add_class(gtk_widget_get_style_context(l), "g4-app");
		slide = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, .02);
		gtk_scale_set_draw_value(GTK_SCALE(slide), FALSE);
		gtk_widget_set_size_request(slide, 210, -1);
		g_signal_connect(slide, "value-changed", G_CALLBACK(on_slide), NULL);
		gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), slide, FALSE, FALSE, 0);
		pop = pop_new(box);
	}
	read_sound();
	gtk_range_set_value(GTK_RANGE(slide), volume);
	pop_show(pop, middle_of(w));
	return TRUE;
}

/* Activity (temperatures, clocks, load, power, with live graphs) and Energy Saver. */
#include "stats.h"

/* ---- Putting the bar together ---- */

static gboolean on_bar_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	cairo_set_source_surface(cr, bar_glass, 0, 0);
	cairo_paint(cr);
	return FALSE;
}

/* The menu bar: solid, as the Mac's with Reduce Transparency on (Dylan: no see-through
 * glass, and no blurring the wallpaper for it each time it changes): light grey with a
 * hairline under it, or in Dark a dark grey. */
static void paint_bar_glass(void)
{
	if (bar_glass)
		cairo_surface_destroy(bar_glass);
	bar_glass = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SW, BAR);
	bar_dark = look_dark;
	cairo_t *cr = cairo_create(bar_glass);
	if (bar_dark)
		cairo_set_source_rgb(cr, 0x2b / 255.0, 0x2b / 255.0, 0x2b / 255.0);
	else
		cairo_set_source_rgb(cr, 0xec / 255.0, 0xec / 255.0, 0xec / 255.0);
	cairo_paint(cr);
	if (bar_dark)
		cairo_set_source_rgb(cr, 0x14 / 255.0, 0x14 / 255.0, 0x14 / 255.0);
	else
		cairo_set_source_rgb(cr, 0xc6 / 255.0, 0xc6 / 255.0, 0xc6 / 255.0);
	cairo_rectangle(cr, 0, BAR - 1, SW, 1);
	cairo_fill(cr);
	cairo_destroy(cr);
	GtkStyleContext *s = gtk_widget_get_style_context(bar);
	if (bar_dark)
		gtk_style_context_add_class(s, "dark");
	else
		gtk_style_context_remove_class(s, "dark");
}

static GtkWidget *bar_item(GtkWidget *menubar, GtkWidget *child, GtkWidget *menu)
{
	GtkWidget *m = gtk_menu_item_new();
	gtk_container_add(GTK_CONTAINER(m), child);
	if (menu)
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(m), menu);
	gtk_menu_shell_append(GTK_MENU_SHELL(menubar), m);
	return m;
}

static GtkWidget *drawing(int w, GCallback draw)
{
	GtkWidget *a = gtk_drawing_area_new();
	gtk_widget_set_size_request(a, w, BAR);
	g_signal_connect(a, "draw", draw, NULL);
	return a;
}

static GtkWidget *panel(const char *role)
{
	GtkWidget *w = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(w), role);
	gtk_window_set_role(GTK_WINDOW(w), role);
	gtk_window_set_type_hint(GTK_WINDOW(w), GDK_WINDOW_TYPE_HINT_DOCK);
	gtk_window_set_decorated(GTK_WINDOW(w), FALSE);
	gtk_window_set_accept_focus(GTK_WINDOW(w), FALSE);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(w), TRUE);
	gtk_window_set_keep_above(GTK_WINDOW(w), TRUE);
	gtk_window_stick(GTK_WINDOW(w));
	gtk_widget_set_app_paintable(w, TRUE);
	return w;
}

/* ---- G4 Linux 27: notifications, in place of dunst (notify.h) ---- */
#include "notify.h"
/* ---- end of notifications ---- */

/* ---- G4 Linux 27: screenshots and recording, Search, folders in the Dock ---- */
#include "capture.h"
#include "shortcuts.h"
#include "search.h"
#include "launchpad.h"
#include "stacks.h"
#include "badges.h"
#include "hotcorners.h"
#include "globalmenu.h"
#include "bluetooth.h"

static void make_bar(void)
{
	bar = panel("menubar");
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "g4-bar");
	gtk_window_set_default_size(GTK_WINDOW(bar), SW, BAR);
	gtk_widget_set_size_request(bar, SW, BAR);
	g_signal_connect(bar, "draw", G_CALLBACK(on_bar_draw), NULL);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_container_add(GTK_CONTAINER(bar), box);

	GtkWidget *left = gtk_menu_bar_new(), *right = gtk_menu_bar_new();
	gtk_box_pack_start(GTK_BOX(box), left, FALSE, FALSE, 4);
	gtk_box_pack_end(GTK_BOX(box), right, FALSE, FALSE, 7);   /* (the last item's drawing has 3 to spare) */

	GtkWidget *g4 = gtk_menu_new();
	g_signal_connect(g4, "show", G_CALLBACK(on_g4_menu), NULL);
	menu_add(g4, "About", G_CALLBACK(about), NULL);
	style_menu(g4);
	GtkWidget *logo = bar_item(left, gtk_image_new_from_file(DATA "/icons/menu-g4.png"), g4);
	gtk_style_context_add_class(gtk_widget_get_style_context(logo), "g4-logo");   /* (where the Mac's apple is) */

	app_label = gtk_label_new("");
	gtk_style_context_add_class(gtk_widget_get_style_context(app_label), "g4-app");
	window_menu = gtk_menu_new();
	GtkWidget *app_menu = gtk_menu_new();
	g_signal_connect(app_menu, "show", G_CALLBACK(on_app_menu), NULL);
	menu_add(app_menu, "Quit", NULL, NULL);
	style_menu(app_menu);
	app_item = bar_item(left, app_label, app_menu);
	/* Then the program in front's own menus, as the Mac's (globalmenu.h); and G4 Linux's
	 * own beside or instead of them: Programs (only if it's asked for: Launchpad, the Dock
	 * and Applications have them), Go and Window. */
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0), *rest = gtk_menu_bar_new();
	gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), rest, FALSE, FALSE, 0);
	GtkWidget *programs = bar_item(rest, gtk_label_new("Programs"), programs_menu());
	GtkWidget *go = bar_item(rest, gtk_label_new("Go"), go_menu());
	g_signal_connect(window_menu, "show", G_CALLBACK(on_window_menu), NULL);
	menu_add(window_menu, "Minimise", NULL, NULL);
	style_menu(window_menu);
	GtkWidget *win = bar_item(rest, gtk_label_new("Window"), window_menu);
	GtkWidget *mine[3] = {programs, go, win};
	for (int i = 0; i < 3; i++) {
		gtk_widget_show_all(mine[i]);             /* (their words shown: then only the items come and go) */
		gtk_widget_set_no_show_all(mine[i], TRUE);
	}
	globalmenu_start(row, programs, go, win);

	/* The right-hand side, as the Mac's: the extras first (the recording's stop button,
	 * Help, the processor when it's asked for), then Bluetooth, Wi-Fi, Sound, the battery, the clock,
	 * Search and the notifications. Each drawing is as wide as what it draws and each
	 * item has the same padding (.g4-right), so they're all the same distance apart. */
	gtk_style_context_add_class(gtk_widget_get_style_context(right), "g4-right");
	capture_bar_item(right);              /* (capture.h) */

	GtkWidget *hm = gtk_menu_new();
	g_signal_connect(hm, "show", G_CALLBACK(on_help_menu), NULL);
	menu_add(hm, "Help Session", NULL, NULL);
	style_menu(hm);
	help_area = drawing(18, G_CALLBACK(draw_help));
	help_item = bar_item(right, help_area, hm);

	stats_area = drawing(21, G_CALLBACK(draw_stats));   /* the bars; and "35°" where it's known (stats_size) */
	stats_item = bar_item(right, stats_area, NULL);
	g_signal_connect(stats_item, "button-press-event", G_CALLBACK(on_stats), NULL);

	bluetooth_bar_item(right);            /* (bluetooth.h: only on a Mac with Bluetooth) */

	GtkWidget *net = gtk_menu_new();
	g_signal_connect(net, "show", G_CALLBACK(on_wifi_menu), NULL);
	menu_add(net, "Wi-Fi Networks…", NULL, NULL);
	style_menu(net);
	wifi_area = drawing(20, G_CALLBACK(draw_wifi));
	wifi_item = bar_item(right, wifi_area, net);

	sound_area = drawing(18, G_CALLBACK(draw_sound));
	sound_item = bar_item(right, sound_area, NULL);
	g_signal_connect(sound_item, "button-press-event", G_CALLBACK(on_sound), NULL);
	gtk_widget_add_events(sound_item, GDK_SCROLL_MASK);
	g_signal_connect(sound_item, "scroll-event", G_CALLBACK(on_sound_scroll), NULL);

	/* Figures all as wide (Inter's tabular ones): the clock and the charge don't move. */
	PangoAttrList *tnum = pango_attr_list_new();
	pango_attr_list_insert(tnum, pango_attr_font_features_new("tnum 1"));

	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	battery_label = gtk_label_new("");
	gtk_label_set_attributes(GTK_LABEL(battery_label), tnum);
	battery_area = drawing(24, G_CALLBACK(draw_battery));
	gtk_box_pack_start(GTK_BOX(b), battery_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), battery_area, FALSE, FALSE, 0);
	battery_item = bar_item(right, b, energy_menu());

	clock_label = gtk_label_new("");
	gtk_label_set_attributes(GTK_LABEL(clock_label), tnum);
	pango_attr_list_unref(tnum);
	clock_item = bar_item(right, clock_label, NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(clock_item), "g4-clock");
	g_signal_connect(clock_item, "button-press-event", G_CALLBACK(on_clock), NULL);
	search_bar_item(right);               /* (search.h) */
	notify_bar_item(right);               /* (notify.h, which starts the service) */
	gtk_widget_show_all(box);
	gtk_widget_set_no_show_all(help_item, TRUE);
	gtk_widget_set_no_show_all(stats_item, TRUE);
	gtk_widget_set_no_show_all(battery_label, TRUE);
	gtk_widget_set_no_show_all(clock_item, TRUE);
	gtk_widget_hide(stats_item);
	read_help();
}

/* ---- Keeping up with the windows ---- */

/* Say where each window's Dock icon is (_NET_WM_ICON_GEOMETRY): minimising pours
 * the window into it (the compositor's Genie). Written only when its slot moves. */
static void place_icons(void)
{
	long dx = MX + (SW - dock_w) / 2, dy = MY + SH - DOCK_H - DOCK_UP;
	for (guint i = 0; i < items->len; i++) {
		Item *it = items->pdata[i];
		long g[4] = {dx + it->x + 5, dy + PAD + 4, ICON - 10, ICON - 10};
		for (guint j = 0; j < it->wins->len; j++) {
			Window w = g_array_index(it->wins, Window, j);
			WinFacts *f = facts_for(w);
			if (!memcmp(f->geom, g, sizeof g))
				continue;   /* (its slot hasn't moved: nothing to tell X) */
			memcpy(f->geom, g, sizeof g);
			gdk_x11_display_error_trap_push(gdk_display_get_default());
			XChangeProperty(dpy, w, atom("_NET_WM_ICON_GEOMETRY"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)g, 4);
			gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
		}
	}
}

static void update_windows(void)
{
	unsigned long n, *v = prop(root, "_NET_CLIENT_LIST", &n);
	gm_windows_now((Window *)v, v ? n : 0);   /* (each window's own menus, made ahead: globalmenu.h) */
	facts_keep_only(v, v ? n : 0);
	for (guint i = 0; i < items->len; i++)
		g_array_set_size(((Item *)items->pdata[i])->wins, 0);
	for (unsigned long i = 0; v && i < n; i++) {
		WinFacts *f = facts_for(v[i]);
		if (!f->ordinary)
			continue;
		Item *it = item_for(v[i]);
		if (!it) {
			g_autofree char *name = g_strdup(f->name), *class = g_strdup(f->class);
			if (!class)
				continue;
			char **match = g_new0(char *, 2);
			match[0] = g_strdup(class);
			/* The Applications folder's name and icon for this program, then
			 * the theme's picture, then the one the program gives itself. */
			Known *k = known_for(name, class);
			g_autofree char *lower = g_ascii_strdown(class, -1);
			cairo_surface_t *pic = k && k->icon ? icon_named(k->icon) : NULL;
			if (!pic)
				pic = icon_named(lower);
			if (!pic)
				pic = icon_of_window(v[i]);
			class[0] = g_ascii_toupper(class[0]);
			it = item_new(k && k->name ? k->name : class, NULL, match, pic, FALSE);
			/* Before the right-hand end: the folders and the Trash, always last. */
			g_ptr_array_insert(items, (int)right_start(), it);
		}
		g_array_append_val(it->wins, v[i]);
		item_note_bus(it, v[i]);
		it->hop = MIN(it->hop, 13);     /* (its window is up: this hop is the last) */
	}
	if (v)
		XFree(v);
	for (guint i = items->len; i-- > 0;) {
		Item *it = items->pdata[i];
		if (!it->pinned && !item_running(it))
			g_ptr_array_remove_index(items, i);
	}
	layout_dock();
	place_icons();
}

static void update_active(void)
{
	Window a = active_window();
	if (a && !still_open(a))
		a = None;
	if ((!a || facts_for(a)->dock) && last_active && still_open(last_active) && gtk_grab_get_current())
		return;              /* only a menu: the same program is still in front */
	if (a && !facts_for(a)->dock) {
		last_active = a;
		Item *it = item_for(a);
		g_autofree char *rname = NULL, *class = NULL;
		const char *name = it ? it->name : NULL;
		if (!name) {
			class = g_strdup(facts_for(a)->class);
			if (class && class[0])
				class[0] = g_ascii_toupper(class[0]);
			name = class ? class : "Program";
		}
		gtk_label_set_text(GTK_LABEL(app_label), name);
		gtk_widget_show(app_item);
		gm_front(a);
	} else {
		/* Nothing in front: only the G4 menu, as the Mac shows only its own. */
		last_active = None;
		gtk_widget_hide(app_item);
		gm_front(None);
	}
}

static gboolean list_changed;     /* (_NET_CLIENT_LIST changed since the last look) */

static gboolean later(gpointer u)
{
	gboolean *waiting = u;
	*waiting = FALSE;
	/* only when windows came or went: a desktop switch or a click changes only which is
	 * in front, and the Dock's windows are as they were */
	if (list_changed) {
		list_changed = FALSE;
		update_windows();
	}
	update_active();
	return FALSE;
}

/* A string another g4-shell left on the root window, taken off it. */
static char *take_root_string(Atom a)
{
	Atom type;
	int format;
	unsigned long n, left;
	unsigned char *data = NULL;
	char *s = NULL;
	if (XGetWindowProperty(dpy, root, a, 0, 4096, True, XA_STRING, &type, &format, &n, &left, &data) == Success && data && n)
		s = g_strndup((char *)data, n);
	if (data)
		XFree(data);
	return s;
}

/* Light or Dark, or the accent, changed (System Settings, or Auto at sunset or sunrise): what the shell
 * draws itself, again. (Its GTK parts have followed already.) */
static void look_changed(void)
{
	if (!read_look())
		return;
	paint_bar_glass();
	if (dock_w)
		paint_dock_glass();
	for (GList *l = gtk_window_list_toplevels(); l; l = g_list_delete_link(l, l))
		gtk_widget_queue_draw(l->data);
}

/* ---- The screen changing size ----
 *
 * A game going full screen changes the screen's size (Chromium B.S.U.: 800x600) and
 * changes it back when it quits; so do a projector and Displays. The root window says
 * so (ConfigureNotify: its size taken from that, as Xlib's DisplayWidth keeps the old
 * one), and 300 ms after the last change (SDL makes two in quick succession) everything
 * that was made for the old size is made again: the wallpaper and the root window's
 * picture, the menu bar's and the Dock's glass, the menu bar's width, the Dock centred at
 * the bottom, both their struts, the windows' minimise targets, the Hot Corners' windows
 * and the banners on screen. What was open over the old screen is put away: Launchpad
 * (its kept pictures let go), Search, a folder from the Dock, the screenshot toolbar; a
 * recording stops and is saved (ffmpeg can't capture more than the screen). g4-wm puts
 * the windows back itself. */
static int screen_w_new, screen_h_new;
static guint screen_timer;

/* Where RandR's primary output is, if one is said and lit. (Asked of X each time: GDK's
 * own idea of the primary monitor didn't follow a change of it, only of the layout.) */
static gboolean primary_place(GdkRectangle *g)
{
	int ev, er;
	if (!XRRQueryExtension(dpy, &ev, &er))
		return FALSE;
	RROutput p = XRRGetOutputPrimary(dpy, root);
	XRRScreenResources *res = p ? XRRGetScreenResourcesCurrent(dpy, root) : NULL;
	gboolean ok = FALSE;
	if (res) {
		XRROutputInfo *o = XRRGetOutputInfo(dpy, res, p);
		XRRCrtcInfo *c = o && o->crtc ? XRRGetCrtcInfo(dpy, res, o->crtc) : NULL;
		if (c && c->width && c->height) {
			*g = (GdkRectangle){c->x, c->y, (int)c->width, (int)c->height};
			ok = TRUE;
		}
		if (c)
			XRRFreeCrtcInfo(c);
		if (o)
			XRRFreeOutputInfo(o);
		XRRFreeScreenResources(res);
	}
	return ok;
}

/* Which display is the main one, and the whole screen's size (RW x RH: as the root
 * window last said, Xlib's DisplayWidth keeping the old one). */
static void main_display(int rw, int rh)
{
	RW = rw;
	RH = rh;
	GdkRectangle g = {0, 0, rw, rh};
	if (!primary_place(&g)) {
		GdkMonitor *m = gdk_display_get_monitor_at_point(gdk_display_get_default(), 0, 0);
		if (m)
			gdk_monitor_get_geometry(m, &g);
	}
	/* (A display outside the screen, as monitors are being rearranged: the screen.) */
	if (g.width <= 0 || g.height <= 0 || g.x < 0 || g.y < 0 || g.x + g.width > rw || g.y + g.height > rh)
		g = (GdkRectangle){0, 0, rw, rh};
	MX = g.x;
	MY = g.y;
	SW = g.width;
	SH = g.height;
}

static gboolean screen_settled(gpointer u)
{
	(void)u;
	screen_timer = 0;
	int ox = MX, oy = MY, ow = SW, oh = SH, orw = RW, orh = RH;
	main_display(screen_w_new, screen_h_new);
	if (ox == MX && oy == MY && ow == SW && oh == SH && orw == RW && orh == RH)
		return G_SOURCE_REMOVE;
	if (hardware_test)
		g_printerr("screen: main display %dx%d+%d+%d -> %dx%d+%d+%d, the screen %dx%d\n", ow, oh, ox, oy, SW, SH, MX, MY, RW, RH);
	/* Put away what was open over the old size. */
	gboolean home = SW == screen_home_w && SH == screen_home_h;
	launchpad_screen_changed(home);
	sr_close();
	sp_close();
	pick_close();
	tb_close();
	if (rec.on)
		rec_stop();
	/* The wallpaper cut to the new size, the root window's picture, both lots of glass. */
	if (wall_file)
		set_wallpaper(wall_file, FALSE);
	/* The menu bar, the screen's width again; the Dock centred at its foot; their struts. */
	gtk_widget_set_size_request(bar, SW, BAR);
	gtk_window_resize(GTK_WINDOW(bar), SW, BAR);
	gtk_window_move(GTK_WINDOW(bar), MX, MY);
	if (gtk_widget_get_realized(bar))
		gdk_window_move_resize(gtk_widget_get_window(bar), MX, MY, SW, BAR);
	reserve(bar, BAR, 0);
	layout_dock();
	gtk_widget_set_size_request(dock, dock_win_w(), dock_win_h());
	gtk_window_resize(GTK_WINDOW(dock), dock_win_w(), dock_win_h());
	gtk_window_move(GTK_WINDOW(dock), dock_win_x(), dock_win_y());
	if (gtk_widget_get_realized(dock))
		gdk_window_move_resize(gtk_widget_get_window(dock), dock_win_x(), dock_win_y(), dock_win_w(), dock_win_h());
	shape_dock();
	reserve(dock, 0, DOCK_H + DOCK_UP + 3);
	place_icons();
	hotcorners_moved();
	note_place();
	gtk_widget_queue_draw(bar);
	gtk_widget_queue_draw(dock);
	XFlush(dpy);
	return G_SOURCE_REMOVE;
}

static void screen_resized(int w, int h)
{
	if (w <= 0 || h <= 0)
		return;
	screen_w_new = w;
	screen_h_new = h;
	if (screen_timer)
		g_source_remove(screen_timer);
	screen_timer = g_timeout_add(300, screen_settled, NULL);
}

/* The displays rearranged, or another made the main one, with the screen the same size. */
static void on_monitors_changed(GdkScreen *s, gpointer u)
{
	(void)s; (void)u;
	screen_resized(screen_w_new, screen_h_new);
}

static GdkFilterReturn on_root_event(GdkXEvent *x, GdkEvent *e, gpointer u)
{
	(void)e; (void)u;
	XEvent *ev = (XEvent *)x;
	static gboolean waiting;
	if (ev->type == KeyPress && ev->xkey.keycode &&
	    (ev->xkey.keycode == key_up || ev->xkey.keycode == key_down || ev->xkey.keycode == key_mute)) {
		volume_key(ev->xkey.keycode);
		return GDK_FILTER_REMOVE;
	}
	/* Command-Shift-3, 4 and 5, Command-Space, Command-Control-Escape (capture.h). */
	if (ev->type == KeyPress && desktop_key(&ev->xkey))
		return GDK_FILTER_REMOVE;
	if (ev->type == KeyRelease)
		desktop_key_up(&ev->xkey);       /* (so a held key's repeats aren't taken as presses) */

	/* (Another display made the main one: RandR says so, the screen the same size.) */
	static int rr_base = -1;
	if (rr_base == -1) {
		int er;
		if (!XRRQueryExtension(dpy, &rr_base, &er))
			rr_base = -2;
	}
	if (rr_base >= 0 && ev->type == rr_base + RRScreenChangeNotify)
		screen_resized(((XRRScreenChangeNotifyEvent *)ev)->width, ((XRRScreenChangeNotifyEvent *)ev)->height);
	if (ev->type == ConfigureNotify && ev->xconfigure.window == root && ev->xconfigure.send_event == False)
		screen_resized(ev->xconfigure.width, ev->xconfigure.height);
	if (ev->type == PropertyNotify && ev->xproperty.state == PropertyNewValue) {
		if (ev->xproperty.atom == atom("_G4_APPEARANCE"))
			look_changed();
		else if (ev->xproperty.atom == atom("_G4_WALLPAPER")) {
			g_autofree char *file = take_root_string(ev->xproperty.atom);
			if (file && g_file_test(file, G_FILE_TEST_IS_REGULAR))
				set_wallpaper(file, TRUE);
		} else if (ev->xproperty.atom == atom("_G4_OPEN")) {
			g_autofree char *what = take_root_string(ev->xproperty.atom);
			if (!g_strcmp0(what, "update"))
				software_update(NULL, NULL);
			else if (!g_strcmp0(what, "about"))
				about(NULL, NULL);
			else if (!g_strcmp0(what, "wallpaper"))
				wallpapers(NULL, NULL);
			else if (!g_strcmp0(what, "activity")) {
				/* The processor's window, when its item is in the menu bar; else Activity Monitor. */
				if (stats_item && gtk_widget_get_visible(stats_item))
					on_stats(stats_item, NULL, NULL);
				else
					run("g4-activity");
			}
			else if (!g_strcmp0(what, "search"))
				search_toggle();
			else if (!g_strcmp0(what, "screenshot"))
				tb_open();
			else if (!g_strcmp0(what, "record"))
				tb_open_recording();      /* (Videos' New Screen Recording) */
			else if (!g_strcmp0(what, "launchpad"))
				launchpad_toggle();
			else if (!g_strcmp0(what, "wifi"))
				on_wifi_settings(NULL, NULL);
			else if (!g_strcmp0(what, "dock")) {
				/* System Settings changed the Dock's size or magnification. */
				load_dock_size();
				if (mag_px && mag_px <= icon_px) mag_px = MIN(icon_px + 16, ICON_SRC);
				layout_dock();
				reserve(dock, 0, DOCK_H + DOCK_UP + 3);
				place_icons();
			} else if (!g_strcmp0(what, "clock")) {
				/* System Settings changed the clock's options or the time zone. */
				load_clock();
				clock_update();
			} else if (!g_strcmp0(what, "menubar")) {
				/* ... the battery's or the processor's item. */
				load_menubar();
			} else if (!g_strcmp0(what, "shortcuts")) {
				/* ... the keyboard shortcuts (shortcuts.h). */
				shortcuts_changed();
			} else if (!g_strcmp0(what, "hotcorners")) {
				/* ... the Hot Corners (hotcorners.h). */
				hotcorners_load();
			}
		}
	}
	if (ev->type == PropertyNotify && ev->xproperty.atom == atom("_NET_CLIENT_LIST"))
		list_changed = TRUE;
	if (ev->type == PropertyNotify && !waiting
	    && (ev->xproperty.atom == atom("_NET_CLIENT_LIST") || ev->xproperty.atom == atom("_NET_ACTIVE_WINDOW"))) {
		waiting = TRUE;
		g_timeout_add(60, later, &waiting);
	}
	/* The program in front: its name and menus at once (they're made already). */
	if (ev->type == PropertyNotify && ev->xproperty.atom == atom("_NET_ACTIVE_WINDOW"))
		update_active();
	return GDK_FILTER_CONTINUE;
}

/* A new keyboard layout (MappingNotify, which names no window, so this filter is
 * GDK's global one): the keys' codes may have moved, so take them again. */
static GdkFilterReturn on_any_event(GdkXEvent *x, GdkEvent *e, gpointer u)
{
	(void)e; (void)u;
	XEvent *ev = (XEvent *)x;
	if (ev->type == MappingNotify && ev->xmapping.request != MappingPointer) {
		XRefreshKeyboardMapping(&ev->xmapping);
		XUngrabKey(dpy, AnyKey, AnyModifier, root);
		grab_volume_keys();
		grab_desktop_keys();
	}
	return GDK_FILTER_CONTINUE;
}

/* A wallpaper's old name, kept as a link to the picture beside it (split-apple.jpg, now
 * tokangawha.jpg): the picture itself, the one the Wallpaper window lists and marks. */
static char *real_wallpaper(const char *file)
{
	if (g_file_test(file, G_FILE_TEST_IS_SYMLINK)) {
		g_autofree char *to = g_file_read_link(file, NULL);
		if (to && !strchr(to, '/')) {
			g_autofree char *dir = g_path_get_dirname(file);
			return g_build_filename(dir, to, NULL);
		}
	}
	return g_strdup(file);
}

static void set_wallpaper(const char *file, gboolean remember)
{
	cairo_surface_t *s = picture(file);
	if (!s)
		return;
	if (wall)
		cairo_surface_destroy(wall);
	wall = s;
	char *copy = real_wallpaper(file);
	g_free(wall_file);
	wall_file = copy;
	put_on_root();
	paint_bar_glass();
	gtk_widget_queue_draw(bar);
	if (dock_w) {
		paint_dock_glass();
		shape_dock();
		gtk_widget_queue_draw(dock);
	}
	if (remember) {
		g_autofree char *f = settings_file("wallpaper"), *dir = g_path_get_dirname(f);
		g_mkdir_with_parents(dir, 0755);
		g_file_set_contents(f, file, -1, NULL);
	}
}

static void make_dock(void)
{
	load_dock_size();
	items = g_ptr_array_new_with_free_func((GDestroyNotify)item_free);
	g_autoptr(GKeyFile) k = settings("dock.conf");
	g_auto(GStrv) groups = g_key_file_get_groups(k, NULL);
	for (char **g = groups; g && *g; g++) {
		g_autofree char *icon = g_key_file_get_string(k, *g, "Icon", NULL);
		g_autofree char *cmd = g_key_file_get_string(k, *g, "Exec", NULL);
		g_autofree char *folder = g_key_file_get_string(k, *g, "Folder", NULL);
		cairo_surface_t *pic = icon ? icon_named(icon) : NULL;
		if (!pic && !g_strcmp0(icon, "launchpad"))
			pic = launchpad_icon();      /* (drawn here when the icon set hasn't one) */
		Item *it = item_new(*g, folder ? NULL : cmd, g_key_file_get_string_list(k, *g, "Match", NULL, NULL), pic, TRUE);
		it->trash = !g_strcmp0(icon, "trash");
		g_ptr_array_add(items, it);
		if (folder) {
			/* A folder in the Dock (stacks.h). */
			g_autofree char *sort = g_key_file_get_string(k, *g, "Sort", NULL);
			g_autofree char *disp = g_key_file_get_string(k, *g, "Display", NULL);
			g_autofree char *view = g_key_file_get_string(k, *g, "View", NULL);
			stack_new(it, folder, sort, disp, view);
		}
	}

	dock = panel("dock");
	/* An alpha channel, for drawing see-through when a compositor runs. */
	GdkVisual *rgba = gdk_screen_get_rgba_visual(gtk_widget_get_screen(dock));
	if (rgba) {
		gtk_widget_set_visual(dock, rgba);
		dock_rgba = TRUE;
	}
	g_signal_connect(gtk_widget_get_screen(dock), "composited-changed", G_CALLBACK(on_composited_changed), NULL);
	gtk_widget_add_events(dock, GDK_POINTER_MOTION_MASK | GDK_LEAVE_NOTIFY_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);
	g_signal_connect(dock, "draw", G_CALLBACK(on_dock_draw), NULL);
	g_signal_connect(dock, "motion-notify-event", G_CALLBACK(on_dock_motion), NULL);
	g_signal_connect(dock, "leave-notify-event", G_CALLBACK(on_dock_leave), NULL);
	g_signal_connect(dock, "button-press-event", G_CALLBACK(on_dock_press), NULL);
	g_signal_connect(dock, "button-release-event", G_CALLBACK(on_dock_release), NULL);
	stacks_accept_drops();
	badges_start();                   /* counts on the icons (badges.h) */
	launchpad_warm_later();           /* Launchpad's pictures made ahead, once (launchpad.h) */

}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win. */
static void g4_colour_fallback(void)
{
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		gboolean have = g_file_test(f, G_FILE_TEST_EXISTS);
		if (have) {
			GtkCssProvider *p = gtk_css_provider_new();
			if (gtk_css_provider_load_from_path(p, f, NULL))
				gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
									  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
			g_object_unref(p);
		}
		g_free(f);
		if (have)
			return;
	}
}

/* (in the theme's colour names, g4_*, so Light and Dark and the accent follow; the bar's words follow its glass) */
static const char *CSS =
	"* { -gtk-icon-shadow: none; }"
	".g4-bar menubar { background: transparent; border: none; box-shadow: none; padding: 0; margin: 0; }"
	/* The Mac's menu bar words: SF at 14 px, regular (the program's name bold), black or
	 * white at 85%. Inter at 13.5 px is the same size: its capitals are taller for its size,
	 * and "Window" and a bold "Finder" come out as wide (measured: 51 and 42 px, the Mac's
	 * 51 and 43). The open title in the accent colour, square. */
	".g4-bar menubar > menuitem { padding: 0 9px; margin: 0; min-height: 22px; border: none; border-radius: 0;"
	"  color: rgba(0,0,0,.85); font-family: Inter; font-size: 13.5px; font-weight: 400;"
	"  text-shadow: none; background: none; box-shadow: none; }"
	".g4-bar menubar > menuitem:hover { background: @g4_accent; color: #fff; }"
	".g4-bar.dark menubar > menuitem { color: rgba(255,255,255,.85); }"
	".g4-bar.dark menubar > menuitem:hover { background: @g4_accent; color: #fff; }"
	".g4-bar .g4-app { font-weight: 700; }"
	".g4-bar menubar > menuitem.g4-logo { padding: 0 9px 0 16px; }"
	".g4-bar menubar.g4-right > menuitem { padding: 0 8px; }"
	".g4-bar menubar.g4-right > menuitem.g4-clock { padding-right: 7px; }"   /* (the last letter's own space) */
	"menu { background: @g4_menu; border: 1px solid @g4_menu_border; border-radius: 7px; padding: 5px; margin: 0; }"
	/* (Frosted glass while the compositor draws it: g4glass.h gives the menu's window .g4-glass.) */
	"window.g4-glass.popup menu { background: @g4_menu_glass; border-color: @g4_menu_glass_border; }"
	"menu menuitem { color: @g4_text; font-family: Inter; font-size: 13px; font-weight: 400; padding: 3px 11px;"
	"  min-height: 17px; border-radius: 5px; text-shadow: none; }"
	"menu menuitem:hover { background: @g4_accent; color: #fff; }"
	"menu menuitem:disabled { color: @g4_text_disabled; }"
	"menu menuitem .g4-keys, menu menuitem accelerator { color: @g4_text_disabled; }"
	"menu menuitem:hover .g4-keys, menu menuitem:hover accelerator { color: rgba(255,255,255,.75); }"
	"menu separator { background: @g4_separator; min-height: 1px; margin: 5px 11px; }"
	"menu menuitem check, menu menuitem radio { color: inherit; background: none; border: none; box-shadow: none; min-width: 13px; min-height: 13px; margin-right: 5px; }"
	/* the one chosen of several (the front window, View's choices) with a tick, as the Mac marks it: not a dot */
	"menu menuitem radio:checked { -gtk-icon-source: -gtk-recolor(url('resource:///org/gtk/libgtk/theme/Adwaita/assets/check-symbolic.svg')); }"
	".g4-pop { background: @g4_menu; border: 1px solid @g4_menu_border; border-radius: 9px; }"
	".g4-pop calendar { background: @g4_menu; color: @g4_text; border: none; font-family: Inter; font-size: 13px; padding: 8px; }"
	".g4-pop calendar.header { border: none; font-weight: 600; background: none; }"
	".g4-pop calendar:selected { background: @g4_accent; color: #fff; border-radius: 6px; }"
	".g4-pop label { color: @g4_text; font-family: Inter; font-size: 13px; }"
	".g4-pop .g4-app { font-weight: 600; }"
	".g4-pop .g4-stat { color: @g4_text_secondary; font-size: 12px; }"
	".g4-about { background: @g4_window; color: @g4_text; font-family: Inter; }"
	".g4-about .g4-key { color: @g4_text_secondary; }"
	".g4-about .g4-update-title { font-size: 15px; font-weight: 600; }"
	".g4-walls scrolledwindow, .g4-walls viewport, .g4-walls flowbox { background: @g4_content; border: none; }"
	".g4-walls flowbox { padding: 8px; }"
	".g4-walls flowboxchild { padding: 6px 7px 5px; border-radius: 9px; }"
	".g4-walls .g4-foot { padding: 9px 14px; border-top: 1px solid @g4_separator; background: @g4_window; }"
	".g4-walls .g4-foot label { font-family: Inter; font-size: 13px; color: @g4_text_secondary; }"
	".g4-walls flowboxchild label { font-family: Inter; font-size: 13px; color: @g4_text; }"
	".g4-walls flowboxchild:hover { background: @g4_hover; }"
	".g4-walls flowboxchild:selected { background: @g4_accent; }"
	".g4-walls flowboxchild:selected label { color: #fff; }"
	/* Search's field: big, light, on the window's own glass. */
	".g4-search entry { background: transparent; border: none; box-shadow: none; outline: none; padding: 0;"
	"  min-height: 0; font-family: Inter; font-size: 22px; font-weight: 300; color: @g4_text; caret-color: @g4_text; }"
	".g4-search entry image { color: @g4_text_secondary; }"
	".g4-search entry selection { background: @g4_highlight; color: @g4_text; }";

/* SIGHUP: start again in place (the same process, so the session doesn't count it as
 * a crash), reading icons, fonts and settings afresh: what the Mac Look sends after
 * installing or removing itself. */
static char **self_argv;
static gboolean on_reload(gpointer u)
{
	(void)u;
	/* Not while Software Update runs: the new g4-shell would not hear it, and the
	 * update, its pipe closed, would stop part-way (as the Mac Look's own install,
	 * inside an update, once made it). */
	if (upd.running) {
		reload_pending = TRUE;
		return G_SOURCE_CONTINUE;
	}
	/* By its real path, so it keeps its name (g4-shell): through /proc/self/exe it
	 * would be called "exe". */
	g_autofree char *self = g_file_read_link("/proc/self/exe", NULL);
	/* Once an update has put a new g4-shell in its place, the link names the old
	 * file "/usr/bin/g4-shell (deleted)": the new one is at the path without it. */
	if (self && g_str_has_suffix(self, " (deleted)"))
		self[strlen(self) - strlen(" (deleted)")] = 0;
	if (self)
		execv(self, self_argv);
	return G_SOURCE_CONTINUE;      /* (only if exec failed: carry on as before) */
}
static gboolean reload_idle(gpointer u)
{
	on_reload(u);
	return G_SOURCE_REMOVE;
}

int main(int argc, char **argv)
{
	self_argv = argv;
	/* After a reload, what the shell before it started and that has since ended. */
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
	gdk_set_allowed_backends("x11");
	if (argc > 2 && (!strcmp(argv[1], "--wallpaper") || !strcmp(argv[1], "--open"))) {
		/* Ask the one that is running, through a property of the root window. */
		gtk_init(&argc, &argv);
		Display *d = GDK_DISPLAY_XDISPLAY(gdk_display_get_default());
		gboolean wp = !strcmp(argv[1], "--wallpaper");
		g_autofree char *value = wp ? g_canonicalize_filename(argv[2], NULL) : g_strdup(argv[2]);
		XChangeProperty(d, DefaultRootWindow(d), XInternAtom(d, wp ? "_G4_WALLPAPER" : "_G4_OPEN", False), XA_STRING, 8,
				PropModeReplace, (unsigned char *)value, strlen(value));
		XFlush(d);
		return 0;
	}
	gtk_init(&argc, &argv);
	gdk_set_program_class("G4 Linux");
	g4_glass_attach(NULL, NULL);    /* (the menus: the menu bar's, the Dock's, the status items') */
	g_unix_signal_add(SIGHUP, on_reload, NULL);
	hardware_test = g_getenv("G4_SHELL_TEST") != NULL;
	{
		g_autofree char *cmdline = NULL;
		g_auto(GStrv) words = NULL;
		if (g_file_get_contents("/proc/cmdline", &cmdline, NULL, NULL))
			words = g_strsplit_set(g_strstrip(cmdline), " \t\n", -1);
		for (char **w = words; w && *w && !live; w++)
			live = !strcmp(*w, "g4linux.live") || g_str_has_prefix(*w, "g4linux.live=");
		live = live || g_getenv("G4_LIVE");
	}
	find_machine();
	if (argc > 1 && !strcmp(argv[1], "--about")) {
		GtkCssProvider *p = gtk_css_provider_new();
		gtk_css_provider_load_from_data(p, CSS, -1, NULL);
		gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
		about(NULL, NULL);
		gtk_main();
		return 0;
	}
	GdkScreen *screen = gdk_screen_get_default();
	dpy = GDK_DISPLAY_XDISPLAY(gdk_display_get_default());
	root = DefaultRootWindow(dpy);
	read_look();                          /* (Light or Dark, before anything is drawn) */
	screen_w_new = gdk_window_get_width(gdk_screen_get_root_window(screen));
	screen_h_new = gdk_window_get_height(gdk_screen_get_root_window(screen));
	main_display(screen_w_new, screen_h_new);
	screen_home_w = SW, screen_home_h = SH;

	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	make_bar();
	make_dock();

	/* The chosen wallpaper, or the first one. */
	g_autofree char *f = settings_file("wallpaper"), *chosen = NULL;
	if (g_file_get_contents(f, &chosen, NULL, NULL))
		g_strstrip(chosen);
	set_wallpaper(chosen && g_file_test(chosen, G_FILE_TEST_EXISTS) ? chosen : default_wallpaper(), FALSE);
	if (!bar_glass)
		paint_bar_glass();

	gtk_widget_realize(bar);
	reserve(bar, BAR, 0);
	gtk_window_move(GTK_WINDOW(bar), MX, MY);
	gtk_widget_show(bar);

	gtk_widget_realize(dock);
	reserve(dock, 0, DOCK_H + DOCK_UP + 3);
	dock_w = 0;
	update_windows();
	gtk_widget_show(dock);
	gdk_window_move(gtk_widget_get_window(dock), dock_win_x(), dock_win_y());
	shape_dock();

	GdkWindow *rw = gdk_screen_get_root_window(screen);
	gdk_window_set_events(rw, gdk_window_get_events(rw) | GDK_PROPERTY_CHANGE_MASK | GDK_STRUCTURE_MASK);
	gdk_window_add_filter(rw, on_root_event, NULL);
	g_signal_connect(screen, "monitors-changed", G_CALLBACK(on_monitors_changed), NULL);
	gdk_window_add_filter(NULL, on_any_event, NULL);
	grab_volume_keys();
	grab_desktop_keys();
	update_active();
	load_clock();
	load_menubar();                       /* (and the processor's sampling, if it's shown) */
	hotcorners_load();                    /* (none: no windows) */
	tick(NULL);
	g_timeout_add_seconds(5, tick, NULL);
	g_timeout_add_seconds(2, trust_applications, GINT_TO_POINTER(0));
	g_timeout_add(1500, welcome_once, NULL);
	wifi_start();
	/* Software Update: look two minutes in, then every six hours (not from the disc). */
	if (!live) {
		g_timeout_add_seconds(120, check_updates_once, NULL);
		g_timeout_add_seconds(6 * 3600, check_updates, NULL);
	}
	gtk_main();
	return 0;
}
