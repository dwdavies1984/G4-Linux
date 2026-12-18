/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Look Up: the Mac's panel with a word's meaning, by the pointer, over whatever program
 * the word was chosen in. g4-dictionary --look-up reads the selection (X's PRIMARY:
 * the text just chosen, in any program), takes its first words, and shows the entry,
 * shortly (three meanings a part of speech), with "Open in Dictionary" under it. Escape,
 * a click elsewhere or another program closes it. */
#include "dictionary.h"
#include <string.h>

static GtkWidget *panel;
static char *panel_word;

/* The chosen text as a word to look up: its first line, the punctuation round it taken
 * off, five words at most. */
static char *tidy(const char *text)
{
	if (!text)
		return NULL;
	char *t = g_strndup(text, strcspn(text, "\r\n"));
	const char *trim = " \t.,;:!?\"'()[]{}<>";
	char *s = t;
	while (*s && strchr(trim, *s))
		s++;
	/* (the curly quotes are three bytes each: taken off whole) */
	while (!strncmp(s, "\xe2\x80\x9c", 3) || !strncmp(s, "\xe2\x80\x98", 3))
		s += 3;
	char *r = g_strdup(s);
	g_free(t);
	gsize n = strlen(r);
	for (gboolean more = TRUE; more && n;) {
		more = FALSE;
		if (n >= 3 && (!strcmp(r + n - 3, "\xe2\x80\x9d") || !strcmp(r + n - 3, "\xe2\x80\x99"))) {
			r[n -= 3] = 0;
			more = TRUE;
		} else if (strchr(trim, r[n - 1])) {
			r[--n] = 0;
			more = TRUE;
		}
	}
	char **words = g_strsplit_set(r, " \t", -1);
	GString *out = g_string_new(NULL);
	for (int i = 0, k = 0; words[i] && k < 5; i++)
		if (*words[i]) {
			g_string_append_printf(out, k++ ? " %s" : "%s", words[i]);
		}
	g_strfreev(words);
	g_free(r);
	if (!out->len || out->len > 80) {
		g_string_free(out, TRUE);
		return NULL;
	}
	return g_string_free(out, FALSE);
}

static void close_panel(void)
{
	if (panel)
		gtk_widget_destroy(panel);
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w;
	(void)u;
	panel = NULL;
	g_clear_pointer(&panel_word, g_free);
}

static void on_open(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	GtkWidget *w = dictionary_window(panel_word);
	gtk_window_present(GTK_WINDOW(w));
	close_panel();
}

static void on_link(GtkTextView *v, const char *word, gpointer data)
{
	(void)v;
	(void)data;
	gtk_window_present(GTK_WINDOW(dictionary_window(word)));
	close_panel();
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w;
	(void)u;
	if (e->keyval == GDK_KEY_Escape) {
		close_panel();
		return TRUE;
	}
	if (e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter) {
		on_open(NULL, NULL);
		return TRUE;
	}
	return FALSE;
}

/* Gone when another program is used (but not before it has been shown and focused). */
static gboolean focused;
static gboolean on_focus_in(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w;
	(void)e;
	(void)u;
	focused = TRUE;
	return FALSE;
}

static gboolean close_later(gpointer u)
{
	(void)u;
	close_panel();
	return G_SOURCE_REMOVE;
}

static gboolean on_focus_out(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w;
	(void)e;
	(void)u;
	if (focused)
		g_idle_add(close_later, NULL);
	return FALSE;
}

static void show_panel(const char *text)
{
	close_panel();
	char *word = tidy(text);
	WnEntry *e = word ? wn_lookup(word) : NULL;
	if (!e && word && strchr(word, ' ')) {   /* "the running dog": running */
		char **w = g_strsplit(word, " ", -1);
		for (int i = 0; w[i] && !e; i++)
			if (strlen(w[i]) > 3)
				e = wn_lookup(w[i]);
		g_strfreev(w);
	}
	panel_word = g_strdup(e ? e->word : word);
	focused = FALSE;
	panel = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_application(GTK_WINDOW(panel), app);
	add_class(panel, "g4-dictionary");
	add_class(panel, "lookup");
	gtk_window_set_title(GTK_WINDOW(panel), "Look Up");
	gtk_window_set_decorated(GTK_WINDOW(panel), FALSE);
	gtk_window_set_type_hint(GTK_WINDOW(panel), GDK_WINDOW_TYPE_HINT_UTILITY);
	gtk_window_set_keep_above(GTK_WINDOW(panel), TRUE);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(panel), TRUE);
	gtk_window_set_skip_pager_hint(GTK_WINDOW(panel), TRUE);
	gtk_window_set_resizable(GTK_WINDOW(panel), FALSE);
	g_signal_connect(panel, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(panel, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(panel, "focus-in-event", G_CALLBACK(on_focus_in), NULL);
	g_signal_connect(panel, "focus-out-event", G_CALLBACK(on_focus_out), NULL);
	/* Rounded, with the corners clear, where windows can be see-through (a compositor);
	 * square elsewhere. */
	GdkScreen *screen = gtk_widget_get_screen(panel);
	if (gdk_screen_is_composited(screen) && gdk_screen_get_rgba_visual(screen)) {
		gtk_widget_set_visual(panel, gdk_screen_get_rgba_visual(screen));
		gtk_widget_set_app_paintable(panel, TRUE);
		add_class(panel, "clear");
	}
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(v, "card");
	gtk_container_add(GTK_CONTAINER(panel), v);
	GtkWidget *tv = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(tv), FALSE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 16);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(tv), 16);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 12);
	gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(tv), 10);
	gtk_widget_set_size_request(tv, 420, -1);
	int size = MAX(text_size - 1, 9);
	if (e)
		entry_show(GTK_TEXT_VIEW(tv), e, SCOPE_DICTIONARY, size, 3);
	else if (word) {
		char *t = g_strdup_printf("No entries found for \xe2\x80\x9c%s\xe2\x80\x9d.", word);
		entry_message(GTK_TEXT_VIEW(tv), NULL, t, size);
		g_free(t);
	} else
		entry_message(GTK_TEXT_VIEW(tv), NULL, "Choose a word, then Look Up (Control-Command-D).", size);
	entry_links(GTK_TEXT_VIEW(tv), on_link, NULL);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sw), TRUE);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), 300);
	gtk_container_add(GTK_CONTAINER(sw), tv);
	gtk_box_pack_start(GTK_BOX(v), sw, TRUE, TRUE, 0);
	GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	add_class(foot, "footer");
	gtk_box_pack_start(GTK_BOX(foot), gtk_label_new("Dictionary"), FALSE, FALSE, 0);
	GtkWidget *open = gtk_button_new_with_label("Open in Dictionary");
	g_signal_connect(open, "clicked", G_CALLBACK(on_open), NULL);
	gtk_box_pack_end(GTK_BOX(foot), open, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), foot, FALSE, FALSE, 0);

	/* By the pointer: under it, or over it when there's no room, and on the screen. */
	GdkDisplay *d = gdk_display_get_default();
	int px = 0, py = 0;
	gdk_device_get_position(gdk_seat_get_pointer(gdk_display_get_default_seat(d)), NULL, &px, &py);
	GdkRectangle area;
	gdk_monitor_get_workarea(gdk_display_get_monitor_at_point(d, px, py), &area);
	gtk_widget_show_all(v);
	int pw, ph;
	gtk_widget_get_preferred_width(panel, NULL, &pw);
	gtk_widget_get_preferred_height_for_width(panel, pw, NULL, &ph);
	int x = CLAMP(px - 40, area.x + 4, area.x + area.width - pw - 4);
	int y = py + 18 + ph <= area.y + area.height ? py + 18 : MAX(area.y + 4, py - 18 - ph);
	gtk_window_move(GTK_WINDOW(panel), x, y);
	gtk_widget_show(panel);
	gtk_window_present(GTK_WINDOW(panel));
	wn_entry_free(e);
	g_free(word);
}

static void got_selection(GtkClipboard *c, const char *text, gpointer u)
{
	(void)c;
	(void)u;
	show_panel(text);
	g_application_release(G_APPLICATION(app));
}

void look_up(const char *text)
{
	if (text) {
		show_panel(text);
		return;
	}
	g_application_hold(G_APPLICATION(app));    /* (until the selection comes) */
	gtk_clipboard_request_text(gtk_clipboard_get(GDK_SELECTION_PRIMARY), got_selection, NULL);
}
