/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Dictionary's window, as the Mac's: back and forward and the text's size at the left of
 * the toolbar, the search field at its right; All, Dictionary and Thesaurus under it;
 * the words beginning with what's typed down the left, the entry for the one chosen on
 * the right. The window's title says how many were found. */
#include "dictionary.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"
#include <string.h>

typedef struct {
	GtkWidget *win, *back, *fwd, *search, *list, *text, *scope_btn[3];
	GtkListStore *store;
	GPtrArray *history;      /* char*: the words shown, in turn */
	int at;                  /* the one showing */
	char *shown;
	char *query;             /* what the list is of */
	gboolean quiet;          /* (the list being filled, or the field set, here) */
	gboolean missing;        /* no words installed: shown how to get them */
} Win;

static GList *wins;

static void update_buttons(Win *w)
{
	gtk_widget_set_sensitive(w->back, w->at > 0);
	gtk_widget_set_sensitive(w->fwd, w->at + 1 < (int)w->history->len);
	GAction *a;   /* (Go's Back and Forward, as the buttons) */
	if ((a = g_action_map_lookup_action(G_ACTION_MAP(w->win), "back")))
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), w->at > 0);
	if ((a = g_action_map_lookup_action(G_ACTION_MAP(w->win), "forward")))
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), w->at + 1 < (int)w->history->len);
}

static void title(Win *w, int found)
{
	char *t = found >= 0 ? g_strdup_printf(found >= 5000 ? "Dictionary (%d+ found)" : "Dictionary (%d found)", found) : g_strdup("Dictionary");
	gtk_window_set_title(GTK_WINDOW(w->win), t);
	g_free(t);
}

/* The entry for word, on the right. push: one more step in the history. */
static void show(Win *w, const char *word, gboolean push)
{
	if (!word)
		return;
	if (push && w->shown && !strcmp(w->shown, word))
		push = FALSE;
	WnEntry *e = wn_lookup(word);
	if (e)
		entry_show(GTK_TEXT_VIEW(w->text), e, scope, text_size, 0);
	else {
		char *t = g_strdup_printf("No entries found for \xe2\x80\x9c%s\xe2\x80\x9d.", word);
		entry_message(GTK_TEXT_VIEW(w->text), NULL, t, text_size);
		g_free(t);
	}
	wn_entry_free(e);
	g_free(w->shown);
	w->shown = g_strdup(word);
	if (push) {
		g_ptr_array_set_size(w->history, w->at + 1);
		g_ptr_array_add(w->history, g_strdup(word));
		w->at = (int)w->history->len - 1;
	}
	update_buttons(w);
}

/* What's in the field: the words beginning with it, and the entry for the nearest. */
static void search_for(Win *w, const char *text, const char *choose, gboolean push)
{
	char *q = g_strstrip(g_strdup(text ? text : ""));
	g_free(w->query);
	w->query = g_strdup(q);
	w->quiet = TRUE;
	gtk_list_store_clear(w->store);
	if (!*q) {
		w->quiet = FALSE;
		title(w, -1);
		entry_message(GTK_TEXT_VIEW(w->text), NULL, "Type a word in the search field to look it up.", text_size);
		g_free(q);
		return;
	}
	int found = 0;
	GPtrArray *words = wn_prefix(q, 300, &found);
	/* "ran": run first (what it's a form of), then the words that begin "ran" */
	char *base = wn_base(q);
	if (base) {
		g_ptr_array_insert(words, 0, base);
		found++;
	}
	int pick = 0;
	for (guint i = 0; i < words->len; i++) {
		GtkTreeIter it;
		gtk_list_store_insert_with_values(w->store, &it, -1, 0, words->pdata[i], -1);
		if (!g_ascii_strcasecmp(words->pdata[i], choose ? choose : q))
			pick = (int)i;
	}
	title(w, found);
	if (words->len) {
		GtkTreePath *p = gtk_tree_path_new_from_indices(pick, -1);
		gtk_tree_view_set_cursor(GTK_TREE_VIEW(w->list), p, NULL, FALSE);
		gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(w->list), p, NULL, FALSE, 0, 0);
		gtk_tree_path_free(p);
		/* "ran", with run first in the list for it: the entry says it's a form of run */
		show(w, base && pick == 0 && !choose ? q : words->pdata[pick], push);
	} else {
		char *t = g_strdup_printf("No entries found for \xe2\x80\x9c%s\xe2\x80\x9d.", q);
		entry_message(GTK_TEXT_VIEW(w->text), NULL, t, text_size);
		g_free(t);
	}
	w->quiet = FALSE;
	g_ptr_array_unref(words);
	g_free(q);
}

static void set_field(Win *w, const char *text)
{
	w->quiet = TRUE;
	gtk_entry_set_text(GTK_ENTRY(w->search), text);
	gtk_editable_set_position(GTK_EDITABLE(w->search), -1);
	w->quiet = FALSE;
}

static void on_search(GtkSearchEntry *e, Win *w)
{
	(void)e;
	char *q = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(w->search))));
	if (!w->quiet && g_strcmp0(q, w->query))     /* (not when it's what we put there) */
		search_for(w, q, NULL, TRUE);
	g_free(q);
}

static void on_cursor(GtkTreeView *tv, Win *w)
{
	if (w->quiet)
		return;
	GtkTreeModel *m;
	GtkTreeIter it;
	if (!gtk_tree_selection_get_selected(gtk_tree_view_get_selection(tv), &m, &it))
		return;
	char *word;
	gtk_tree_model_get(m, &it, 0, &word, -1);
	show(w, word, TRUE);
	g_free(word);
}

/* A word in an entry, clicked: looked up, as if typed. */
static void on_link(GtkTextView *v, const char *word, gpointer data)
{
	(void)v;
	Win *w = data;
	set_field(w, word);
	search_for(w, word, word, TRUE);
}

static void go_history(Win *w, int step)
{
	int to = w->at + step;
	if (to < 0 || to >= (int)w->history->len)
		return;
	w->at = to;
	const char *word = w->history->pdata[to];
	set_field(w, word);
	search_for(w, word, word, FALSE);
}

static void on_back(GtkButton *b, Win *w)
{
	(void)b;
	go_history(w, -1);
}

static void on_fwd(GtkButton *b, Win *w)
{
	(void)b;
	go_history(w, 1);
}

static void resize(int by)
{
	int s = CLAMP(text_size + by, 9, 24);
	if (s == text_size)
		return;
	text_size = s;
	settings_save();
	dictionary_restyle();
}

static void on_smaller(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	resize(-1);
}

static void on_bigger(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	resize(1);
}

static void on_scope(GtkToggleButton *b, Win *w)
{
	if (!gtk_toggle_button_get_active(b) || w->quiet)
		return;
	for (int i = 0; i < 3; i++)
		if (GTK_WIDGET(b) == w->scope_btn[i])
			scope = i;
	settings_save();
	dictionary_restyle();
}

void dictionary_restyle(void)
{
	for (GList *l = wins; l; l = l->next) {
		Win *w = l->data;
		w->quiet = TRUE;
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->scope_btn[scope]), TRUE);
		w->quiet = FALSE;
		if (w->shown) {
			char *s = g_strdup(w->shown);
			show(w, s, FALSE);
			g_free(s);
		}
	}
}

/* Up and Down in the field move through the list; Return looks the chosen one up. */
static gboolean on_field_key(GtkWidget *e, GdkEventKey *ev, Win *w)
{
	(void)e;
	if (ev->keyval != GDK_KEY_Up && ev->keyval != GDK_KEY_Down)
		return FALSE;
	GtkTreePath *p = NULL;
	gtk_tree_view_get_cursor(GTK_TREE_VIEW(w->list), &p, NULL);
	int i = p ? gtk_tree_path_get_indices(p)[0] : -1, n = gtk_tree_model_iter_n_children(GTK_TREE_MODEL(w->store), NULL);
	if (p)
		gtk_tree_path_free(p);
	i = CLAMP(i + (ev->keyval == GDK_KEY_Up ? -1 : 1), 0, n - 1);
	if (n > 0) {
		p = gtk_tree_path_new_from_indices(i, -1);
		gtk_tree_view_set_cursor(GTK_TREE_VIEW(w->list), p, NULL, FALSE);
		gtk_tree_path_free(p);
	}
	return TRUE;
}

static gboolean on_key(GtkWidget *win, GdkEventKey *ev, Win *w)
{
	(void)win;
	gboolean cmd = (ev->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)) != 0;
	if (!cmd)
		return FALSE;
	switch (ev->keyval) {
	case GDK_KEY_f:
	case GDK_KEY_l:
		gtk_widget_grab_focus(w->search);
		return TRUE;
	case GDK_KEY_bracketleft:
		go_history(w, -1);
		return TRUE;
	case GDK_KEY_bracketright:
		go_history(w, 1);
		return TRUE;
	case GDK_KEY_plus:
	case GDK_KEY_equal:
		resize(1);
		return TRUE;
	case GDK_KEY_minus:
		resize(-1);
		return TRUE;
	case GDK_KEY_n:
		gtk_window_present(GTK_WINDOW(dictionary_window(NULL)));
		return TRUE;
	case GDK_KEY_w:
		gtk_widget_destroy(w->win);
		return TRUE;
	}
	return FALSE;
}

static gboolean on_first_draw(GtkWidget *t, cairo_t *cr, gpointer u)
{
	(void)cr;
	(void)u;
	g_printerr("first entry drawn: %.0f ms\n", (g_get_monotonic_time() - started) / 1000.0);
	g_signal_handlers_disconnect_by_func(t, on_first_draw, u);
	return FALSE;
}

static void on_destroy(GtkWidget *win, Win *w)
{
	(void)win;
	wins = g_list_remove(wins, w);
	g_ptr_array_unref(w->history);
	g_free(w->shown);
	g_free(w->query);
	g_object_unref(w->store);
	g_free(w);
}

/* A chevron, for back and forward. */
static gboolean draw_chevron(GtkWidget *a, cairo_t *cr, gpointer dir)
{
	int W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a);
	GdkRGBA c;
	gtk_style_context_get_color(gtk_widget_get_style_context(a), gtk_widget_get_state_flags(a), &c);
	gdk_cairo_set_source_rgba(cr, &c);
	double d = GPOINTER_TO_INT(dir) ? 1 : -1, x = W / 2.0, y = H / 2.0;
	cairo_move_to(cr, x - 2.5 * d, y - 5);
	cairo_line_to(cr, x + 2.5 * d, y);
	cairo_line_to(cr, x - 2.5 * d, y + 5);
	cairo_set_line_width(cr, 1.6);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_stroke(cr);
	return TRUE;
}

static GtkWidget *chevron_button(int right)
{
	GtkWidget *b = gtk_button_new(), *a = gtk_drawing_area_new();
	gtk_widget_set_size_request(a, 14, 16);
	g_signal_connect(a, "draw", G_CALLBACK(draw_chevron), GINT_TO_POINTER(right));
	gtk_container_add(GTK_CONTAINER(b), a);
	gtk_widget_set_tooltip_text(b, right ? "Forward" : "Back");
	return b;
}

/* No words installed (an App Store add-on, g4linux/dictionary-data): a button to their
 * page there; the window looks again each time it comes back to the front. */
static void on_get_words(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	char *argv[] = {"g4-store", "--page", "app:g4linux/dictionary-data", NULL};
	g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
}

static void no_words(Win *w)
{
	GtkTextView *tv = GTK_TEXT_VIEW(w->text);
	entry_message(tv, "No dictionary",
		      "The dictionary\xe2\x80\x99s words are a free download from the App Store.", text_size);
	GtkTextBuffer *buf = gtk_text_view_get_buffer(tv);
	GtkTextIter end;
	gtk_text_buffer_get_end_iter(buf, &end);
	gtk_text_buffer_insert(buf, &end, "\n\n", -1);
	gtk_text_buffer_get_end_iter(buf, &end);
	GtkWidget *b = gtk_button_new_with_label("Download the dictionary\xe2\x80\xa6");
	g_signal_connect(b, "clicked", G_CALLBACK(on_get_words), NULL);
	gtk_text_view_add_child_at_anchor(tv, b, gtk_text_buffer_create_child_anchor(buf, &end));
	gtk_widget_show(b);
	w->missing = TRUE;
}

static gboolean on_focus_in(GtkWidget *wid, GdkEvent *e, Win *w)
{
	(void)wid; (void)e;
	if (w->missing) {
		wn_forget();
		if (wn_open()) {
			w->missing = FALSE;
			search_for(w, "", NULL, FALSE);
			gtk_widget_grab_focus(w->search);
		}
	}
	return FALSE;
}

/* g4-wm draws the title bar in the toolbar's colour, with no line between: one band. */
static void on_realize_unified(GtkWidget *win, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(win), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"unified", 7);
}


/* ---- The menu bar's menus (g4menu.h): each item an action of the window's (win.*) ---- */

static void a_new(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; (void)w; gtk_window_present(GTK_WINDOW(dictionary_window(NULL))); }
static void a_close(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; gtk_widget_destroy(((Win *)w)->win); }
static void a_find(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; gtk_widget_grab_focus(((Win *)w)->search); }
static void a_back(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; go_history(w, -1); }
static void a_forward(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; go_history(w, 1); }
static void a_bigger(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; (void)w; resize(1); }
static void a_smaller(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; (void)w; resize(-1); }

static const GActionEntry win_actions[] = {
	{"new-window", a_new, NULL, NULL, NULL, {0}}, {"close", a_close, NULL, NULL, NULL, {0}},
	{"find", a_find, NULL, NULL, NULL, {0}}, {"back", a_back, NULL, NULL, NULL, {0}},
	{"forward", a_forward, NULL, NULL, NULL, {0}}, {"bigger", a_bigger, NULL, NULL, NULL, {0}},
	{"smaller", a_smaller, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Dictionary", NULL, NULL},
	{"Hide Dictionary", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Dictionary", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Window", "win.new-window", "<Primary>n"}, {"-", NULL, NULL}, {"Close", "win.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL}, {"Find", "win.find", "<Primary>f"},
	{"View", NULL, NULL},
	{"Bigger Text", "win.bigger", "<Primary>plus"}, {"Smaller Text", "win.smaller", "<Primary>minus"},
	{"Go", NULL, NULL},
	{"Back", "win.back", "<Primary>bracketleft"}, {"Forward", "win.forward", "<Primary>bracketright"},
};

GtkWidget *dictionary_window(const char *word)
{
	Win *w = g_new0(Win, 1);
	w->history = g_ptr_array_new_with_free_func(g_free);
	w->at = -1;
	static gboolean menus;
	if (!menus)   /* (once: the program's) */
		g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	menus = TRUE;
	w->win = gtk_application_window_new(app);
	g_action_map_add_action_entries(G_ACTION_MAP(w->win), win_actions, G_N_ELEMENTS(win_actions), w);
	g_object_set_data(G_OBJECT(w->win), "dictionary", w);
	add_class(w->win, "g4-dictionary");
	g_signal_connect(w->win, "realize", G_CALLBACK(on_realize_unified), NULL);
	gtk_window_set_default_size(GTK_WINDOW(w->win), 780, 560);
	title(w, -1);
	g_signal_connect(w->win, "destroy", G_CALLBACK(on_destroy), w);
	g_signal_connect(w->win, "key-press-event", G_CALLBACK(on_key), w);
	g_signal_connect(w->win, "focus-in-event", G_CALLBACK(on_focus_in), w);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(w->win), v);

	/* the toolbar: back, forward; smaller, bigger; the search field */
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	add_class(bar, "g4-toolbar");
	add_class(bar, "with-scopes");
	gtk_box_pack_start(GTK_BOX(v), bar, FALSE, FALSE, 0);
	GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(nav, "pair");
	gtk_widget_set_valign(nav, GTK_ALIGN_CENTER);
	w->back = chevron_button(0);
	w->fwd = chevron_button(1);
	g_signal_connect(w->back, "clicked", G_CALLBACK(on_back), w);
	g_signal_connect(w->fwd, "clicked", G_CALLBACK(on_fwd), w);
	gtk_box_pack_start(GTK_BOX(nav), w->back, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(nav), w->fwd, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), nav, FALSE, FALSE, 0);
	GtkWidget *sizes = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(sizes, "pair");
	gtk_widget_set_valign(sizes, GTK_ALIGN_CENTER);
	GtkWidget *small = gtk_button_new_with_label("A"), *big = gtk_button_new_with_label("A");
	add_class(small, "size-small");
	add_class(big, "size-big");
	gtk_widget_set_tooltip_text(small, "Smaller text");
	gtk_widget_set_tooltip_text(big, "Bigger text");
	g_signal_connect(small, "clicked", G_CALLBACK(on_smaller), NULL);
	g_signal_connect(big, "clicked", G_CALLBACK(on_bigger), NULL);
	gtk_box_pack_start(GTK_BOX(sizes), small, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(sizes), big, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), sizes, FALSE, FALSE, 0);
	w->search = gtk_search_entry_new();
	gtk_widget_set_valign(w->search, GTK_ALIGN_CENTER);
	gtk_entry_set_placeholder_text(GTK_ENTRY(w->search), "Search");
	gtk_widget_set_size_request(w->search, 300, -1);
	g_signal_connect(w->search, "search-changed", G_CALLBACK(on_search), w);
	g_signal_connect(w->search, "key-press-event", G_CALLBACK(on_field_key), w);
	gtk_box_pack_end(GTK_BOX(bar), w->search, FALSE, FALSE, 0);

	/* All, Dictionary, Thesaurus */
	GtkWidget *sb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	add_class(sb, "scopebar");
	gtk_box_pack_start(GTK_BOX(v), sb, FALSE, FALSE, 0);
	const char *names[] = {"All", "Dictionary", "Thesaurus"};
	for (int i = 0; i < 3; i++) {
		w->scope_btn[i] = i ? gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(w->scope_btn[0]), names[i])
				    : gtk_radio_button_new_with_label(NULL, names[i]);
		gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(w->scope_btn[i]), FALSE);
		gtk_box_pack_start(GTK_BOX(sb), w->scope_btn[i], FALSE, FALSE, 0);
	}
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->scope_btn[scope]), TRUE);
	for (int i = 0; i < 3; i++)
		g_signal_connect(w->scope_btn[i], "toggled", G_CALLBACK(on_scope), w);

	/* the words; the entry */
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(v), h, TRUE, TRUE, 0);
	w->store = gtk_list_store_new(1, G_TYPE_STRING);
	w->list = gtk_tree_view_new_with_model(GTK_TREE_MODEL(w->store));
	gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(w->list), FALSE);
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(w->list), FALSE);
	gtk_tree_view_set_fixed_height_mode(GTK_TREE_VIEW(w->list), TRUE);
	GtkCellRenderer *cr = gtk_cell_renderer_text_new();
	g_object_set(cr, "xpad", 18, "ypad", 5, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
	GtkTreeViewColumn *col = gtk_tree_view_column_new_with_attributes(NULL, cr, "text", 0, NULL);
	gtk_tree_view_column_set_sizing(col, GTK_TREE_VIEW_COLUMN_FIXED);
	gtk_tree_view_append_column(GTK_TREE_VIEW(w->list), col);
	g_signal_connect(w->list, "cursor-changed", G_CALLBACK(on_cursor), w);
	GtkWidget *lsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(lsw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(lsw, 220, -1);
	add_class(lsw, "wordlist");
	add_class(lsw, "g4-sidebar");
	gtk_container_add(GTK_CONTAINER(lsw), w->list);
	gtk_box_pack_start(GTK_BOX(h), lsw, FALSE, FALSE, 0);
	w->text = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(w->text), FALSE);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(w->text), FALSE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(w->text), GTK_WRAP_WORD);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(w->text), 28);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(w->text), 28);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(w->text), 20);
	gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(w->text), 20);
	entry_links(GTK_TEXT_VIEW(w->text), on_link, w);
	if (g_getenv("G4_DICTIONARY_TIMING") && !wins)
		g_signal_connect_after(w->text, "draw", G_CALLBACK(on_first_draw), NULL);
	GtkWidget *tsw = gtk_scrolled_window_new(NULL, NULL);
	/* (AUTOMATIC across, though the text wraps: with NEVER, the wrapped text's width
	 * becomes the window's least, and it widens with each long entry) */
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tsw), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
	add_class(tsw, "page");
	gtk_container_add(GTK_CONTAINER(tsw), w->text);
	gtk_box_pack_start(GTK_BOX(h), tsw, TRUE, TRUE, 0);

	wins = g_list_append(wins, w);
	gtk_widget_show_all(w->win);
	update_buttons(w);
	if (!wn_open())
		no_words(w);
	else if (word && *word) {
		set_field(w, word);
		search_for(w, word, word, TRUE);
	} else
		search_for(w, "", NULL, FALSE);
	gtk_widget_grab_focus(w->search);
	return w->win;
}
