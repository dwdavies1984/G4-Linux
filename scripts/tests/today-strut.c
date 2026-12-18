/* SPDX-License-Identifier: GPL-2.0-or-later */
/* today-strut: a stand-in for the menu bar and Dock (g4-shell) on the tests' headless
 * screen: the wallpaper on the root window, a menu bar 24 pixels high at the top and a
 * Dock's band at the bottom, each reserving its room (_NET_WM_STRUT_PARTIAL), as
 * g4-shell's do, so Today sits where it will on the desktop.
 *   today-strut [WALLPAPER]   (else ~/.config/g4linux/wallpaper) */
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <X11/Xatom.h>

#define BAR 24
#define DOCK 64

static int SW, SH;
static cairo_surface_t *wall;

static gboolean draw_desk(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	cairo_set_source_surface(cr, wall, 0, 0);
	cairo_paint(cr);
	return TRUE;
}

static void strut(GtkWidget *w, long top, long bottom)
{
	Display *dpy = GDK_DISPLAY_XDISPLAY(gdk_display_get_default());
	Window x = GDK_WINDOW_XID(gtk_widget_get_window(w));
	long s[12] = {0, 0, top, bottom, 0, 0, 0, 0, 0, top ? SW - 1 : 0, 0, bottom ? SW - 1 : 0};
	XChangeProperty(dpy, x, XInternAtom(dpy, "_NET_WM_STRUT", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)s, 4);
	XChangeProperty(dpy, x, XInternAtom(dpy, "_NET_WM_STRUT_PARTIAL", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)s, 12);
	Atom dock = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DOCK", False);
	XChangeProperty(dpy, x, XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False), XA_ATOM, 32, PropModeReplace, (unsigned char *)&dock, 1);
}

static gboolean draw_bar(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	cairo_set_source_rgba(cr, .93, .93, .95, 1);
	cairo_paint(cr);
	PangoLayout *l = gtk_widget_create_pango_layout(w, "G4    Finder    File    Edit    View    Go    Window");
	cairo_set_source_rgb(cr, .1, .1, .12);
	cairo_move_to(cr, 12, 4);
	pango_cairo_show_layout(cr, l);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree char *t = g_date_time_format(now, "%a %-d %b  %-I:%M %p      ☰");
	pango_layout_set_text(l, t, -1);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	cairo_move_to(cr, gtk_widget_get_allocated_width(w) - lw - 12, 4);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return TRUE;
}

static gboolean draw_dock(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	cairo_set_source_rgba(cr, .22, .32, .46, 1);
	cairo_paint(cr);
	double dw = 560, x = (W - dw) / 2;
	cairo_set_source_rgba(cr, 1, 1, 1, .35);
	cairo_rectangle(cr, x, 8, dw, H - 14);
	cairo_fill(cr);
	for (int i = 0; i < 11; i++) {
		cairo_set_source_rgb(cr, .3 + .06 * (i % 5), .45 + .04 * (i % 3), .75 - .05 * (i % 4));
		cairo_rectangle(cr, x + 14 + i * 49, 14, 40, 40);
		cairo_fill(cr);
	}
	return TRUE;
}

int main(int argc, char **argv)
{
	gtk_init(&argc, &argv);
	GdkWindow *root = gdk_get_default_root_window();
	SW = gdk_window_get_width(root);
	SH = gdk_window_get_height(root);
	g_autofree char *file = NULL;
	if (argc > 1)
		file = g_strdup(argv[1]);
	else {
		g_autofree char *f = g_build_filename(g_get_user_config_dir(), "g4linux", "wallpaper", NULL);
		if (g_file_get_contents(f, &file, NULL, NULL))
			g_strstrip(file);
	}
	/* The wallpaper, scaled to cover, as the shell does, on a desktop window. */
	g_autoptr(GdkPixbuf) p = file ? gdk_pixbuf_new_from_file(file, NULL) : NULL;
	if (p) {
		wall = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SW, SH);
		cairo_t *cr = cairo_create(wall);
		double w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), k = MAX(SW / w, SH / h);
		cairo_translate(cr, (SW - w * k) / 2, (SH - h * k) / 2);
		cairo_scale(cr, k, k);
		gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
		cairo_paint(cr);
		cairo_destroy(cr);
		GtkWidget *desk = gtk_window_new(GTK_WINDOW_TOPLEVEL);
		gtk_window_set_type_hint(GTK_WINDOW(desk), GDK_WINDOW_TYPE_HINT_DESKTOP);
		gtk_window_set_decorated(GTK_WINDOW(desk), FALSE);
		gtk_window_set_default_size(GTK_WINDOW(desk), SW, SH);
		gtk_window_move(GTK_WINDOW(desk), 0, 0);
		gtk_widget_set_app_paintable(desk, TRUE);
		g_signal_connect(desk, "draw", G_CALLBACK(draw_desk), NULL);
		gtk_widget_show(desk);
	}
	GtkWidget *bar = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_type_hint(GTK_WINDOW(bar), GDK_WINDOW_TYPE_HINT_DOCK);
	gtk_window_set_decorated(GTK_WINDOW(bar), FALSE);
	gtk_window_set_default_size(GTK_WINDOW(bar), SW, BAR);
	gtk_window_move(GTK_WINDOW(bar), 0, 0);
	g_signal_connect(bar, "draw", G_CALLBACK(draw_bar), NULL);
	gtk_widget_realize(bar);
	strut(bar, BAR, 0);
	gtk_widget_show(bar);
	GtkWidget *dock = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_type_hint(GTK_WINDOW(dock), GDK_WINDOW_TYPE_HINT_DOCK);
	gtk_window_set_decorated(GTK_WINDOW(dock), FALSE);
	gtk_window_set_default_size(GTK_WINDOW(dock), SW, DOCK);
	gtk_window_move(GTK_WINDOW(dock), 0, SH - DOCK);
	g_signal_connect(dock, "draw", G_CALLBACK(draw_dock), NULL);
	gtk_widget_realize(dock);
	strut(dock, 0, DOCK);
	gtk_widget_show(dock);
	gtk_main();
	return 0;
}
