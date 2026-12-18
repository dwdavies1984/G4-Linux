/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Console's window, as the Mac's: Now, Clear, Reload and Info in the toolbar, with
 * Search; All Messages or Errors and Faults under it; the logs down the left (this Mac's
 * own, then the log files); the messages, and the one chosen in full under them. */
#include "console.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"
#include <string.h>

typedef struct {
	GtkWidget *win, *side, *side_sw, *stack, *view, *paned, *details, *d_proc, *d_time, *d_text, *search, *scope[2];
	GtkWidget *lock_label, *empty_label;
	GPtrArray *sources;
	Source *cur;
	GArray *rows;
	gboolean errors_only;
} Win;

static char *thousands(guint n)
{
	char raw[24];
	snprintf(raw, sizeof raw, "%u", n);
	GString *s = g_string_new(NULL);
	int len = (int)strlen(raw);
	for (int i = 0; i < len; i++) {
		if (i && (len - i) % 3 == 0)
			g_string_append_c(s, ',');
		g_string_append_c(s, raw[i]);
	}
	return g_string_free(s, FALSE);
}

static void set_title(Win *w)
{
	char *n = thousands(w->rows ? w->rows->len : 0), *t = g_strdup_printf("Console (%s message%s)", n, w->rows && w->rows->len == 1 ? "" : "s");
	gtk_window_set_title(GTK_WINDOW(w->win), w->cur && w->cur->loaded ? t : "Console");
	g_free(n);
	g_free(t);
}

static gboolean matches(Win *w, Entry *e)
{
	if (w->errors_only && e->level != 'E')
		return FALSE;
	const char *q = gtk_entry_get_text(GTK_ENTRY(w->search));
	if (!*q)
		return TRUE;
	gsize ql = strlen(q);
	const char *s = (const char *)w->cur->text->data + e->start;
	for (guint i = 0; i + ql <= e->len; i++)
		if (!g_ascii_strncasecmp(s + i, q, ql))
			return TRUE;
	return FALSE;
}

static void add_rows(Win *w, guint from)
{
	for (guint i = MAX(from, w->cur->cleared); i < w->cur->entries->len; i++)
		if (matches(w, &g_array_index(w->cur->entries, Entry, i)))
			g_array_append_val(w->rows, i);
}

/* What's shown: the messages, or why there are none. */
static void refresh(Win *w)
{
	Source *s = w->cur;
	if (!s)
		return;
	if (s->locked && !s->elevated) {
		char *t = g_strdup_printf("Only an administrator can read \xe2\x80\x9c%s\xe2\x80\x9d.", s->name);
		gtk_label_set_text(GTK_LABEL(w->lock_label), t);
		g_free(t);
		gtk_stack_set_visible_child_name(GTK_STACK(w->stack), "locked");
	} else if (s->error && (!s->entries || !s->entries->len)) {
		char *t = g_strdup_printf("\xe2\x80\x9c%s\xe2\x80\x9d can\xe2\x80\x99t be read: %s", s->name, s->error);
		gtk_label_set_text(GTK_LABEL(w->empty_label), t);
		g_free(t);
		gtk_stack_set_visible_child_name(GTK_STACK(w->stack), "empty");
	} else
		gtk_stack_set_visible_child_name(GTK_STACK(w->stack), "list");
	set_title(w);
}

static void rebuild(Win *w)
{
	if (w->rows)
		g_array_unref(w->rows);
	w->rows = g_array_new(FALSE, FALSE, sizeof(guint));
	if (w->cur && w->cur->entries)
		add_rows(w, 0);
	logview_set(w->view, w->cur, w->rows);
	refresh(w);
}

static void on_changed(Source *s, guint from, gpointer data)
{
	Win *w = data;
	if (s != w->cur)
		return;
	if (!from)
		rebuild(w);
	else {
		add_rows(w, from);
		logview_grew(w->view);
		set_title(w);
	}
}

static void choose(Win *w, Source *s)
{
	if (w->cur == s)
		return;
	if (w->cur) {
		w->cur->changed = NULL;
		source_close(w->cur);
	}
	w->cur = s;
	s->changed = on_changed;
	s->data = w;
	s->cleared = 0;
	if (w->rows)
		g_array_set_size(w->rows, 0);
	logview_set(w->view, NULL, NULL);
	source_open(s);
	refresh(w);
}

/* ---- The one chosen, in full ---- */

static void on_select(GtkWidget *v, gpointer data)
{
	Win *w = data;
	int i = logview_selected(v);
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w->d_text));
	if (i < 0 || !w->cur || !w->cur->entries) {
		gtk_label_set_text(GTK_LABEL(w->d_proc), "");
		gtk_label_set_text(GTK_LABEL(w->d_time), "");
		gtk_text_buffer_set_text(b, "", 0);
		return;
	}
	Entry *e = &g_array_index(w->cur->entries, Entry, i);
	const char *s = (const char *)w->cur->text->data + e->start;
	char *proc = e->proc_len ? g_strndup(s + e->proc_at, e->proc_len) : g_strdup(w->cur->name);
	char *when = g_strndup(s + e->time_at, e->time_len);
	gtk_label_set_text(GTK_LABEL(w->d_proc), proc);
	gtk_label_set_text(GTK_LABEL(w->d_time), when);
	gtk_text_buffer_set_text(b, s + e->msg_at, (int)(e->len - e->msg_at));
	g_free(proc);
	g_free(when);
}

/* ---- The toolbar ---- */

static void on_now(GtkButton *b, Win *w)
{
	(void)b;
	logview_follow(w->view);
}

static void on_clear(GtkButton *b, Win *w)
{
	(void)b;
	if (w->cur && w->cur->entries) {
		w->cur->cleared = w->cur->entries->len;
		rebuild(w);
	}
}

static void on_reload(GtkButton *b, Win *w)
{
	(void)b;
	if (!w->cur)
		return;
	if (w->cur->elevated)
		source_unlock(w->cur);
	else
		source_open(w->cur);
	w->cur->cleared = 0;
}

static void on_info(GtkToggleButton *b, Win *w)
{
	gtk_widget_set_visible(w->details, gtk_toggle_button_get_active(b));
}

static void on_search(GtkSearchEntry *e, Win *w)
{
	(void)e;
	rebuild(w);
}

static void on_scope(GtkToggleButton *b, Win *w)
{
	if (!gtk_toggle_button_get_active(b))
		return;
	w->errors_only = GTK_WIDGET(b) == w->scope[1];
	rebuild(w);
}

static void on_sidebar(GtkToggleButton *b, Win *w)
{
	gtk_widget_set_visible(w->side_sw, gtk_toggle_button_get_active(b));
}

static void on_unlock(GtkButton *b, Win *w)
{
	(void)b;
	if (w->cur)
		source_unlock(w->cur);
}

static void on_side(GtkListBox *lb, GtkListBoxRow *row, Win *w)
{
	(void)lb;
	if (row)
		choose(w, w->sources->pdata[gtk_list_box_row_get_index(row)]);
}

static gboolean on_key(GtkWidget *win, GdkEventKey *e, Win *w)
{
	(void)win;
	if (!(e->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)))
		return FALSE;
	switch (e->keyval) {
	case GDK_KEY_f: gtk_widget_grab_focus(w->search); return TRUE;
	case GDK_KEY_k: on_clear(NULL, w); return TRUE;
	case GDK_KEY_r: on_reload(NULL, w); return TRUE;
	case GDK_KEY_w: gtk_widget_destroy(w->win); return TRUE;
	}
	return FALSE;
}

static void on_destroy(GtkWidget *x, Win *w)
{
	(void)x;
	g_ptr_array_unref(w->sources);   /* (each closed: its file watch, its helper) */
	if (w->rows)
		g_array_unref(w->rows);
	g_free(w);
}

/* ---- Making it ---- */

enum { G_NOW, G_CLEAR, G_RELOAD, G_INFO, G_LOCK, G_SIDEBAR, G_LOG };

static gboolean draw_glyph(GtkWidget *a, cairo_t *cr, gpointer kind)
{
	int k = GPOINTER_TO_INT(kind);
	double cx = gtk_widget_get_allocated_width(a) / 2.0, cy = gtk_widget_get_allocated_height(a) / 2.0;
	GdkRGBA c;
	gtk_style_context_get_color(gtk_widget_get_style_context(a), gtk_widget_get_state_flags(a), &c);
	gdk_cairo_set_source_rgba(cr, &c);
	cairo_set_line_width(cr, 1.4);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	switch (k) {
	case G_NOW:      /* down to the newest */
		cairo_move_to(cr, cx, cy - 7);
		cairo_line_to(cr, cx, cy + 4);
		cairo_move_to(cr, cx - 4, cy);
		cairo_line_to(cr, cx, cy + 4);
		cairo_line_to(cr, cx + 4, cy);
		cairo_move_to(cr, cx - 6, cy + 7.5);
		cairo_line_to(cr, cx + 6, cy + 7.5);
		cairo_stroke(cr);
		break;
	case G_CLEAR:    /* a page with a corner swept off */
		cairo_move_to(cr, cx - 6, cy - 7);
		cairo_line_to(cr, cx + 3, cy - 7);
		cairo_line_to(cr, cx + 6, cy - 4);
		cairo_line_to(cr, cx + 6, cy + 7);
		cairo_line_to(cr, cx - 6, cy + 7);
		cairo_close_path(cr);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - 3, cy + 3);
		cairo_line_to(cr, cx + 3, cy - 3);
		cairo_stroke(cr);
		break;
	case G_RELOAD:
		cairo_arc(cr, cx, cy, 6, -G_PI / 2 + .5, 3 * G_PI / 2 - .2);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - .5, cy - 9);
		cairo_line_to(cr, cx + 2.5, cy - 6);
		cairo_line_to(cr, cx - .5, cy - 3);
		cairo_stroke(cr);
		break;
	case G_INFO:
		cairo_arc(cr, cx, cy, 7, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_arc(cr, cx, cy - 3.5, 1.1, 0, 2 * G_PI);
		cairo_fill(cr);
		cairo_rectangle(cr, cx - .8, cy - 1, 1.6, 5.5);
		cairo_fill(cr);
		break;
	case G_LOCK:
		cairo_rectangle(cr, cx - 6, cy - 1, 12, 9);
		cairo_fill(cr);
		cairo_arc(cr, cx, cy - 3, 4, G_PI, 2 * G_PI);
		cairo_line_to(cr, cx + 4, cy - 1);
		cairo_move_to(cr, cx - 4, cy - 1);
		cairo_line_to(cr, cx - 4, cy - 3);
		cairo_stroke(cr);
		break;
	case G_SIDEBAR:
		cairo_rectangle(cr, cx - 7.5, cy - 5.5, 15, 11);
		cairo_move_to(cr, cx - 2.5, cy - 5.5);
		cairo_line_to(cr, cx - 2.5, cy + 5.5);
		cairo_stroke(cr);
		break;
	case G_LOG:      /* a page of lines */
		cairo_set_line_width(cr, 1.1);
		cairo_rectangle(cr, cx - 5, cy - 6.5, 10, 13);
		cairo_stroke(cr);
		for (int i = 0; i < 3; i++) {
			cairo_move_to(cr, cx - 2.5, cy - 3 + i * 3);
			cairo_line_to(cr, cx + 2.5, cy - 3 + i * 3);
		}
		cairo_stroke(cr);
		break;
	}
	return TRUE;
}

static GtkWidget *glyph(int kind, int w, int h)
{
	GtkWidget *a = gtk_drawing_area_new();
	gtk_widget_set_size_request(a, w, h);
	g_signal_connect(a, "draw", G_CALLBACK(draw_glyph), GINT_TO_POINTER(kind));
	return a;
}

/* A toolbar button as Console's: its picture, and its name under it. */
static GtkWidget *tool(GtkWidget *bar, int kind, const char *label, gboolean toggle)
{
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *b = toggle ? gtk_toggle_button_new() : gtk_button_new();
	gtk_container_add(GTK_CONTAINER(b), glyph(kind, 20, 18));
	gtk_widget_set_halign(b, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(v), b, FALSE, FALSE, 0);
	GtkWidget *l = gtk_label_new(label);
	add_class(l, "tool-label");
	gtk_box_pack_start(GTK_BOX(v), l, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), v, FALSE, FALSE, 0);
	return b;
}

static void side_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer data)
{
	Win *w = data;
	int i = gtk_list_box_row_get_index(row);
	Source *s = w->sources->pdata[i], *p = before ? w->sources->pdata[gtk_list_box_row_get_index(before)] : NULL;
	if ((!p || p->section != s->section) && !gtk_list_box_row_get_header(row)) {
		GtkWidget *h = gtk_label_new(s->section ? "Log Files" : "This Mac");
		add_class(h, "g4-sidebar-heading");
		gtk_label_set_xalign(GTK_LABEL(h), 0);
		gtk_list_box_row_set_header(row, h);
	}
}

/* ---- The menu bar's menus (g4menu.h): each item an action of the window's (win.*), as its buttons ---- */

static GtkToggleButton *button(Win *w, const char *name) { return g_object_get_data(G_OBJECT(w->win), name); }

static void a_close(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; gtk_widget_destroy(((Win *)w)->win); }
static void a_reload(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; on_reload(NULL, w); }
static void a_clear(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; on_clear(NULL, w); }
static void a_now(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; on_now(NULL, w); }
static void a_find(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; gtk_widget_grab_focus(((Win *)w)->search); }
static void a_sidebar(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; gtk_toggle_button_set_active(button(w, "side-button"), g_variant_get_boolean(v)); }
static void a_info(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; gtk_toggle_button_set_active(button(w, "info-button"), g_variant_get_boolean(v)); }

static void a_scope(GSimpleAction *a, GVariant *v, gpointer data)
{
	(void)a;
	Win *w = data;
	int i = g_variant_get_int32(v);
	if (i == 0 || i == 1)
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->scope[i]), TRUE);
}

static const GActionEntry win_actions[] = {
	{"close", a_close, NULL, NULL, NULL, {0}}, {"reload", a_reload, NULL, NULL, NULL, {0}},
	{"clear", a_clear, NULL, NULL, NULL, {0}}, {"now", a_now, NULL, NULL, NULL, {0}},
	{"find", a_find, NULL, NULL, NULL, {0}}, {"sidebar", NULL, NULL, "true", a_sidebar, {0}},
	{"info", NULL, NULL, "true", a_info, {0}}, {"scope", NULL, "i", "0", a_scope, {0}},
};

static const G4Menu menu[] = {
	{"Console", NULL, NULL},
	{"Hide Console", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Console", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"Close", "win.close", "<Primary>w"}, {"-", NULL, NULL}, {"Reload", "win.reload", "<Primary>r"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL},
	{"Clear", "win.clear", "<Primary>k"}, {"-", NULL, NULL}, {"Find", "win.find", "<Primary>f"},
	{"View", NULL, NULL},
	{"Show Sidebar", "win.sidebar", NULL}, {"Show Info", "win.info", NULL}, {"-", NULL, NULL},
	{"All Messages", "win.scope(0)", NULL}, {"Errors and Faults", "win.scope(1)", NULL}, {"-", NULL, NULL},
	{"Show the Newest", "win.now", NULL},
};

/* The ticks, as the window's buttons are */
static void win_menus(Win *w)
{
	GActionMap *m = G_ACTION_MAP(w->win);
	GAction *a;
	if ((a = g_action_map_lookup_action(m, "sidebar")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(gtk_toggle_button_get_active(button(w, "side-button"))));
	if ((a = g_action_map_lookup_action(m, "info")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(gtk_toggle_button_get_active(button(w, "info-button"))));
	if ((a = g_action_map_lookup_action(m, "scope")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w->scope[1]))));
}

/* g4-wm draws the title bar in the toolbar's colour, with no line between: one band. */
static void on_realize_unified(GtkWidget *win, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(win), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"unified", 7);
}


GtkWidget *console_window(void)
{
	Win *w = g_new0(Win, 1);
	w->sources = sources_find();
	static gboolean menus;
	if (!menus)   /* (once: the program's) */
		g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	menus = TRUE;
	w->win = gtk_application_window_new(app);
	g_action_map_add_action_entries(G_ACTION_MAP(w->win), win_actions, G_N_ELEMENTS(win_actions), w);
	add_class(w->win, "g4-console");
	g_signal_connect(w->win, "realize", G_CALLBACK(on_realize_unified), NULL);
	gtk_window_set_default_size(GTK_WINDOW(w->win), 920, 600);
	gtk_window_set_title(GTK_WINDOW(w->win), "Console");
	g_signal_connect(w->win, "destroy", G_CALLBACK(on_destroy), w);
	g_signal_connect(w->win, "key-press-event", G_CALLBACK(on_key), w);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(w->win), v);

	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	add_class(bar, "g4-toolbar");
	add_class(bar, "with-scopes");
	gtk_box_pack_start(GTK_BOX(v), bar, FALSE, FALSE, 0);
	GtkWidget *b = tool(bar, G_NOW, "Now", FALSE);
	gtk_widget_set_tooltip_text(b, "Show the newest messages, and keep showing them");
	g_signal_connect(b, "clicked", G_CALLBACK(on_now), w);
	gtk_box_pack_start(GTK_BOX(bar), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0), FALSE, FALSE, 12);
	b = tool(bar, G_CLEAR, "Clear", FALSE);
	gtk_widget_set_tooltip_text(b, "Hide the messages so far (Command-K)");
	g_signal_connect(b, "clicked", G_CALLBACK(on_clear), w);
	b = tool(bar, G_RELOAD, "Reload", FALSE);
	gtk_widget_set_tooltip_text(b, "Read the log again (Command-R)");
	g_signal_connect(b, "clicked", G_CALLBACK(on_reload), w);
	gtk_box_pack_start(GTK_BOX(bar), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0), FALSE, FALSE, 12);
	b = tool(bar, G_INFO, "Info", TRUE);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), TRUE);
	g_signal_connect(b, "toggled", G_CALLBACK(on_info), w);
	g_object_set_data(G_OBJECT(w->win), "info-button", b);
	g_signal_connect_swapped(b, "toggled", G_CALLBACK(win_menus), w);
	w->search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(w->search), "Search");
	gtk_widget_set_valign(w->search, GTK_ALIGN_START);
	gtk_widget_set_margin_top(w->search, 2);
	g_signal_connect(w->search, "search-changed", G_CALLBACK(on_search), w);
	gtk_box_pack_start(GTK_BOX(bar), w->search, TRUE, TRUE, 10);

	GtkWidget *sb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	add_class(sb, "scopebar");
	gtk_box_pack_start(GTK_BOX(v), sb, FALSE, FALSE, 0);
	GtkWidget *st = gtk_toggle_button_new();
	add_class(st, "plain");
	gtk_container_add(GTK_CONTAINER(st), glyph(G_SIDEBAR, 20, 16));
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(st), TRUE);
	gtk_widget_set_tooltip_text(st, "Show or hide the logs");
	g_signal_connect(st, "toggled", G_CALLBACK(on_sidebar), w);
	g_object_set_data(G_OBJECT(w->win), "side-button", st);
	g_signal_connect_swapped(st, "toggled", G_CALLBACK(win_menus), w);
	gtk_box_pack_start(GTK_BOX(sb), st, FALSE, FALSE, 0);
	w->scope[0] = gtk_radio_button_new_with_label(NULL, "All Messages");
	w->scope[1] = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(w->scope[0]), "Errors and Faults");
	for (int i = 0; i < 2; i++) {
		gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(w->scope[i]), FALSE);
		add_class(w->scope[i], "scope");
		g_signal_connect(w->scope[i], "toggled", G_CALLBACK(on_scope), w);
		g_signal_connect_swapped(w->scope[i], "toggled", G_CALLBACK(win_menus), w);
		gtk_box_pack_start(GTK_BOX(sb), w->scope[i], FALSE, FALSE, 0);
	}

	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(v), h, TRUE, TRUE, 0);
	w->side = gtk_list_box_new();
	gtk_list_box_set_header_func(GTK_LIST_BOX(w->side), side_header, w, NULL);
	for (guint i = 0; i < w->sources->len; i++) {
		Source *s = w->sources->pdata[i];
		GtkWidget *row = gtk_list_box_row_new(), *rb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
		gtk_box_pack_start(GTK_BOX(rb), glyph(s->locked ? G_LOCK : G_LOG, 16, 16), FALSE, FALSE, 0);
		GtkWidget *l = gtk_label_new(s->name);
		gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_box_pack_start(GTK_BOX(rb), l, TRUE, TRUE, 0);
		gtk_container_add(GTK_CONTAINER(row), rb);
		gtk_widget_set_tooltip_text(row, s->kind == SRC_KERNEL ? "The kernel\xe2\x80\x99s messages (dmesg)" : s->path);
		gtk_list_box_insert(GTK_LIST_BOX(w->side), row, -1);
	}
	g_signal_connect(w->side, "row-selected", G_CALLBACK(on_side), w);
	w->side_sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(w->side_sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(w->side_sw, 190, -1);
	add_class(w->side_sw, "g4-sidebar");
	gtk_container_add(GTK_CONTAINER(w->side_sw), w->side);
	gtk_box_pack_start(GTK_BOX(h), w->side_sw, FALSE, FALSE, 0);

	w->stack = gtk_stack_new();
	gtk_box_pack_start(GTK_BOX(h), w->stack, TRUE, TRUE, 0);
	w->paned = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
	w->view = logview_new();
	logview_on_select(w->view, on_select, w);
	gtk_paned_pack1(GTK_PANED(w->paned), w->view, TRUE, FALSE);
	w->details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	add_class(w->details, "details");
	GtkWidget *dh = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	w->d_proc = gtk_label_new(NULL);
	add_class(w->d_proc, "d-proc");
	gtk_label_set_selectable(GTK_LABEL(w->d_proc), TRUE);
	w->d_time = gtk_label_new(NULL);
	add_class(w->d_time, "d-time");
	gtk_label_set_selectable(GTK_LABEL(w->d_time), TRUE);
	gtk_box_pack_start(GTK_BOX(dh), w->d_proc, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(dh), w->d_time, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(w->details), dh, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(w->details), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
	w->d_text = gtk_text_view_new();
	add_class(w->d_text, "d-text");
	gtk_text_view_set_editable(GTK_TEXT_VIEW(w->d_text), FALSE);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(w->d_text), FALSE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(w->d_text), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_monospace(GTK_TEXT_VIEW(w->d_text), TRUE);
	GtkWidget *dsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(dsw), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(dsw), w->d_text);
	gtk_box_pack_start(GTK_BOX(w->details), dsw, TRUE, TRUE, 0);
	gtk_paned_pack2(GTK_PANED(w->paned), w->details, FALSE, FALSE);
	gtk_paned_set_position(GTK_PANED(w->paned), 330);
	gtk_stack_add_named(GTK_STACK(w->stack), w->paned, "list");

	GtkWidget *lockp = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	add_class(lockp, "page");
	gtk_widget_set_valign(lockp, GTK_ALIGN_FILL);
	GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_valign(inner, GTK_ALIGN_CENTER);
	gtk_widget_set_vexpand(inner, TRUE);
	gtk_box_pack_start(GTK_BOX(inner), glyph(G_LOCK, 40, 30), FALSE, FALSE, 0);
	w->lock_label = gtk_label_new(NULL);
	gtk_box_pack_start(GTK_BOX(inner), w->lock_label, FALSE, FALSE, 0);
	GtkWidget *ub = gtk_button_new_with_label("Read as Administrator\xe2\x80\xa6");
	add_class(ub, "unlock");
	gtk_widget_set_halign(ub, GTK_ALIGN_CENTER);
	g_signal_connect(ub, "clicked", G_CALLBACK(on_unlock), w);
	gtk_box_pack_start(GTK_BOX(inner), ub, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(lockp), inner, TRUE, TRUE, 0);
	gtk_stack_add_named(GTK_STACK(w->stack), lockp, "locked");
	GtkWidget *emptyp = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(emptyp, "page");
	w->empty_label = gtk_label_new(NULL);
	gtk_label_set_line_wrap(GTK_LABEL(w->empty_label), TRUE);
	gtk_widget_set_vexpand(w->empty_label, TRUE);
	gtk_box_pack_start(GTK_BOX(emptyp), w->empty_label, TRUE, TRUE, 0);
	gtk_stack_add_named(GTK_STACK(w->stack), emptyp, "empty");

	gtk_widget_show_all(w->win);
	gtk_list_box_select_row(GTK_LIST_BOX(w->side), gtk_list_box_get_row_at_index(GTK_LIST_BOX(w->side), 0));
	return w->win;
}
