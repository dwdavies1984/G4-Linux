/* SPDX-License-Identifier: GPL-2.0-or-later */
/* gtktest MODE: GTK 3 windows of each kind, for g4-wm's tests. Says what happens to
 * them on standard output, a line at a time ("state ...", "size W H").
 *   normal TITLE   a plain window
 *   chooser        a window and a file chooser dialog for it
 *   csd            a window with a header bar (drawn by GTK itself)
 *   modal          a window and a modal dialog for it
 *   selfresize     a window that changes its own size every 150 ms
 *   menu           a window that opens a popup menu (override-redirect) a second in
 *   fullscreen     a window that asks for full screen a second in, and back two later */
#include <gtk/gtk.h>
#include <stdio.h>
#include <string.h>

static gboolean on_state(GtkWidget *w, GdkEventWindowState *e, gpointer u)
{
	(void)w; (void)u;
	GdkWindowState s = e->new_window_state;
	printf("state%s%s%s%s%s\n", s & GDK_WINDOW_STATE_ICONIFIED ? " iconified" : "",
	       s & GDK_WINDOW_STATE_MAXIMIZED ? " maximized" : "", s & GDK_WINDOW_STATE_FULLSCREEN ? " fullscreen" : "",
	       s & GDK_WINDOW_STATE_FOCUSED ? " focused" : "", s & GDK_WINDOW_STATE_STICKY ? " sticky" : "");
	return FALSE;
}

static gboolean on_configure(GtkWidget *w, GdkEventConfigure *e, gpointer u)
{
	(void)w; (void)u;
	printf("size %d %d at %d %d\n", e->width, e->height, e->x, e->y);
	return FALSE;
}

static GtkWidget *window(const char *title, int w, int h)
{
	GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(win), title);
	gtk_window_set_default_size(GTK_WINDOW(win), w, h);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(box), 12);
	gtk_box_pack_start(GTK_BOX(box), gtk_label_new(title), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gtk_entry_new(), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gtk_button_new_with_label("A Button"), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(win), box);
	g_signal_connect(win, "window-state-event", G_CALLBACK(on_state), NULL);
	g_signal_connect(win, "configure-event", G_CALLBACK(on_configure), NULL);
	g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), NULL);
	return win;
}

static int grow;
static gboolean resize_step(gpointer w)
{
	grow = (grow + 1) % 6;
	gtk_window_resize(GTK_WINDOW(w), 300 + grow * 40, 200 + grow * 30);
	return TRUE;
}

static gboolean pop_menu(gpointer w)
{
	GtkWidget *menu = gtk_menu_new();
	for (int i = 0; i < 4; i++) {
		char t[32];
		snprintf(t, sizeof t, "Item %d", i + 1);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_menu_item_new_with_label(t));
	}
	gtk_widget_show_all(menu);
	GdkRectangle r = {40, 40, 1, 1};
	gtk_menu_popup_at_rect(GTK_MENU(menu), gtk_widget_get_window(w), &r, GDK_GRAVITY_NORTH_WEST,
			       GDK_GRAVITY_NORTH_WEST, NULL);
	printf("menu shown\n");
	return FALSE;
}

static gboolean go_full(gpointer w) { gtk_window_fullscreen(GTK_WINDOW(w)); return FALSE; }
static gboolean go_back(gpointer w) { gtk_window_unfullscreen(GTK_WINDOW(w)); return FALSE; }

static gboolean open_chooser(gpointer parent)
{
	GtkWidget *d = gtk_file_chooser_dialog_new("Open a File", GTK_WINDOW(parent), GTK_FILE_CHOOSER_ACTION_OPEN,
						   "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
	g_signal_connect(d, "window-state-event", G_CALLBACK(on_state), NULL);
	gtk_widget_show_all(d);
	printf("chooser shown\n");
	return FALSE;
}

static gboolean open_modal(gpointer parent)
{
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(parent), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL, "Save changes?");
	gtk_window_set_title(GTK_WINDOW(d), "Modal");
	gtk_widget_show_all(d);
	printf("modal shown\n");
	return FALSE;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	gtk_init(&argc, &argv);
	const char *mode = argc > 1 ? argv[1] : "normal";
	const char *title = argc > 2 ? argv[2] : "GTK Window";
	GtkWidget *w;
	if (!strcmp(mode, "csd")) {
		w = window(title, 420, 260);
		GtkWidget *hb = gtk_header_bar_new();
		gtk_header_bar_set_title(GTK_HEADER_BAR(hb), title);
		gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(hb), TRUE);
		gtk_window_set_titlebar(GTK_WINDOW(w), hb);
	} else {
		w = window(title, 420, 260);
	}
	gtk_widget_show_all(w);
	if (!strcmp(mode, "chooser"))
		g_timeout_add(500, open_chooser, w);
	else if (!strcmp(mode, "modal"))
		g_timeout_add(500, open_modal, w);
	else if (!strcmp(mode, "selfresize"))
		g_timeout_add(150, resize_step, w);
	else if (!strcmp(mode, "menu"))
		g_timeout_add(1000, pop_menu, w);
	else if (!strcmp(mode, "fullscreen")) {
		g_timeout_add(1000, go_full, w);
		g_timeout_add(3000, go_back, w);
	}
	printf("ready\n");
	gtk_main();
	return 0;
}
