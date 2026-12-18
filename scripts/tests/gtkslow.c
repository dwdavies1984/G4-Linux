/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * gtkslow: a GTK program whose first frame takes as long as a G4's might (for
 * scripts/tests/compositor-firstframe.sh): its window, then MS milliseconds drawing it.
 * Until that frame is done its window must show the window's colour, never the wallpaper.
 *   gtkslow MS [rgba]     rgba: a 32-bit window, as an app with a glass sidebar has
 */
#include <gtk/gtk.h>
#include <stdlib.h>
#include <string.h>

static int first_ms;

static gboolean draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	if (first_ms) {
		g_usleep((gulong)first_ms * 1000);     /* (the first frame, slowly) */
		first_ms = 0;
	}
	cairo_set_source_rgb(cr, 0.25, 0.55, 0.35);
	cairo_paint(cr);
	return TRUE;
}

int main(int argc, char **argv)
{
	gtk_init(&argc, &argv);
	first_ms = argc > 1 ? atoi(argv[1]) : 600;
	GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	if (argc > 2 && !strcmp(argv[2], "rgba")) {
		GdkVisual *v = gdk_screen_get_rgba_visual(gdk_screen_get_default());
		if (v) gtk_widget_set_visual(win, v);
		gtk_widget_set_app_paintable(win, TRUE);
	}
	gtk_window_set_title(GTK_WINDOW(win), "Slow");
	gtk_window_set_default_size(GTK_WINDOW(win), 520, 380);
	GtkWidget *da = gtk_drawing_area_new();
	g_signal_connect(da, "draw", G_CALLBACK(draw), NULL);
	gtk_container_add(GTK_CONTAINER(win), da);
	g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), NULL);
	gtk_widget_show_all(win);
	gtk_main();
	return 0;
}
