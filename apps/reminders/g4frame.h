/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4frame.h: a window with no title bar, as the modern Mac's sidebar windows are: the sidebar runs the full
 * height, the toolbar shares its top row, and g4-wm draws only the three lights, over the sidebar's top-left
 * corner (its frame style "integrated"). The same file in each program that has it.
 *
 *   g4_frame_integrate(window, sidebar, row)   once, before the window is shown. row: the height of the top row
 *                                              (the toolbar's, and the space left at the sidebar's top for the
 *                                              lights). Empty places in that row move the window when dragged;
 *                                              a double click there does what one on a title bar does (into the
 *                                              Dock). The window keeps its title (the Window menu, All Windows).
 *   g4_frame_lights_space(row)                 an empty box that tall, for the top of the sidebar.
 *
 * It tells g4-wm the style (_G4_FRAME_STYLE "integrated:ROW") and what is under the lights: the sidebar's own
 * background colour (_G4_FRAME_BG, 0xAARRGGBB), again whenever it changes (Light and Dark, the window going
 * behind others, frosted glass coming and going). A window manager that doesn't know the style shows its usual
 * title bar above, and the sidebar's top is simply empty. */
#ifndef G4FRAME_H
#define G4FRAME_H
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <string.h>

typedef struct {
	GtkWidget *sidebar;
	int row;
	guint32 said;           /* the colour said last (0: none yet) */
} G4Frame;

static void g4_frame_say_bg(GtkWidget *sidebar, G4Frame *f)
{
	GtkWidget *top = gtk_widget_get_toplevel(sidebar);
	GdkWindow *w = gtk_widget_get_realized(top) ? gtk_widget_get_window(top) : NULL;
	if (!w)
		return;
	GtkStyleContext *sc = gtk_widget_get_style_context(sidebar);
	GdkRGBA *c = NULL;
	gtk_style_context_get(sc, gtk_style_context_get_state(sc), GTK_STYLE_PROPERTY_BACKGROUND_COLOR, &c, NULL);
	if (!c)
		return;
	guint32 argb = (guint32)(CLAMP(c->alpha, 0, 1) * 255 + 0.5) << 24 | (guint32)(CLAMP(c->red, 0, 1) * 255 + 0.5) << 16 |
		       (guint32)(CLAMP(c->green, 0, 1) * 255 + 0.5) << 8 | (guint32)(CLAMP(c->blue, 0, 1) * 255 + 0.5);
	gdk_rgba_free(c);
	if (!(argb >> 24))
		argb = 0;                  /* (nothing painted: the window's grey, which g4-wm then uses) */
	if (argb == f->said)
		return;
	f->said = argb;
	long v = argb;
	gdk_property_change(w, gdk_atom_intern_static_string("_G4_FRAME_BG"), gdk_atom_intern_static_string("CARDINAL"), 32,
			    GDK_PROP_MODE_REPLACE, (const guchar *)&v, 1);
}

static void g4_frame_style_updated(GtkWidget *sidebar, gpointer u)
{
	g4_frame_say_bg(sidebar, u);
}

static void g4_frame_state_changed(GtkWidget *sidebar, GtkStateFlags was, gpointer u)
{
	(void)was;
	g4_frame_say_bg(sidebar, u);
}

static void g4_frame_realized(GtkWidget *win, gpointer u)
{
	G4Frame *f = u;
	char style[24];
	g_snprintf(style, sizeof style, "integrated:%d", f->row);
	gdk_property_change(gtk_widget_get_window(win), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)style,
			    (int)strlen(style));
	f->said = 0;
	g4_frame_say_bg(f->sidebar, f);
}

/* A press in the top row that nothing in it took (buttons, fields and the like take their own): a drag moves
 * the window, a double click sends it into the Dock, as its title bar would. */
static gboolean g4_frame_press(GtkWidget *win, GdkEventButton *e, gpointer u)
{
	G4Frame *f = u;
	if (e->button != 1 || e->window != gtk_widget_get_window(win))
		return FALSE;
	if (e->y >= f->row)
		return FALSE;
	if (e->type == GDK_2BUTTON_PRESS) {
		gtk_window_iconify(GTK_WINDOW(win));
		return TRUE;
	}
	if (e->type == GDK_BUTTON_PRESS)
		gtk_window_begin_move_drag(GTK_WINDOW(win), e->button, (int)e->x_root, (int)e->y_root, e->time);
	return TRUE;
}

G_GNUC_UNUSED static GtkWidget *g4_frame_lights_space(int row)
{
	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_size_request(b, -1, row);
	return b;
}

G_GNUC_UNUSED static void g4_frame_integrate(GtkWindow *win, GtkWidget *sidebar, int row)
{
	GdkDisplay *d = gdk_display_get_default();
	if (!d || !GDK_IS_X11_DISPLAY(d))
		return;
	G4Frame *f = g_new0(G4Frame, 1);
	f->sidebar = sidebar;
	f->row = row;
	g_object_set_data_full(G_OBJECT(win), "g4-frame", f, g_free);
	gtk_widget_add_events(GTK_WIDGET(win), GDK_BUTTON_PRESS_MASK);
	g_signal_connect(win, "realize", G_CALLBACK(g4_frame_realized), f);
	g_signal_connect(win, "button-press-event", G_CALLBACK(g4_frame_press), f);
	g_signal_connect(sidebar, "style-updated", G_CALLBACK(g4_frame_style_updated), f);
	g_signal_connect(sidebar, "state-flags-changed", G_CALLBACK(g4_frame_state_changed), f);
}
#endif
