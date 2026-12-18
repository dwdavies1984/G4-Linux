/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4glass.h: frosted glass for a program's sidebar and its menus. The desktop shows through
 * them, blurred, tinted by the theme. The same file in each program that has it (the
 * first copy is shell/g4glass.h).
 *
 *   g4_glass_attach(window, sidebar)  once, before the window is shown: the sidebar (one widget
 *                                     with the style class g4-sidebar, the only one in it that
 *                                     paints a background) becomes glass. sidebar may be NULL:
 *                                     then only the program's menus are glass.
 *   g4_glass_add(window, widget)      another part of the same window (a tab's own sidebar: only
 *                                     those showing count). The window must have been given one
 *                                     before it was shown: g4_glass_add(window, NULL) does just
 *                                     that, for a window whose sidebars come later.
 *   g4_glass_whole(window, radius)    a window that paints itself (a banner, a panel): all of it
 *                                     glass, its corners of that radius. It paints its own tint
 *                                     (see-through) while g4_glass_on says so, solid otherwise.
 *   g4_glass_on(widget)               whether widget's window is drawn as glass now (for a
 *                                     program that paints its own sidebar with cairo: the
 *                                     theme's g4_sidebar_glass then, else g4_sidebar).
 *
 * How it works. While g4-compositor draws glass, the window that holds its selection
 * (_NET_WM_CM_Sn) has _G4_GLASS (CARDINAL 1), and so has the root window (2: ask the owner). Each glass window says where its glass is: _G4_GLASS_REGION (CARDINAL x y w h radius,
 * once for each part, in the window's own coordinates). The compositor draws a frosted copy of
 * the wallpaper under those parts: made once for each wallpaper, so a window costs the G4
 * nothing more to move. Windows behind don't show through, only the desktop.
 *
 * The window is given a visual with transparency (only when there's glass to show as it's
 * made). While glass is on, it has the style class g4-glass: the theme then makes the window's
 * own background transparent and the sidebar's a tint (g4_sidebar_glass). This file paints
 * the window's grey everywhere but its glass, so nothing else in it can show through by
 * mistake. Glass comes and goes with the compositor (a menu, or the window, is drawn solid
 * again at once); a window made while there was none stays solid until it's made again.
 * Only the window in front shows its glass, as on the Mac: a window behind (GTK's backdrop
 * state) has its sidebar drawn solid by the theme, and says it has no glass (an empty
 * _G4_GLASS_REGION) a moment after it's redrawn: the compositor then draws it as an opaque
 * window, nothing blended. Menus get it the same way: GTK already gives a menu a window with transparency under a
 * compositor, and its region is the menu inside the window's shadow, with the menu's own
 * rounded corners. Popovers and tooltips stay solid (GTK draws popovers inside the window:
 * there's no desktop behind them). */
#ifndef G4GLASS_H
#define G4GLASS_H
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <string.h>

#define G4_GLASS_PARTS 32       /* widgets that can be glass in a window (a tab's sidebar each) */
#define G4_GLASS_RECTS 8        /* ...and of those, showing at once (as the compositor reads) */

typedef struct {
	GtkWindow *win;
	GtkWidget *parts[G4_GLASS_PARTS];
	int n;
	gboolean menu;          /* a menu's own window, or one that paints itself: drawn by itself, never behind */
	int radius;             /* its corners' radius; -1: the part's own (the theme's, for a menu) */
	guint idle;             /* the region to be said again */
	guint later;            /* ...or that there's none, once the window has drawn itself solid */
	long said[G4_GLASS_RECTS * 5];
	int nsaid;              /* -1: none said */
} G4Glass;

static GSList *g4_glass_all;     /* every G4Glass, windows' and menus' */
static int g4_glass_state = -1;  /* the compositor draws glass: 1, 0, -1 not yet asked */

static Display *g4_glass_xdpy(void)
{
	GdkDisplay *d = gdk_display_get_default();
	return d && GDK_IS_X11_DISPLAY(d) ? GDK_DISPLAY_XDISPLAY(d) : NULL;
}

/* A CARDINAL property's value (0 if none, or the window has gone). */
static long g4_glass_card(Display *x, Window w, Atom a)
{
	Atom type = None;
	int fmt = 0;
	unsigned long n = 0, after = 0;
	unsigned char *data = NULL;
	long v = 0;
	GdkDisplay *d = gdk_display_get_default();
	gdk_x11_display_error_trap_push(d);
	if (XGetWindowProperty(x, w, a, 0, 1, False, XA_CARDINAL, &type, &fmt, &n, &after, &data) == Success && data && fmt == 32 &&
	    n == 1)
		v = *(long *)data;
	if (data)
		XFree(data);
	gdk_x11_display_error_trap_pop_ignored(d);
	return v;
}

/* _G4_GLASS on the root window: 2, glass is on if the window that holds the compositor's
 * selection (_NET_WM_CM_Sn) has _G4_GLASS 1 too. That goes with the compositor however it ends
 * (killed, crashed), where a property on the root window outlives it. (1 on the root window:
 * a compositor from before, which said it only there.) */
static int g4_glass_ask(void)
{
	Display *x = g4_glass_xdpy();
	GdkScreen *s = gdk_screen_get_default();
	if (!x || !s || !gdk_screen_is_composited(s) || !gdk_screen_get_rgba_visual(s))
		return 0;
	Atom a = gdk_x11_get_xatom_by_name("_G4_GLASS");
	long v = g4_glass_card(x, GDK_ROOT_WINDOW(), a);
	if (v != 2)
		return v == 1;
	char name[32];
	g_snprintf(name, sizeof name, "_NET_WM_CM_S%d", gdk_x11_screen_get_screen_number(s));
	Window owner = XGetSelectionOwner(x, gdk_x11_get_xatom_by_name(name));
	return owner != None && g4_glass_card(x, owner, a) == 1;
}

/* This window is drawn as glass now: glass is on, and its window has transparency. */
static gboolean g4_glass_live(G4Glass *g)
{
	GtkWidget *w = GTK_WIDGET(g->win);
	GdkVisual *v = gtk_widget_get_visual(w);
	return g4_glass_state == 1 && v && gdk_visual_get_depth(v) == 32;
}

G_GNUC_UNUSED static gboolean g4_glass_on(GtkWidget *widget)
{
	GtkWidget *top = widget ? gtk_widget_get_toplevel(widget) : NULL;
	G4Glass *g = top ? g_object_get_data(G_OBJECT(top), "g4-glass") : NULL;
	return g && g4_glass_live(g);
}

/* The parts' rectangles in the window's coordinates, those showing now. */
static int g4_glass_rects(G4Glass *g, long *out)
{
	GtkWidget *top = GTK_WIDGET(g->win);
	int W = gtk_widget_get_allocated_width(top), H = gtk_widget_get_allocated_height(top), k = 0;
	for (int i = 0; i < g->n && k < G4_GLASS_RECTS; i++) {
		GtkWidget *p = g->parts[i];
		if (!p || !gtk_widget_is_drawable(p) || gtk_widget_get_toplevel(p) != top)
			continue;
		int x = 0, y = 0, w = gtk_widget_get_allocated_width(p), h = gtk_widget_get_allocated_height(p);
		if (p != top && !gtk_widget_translate_coordinates(p, top, 0, 0, &x, &y))
			continue;
		int x1 = MIN(x + w, W), y1 = MIN(y + h, H);
		x = MAX(x, 0);
		y = MAX(y, 0);
		if (x1 <= x || y1 <= y)
			continue;
		int r = g->radius > 0 ? g->radius : 0;
		if (g->menu && g->radius < 0) {
			/* The menu's own rounded corners (the theme's .csd menu). */
			GtkStyleContext *c = gtk_widget_get_style_context(p);
			gtk_style_context_get(c, gtk_style_context_get_state(c), GTK_STYLE_PROPERTY_BORDER_RADIUS, &r, NULL);
			r = CLAMP(r, 0, MIN(x1 - x, y1 - y) / 2);
		}
		long *q = out + 5 * k++;
		q[0] = x; q[1] = y; q[2] = x1 - x; q[3] = y1 - y; q[4] = r;
	}
	return k;
}

/* Glass shows: glass is on, and the window is in front (a menu always is). */
static gboolean g4_glass_showing(G4Glass *g)
{
	return g4_glass_live(g) && (g->menu || !(gtk_widget_get_state_flags(GTK_WIDGET(g->win)) & GTK_STATE_FLAG_BACKDROP));
}

static gboolean g4_glass_later(gpointer u);

/* Say where the glass is (_G4_GLASS_REGION), or that there's none: only when it changed. It's
 * said as the window is made, so the compositor knows before the window's first frame; and
 * that there's none only a moment after the window has drawn itself solid (said at once, the
 * compositor could draw a frame of a see-through sidebar with no frost under it). */
static void g4_glass_say_now(G4Glass *g, gboolean now)
{
	GdkWindow *gw = gtk_widget_get_window(GTK_WIDGET(g->win));
	Display *x = g4_glass_xdpy();
	if (!gw || !x || !GDK_IS_X11_WINDOW(gw))
		return;
	long r[G4_GLASS_RECTS * 5];
	int n = g4_glass_showing(g) ? g4_glass_rects(g, r) : 0;
	if (n == g->nsaid && (n == 0 || !memcmp(r, g->said, sizeof(long) * 5 * n)))
		return;
	if (g->later) {
		g_source_remove(g->later);
		g->later = 0;
	}
	if (!n && g->nsaid > 0 && !now && gtk_widget_get_mapped(GTK_WIDGET(g->win))) {
		g->later = g_timeout_add(250, g4_glass_later, g);
		return;
	}
	Atom a = gdk_x11_get_xatom_by_name("_G4_GLASS_REGION");
	GdkVisual *v = gtk_widget_get_visual(GTK_WIDGET(g->win));
	if (n || (!g->menu && v && gdk_visual_get_depth(v) == 32))
		/* (A window with none just now still says so, empty: then the compositor knows it's
		 * opaque everywhere, and draws it without blending, as it would a 24-bit window.) */
		XChangeProperty(x, GDK_WINDOW_XID(gw), a, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)r, 5 * n);
	else
		XDeleteProperty(x, GDK_WINDOW_XID(gw), a);
	memcpy(g->said, r, sizeof(long) * 5 * n);
	g->nsaid = n;
}

static void g4_glass_say(G4Glass *g)
{
	g4_glass_say_now(g, FALSE);
}

static gboolean g4_glass_later(gpointer u)
{
	G4Glass *g = u;
	g->later = 0;
	g4_glass_say_now(g, TRUE);
	return G_SOURCE_REMOVE;
}

static gboolean g4_glass_idle(gpointer u)
{
	G4Glass *g = u;
	g->idle = 0;
	g4_glass_say(g);
	return G_SOURCE_REMOVE;
}

static void g4_glass_soon(G4Glass *g)
{
	if (!g->idle)
		g->idle = g_idle_add_full(G_PRIORITY_HIGH_IDLE + 15, g4_glass_idle, g, NULL);   /* (after GTK's layout, before its drawing) */
}

static void g4_glass_moved(GtkWidget *w, GdkRectangle *a, gpointer u)
{
	(void)w; (void)a;
	g4_glass_soon(u);
}

static void g4_glass_state_changed(GtkWidget *w, GtkStateFlags was, gpointer u)
{
	if ((was ^ gtk_widget_get_state_flags(w)) & GTK_STATE_FLAG_BACKDROP)
		g4_glass_soon(u);
}

static void g4_glass_shown(GtkWidget *w, gpointer u)
{
	(void)w;
	g4_glass_soon(u);
}

/* Glass on or off for this window: its class (the theme's rules), its drawing, its region. */
static void g4_glass_apply(G4Glass *g)
{
	GtkStyleContext *c = gtk_widget_get_style_context(GTK_WIDGET(g->win));
	if (g4_glass_live(g))
		gtk_style_context_add_class(c, "g4-glass");
	else
		gtk_style_context_remove_class(c, "g4-glass");
	gtk_widget_queue_draw(GTK_WIDGET(g->win));
	if (gtk_widget_get_realized(GTK_WIDGET(g->win)))
		g4_glass_say(g);
}

/* The window's own grey everywhere but its glass, and nothing at all there: the theme makes
 * the window's background transparent while it's glass, and what's drawn over this (the
 * sidebar's tint, its rows and words, everything else in the window) is drawn as ever. */
static gboolean g4_glass_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	G4Glass *g = u;
	if (g->menu || !g4_glass_live(g))
		return FALSE;
	GtkStyleContext *c = gtk_widget_get_style_context(w);
	GdkRGBA bg = {.925, .925, .925, 1};
	if (!gtk_style_context_lookup_color(c, "g4_window", &bg))
		gtk_style_context_lookup_color(c, "theme_bg_color", &bg);
	long r[G4_GLASS_RECTS * 5];
	int n = g4_glass_showing(g) ? g4_glass_rects(g, r) : 0;
	cairo_save(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
	cairo_rectangle(cr, 0, 0, gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
	for (int i = 0; i < n; i++)
		cairo_rectangle(cr, r[5 * i], r[5 * i + 1], r[5 * i + 2], r[5 * i + 3]);
	cairo_set_source_rgb(cr, bg.red, bg.green, bg.blue);
	cairo_fill(cr);
	cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
	if (!g4_glass_showing(g))
		n = 0;       /* (behind: the theme draws the sidebar solid over the grey) */
	for (int i = 0; i < n; i++)
		cairo_rectangle(cr, r[5 * i], r[5 * i + 1], r[5 * i + 2], r[5 * i + 3]);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_fill(cr);
	cairo_restore(cr);
	return FALSE;
}

static void g4_glass_gone(gpointer u)
{
	G4Glass *g = u;
	if (g->idle)
		g_source_remove(g->idle);
	if (g->later)
		g_source_remove(g->later);
	for (int i = 0; i < g->n; i++)
		if (g->parts[i])
			g_object_remove_weak_pointer(G_OBJECT(g->parts[i]), (gpointer *)&g->parts[i]);
	g4_glass_all = g_slist_remove(g4_glass_all, g);
	g_free(g);
}

/* Glass came or went (the compositor started, ended, or glass=0 in its settings). */
static void g4_glass_recheck(void)
{
	int now = g4_glass_ask();
	if (now == g4_glass_state)
		return;
	g4_glass_state = now;
	for (GSList *l = g4_glass_all; l; l = l->next)
		g4_glass_apply(l->data);
}

static GdkFilterReturn g4_glass_root_event(GdkXEvent *xe, GdkEvent *e, gpointer u)
{
	(void)e; (void)u;
	XEvent *x = xe;
	if (x->type == PropertyNotify && x->xproperty.atom == gdk_x11_get_xatom_by_name("_G4_GLASS"))
		g4_glass_recheck();
	return GDK_FILTER_CONTINUE;
}

static void g4_glass_composited(GdkScreen *s, gpointer u)
{
	(void)s; (void)u;
	g4_glass_recheck();
}

static G4Glass *g4_glass_new(GtkWindow *win, gboolean menu)
{
	G4Glass *g = g_new0(G4Glass, 1);
	g->win = win;
	g->menu = menu;
	g->radius = -1;
	g->nsaid = -1;
	g_object_set_data_full(G_OBJECT(win), "g4-glass", g, g4_glass_gone);
	g4_glass_all = g_slist_prepend(g4_glass_all, g);
	g_signal_connect(win, "realize", G_CALLBACK(g4_glass_shown), g);
	g_signal_connect(win, "map", G_CALLBACK(g4_glass_shown), g);
	g_signal_connect(win, "size-allocate", G_CALLBACK(g4_glass_moved), g);
	g_signal_connect(win, "draw", G_CALLBACK(g4_glass_draw), g);
	g_signal_connect(win, "state-flags-changed", G_CALLBACK(g4_glass_state_changed), g);
	return g;
}

static void g4_glass_part(G4Glass *g, GtkWidget *w)
{
	int i = 0;
	for (; i < g->n; i++)
		if (g->parts[i] == w)
			return;
	for (i = 0; i < g->n && g->parts[i]; i++)
		;     /* (a part gone: its place is taken) */
	if (i == G4_GLASS_PARTS)
		return;
	g->parts[i] = w;
	g_object_add_weak_pointer(G_OBJECT(w), (gpointer *)&g->parts[i]);
	if (i == g->n)
		g->n++;
	g_signal_connect(w, "size-allocate", G_CALLBACK(g4_glass_moved), g);
	g_signal_connect(w, "map", G_CALLBACK(g4_glass_shown), g);
	g_signal_connect(w, "unmap", G_CALLBACK(g4_glass_shown), g);
	g4_glass_soon(g);
}

/* A menu as it's first shown (before its window is made): glass like the rest. */
static gboolean g4_glass_menu_shown(GSignalInvocationHint *h, guint n, const GValue *v, gpointer u)
{
	(void)h; (void)n; (void)u;
	GtkWidget *m = g_value_get_object(&v[0]);
	if (!GTK_IS_MENU(m) || g_object_get_data(G_OBJECT(m), "g4-glass-menu"))
		return TRUE;
	GtkWidget *top = gtk_widget_get_toplevel(m);
	if (!GTK_IS_WINDOW(top) || g_object_get_data(G_OBJECT(top), "g4-glass"))
		return TRUE;
	g_object_set_data(G_OBJECT(m), "g4-glass-menu", GINT_TO_POINTER(1));
	GdkVisual *rgba = gdk_screen_get_rgba_visual(gtk_widget_get_screen(top));
	if (g4_glass_state == 1 && rgba && !gtk_widget_get_realized(top))
		gtk_widget_set_visual(top, rgba);
	G4Glass *g = g4_glass_new(GTK_WINDOW(top), TRUE);
	g4_glass_part(g, m);
	g4_glass_apply(g);
	return TRUE;
}

/* Once for the program: listen for glass coming and going, and make its menus glass. */
static void g4_glass_start(void)
{
	static gboolean started;
	if (started || !g4_glass_xdpy())
		return;
	started = TRUE;
	GdkWindow *root = gdk_get_default_root_window();
	gdk_window_set_events(root, gdk_window_get_events(root) | GDK_PROPERTY_CHANGE_MASK);
	gdk_window_add_filter(root, g4_glass_root_event, NULL);
	g_signal_connect(gdk_screen_get_default(), "composited-changed", G_CALLBACK(g4_glass_composited), NULL);
	g_signal_add_emission_hook(g_signal_lookup("show", GTK_TYPE_WIDGET), 0, g4_glass_menu_shown, NULL, NULL);
	g4_glass_state = g4_glass_ask();
}

G_GNUC_UNUSED static void g4_glass_add(GtkWindow *win, GtkWidget *widget)
{
	g4_glass_start();
	if (!g4_glass_xdpy())
		return;
	G4Glass *g = g_object_get_data(G_OBJECT(win), "g4-glass");
	if (!g) {
		/* Transparency for the window, if there's glass to show as it's made. */
		GdkVisual *rgba = gdk_screen_get_rgba_visual(gtk_widget_get_screen(GTK_WIDGET(win)));
		if (g4_glass_state == 1 && rgba && !gtk_widget_get_realized(GTK_WIDGET(win)))
			gtk_widget_set_visual(GTK_WIDGET(win), rgba);
		g = g4_glass_new(win, FALSE);
	}
	if (widget)
		g4_glass_part(g, widget);
	g4_glass_apply(g);
}

G_GNUC_UNUSED static void g4_glass_whole(GtkWidget *win, int radius)
{
	g4_glass_start();
	if (!g4_glass_xdpy() || !GTK_IS_WINDOW(win) || g_object_get_data(G_OBJECT(win), "g4-glass"))
		return;
	GdkVisual *rgba = gdk_screen_get_rgba_visual(gtk_widget_get_screen(win));
	if (g4_glass_state == 1 && rgba && !gtk_widget_get_realized(win))
		gtk_widget_set_visual(win, rgba);
	G4Glass *g = g4_glass_new(GTK_WINDOW(win), TRUE);
	g->radius = radius;
	g4_glass_part(g, win);
	g4_glass_apply(g);
}

G_GNUC_UNUSED static void g4_glass_attach(GtkWindow *win, GtkWidget *sidebar)
{
	g4_glass_start();
	if (win && sidebar)
		g4_glass_add(win, sidebar);
}

#endif
