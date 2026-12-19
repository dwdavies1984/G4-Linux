/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The window, as the Mac's Finder: the toolbar (back and forward, the four views,
 * Group By, the action menu, Tags, search), the tab bar, the sidebar (Favourites with
 * Recents, Locations, Tags), the views with the preview pane at their right, the path
 * bar and the status line; and going places, choosing, opening, tabs and the keyboard.
 *
 * A window (a Frame) holds tabs. Each tab is a Win: its own toolbar, sidebar, views and
 * history, one page of the window's stack, so all the code about one place stays as it
 * was for a window; the tab bar under the active tab's toolbar is made again when tabs
 * come, go or change their names. Merge All Windows moves other windows' pages in.
 */
#include "files.h"
#define G4MENU_OWN_KEYS   /* (win_key reads them: Command or Control) */
#include "g4menu.h"
#include "g4glass.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CMD_MASK (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)

/* A window: its tabs are Wins, each a page of its stack (see "Tabs"). */
struct Frame {
	GtkWidget *window, *stack;
	GList *tabs;        /* Win, in the tab bar's order */
	Win *active;
};

static GVolumeMonitor *vm;
static GFileMonitor *trash_monitor;
static gboolean trash_full;
int first_window_size(int *w, int *h);

static void sidebar_build(Win *w);
static void win_set_title(Win *w, const char *title);
static void frame_tabs_changed(Win *w);
static void close_tab(Win *w);
static void tab_free(Win *w);
static void grouped_queue(Win *w);
static void preview_place(Win *w);
static GtkWidget *build_menu(Win *w, gboolean on_items);
static void frames_merge(Win *w);
static void tab_to_window(Win *w);
static void next_tab(Win *w, int step);
static void view_focus(Win *w);
static void frame_menus(Frame *f);
static GList *frames;
static void sidebar_sync(Win *w);
static void pathbar_update(Win *w);
static void bars_apply(Win *w);
static void try_select_after(Win *w);
static void update_nav_buttons(Win *w);
static gboolean scale_fits(Win *w);
static void open_search(Win *w);
static void toggle_sidebar(Win *w);
static void queue_fold(Win *w);

Win *win_for_widget(GtkWidget *wid)
{
	GtkWidget *top = gtk_widget_get_toplevel(wid);
	return top ? g_object_get_data(G_OBJECT(top), "win") : NULL;
}

/* ---- List view (also the list under Covers) ---- */

static void name_icon_data(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
	(void)c;
	(void)d;
	Entry *e = row_entry(m, it);
	if (!e || e->dummy)
		g_object_set(r, "pixbuf", NULL, NULL);
	else
		g_object_set(r, "pixbuf", icon_pixbuf(e->icon, 16), NULL);
}

static void name_text_data(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
	(void)c;
	(void)d;
	Entry *e = row_entry(m, it);
	if (!e) {
		g_object_set(r, "text", "", NULL);
		return;
	}
	if (e->header) {   /* a group's title, with Group By */
		g_object_set(r, "text", e->name, "foreground", NULL, "style", PANGO_STYLE_NORMAL, "weight", PANGO_WEIGHT_BOLD, NULL);
		return;
	}
	char *label = entry_label(e);   /* (without a hidden extension) */
	g_object_set(r, "text", label, "foreground", e->dummy || e->hidden ? "#8e8e93" : NULL,
		     "style", e->dummy ? PANGO_STYLE_ITALIC : PANGO_STYLE_NORMAL, "weight", PANGO_WEIGHT_NORMAL, NULL);
	g_free(label);
}

static void dots_data(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
	(void)c;
	(void)d;
	Entry *e = row_entry(m, it);
	g_object_set(r, "pixbuf", e && !e->dummy ? tags_dots_pixbuf(e->tags) : NULL, NULL);
}

/* (Each row is drawn again and again as the list scrolls: its date and size are
 * formatted once and kept, until the file or the day changes.) */
static int today_number(void)
{
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	return tm.tm_year * 400 + tm.tm_yday;
}

static void date_data(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
	(void)c;
	(void)d;
	Entry *e = row_entry(m, it);
	if (!e || e->dummy) {
		cached_text_set(r, "");
		return;
	}
	int day = today_number();
	if (!e->date_text || e->date_for != e->mtime || e->date_day != day) {
		g_free(e->date_text);
		e->date_text = format_date(e->mtime);
		e->date_for = e->mtime;
		e->date_day = day;
	}
	cached_text_set(r, e->date_text);
}

static void size_data(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
	(void)c;
	(void)d;
	Entry *e = row_entry(m, it);
	if (!e || e->dummy) {
		cached_text_set(r, "");
		return;
	}
	if (e->is_dir) {
		cached_text_set(r, "--");
		return;
	}
	if (!e->size_text || e->size_for != e->size) {
		g_free(e->size_text);
		e->size_text = g_format_size(e->size);
		e->size_for = e->size;
	}
	cached_text_set(r, e->size_text);
}

static void kind_data(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
	(void)c;
	(void)d;
	Entry *e = row_entry(m, it);
	cached_text_set(r, e && !e->dummy && e->kind ? e->kind : "");
}

static void sync_sort_headers(Win *w);

static void win_sort(Win *w, int sort)
{
	if (w->sort == sort)
		w->order = w->order == GTK_SORT_ASCENDING ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING;
	else {
		w->sort = sort;
		/* Newest and biggest first, as the Mac does. */
		w->order = sort == SORT_DATE || sort == SORT_SIZE ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING;
	}
	if (w->store)
		store_set_sort(w->store, w->sort, w->order);
	sync_sort_headers(w);
}

void win_set_sort(Win *w, int sort)
{
	if (w->sort != sort)
		win_sort(w, sort);
}

/* View Options: the Icons view's look, this window's. */
void win_get_look(Win *w, ViewLook *l, int *sort)
{
	l->icon = w->icon_size;
	l->spacing = w->spacing;
	l->text_px = w->text_px;
	l->label_right = w->label_right;
	l->previews = w->previews;
	if (sort)
		*sort = w->sort;
}

void win_set_look(Win *w, ViewLook *l)
{
	w->spacing = l->spacing;
	w->text_px = l->text_px;
	w->label_right = l->label_right;
	w->previews = l->previews;
	grid_set_look(w->grid, w->spacing, w->text_px, w->label_right, w->previews);
	if (l->icon != w->icon_size) {
		w->icon_size = l->icon;
		grid_set_icon_size(w->grid, l->icon);
		if (w->size_scale)
			gtk_range_set_value(GTK_RANGE(w->size_scale), l->icon);
	}
}

/* Command-double-click (or a middle click) on a folder: a new tab, or a new window when
 * Finder Preferences says folders open in windows. */
void win_open_cmd(Win *w, GList *entries)
{
	if (prefs.tabs)
		win_open_in_tab(w, entries);
	else
		win_open(w, entries, TRUE);
}

static void rebuild_sidebars(void);

/* Finder Preferences changed: the sidebars, and every view's names and order. */
void win_prefs_changed(gboolean sidebar, gboolean views)
{
	if (sidebar)
		rebuild_sidebars();
	for (GList *l = windows; views && l; l = l->next) {
		Win *w = l->data;
		if (w->store)
			store_set_sort(w->store, w->sort, w->order);   /* (folders on top, or not) */
		if (w->window)
			gtk_widget_queue_draw(w->window);
	}
}

static void on_header(GtkTreeViewColumn *c, Win *w)
{
	win_sort(w, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(c), "sort")));
}

static void sync_sort_headers(Win *w)
{
	GtkTreeView *tvs[2] = {GTK_TREE_VIEW(w->list), w->covers ? covers_list(w->covers) : NULL};
	for (int t = 0; t < 2; t++) {
		if (!tvs[t])
			continue;
		for (int i = 0; i < 4; i++) {
			GtkTreeViewColumn *c = gtk_tree_view_get_column(tvs[t], i);
			if (!c)
				continue;
			int s = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(c), "sort"));
			gtk_tree_view_column_set_sort_indicator(c, s == w->sort);
			/* GTK draws ascending as an upward arrow; the Mac's points down for A to Z. */
			gtk_tree_view_column_set_sort_order(c, w->order == GTK_SORT_ASCENDING ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING);
		}
	}
}

/* Leopard's stripes, drawn under the rows and on down to the bottom. */
static gboolean list_stripes(GtkWidget *tvw, cairo_t *cr, gpointer u)
{
	(void)u;
	GtkTreeView *tv = GTK_TREE_VIEW(tvw);
	int W = gtk_widget_get_allocated_width(tvw), H = gtk_widget_get_allocated_height(tvw);
	set_rgb(cr, C_CONTENT, 1);
	cairo_paint(cr);
	GdkRectangle vis;
	gtk_tree_view_get_visible_rect(tv, &vis);
	int rh = 20;
	GtkTreeModel *m = gtk_tree_view_get_model(tv);
	GtkTreeIter it;
	if (m && gtk_tree_model_get_iter_first(m, &it)) {
		GtkTreePath *p = gtk_tree_path_new_first();
		GdkRectangle br;
		gtk_tree_view_get_background_area(tv, p, NULL, &br);
		gtk_tree_path_free(p);
		if (br.height > 4)
			rh = br.height;
	}
	int ox, oy;
	gtk_tree_view_convert_bin_window_to_widget_coords(tv, 0, 0, &ox, &oy);
	for (int k = vis.y / rh;; k++) {
		int y = k * rh - vis.y + oy;
		if (y > H)
			break;
		if (k % 2) {
			cairo_rectangle(cr, 0, MAX(y, oy), W, rh - MAX(0, oy - y));
			set_rgb(cr, C_ROW_ALT, 1);
			cairo_fill(cr);
		}
	}
	return FALSE;
}

static gboolean list_select_fn(GtkTreeSelection *s, GtkTreeModel *m, GtkTreePath *p, gboolean cur, gpointer d)
{
	(void)s;
	Win *w = d;
	if (w->list_defer)
		return FALSE;
	GtkTreeIter it;
	if (!cur && gtk_tree_model_get_iter(m, &it, p)) {
		Entry *e = row_entry(m, &it);
		if (!e || e->dummy)
			return FALSE;
	}
	return TRUE;
}

gboolean list_button_press(GtkWidget *tvw, GdkEventButton *ev, Win *w)
{
	GtkTreeView *tv = GTK_TREE_VIEW(tvw);
	if (ev->window != gtk_tree_view_get_bin_window(tv))
		return FALSE;
	if (ev->state & (GDK_MOD4_MASK | GDK_SUPER_MASK))
		ev->state |= GDK_CONTROL_MASK;  /* Cmd-click adds to the selection, as Ctrl-click does */
	GtkTreePath *p = NULL;
	gtk_tree_view_get_path_at_pos(tv, (int)ev->x, (int)ev->y, &p, NULL, NULL, NULL);
	GtkTreeSelection *sel = gtk_tree_view_get_selection(tv);
	gtk_widget_grab_focus(tvw);
	if (ev->button == 2 && ev->type == GDK_BUTTON_PRESS) {
		GtkTreeIter it;
		GtkTreeModel *m = gtk_tree_view_get_model(tv);
		Entry *e = p && gtk_tree_model_get_iter(m, &it, p) ? row_entry(m, &it) : NULL;
		if (e && !e->dummy && e->is_dir) {
			GList *l = g_list_prepend(NULL, e);
			win_open_cmd(w, l);
			g_list_free(l);
		}
		gtk_tree_path_free(p);
		return TRUE;
	}
	if (ev->button == 3 && ev->type == GDK_BUTTON_PRESS) {
		if (p && !gtk_tree_selection_path_is_selected(sel, p)) {
			gtk_tree_selection_unselect_all(sel);
			gtk_tree_selection_select_path(sel, p);
		} else if (!p)
			gtk_tree_selection_unselect_all(sel);
		win_popup_menu(w, (GdkEvent *)ev, p != NULL);
		gtk_tree_path_free(p);
		return TRUE;
	}
	if (ev->button == 1 && ev->type == GDK_BUTTON_PRESS) {
		if (!p) {
			if (!(ev->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)))
				gtk_tree_selection_unselect_all(sel);
		} else if (!(ev->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) && gtk_tree_selection_path_is_selected(sel, p) &&
			   gtk_tree_selection_count_selected_rows(sel) > 1) {
			/* Pressing on one of several chosen rows may start dragging them all. */
			w->list_defer = TRUE;
			if (w->list_defer_path)
				gtk_tree_path_free(w->list_defer_path);
			w->list_defer_path = p;
			p = NULL;
		}
	}
	gtk_tree_path_free(p);
	return FALSE;
}

gboolean list_button_release(GtkWidget *tvw, GdkEventButton *ev, Win *w)
{
	(void)ev;
	if (w->list_defer) {
		w->list_defer = FALSE;
		if (w->list_defer_path) {
			GtkTreeView *tv = GTK_TREE_VIEW(tvw);
			GtkTreeSelection *sel = gtk_tree_view_get_selection(tv);
			gtk_tree_selection_unselect_all(sel);
			gtk_tree_selection_select_path(sel, w->list_defer_path);
			gtk_tree_view_set_cursor(tv, w->list_defer_path, NULL, FALSE);
			gtk_tree_path_free(w->list_defer_path);
			w->list_defer_path = NULL;
		}
	}
	return FALSE;
}

static GList *tree_selected(GtkTreeView *tv)
{
	GtkTreeModel *m;
	GList *rows = gtk_tree_selection_get_selected_rows(gtk_tree_view_get_selection(tv), &m), *out = NULL;
	for (GList *r = rows; r; r = r->next) {
		GtkTreeIter it;
		if (gtk_tree_model_get_iter(m, &it, r->data)) {
			Entry *e = row_entry(m, &it);
			if (e && !e->dummy)
				out = g_list_prepend(out, e);
		}
	}
	g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
	return g_list_reverse(out);
}

static void tree_select(GtkTreeView *tv, GList *files, gboolean scroll)
{
	GtkTreeSelection *sel = gtk_tree_view_get_selection(tv);
	GtkTreeModel *m = gtk_tree_view_get_model(tv);
	gtk_tree_selection_unselect_all(sel);
	if (!m || !files)
		return;
	GPtrArray *found = g_ptr_array_new_with_free_func((GDestroyNotify)gtk_tree_path_free);
	GtkTreeIter it;
	gboolean ok = gtk_tree_model_get_iter_first(m, &it);
	while (ok) {
		Entry *e = row_entry(m, &it);
		if (e && !e->dummy)
			for (GList *f = files; f; f = f->next)
				if (g_file_equal(f->data, e->file)) {
					g_ptr_array_add(found, gtk_tree_model_get_path(m, &it));
					break;
				}
		ok = gtk_tree_model_iter_next(m, &it);
	}
	if (found->len) {
		gtk_tree_view_set_cursor(tv, found->pdata[0], NULL, FALSE);
		for (guint i = 1; i < found->len; i++)
			gtk_tree_selection_select_path(sel, found->pdata[i]);
		if (scroll)
			gtk_tree_view_scroll_to_cell(tv, found->pdata[0], NULL, FALSE, 0, 0);
	}
	g_ptr_array_unref(found);
}

static void on_tree_sel_changed(GtkTreeSelection *s, Win *w)
{
	(void)s;
	win_selection_changed(w);
}

static void on_row_activated(GtkTreeView *tv, GtkTreePath *p, GtkTreeViewColumn *c, Win *w)
{
	(void)c;
	GtkTreeModel *m = gtk_tree_view_get_model(tv);
	GtkTreeIter it;
	if (!gtk_tree_model_get_iter(m, &it, p))
		return;
	Entry *e = row_entry(m, &it);
	if (!e || e->dummy)
		return;
	GList *sel = tree_selected(tv);
	if (!g_list_find(sel, e)) {
		g_list_free(sel);
		sel = g_list_prepend(NULL, e);
	}
	GdkModifierType mods = 0;
	gtk_get_current_event_state(&mods);
	if (mods & CMD_MASK)
		win_open_cmd(w, sel);
	else
		win_open(w, sel, FALSE);
	g_list_free(sel);
}

/* A folder opened with its triangle is read when first opened. */
static gboolean on_test_expand(GtkTreeView *tv, GtkTreeIter *it, GtkTreePath *p, Win *w)
{
	(void)p;
	GtkTreeModel *m = gtk_tree_view_get_model(tv);
	Entry *e = row_entry(m, it);
	if (!e || e->dummy || !e->is_dir || !e->owner)
		return FALSE;
	if (g_hash_table_lookup(e->owner->kids, e->base))
		return FALSE;
	Loader *k = loader_new(e->file, e->owner->store, &e->iter, w->show_hidden, NULL, NULL, w);
	g_hash_table_insert(e->owner->kids, g_strdup(e->base), k);
	return FALSE;
}

static void on_name_edited(GtkCellRendererText *r, char *path, char *text, Win *w)
{
	g_object_set(r, "editable", FALSE, NULL);
	GtkTreeView *tv = g_object_get_data(G_OBJECT(r), "tv");
	GtkTreeModel *m = gtk_tree_view_get_model(tv);
	GtkTreeIter it;
	if (!m || !gtk_tree_model_get_iter_from_string(m, &it, path))
		return;
	Entry *e = row_entry(m, &it);
	if (e && !e->dummy && text && *text && strcmp(text, e->name)) {
		GFile *f = g_object_ref(e->file);
		ops_rename(GTK_WINDOW(w->window), f, text);
		g_object_unref(f);
	}
}

static void on_name_canceled(GtkCellRenderer *r, gpointer u)
{
	(void)u;
	g_object_set(r, "editable", FALSE, NULL);
}

static gboolean select_stem_idle(gpointer p)
{
	GtkEntry *en = p;
	const char *t = gtk_entry_get_text(en);
	const char *dot = strrchr(t, '.');
	gtk_editable_select_region(GTK_EDITABLE(en), 0, dot && dot != t ? (int)g_utf8_pointer_to_offset(t, dot) : -1);
	g_object_unref(en);
	return G_SOURCE_REMOVE;
}

static void on_editing_started(GtkCellRenderer *r, GtkCellEditable *ed, char *path, gpointer u)
{
	(void)r;
	(void)path;
	(void)u;
	if (GTK_IS_ENTRY(ed))
		g_idle_add(select_stem_idle, g_object_ref(ed));
}

static void tree_drag_begin(GtkWidget *tv, GdkDragContext *ctx, Win *w)
{
	(void)ctx;
	w->list_defer = FALSE;
	if (w->list_defer_path) {
		gtk_tree_path_free(w->list_defer_path);
		w->list_defer_path = NULL;
	}
	g_list_free_full(dnd_own, g_object_unref);
	dnd_own = NULL;
	GList *sel = tree_selected(GTK_TREE_VIEW(tv));
	for (GList *l = sel; l; l = l->next)
		dnd_own = g_list_append(dnd_own, g_object_ref(((Entry *)l->data)->file));
	g_list_free(sel);
}

static void tree_drag_get(GtkWidget *tv, GdkDragContext *ctx, GtkSelectionData *data, guint info, guint time, Win *w)
{
	(void)ctx;
	(void)info;
	(void)time;
	(void)w;
	g_signal_stop_emission_by_name(tv, "drag-data-get");
	GList *sel = tree_selected(GTK_TREE_VIEW(tv)), *files = NULL;
	for (GList *l = sel; l; l = l->next)
		files = g_list_append(files, ((Entry *)l->data)->file);
	dnd_set_uris(data, files);
	g_list_free(files);
	g_list_free(sel);
}

static void tree_drag_end(GtkWidget *tv, GdkDragContext *ctx, Win *w)
{
	(void)tv;
	(void)ctx;
	(void)w;
	g_list_free_full(dnd_own, g_object_unref);
	dnd_own = NULL;
}

static GFile *tree_drop_dest(GtkWidget *tvw, int x, int y, gpointer data)
{
	Win *w = data;
	GtkTreeView *tv = GTK_TREE_VIEW(tvw);
	int bx, by;
	gtk_tree_view_convert_widget_to_bin_window_coords(tv, x, y, &bx, &by);
	GtkTreePath *p = NULL;
	GFile *dest = NULL;
	if (by >= 0 && gtk_tree_view_get_path_at_pos(tv, bx, by, &p, NULL, NULL, NULL)) {
		GtkTreeModel *m = gtk_tree_view_get_model(tv);
		GtkTreeIter it;
		if (gtk_tree_model_get_iter(m, &it, p)) {
			Entry *e = row_entry(m, &it);
			if (e && !e->dummy) {
				if (e->is_dir && !(dnd_own && gtk_tree_selection_iter_is_selected(gtk_tree_view_get_selection(tv), &it)))
					dest = g_object_ref(e->file);
				else if (e->owner)
					dest = g_object_ref(e->owner->dir);
			}
		}
		gtk_tree_path_free(p);
	}
	GFile *dir = g_object_get_data(G_OBJECT(tvw), "dir");
	if (!dest && dir)
		dest = g_object_ref(dir);
	if (!dest && w->location)
		dest = g_object_ref(w->location);
	return dest;
}

static void tree_drop_hl(GtkWidget *tvw, int x, int y, gboolean on, gpointer data)
{
	(void)data;
	GtkTreeView *tv = GTK_TREE_VIEW(tvw);
	GtkTreePath *p = NULL;
	if (on) {
		int bx, by;
		gtk_tree_view_convert_widget_to_bin_window_coords(tv, x, y, &bx, &by);
		if (by >= 0 && gtk_tree_view_get_path_at_pos(tv, bx, by, &p, NULL, NULL, NULL)) {
			GtkTreeModel *m = gtk_tree_view_get_model(tv);
			GtkTreeIter it;
			Entry *e = gtk_tree_model_get_iter(m, &it, p) ? row_entry(m, &it) : NULL;
			if (!e || e->dummy || !e->is_dir) {
				gtk_tree_path_free(p);
				p = NULL;
			}
		}
	}
	gtk_tree_view_set_drag_dest_row(tv, p, GTK_TREE_VIEW_DROP_INTO_OR_AFTER);
	gtk_tree_path_free(p);
}

void list_attach_dnd(Win *w, GtkWidget *tv)
{
	gtk_tree_view_enable_model_drag_source(GTK_TREE_VIEW(tv), GDK_BUTTON1_MASK, uri_targets, n_uri_targets, GDK_ACTION_COPY | GDK_ACTION_MOVE);
	g_signal_connect(tv, "drag-begin", G_CALLBACK(tree_drag_begin), w);
	g_signal_connect(tv, "drag-data-get", G_CALLBACK(tree_drag_get), w);
	g_signal_connect(tv, "drag-end", G_CALLBACK(tree_drag_end), w);
	drop_setup(tv, tree_drop_dest, tree_drop_hl, w);
}

static GtkTreeViewColumn *text_column(GtkTreeView *tv, const char *title, int sort, int width, float xalign, GtkTreeCellDataFunc f, Win *w)
{
	GtkCellRenderer *r = cached_text_new();
	g_object_set(r, "xalign", xalign, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
	GtkTreeViewColumn *c = gtk_tree_view_column_new();
	gtk_tree_view_column_set_title(c, title);
	gtk_tree_view_column_pack_start(c, r, TRUE);
	gtk_tree_view_column_set_cell_data_func(c, r, f, NULL, NULL);
	gtk_tree_view_column_set_sizing(c, GTK_TREE_VIEW_COLUMN_FIXED);
	gtk_tree_view_column_set_fixed_width(c, width);
	gtk_tree_view_column_set_resizable(c, TRUE);
	gtk_tree_view_column_set_clickable(c, TRUE);
	g_object_set_data(G_OBJECT(c), "sort", GINT_TO_POINTER(sort));
	g_signal_connect(c, "clicked", G_CALLBACK(on_header), w);
	gtk_tree_view_append_column(tv, c);
	return c;
}

/* Rows show nothing for the pointer over them (the theme's treeview:hover is clear), but
 * GtkTreeView still draws the row under the pointer again, and the one it left, on every
 * pointer move and every scroll step: a scroll step drew five rows where three are new.
 * Moves over the rows with no button down go no further; drags, rubber bands, column
 * headers and tooltips are untouched. */
static gboolean list_hover(GtkWidget *tv, GdkEventMotion *ev, gpointer d)
{
	(void)d;
	return ev->window == gtk_tree_view_get_bin_window(GTK_TREE_VIEW(tv)) &&
	       !(ev->state & (GDK_BUTTON1_MASK | GDK_BUTTON2_MASK | GDK_BUTTON3_MASK));
}

void list_columns_add(Win *w, GtkTreeView *tv, gboolean expanders)
{
	g_signal_connect(tv, "motion-notify-event", G_CALLBACK(list_hover), NULL);
	GtkTreeViewColumn *c = gtk_tree_view_column_new();
	gtk_tree_view_column_set_title(c, "Name");
	/* Fixed widths: the first row may be a group's title, with no icon or tags to
	 * measure them by. */
	GtkCellRenderer *ri = gtk_cell_renderer_pixbuf_new();
	g_object_set(ri, "xpad", 2, NULL);
	gtk_cell_renderer_set_fixed_size(ri, 20, -1);
	gtk_tree_view_column_pack_start(c, ri, FALSE);
	gtk_tree_view_column_set_cell_data_func(c, ri, name_icon_data, NULL, NULL);
	GtkCellRenderer *rt = gtk_cell_renderer_text_new();
	g_object_set(rt, "ellipsize", PANGO_ELLIPSIZE_MIDDLE, NULL);
	gtk_tree_view_column_pack_start(c, rt, TRUE);
	gtk_tree_view_column_set_cell_data_func(c, rt, name_text_data, NULL, NULL);
	GtkCellRenderer *rd = gtk_cell_renderer_pixbuf_new();
	g_object_set(rd, "xpad", 2, "xalign", 0.0, NULL);
	gtk_cell_renderer_set_fixed_size(rd, 40, -1);
	gtk_tree_view_column_pack_start(c, rd, FALSE);
	gtk_tree_view_column_set_cell_data_func(c, rd, dots_data, NULL, NULL);
	g_object_set_data(G_OBJECT(rt), "tv", tv);
	g_signal_connect(rt, "edited", G_CALLBACK(on_name_edited), w);
	g_signal_connect(rt, "editing-canceled", G_CALLBACK(on_name_canceled), w);
	g_signal_connect(rt, "editing-started", G_CALLBACK(on_editing_started), w);
	gtk_tree_view_column_set_sizing(c, GTK_TREE_VIEW_COLUMN_FIXED);
	gtk_tree_view_column_set_fixed_width(c, 280);
	gtk_tree_view_column_set_resizable(c, TRUE);
	gtk_tree_view_column_set_expand(c, TRUE);
	gtk_tree_view_column_set_clickable(c, TRUE);
	g_object_set_data(G_OBJECT(c), "sort", GINT_TO_POINTER(SORT_NAME));
	g_object_set_data(G_OBJECT(c), "cell", rt);
	g_signal_connect(c, "clicked", G_CALLBACK(on_header), w);
	gtk_tree_view_append_column(tv, c);
	text_column(tv, "Date Modified", SORT_DATE, 170, 0, date_data, w);
	text_column(tv, "Size", SORT_SIZE, 76, 1, size_data, w);
	text_column(tv, "Kind", SORT_KIND, 150, 0, kind_data, w);
	gtk_tree_view_set_fixed_height_mode(tv, TRUE);
	gtk_tree_view_set_enable_search(tv, FALSE);
	gtk_tree_view_set_rubber_banding(tv, TRUE);
	gtk_tree_view_set_show_expanders(tv, expanders);
	gtk_tree_view_set_level_indentation(tv, expanders ? 4 : 0);
	GtkTreeSelection *sel = gtk_tree_view_get_selection(tv);
	gtk_tree_selection_set_mode(sel, GTK_SELECTION_MULTIPLE);
	gtk_tree_selection_set_select_function(sel, list_select_fn, w, NULL);
	g_signal_connect(sel, "changed", G_CALLBACK(on_tree_sel_changed), w);
	g_signal_connect(tv, "row-activated", G_CALLBACK(on_row_activated), w);
	g_signal_connect(tv, "test-expand-row", G_CALLBACK(on_test_expand), w);
	g_signal_connect(tv, "button-press-event", G_CALLBACK(list_button_press), w);
	g_signal_connect(tv, "button-release-event", G_CALLBACK(list_button_release), w);
	g_signal_connect(tv, "draw", G_CALLBACK(list_stripes), w);
	list_attach_dnd(w, GTK_WIDGET(tv));
}

static GtkTreeView *active_tree(Win *w)
{
	if (w->mode == VIEW_LIST)
		return GTK_TREE_VIEW(w->list);
	if (w->mode == VIEW_COVERS)
		return covers_list(w->covers);
	return NULL;
}

/* ---- Choosing ---- */

GList *win_selected(Win *w)
{
	if (w->desk)
		return desk_selected(w->desk);
	switch (w->mode) {
	case VIEW_ICONS:
		return grid_selected(w->grid);
	case VIEW_LIST:
	case VIEW_COVERS:
		return tree_selected(active_tree(w));
	case VIEW_COLUMNS:
		return columns_selected(w->columns);
	case VIEW_GALLERY:
		return gallery_selected(w->gallery);
	case N_VIEWS:
		break;
	}
	return NULL;
}

GList *win_selected_files(Win *w)
{
	GList *sel = win_selected(w), *files = NULL;
	for (GList *l = sel; l; l = l->next)
		files = g_list_append(files, g_object_ref(((Entry *)l->data)->file));
	g_list_free(sel);
	return files;
}

GFile *win_target_dir(Win *w)
{
	if (w->mode == VIEW_COLUMNS) {
		GFile *d = columns_dir(w->columns);
		if (d)
			return d;
	}
	return w->location;
}

void win_select_files(Win *w, GList *files, gboolean scroll)
{
	if (w->desk) {
		desk_select_files(w->desk, files);
		return;
	}
	switch (w->mode) {
	case VIEW_ICONS:
		grid_select(w->grid, files, scroll);
		break;
	case VIEW_LIST:
	case VIEW_COVERS:
		tree_select(active_tree(w), files, scroll);
		break;
	case VIEW_COLUMNS:
		columns_select(w->columns, files);
		break;
	case VIEW_GALLERY:
		gallery_select(w->gallery, files, scroll);
		break;
	case N_VIEWS:
		break;
	}
}

static void select_all(Win *w)
{
	if (w->desk) {
		desk_select_all(w->desk);
		return;
	}
	switch (w->mode) {
	case VIEW_ICONS:
		grid_select_all(w->grid);
		break;
	case VIEW_LIST:
	case VIEW_COVERS:
		gtk_tree_selection_select_all(gtk_tree_view_get_selection(active_tree(w)));
		break;
	case VIEW_COLUMNS:
		columns_select_all(w->columns);
		break;
	case VIEW_GALLERY:
		gallery_select_all(w->gallery);
		break;
	case N_VIEWS:
		break;
	}
}

void win_rename(Win *w)
{
	if (w->desk) {
		desk_rename(w->desk);
		return;
	}
	GList *sel = win_selected(w);
	if (g_list_length(sel) != 1) {
		g_list_free(sel);
		return;
	}
	Entry *e = sel->data;
	g_list_free(sel);
	if (e->is_app || file_is_trash(e->file))
		return;
	if (w->mode == VIEW_ICONS)
		grid_rename(w->grid);
	else if (w->mode == VIEW_GALLERY)
		win_rename_dialog(w, e);
	else if (w->mode == VIEW_COLUMNS)
		columns_rename(w->columns);
	else {
		GtkTreeView *tv = active_tree(w);
		GtkTreeModel *m;
		GList *rows = gtk_tree_selection_get_selected_rows(gtk_tree_view_get_selection(tv), &m);
		if (rows) {
			GtkTreeViewColumn *c = gtk_tree_view_get_column(tv, 0);
			GtkCellRenderer *r = g_object_get_data(G_OBJECT(c), "cell");
			g_object_set(r, "editable", TRUE, NULL);
			gtk_tree_view_set_cursor_on_cell(tv, rows->data, c, r, TRUE);
		}
		g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
	}
}

static guint sel_idle;

static gboolean selection_changed_idle(gpointer p)
{
	Win *w = p;
	w->status_id = 0;
	win_update_status(w);
	pathbar_update(w);
	quickview_update(w);
	/* The preview pane: the window's, or Gallery's own (Columns' follows its columns). */
	Preview *pane = w->mode == VIEW_GALLERY && w->gallery ? gallery_pane(w->gallery) : w->mode == VIEW_COLUMNS ? NULL : w->preview;
	if (pane && w->show_preview[w->mode]) {
		GList *sel = win_selected(w);
		preview_show(pane, sel);
		g_list_free(sel);
	}
	return G_SOURCE_REMOVE;
}

/* A rename box for the views that have no names to edit in place (Gallery). */
static void on_rename_response(GtkDialog *d, int resp, gpointer p)
{
	GFile *f = p;
	if (resp == GTK_RESPONSE_OK) {
		GtkWidget *en = g_object_get_data(G_OBJECT(d), "entry");
		const char *t = gtk_entry_get_text(GTK_ENTRY(en)), *old = g_object_get_data(G_OBJECT(d), "old");
		if (*t && g_strcmp0(t, old))
			ops_rename(gtk_window_get_transient_for(GTK_WINDOW(d)), f, t);
	}
	g_object_unref(f);
	gtk_widget_destroy(GTK_WIDGET(d));
}

void win_rename_dialog(Win *w, Entry *e)
{
	GtkWidget *d = gtk_dialog_new_with_buttons("Rename", GTK_WINDOW(w->window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "Rename", GTK_RESPONSE_OK, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(box), 12);
	gtk_box_set_spacing(GTK_BOX(box), 8);
	char *q = g_strdup_printf("A new name for “%s”:", e->name);
	gtk_box_pack_start(GTK_BOX(box), label_new(q, NULL, 0), FALSE, FALSE, 0);
	g_free(q);
	GtkWidget *en = gtk_entry_new();
	char *shown = entry_label(e);    /* (without an extension Preferences hides) */
	gtk_entry_set_text(GTK_ENTRY(en), shown);
	gtk_entry_set_activates_default(GTK_ENTRY(en), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(en), 32);
	gtk_box_pack_start(GTK_BOX(box), en, FALSE, FALSE, 0);
	g_object_set_data(G_OBJECT(d), "entry", en);
	g_object_set_data_full(G_OBJECT(d), "old", g_strdup(shown), g_free);
	g_signal_connect(d, "response", G_CALLBACK(on_rename_response), g_object_ref(e->file));
	gtk_widget_show_all(d);
	const char *dot = strrchr(shown, '.');
	gtk_editable_select_region(GTK_EDITABLE(en), 0, dot && dot != shown ? (int)g_utf8_pointer_to_offset(shown, dot) : -1);
	g_free(shown);
}

void win_selection_changed(Win *w)
{
	(void)sel_idle;
	if (w->desk) {
		quickview_update(w);
		return;
	}
	if (w->closing)
		return;
	/* At most every 80 ms: holding an arrow key, or Covers gliding along, changes the
	 * choice many times a second, and the path bar and Quick View need not follow
	 * each one. */
	if (!w->status_id)
		w->status_id = g_timeout_add(80, selection_changed_idle, w);
}

/* ---- Status line ---- */

static int view_count(Win *w)
{
	GtkTreeModel *m = w->model;
	if (w->mode == VIEW_COLUMNS) {
		GFile *d = columns_dir(w->columns);
		if (d && w->location && !g_file_equal(d, w->location))
			m = NULL;
	}
	if (!m)
		return -1;
	return gtk_tree_model_iter_n_children(m, NULL);
}

void win_update_status(Win *w)
{
	if (!w->status_label || !prefs.status_bar)   /* (hidden: counted when it's shown, bars_apply) */
		return;
	GList *sel = win_selected(w);
	int n = view_count(w), s = g_list_length(sel);
	g_list_free(sel);
	GString *t = g_string_new(NULL);
	if (w->loader && !w->loader->loaded)
		g_string_append(t, "Loading…");
	else if (n < 0) {
		if (s)
			g_string_append_printf(t, "%d selected", s);
	} else if (s)
		g_string_append_printf(t, "%d of %d selected", s, n);
	else
		g_string_append_printf(t, n == 1 ? "%d item" : "%d items", n);
	if (w->have_free && !file_is_trash(w->location)) {
		char *f = g_format_size(w->free_space);
		g_string_append_printf(t, "%s%s available", t->len ? ", " : "", f);
		g_free(f);
	}
	gtk_label_set_text(GTK_LABEL(w->status_label), t->str);
	g_string_free(t, TRUE);
}

static void on_fs_info(GObject *src, GAsyncResult *res, gpointer p)
{
	GError *err = NULL;
	GFileInfo *i = g_file_query_filesystem_info_finish(G_FILE(src), res, &err);
	if (!i) {
		g_error_free(err);
		return;
	}
	Win *w = p;
	if (g_list_find(windows, w) && w->location && g_file_equal(w->location, G_FILE(src))) {
		w->have_free = g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_FILESYSTEM_FREE);
		w->free_space = g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_FILESYSTEM_FREE);
		win_update_status(w);
	}
	g_object_unref(i);
}

static void query_free(Win *w)
{
	if (w->fs_cancel) {
		g_cancellable_cancel(w->fs_cancel);
		g_object_unref(w->fs_cancel);
	}
	w->fs_cancel = g_cancellable_new();
	w->have_free = FALSE;
	if (file_is_virtual(w->location))
		return;
	g_file_query_filesystem_info_async(w->location, G_FILE_ATTRIBUTE_FILESYSTEM_FREE, G_PRIORITY_DEFAULT, w->fs_cancel, on_fs_info, w);
}

/* ---- Going places ---- */

static gboolean match_search(GtkTreeModel *m, GtkTreeIter *it, gpointer p)
{
	Win *w = p;
	Entry *e = row_entry(m, it);
	if (!e || e->dummy || !w->search_fold || e->owner != w->loader)
		return TRUE;
	return strstr(e->fold, w->search_fold) != NULL;
}

static void set_views_model(Win *w)
{
	GtkTreeModel *m = GTK_TREE_MODEL(w->store);
	GtkTreeModel *old = w->model;
	if (w->search_fold && w->store) {
		m = gtk_tree_model_filter_new(GTK_TREE_MODEL(w->store), NULL);
		gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(m), match_search, w, NULL);
	} else if (m)
		g_object_ref(m);
	w->model = m;
	grid_set_model(w->grid, m);
	if (w->gallery)
		gallery_set_model(w->gallery, m);
	covers_set_model(w->covers, m);
	if (w->group)
		grouped_queue(w);   /* the List view gets its rows with the titles */
	else
		gtk_tree_view_set_model(GTK_TREE_VIEW(w->list), m);
	if (w->mode == VIEW_COLUMNS)
		columns_set_root(w->columns, m, w->location);
	else
		columns_set_root(w->columns, NULL, NULL);
	if (old)
		g_object_unref(old);
}

static void on_loaded(Loader *l, gpointer p);
static void on_changed(Loader *l, gpointer p);

static void start_load(Win *w)
{
	GtkTreeStore *store = store_new(w->sort, w->order, w->group);
	Loader *l = loader_new(w->location, store, NULL, w->show_hidden, on_loaded, on_changed, w);
	g_object_unref(store);
	if (w->nav_cancel)
		g_cancellable_cancel(w->nav_cancel);
	/* Until it is read, the old folder stays in view; the status line says Loading. */
	g_object_set_data_full(G_OBJECT(w->page), "pending-loader", l, (GDestroyNotify)loader_free);
	win_update_status(w);
	gtk_label_set_text(GTK_LABEL(w->status_label), "Loading…");
}

static void on_loaded(Loader *l, gpointer p)
{
	Win *w = p;
	if (g_object_get_data(G_OBJECT(w->page), "pending-loader") != l)
		return;
	g_object_steal_data(G_OBJECT(w->page), "pending-loader");
	if (l->error) {
		char *name = file_display_name(l->dir);
		char *msg = g_strdup_printf("The folder “%s” can’t be opened.", name);
		show_error(GTK_WINDOW(w->window), msg, l->error->message);
		g_free(msg);
		g_free(name);
		/* Back to where it was showing. */
		if (w->loader && !g_file_equal(w->loader->dir, w->location)) {
			g_object_unref(w->location);
			w->location = g_object_ref(w->loader->dir);
			if (w->back) {
				g_object_unref(w->back->data);
				w->back = g_list_delete_link(w->back, w->back);
			}
			char *t = file_display_name(w->location);
			win_set_title(w, t);
			g_free(t);
			update_nav_buttons(w);
			sidebar_sync(w);
		}
		loader_free(l);
		win_update_status(w);
		pathbar_update(w);
		return;
	}
	gint64 t0 = g_get_monotonic_time();
	Loader *old = w->loader;
	GtkTreeStore *old_store = w->store ? g_object_ref(w->store) : NULL;
	w->loader = l;
	g_clear_object(&w->store);
	w->store = g_object_ref(l->store);
	set_views_model(w);
	/* The views hold the new rows now: the old ones can go. */
	loader_free(old);
	g_clear_object(&old_store);
	if (debug_fps) {
		char *p = g_file_get_parse_name(l->dir);
		g_printerr("folder %s: %u items read and sorted in %.0f ms, shown in %.0f ms more\n", p, g_hash_table_size(l->entries), l->took / 1000.0,
			   (g_get_monotonic_time() - t0) / 1000.0);
		g_free(p);
	}
	query_free(w);
	try_select_after(w);
	if (w->mode == VIEW_GALLERY && !w->select_after) {
		GList *sel = win_selected(w);
		if (!sel && w->gallery)
			gallery_select(w->gallery, NULL, TRUE);   /* Gallery always shows one */
		g_list_free(sel);
	}
	win_update_status(w);
	pathbar_update(w);
	win_selection_changed(w);
	if (w->quickview_after) {
		w->quickview_after = FALSE;
		quickview_open(w);
	}
}

static void on_changed(Loader *l, gpointer p)
{
	(void)l;
	Win *w = p;
	try_select_after(w);
	win_selection_changed(w);
	quickview_file_changed(w);
}

static void update_nav_buttons(Win *w)
{
	gtk_widget_set_sensitive(w->back_btn, w->back != NULL);
	gtk_widget_set_sensitive(w->fwd_btn, w->fwd != NULL);
}

static void set_location(Win *w, GFile *loc)
{
	if (w->location != loc) {
		g_clear_object(&w->location);
		w->location = g_object_ref(loc);
	}
	char *t = file_display_name(loc);
	win_set_title(w, t);
	g_free(t);
	if (w->search_fold) {
		g_clear_pointer(&w->search_fold, g_free);
		g_signal_handlers_block_matched(w->search, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
		gtk_entry_set_text(GTK_ENTRY(w->search), "");
		g_signal_handlers_unblock_matched(w->search, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
	}
	update_nav_buttons(w);
	sidebar_sync(w);
}

void win_go(Win *w, GFile *loc, gboolean history, GFile *select)
{
	if (!loc)
		return;
	GFileType t = g_file_is_native(loc) && !file_is_virtual(loc) ? g_file_query_file_type(loc, 0, NULL) : G_FILE_TYPE_DIRECTORY;
	if (t != G_FILE_TYPE_DIRECTORY && t != G_FILE_TYPE_UNKNOWN) {
		/* A file: open it, don't go into it. */
		char *uri = g_file_get_uri(loc);
		g_app_info_launch_default_for_uri_async(uri, NULL, NULL, NULL, NULL);
		g_free(uri);
		return;
	}
	if (history && w->location && !g_file_equal(w->location, loc)) {
		w->back = g_list_prepend(w->back, g_object_ref(w->location));
		g_list_free_full(w->fwd, g_object_unref);
		w->fwd = NULL;
	}
	g_list_free_full(w->select_after, g_object_unref);
	w->select_after = select ? g_list_prepend(NULL, g_object_ref(select)) : NULL;
	w->rename_after = FALSE;
	set_location(w, loc);
	start_load(w);
	pathbar_update(w);
}

void win_reload(Win *w)
{
	g_list_free_full(w->select_after, g_object_unref);
	w->select_after = win_selected_files(w);
	start_load(w);
}

static void go_back(Win *w)
{
	if (!w->back)
		return;
	GFile *to = w->back->data;
	w->back = g_list_delete_link(w->back, w->back);
	GFile *from = g_object_ref(w->location);
	w->fwd = g_list_prepend(w->fwd, g_object_ref(from));
	win_go(w, to, FALSE, from);
	g_object_unref(to);
	g_object_unref(from);
}

static void go_forward(Win *w)
{
	if (!w->fwd)
		return;
	GFile *to = w->fwd->data;
	w->fwd = g_list_delete_link(w->fwd, w->fwd);
	w->back = g_list_prepend(w->back, g_object_ref(w->location));
	win_go(w, to, FALSE, NULL);
	g_object_unref(to);
}

static void go_up(Win *w)
{
	GFile *here = win_target_dir(w);
	GFile *p = here ? g_file_get_parent(here) : NULL;
	if (p) {
		GFile *from = g_object_ref(here);
		win_go(w, p, TRUE, from);
		g_object_unref(from);
		g_object_unref(p);
	}
}

static void go_path(Win *w, const char *path)
{
	if (!path)
		return;
	GFile *f = g_file_new_for_path(path);
	win_go(w, f, TRUE, NULL);
	g_object_unref(f);
}

static void go_special(Win *w, GUserDirectory d)
{
	const char *p = g_get_user_special_dir(d);
	go_path(w, p ? p : g_get_home_dir());
}

static gboolean files_contain(GList *files, GFile *f)
{
	for (GList *l = files; l; l = l->next)
		if (g_file_equal(l->data, f))
			return TRUE;
	return FALSE;
}

/* Items just made, copied or renamed: chosen (and renamed) once they show. */
void win_try_select_after(Win *w)
{
	try_select_after(w);
}

static void try_select_after(Win *w)
{
	if (!w->select_after)
		return;
	GFile *first = w->select_after->data;
	GFile *dir = g_file_get_parent(first);
	gboolean present = FALSE;
	Loader *l = NULL;
	if (w->mode == VIEW_COLUMNS && dir)
		l = columns_loader_for(w->columns, dir);
	else if (w->loader && dir && g_file_equal(dir, w->loader->dir))
		l = w->loader;
	if (l)
		present = loader_find(l, first) != NULL;
	g_clear_object(&dir);
	if (!present)
		return;
	GList *files = w->select_after;
	w->select_after = NULL;
	gboolean rename = w->rename_after;
	w->rename_after = FALSE;
	win_select_files(w, files, TRUE);
	GList *sel = win_selected(w);
	gboolean got = sel && files_contain(files, ((Entry *)sel->data)->file);
	g_list_free(sel);
	if (got && rename)
		win_rename(w);
	g_list_free_full(files, g_object_unref);
}

void win_after_op(GFile *dir, GList *created, gboolean rename)
{
	for (GList *l = windows; l; l = l->next) {
		Win *w = l->data;
		GFile *t = win_target_dir(w);
		if (!t || !g_file_equal(t, dir))
			continue;
		g_list_free_full(w->select_after, g_object_unref);
		w->select_after = NULL;
		for (GList *c = created; c; c = c->next)
			w->select_after = g_list_append(w->select_after, g_object_ref(c->data));
		w->rename_after = rename && gtk_window_is_active(GTK_WINDOW(w->window)) && win_is_shown(w);
		if (w->mode == VIEW_COLUMNS)
			columns_reload(w->columns);
		else if (w->loader)
			loader_refresh_soon(w->loader);
		try_select_after(w);
	}
	desk_after_op(dir, created, rename);
}

/* ---- Opening ---- */

static void on_chooser_response(GtkDialog *d, int resp, gpointer p)
{
	GFile *f = p;
	if (resp == GTK_RESPONSE_OK) {
		GAppInfo *a = gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(d));
		if (a) {
			GList *l = g_list_prepend(NULL, f);
			GdkAppLaunchContext *ctx = gdk_display_get_app_launch_context(gtk_widget_get_display(GTK_WIDGET(d)));
			GError *err = NULL;
			if (!g_app_info_launch(a, l, G_APP_LAUNCH_CONTEXT(ctx), &err)) {
				show_error(gtk_window_get_transient_for(GTK_WINDOW(d)), "The program couldn’t be opened.", err->message);
				g_error_free(err);
			}
			g_object_unref(ctx);
			g_list_free(l);
			g_object_unref(a);
		}
	}
	g_object_unref(f);
	gtk_widget_destroy(GTK_WIDGET(d));
}

void choose_app(GtkWindow *parent, GFile *f);
void choose_app(GtkWindow *parent, GFile *f)
{
	GtkWidget *d = gtk_app_chooser_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, f);
	gtk_window_set_title(GTK_WINDOW(d), "Open With");
	g_signal_connect(d, "response", G_CALLBACK(on_chooser_response), g_object_ref(f));
	gtk_widget_show(d);
}

typedef struct {
	GtkWindow *parent;
	GFile *file;
} OpenCtx;

static void open_done(GObject *src, GAsyncResult *res, gpointer p)
{
	(void)src;
	OpenCtx *c = p;
	GError *err = NULL;
	if (!g_app_info_launch_default_for_uri_finish(res, &err)) {
		if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED) || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND) ||
		    g_error_matches(err, G_IO_ERROR, G_IO_ERROR_FAILED))
			choose_app(c->parent, c->file);
		else
			show_error(c->parent, "The document couldn’t be opened.", err->message);
		g_error_free(err);
	}
	if (c->parent)
		g_object_remove_weak_pointer(G_OBJECT(c->parent), (gpointer *)&c->parent);
	g_object_unref(c->file);
	g_free(c);
}

static void open_file(Win *w, Entry *e)
{
	GdkAppLaunchContext *ctx = gdk_display_get_app_launch_context(gtk_widget_get_display(w->window));
	if (e->is_app) {
		GError *err = NULL;
		if (!g_app_info_launch(e->app, NULL, G_APP_LAUNCH_CONTEXT(ctx), &err)) {
			char *msg = g_strdup_printf("“%s” couldn’t be opened.", e->name);
			show_error(GTK_WINDOW(w->window), msg, err->message);
			g_free(msg);
			g_error_free(err);
		}
	} else {
		char *uri = g_file_get_uri(e->file);
		OpenCtx *c = g_new0(OpenCtx, 1);
		c->parent = GTK_WINDOW(w->window);
		g_object_add_weak_pointer(G_OBJECT(c->parent), (gpointer *)&c->parent);
		c->file = g_object_ref(e->file);
		g_app_info_launch_default_for_uri_async(uri, G_APP_LAUNCH_CONTEXT(ctx), NULL, open_done, c);
		g_free(uri);
	}
	g_object_unref(ctx);
}

void win_open(Win *w, GList *entries, gboolean new_window)
{
	int dirs = 0, n = 0;
	for (GList *l = entries; l; l = l->next, n++)
		dirs += ((Entry *)l->data)->is_dir;
	if (n > 12) {
		GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(w->window), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL,
						      "Are you sure you want to open %d items?", n);
		int r = gtk_dialog_run(GTK_DIALOG(d));
		gtk_widget_destroy(d);
		if (r != GTK_RESPONSE_OK)
			return;
	}
	GList *copy = g_list_copy(entries);
	for (GList *l = copy; l; l = l->next) {
		Entry *e = l->data;
		if (e->is_dir) {
			if (new_window || dirs > 1 || w->desk)   /* (from the desktop: always a window) */
				win_new(e->file, w->mode);
			else {
				GFile *f = g_object_ref(e->file);
				win_go(w, f, TRUE, NULL);
				g_object_unref(f);
				break; /* the entries are gone with the old folder */
			}
		} else if (file_is_trash(e->file)) {
			show_error(GTK_WINDOW(w->window), "Items in the Trash can’t be opened.",
				   "To use it, first drag it out of the Trash, or choose Put Back.");
			break;
		} else
			open_file(w, e);
	}
	g_list_free(copy);
}

/* Folders in new tabs (Cmd-double-click, a middle click, Open in New Tab); anything
 * else opens as it would. */
void win_open_in_tab(Win *w, GList *entries)
{
	GList *dirs = NULL, *rest = NULL;
	for (GList *l = entries; l; l = l->next) {
		Entry *e = l->data;
		if (e->is_dir)
			dirs = g_list_append(dirs, g_object_ref(e->file));
		else
			rest = g_list_append(rest, e);
	}
	if (rest)
		win_open(w, rest, FALSE);
	g_list_free(rest);
	gboolean first = TRUE;
	for (GList *l = dirs; l; l = l->next) {
		win_new_tab(w, l->data, first);
		first = FALSE;
	}
	g_list_free_full(dirs, g_object_unref);
}

/* ---- Group By and Sort By ---- */

static void win_sort(Win *w, int sort);

static void win_set_group(Win *w, int group)
{
	if (group == w->group)
		return;
	w->group = group;
	if (w->store)
		store_set_group(w->store, group);
	grid_regroup(w->grid);
	grouped_queue(w);
}

static void win_sort_by(Win *w, int sort)
{
	if (w->sort != sort)
		win_sort(w, sort);
	grid_regroup(w->grid);
}

static void on_group_item(GtkMenuItem *mi, Win *w)
{
	if (!gtk_check_menu_item_get_active(GTK_CHECK_MENU_ITEM(mi)))
		return;
	int v = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(mi), "value"));
	if (g_object_get_data(G_OBJECT(mi), "sort"))
		win_sort_by(w, v);
	else
		win_set_group(w, v);
}

static const char *group_names[N_GROUPS] = {"None", "Name", "Kind", "Date Modified", "Size", "Tags"};

/* The Group By button's menu: how items are grouped, and how sorted within. */
static GtkWidget *group_menu(Win *w)
{
	GtkWidget *menu = gtk_menu_new();
	GtkWidget *t = gtk_menu_item_new_with_label("Group By");
	gtk_widget_set_sensitive(t, FALSE);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), t);
	GSList *grp = NULL;
	for (int i = 0; i < N_GROUPS; i++) {
		GtkWidget *mi = gtk_radio_menu_item_new_with_label(grp, group_names[i]);
		grp = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(mi));
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), w->group == i);
		g_object_set_data(G_OBJECT(mi), "value", GINT_TO_POINTER(i));
		g_signal_connect(mi, "activate", G_CALLBACK(on_group_item), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	}
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
	t = gtk_menu_item_new_with_label("Sort By");
	gtk_widget_set_sensitive(t, FALSE);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), t);
	static const int sorts[] = {SORT_NAME, SORT_KIND, SORT_DATE, SORT_SIZE};
	static const char *sort_names[] = {"Name", "Kind", "Date Modified", "Size"};
	GSList *sg = NULL;
	for (int i = 0; i < 4; i++) {
		GtkWidget *mi = gtk_radio_menu_item_new_with_label(sg, sort_names[i]);
		sg = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(mi));
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), w->sort == sorts[i]);
		g_object_set_data(G_OBJECT(mi), "value", GINT_TO_POINTER(sorts[i]));
		g_object_set_data(G_OBJECT(mi), "sort", GINT_TO_POINTER(1));
		g_signal_connect(mi, "activate", G_CALLBACK(on_group_item), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	}
	gtk_widget_show_all(menu);
	return menu;
}

static void popup_below(Win *w, GtkWidget *menu, GtkWidget *b)
{
	gtk_menu_attach_to_widget(GTK_MENU(menu), w->window, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(menu_destroy_later), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(menu), b, GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

static void on_group_btn(GtkButton *b, Win *w)
{
	popup_below(w, group_menu(w), GTK_WIDGET(b));
}

/* The toolbar's Tags button: the chosen items' tags, in a popover. */
static void on_tags_btn(GtkButton *b, Win *w)
{
	GList *files = win_selected_files(w);
	gboolean local = files != NULL;
	for (GList *l = files; l; l = l->next)
		if (!g_file_peek_path(l->data) || file_is_trash(l->data))
			local = FALSE;
	if (local)
		tags_popover(GTK_WIDGET(b), w, files);
	g_list_free_full(files, g_object_unref);
}

/* ---- Actions: the menus and the keyboard share these ---- */

static void open_with(GtkMenuItem *mi, Win *w)
{
	GAppInfo *a = g_object_get_data(G_OBJECT(mi), "app");
	GList *files = win_selected_files(w);
	GdkAppLaunchContext *ctx = gdk_display_get_app_launch_context(gtk_widget_get_display(w->window));
	GError *err = NULL;
	if (a && files && !g_app_info_launch(a, files, G_APP_LAUNCH_CONTEXT(ctx), &err)) {
		show_error(GTK_WINDOW(w->window), "The program couldn’t be opened.", err->message);
		g_error_free(err);
	}
	g_object_unref(ctx);
	g_list_free_full(files, g_object_unref);
}

static void on_open_other(GtkMenuItem *mi, Win *w)
{
	GFile *f = g_object_get_data(G_OBJECT(mi), "file");
	if (f)
		choose_app(GTK_WINDOW(w->window), f);
}

static GMount *mount_at(GFile *f)
{
	GMount *m = f ? g_file_find_enclosing_mount(f, NULL, NULL) : NULL;
	if (m) {
		GFile *root = g_mount_get_root(m);
		gboolean is_root = g_file_equal(root, f);
		g_object_unref(root);
		if (!is_root || !(g_mount_can_eject(m) || g_mount_can_unmount(m)))
			g_clear_object(&m);
	}
	return m;
}

static void win_do(Win *w, const char *a)
{
	GtkWindow *gw = GTK_WINDOW(w->window);
	if (!strcmp(a, "open")) {
		GList *sel = win_selected(w);
		win_open(w, sel, FALSE);
		g_list_free(sel);
	} else if (!strcmp(a, "open-window")) {
		GList *sel = win_selected(w);
		win_open(w, sel, TRUE);
		g_list_free(sel);
	} else if (!strcmp(a, "trash")) {
		if (file_is_trash(win_target_dir(w)))
			return;
		GList *files = win_selected_files(w);
		ops_run(gw, OP_TRASH, files, NULL);
		g_list_free_full(files, g_object_unref);
	} else if (!strcmp(a, "put-back")) {
		GList *files = win_selected_files(w);
		ops_run(gw, OP_PUT_BACK, files, NULL);
		g_list_free_full(files, g_object_unref);
	} else if (!strcmp(a, "info")) {
		GList *files = win_selected_files(w);
		if (!files)
			info_show(gw, win_target_dir(w));
		int n = 0;
		for (GList *l = files; l && n < 10; l = l->next, n++)
			info_show(gw, l->data);
		g_list_free_full(files, g_object_unref);
	} else if (!strcmp(a, "rename")) {
		win_rename(w);
	} else if (!strcmp(a, "duplicate")) {
		if (file_is_trash(win_target_dir(w)))
			return;
		GList *files = win_selected_files(w);
		ops_run(gw, OP_DUPLICATE, files, NULL);
		g_list_free_full(files, g_object_unref);
	} else if (!strcmp(a, "quickview")) {
		quickview_toggle(w);
	} else if (!strcmp(a, "copy")) {
		GList *files = win_selected_files(w);
		ops_copy_clipboard(files);
		g_list_free_full(files, g_object_unref);
	} else if (!strcmp(a, "paste")) {
		ops_paste(w);
	} else if (!strcmp(a, "new-folder")) {
		if (w->desk)
			desk_action(w->desk, "new-folder");
		ops_new_folder(w);
	} else if (!strcmp(a, "empty-trash")) {
		ops_empty_trash(gw);
	} else if (!strcmp(a, "new-window")) {
		GFile *where = prefs_new_window_location();
		win_new(where, w->mode);
		g_object_unref(where);
	} else if (!strcmp(a, "view-options")) {
		view_options_show(w);
	} else if (!strcmp(a, "preferences")) {
		prefs_show(GTK_WINDOW(w->window), 0);
	} else if (!strcmp(a, "eject")) {
		GList *sel = win_selected(w);
		GMount *m = sel ? mount_at(((Entry *)sel->data)->file) : NULL;
		if (!m)
			m = mount_at(w->location);
		g_list_free(sel);
		if (m) {
			ops_eject_mount(gw, m);
			g_object_unref(m);
		}
	} else if (!strcmp(a, "hidden")) {
		w->show_hidden = !w->show_hidden;
		win_reload(w);
	} else if (!strcmp(a, "select-all")) {
		select_all(w);
	} else if (!strcmp(a, "sidebar")) {
		toggle_sidebar(w);
	} else if (!strcmp(a, "preview")) {
		w->show_preview[w->mode] = !w->show_preview[w->mode];
		preview_place(w);
	} else if (!strcmp(a, "pathbar") || !strcmp(a, "statusbar")) {
		/* (every window's, as Finder's: a choice of the program's, kept) */
		gboolean *on = !strcmp(a, "pathbar") ? &prefs.path_bar : &prefs.status_bar;
		*on = !*on;
		prefs_save();
		for (GList *l = windows; l; l = l->next)
			bars_apply(l->data);
	} else if (!strcmp(a, "new-tab")) {
		GFile *home = g_file_new_for_path(g_get_home_dir());
		win_new_tab(w, home, TRUE);
		g_object_unref(home);
	} else if (!strcmp(a, "open-tab")) {
		GList *sel = win_selected(w);
		win_open_in_tab(w, sel);
		g_list_free(sel);
	} else if (!strcmp(a, "close-tab")) {
		close_tab(w);
	} else if (!strcmp(a, "merge")) {
		frames_merge(w);
	} else if (!strcmp(a, "tab-window")) {
		tab_to_window(w);
	} else if (!strcmp(a, "rotate")) {
		GList *sel = win_selected(w);
		ops_rotate_left(gw, sel);
		g_list_free(sel);
	} else if (!strcmp(a, "markup")) {
		GList *sel = win_selected(w);
		if (sel && !sel->next && markup_can(sel->data))
			markup_open(gw, ((Entry *)sel->data)->file);
		g_list_free(sel);
	} else if (!strcmp(a, "compress")) {
		GList *sel = win_selected(w);
		compress_items(w, sel);
		g_list_free(sel);
	} else if (!strcmp(a, "tags")) {
		if (w->desk)
			desk_tags(w->desk);
		else
			on_tags_btn(GTK_BUTTON(w->tags_btn), w);
	} else if (g_str_has_prefix(a, "desk-")) {
		if (w->desk)
			desk_action(w->desk, a + 5);
	} else if (g_str_has_prefix(a, "view")) {
		win_set_mode(w, (ViewMode)(a[4] - '0'));
	}
	if (w->frame && (!strcmp(a, "hidden") || !strcmp(a, "sidebar") || !strcmp(a, "preview") || !strcmp(a, "pathbar") ||
			 !strcmp(a, "statusbar")))
		frame_menus(w->frame);
}

void win_action(Win *w, const char *action)
{
	win_do(w, action);
}

/* A popup menu goes once it has closed. Not at once: GTK closes a menu ("deactivate")
   before it runs the chosen item, and destroying the menu then would disconnect the
   item's handler, so nothing would happen. */
static gboolean menu_destroy_idle(gpointer menu)
{
	gtk_widget_destroy(menu);
	g_object_unref(menu);
	return G_SOURCE_REMOVE;
}

void menu_destroy_later(GtkWidget *menu)
{
	g_idle_add(menu_destroy_idle, g_object_ref(menu));
}

static void on_menu_item(GtkMenuItem *mi, Win *w)
{
	win_do(w, g_object_get_data(G_OBJECT(mi), "action"));
}

static GtkWidget *menu_add(GtkWidget *menu, Win *w, const char *label, const char *action, gboolean sensitive)
{
	GtkWidget *mi = gtk_menu_item_new_with_label(label);
	g_object_set_data(G_OBJECT(mi), "action", (gpointer)action);
	g_signal_connect(mi, "activate", G_CALLBACK(on_menu_item), w);
	gtk_widget_set_sensitive(mi, sensitive);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	return mi;
}

static void menu_sep(GtkWidget *menu)
{
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
}

/* The empty desktop's menu, as Finder's: New Folder, Get Info, Change Desktop
 * Background…, and the View menu's Use Stacks, Sort By and Clean Up. */
static void desk_menu(GtkWidget *menu, Win *w)
{
	Desktop *d = w->desk;
	menu_add(menu, w, "New Folder", "new-folder", TRUE);
	menu_sep(menu);
	menu_add(menu, w, "Get Info", "info", TRUE);
	if (ops_can_paste()) {
		menu_sep(menu);
		menu_add(menu, w, "Paste Items", "paste", TRUE);
	}
	menu_sep(menu);
	menu_add(menu, w, "Change Desktop Background…", "desk-wallpaper", TRUE);
	menu_sep(menu);
	gboolean stacks = desk_uses_stacks(d);
	GtkWidget *st = gtk_check_menu_item_new_with_label("Use Stacks");
	gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(st), stacks);
	g_object_set_data(G_OBJECT(st), "action", (gpointer) "desk-stacks");
	g_signal_connect(st, "activate", G_CALLBACK(on_menu_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), st);
	const char *names[] = {"None", "Snap to Grid", NULL, "Name", "Kind", "Date Modified", "Size", "Tags"};
	const char *keys[] = {"none", "grid", NULL, "name", "kind", "date", "size", "tags"};
	const char *acts[] = {"desk-sort-none", "desk-sort-grid", NULL, "desk-sort-name", "desk-sort-kind", "desk-sort-date",
			      "desk-sort-size", "desk-sort-tags"};
	const char *cacts[] = {NULL, NULL, NULL, "desk-cleanup-name", "desk-cleanup-kind", "desk-cleanup-date", "desk-cleanup-size",
			       "desk-cleanup-tags"};
	GtkWidget *sort = gtk_menu_new(), *by = gtk_menu_new();
	GSList *group = NULL;
	for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
		if (!names[i]) {
			menu_sep(sort);
			continue;
		}
		GtkWidget *mi = gtk_radio_menu_item_new_with_label(group, names[i]);
		group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(mi));
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), !strcmp(desk_sort_by(d), keys[i]));
		g_object_set_data(G_OBJECT(mi), "action", (gpointer)acts[i]);
		g_signal_connect(mi, "activate", G_CALLBACK(on_menu_item), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(sort), mi);
		if (cacts[i])
			menu_add(by, w, names[i], cacts[i], TRUE);
	}
	GtkWidget *sm = gtk_menu_item_new_with_label("Sort By");
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(sm), sort);
	gtk_widget_set_sensitive(sm, !stacks);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), sm);
	gboolean free_places = !stacks && (!strcmp(desk_sort_by(d), "none") || !strcmp(desk_sort_by(d), "grid"));
	menu_add(menu, w, "Clean Up", "desk-cleanup", free_places);
	GtkWidget *cb = gtk_menu_item_new_with_label("Clean Up By");
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(cb), by);
	gtk_widget_set_sensitive(cb, free_places);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), cb);
	menu_add(menu, w, "Show View Options", "view-options", TRUE);
}

static GtkWidget *build_menu(Win *w, gboolean on_items)
{
	apps_refresh();
	GtkWidget *menu = gtk_menu_new();
	GList *sel = on_items ? win_selected(w) : NULL;
	int n = g_list_length(sel);
	GFile *dir = win_target_dir(w);
	gboolean in_trash = file_is_trash(dir);
	if (n && w->desk && desk_is_volume(sel->data)) {
		/* A disk on the desktop: Open, Eject, Get Info (as Finder's). */
		Entry *e = sel->data;
		menu_add(menu, w, "Open", "open", TRUE);
		menu_sep(menu);
		char *ej = g_strdup_printf("Eject “%s”", e->name);
		GMount *m = mount_at(e->file);
		menu_add(menu, w, ej, "eject", m != NULL);
		g_clear_object(&m);
		g_free(ej);
		menu_sep(menu);
		menu_add(menu, w, "Get Info", "info", TRUE);
	} else if (n) {
		Entry *e = sel->data;
		menu_add(menu, w, "Open", "open", TRUE);
		if (!e->is_dir && !e->is_app && !in_trash) {
			GtkWidget *sub = gtk_menu_new();
			GList *apps = g_app_info_get_all_for_type(e->type);
			GAppInfo *def = g_app_info_get_default_for_type(e->type, FALSE);
			int k = 0;
			for (GList *l = apps; l && k < 14; l = l->next, k++) {
				GAppInfo *ai = l->data;
				char *label = def && g_app_info_equal(def, ai) ? g_strdup_printf("%s (default)", g_app_info_get_name(ai))
									  : g_strdup(g_app_info_get_name(ai));
				GtkWidget *mi = gtk_menu_item_new_with_label(label);
				g_free(label);
				g_object_set_data_full(G_OBJECT(mi), "app", g_object_ref(ai), g_object_unref);
				g_signal_connect(mi, "activate", G_CALLBACK(open_with), w);
				gtk_menu_shell_append(GTK_MENU_SHELL(sub), mi);
			}
			if (k)
				gtk_menu_shell_append(GTK_MENU_SHELL(sub), gtk_separator_menu_item_new());
			GtkWidget *other = gtk_menu_item_new_with_label("Other…");
			g_signal_connect(other, "activate", G_CALLBACK(on_open_other), w);
			g_object_set_data_full(G_OBJECT(other), "file", g_object_ref(e->file), g_object_unref);
			gtk_menu_shell_append(GTK_MENU_SHELL(sub), other);
			g_list_free_full(apps, g_object_unref);
			g_clear_object(&def);
			GtkWidget *ow = gtk_menu_item_new_with_label("Open With");
			gtk_menu_item_set_submenu(GTK_MENU_ITEM(ow), sub);
			gtk_menu_shell_append(GTK_MENU_SHELL(menu), ow);
		}
		if (n == 1 && e->is_dir && !w->desk) {
			menu_add(menu, w, "Open in New Tab", "open-tab", TRUE);
			menu_add(menu, w, "Open in New Window", "open-window", TRUE);
		}
		menu_sep(menu);
		if (in_trash)
			menu_add(menu, w, "Put Back", "put-back", TRUE);
		else
			menu_add(menu, w, "Move to Trash", "trash", TRUE);
		menu_sep(menu);
		menu_add(menu, w, "Get Info", "info", TRUE);
		menu_add(menu, w, "Rename", "rename", n == 1 && !in_trash && !e->is_app);
		if (compress_can(w, sel)) {
			/* As the Mac: Compress "name", or Compress N Items (Archive Utility). */
			char *cl = compress_label(sel);
			menu_add(menu, w, cl, "compress", TRUE);
			g_free(cl);
		}
		menu_add(menu, w, "Duplicate", "duplicate", !in_trash);
		char *qv = n == 1 ? g_strdup_printf("Quick View “%s”", e->name) : g_strdup_printf("Quick View %d Items", n);
		menu_add(menu, w, qv, "quickview", TRUE);
		g_free(qv);
		if (n == 1 && !in_trash && markup_can(e))
			menu_add(menu, w, "Markup", "markup", TRUE);
		gboolean turn = !in_trash && n <= 100;
		for (GList *l = sel; l && turn; l = l->next)
			turn = ops_can_rotate(l->data);
		if (turn)
			menu_add(menu, w, "Rotate Left", "rotate", TRUE);
		if (!in_trash && share_can(sel)) {
			GtkWidget *sh = gtk_menu_item_new_with_label("Share");
			gtk_menu_item_set_submenu(GTK_MENU_ITEM(sh), share_menu(w, sel));
			gtk_menu_shell_append(GTK_MENU_SHELL(menu), sh);
		}
		menu_sep(menu);
		char *cp = n == 1 ? g_strdup_printf("Copy “%s”", e->name) : g_strdup_printf("Copy %d Items", n);
		menu_add(menu, w, cp, "copy", TRUE);
		g_free(cp);
		gboolean taggable = !in_trash;
		for (GList *l = sel; l && taggable; l = l->next)
			taggable = g_file_peek_path(((Entry *)l->data)->file) != NULL;
		if (taggable) {
			/* The Mac's row of colours, then Tags… for the popover. */
			menu_sep(menu);
			if (prefs.tags_menu)     /* (the colours Preferences > Tags puts in menus) */
				gtk_menu_shell_append(GTK_MENU_SHELL(menu), tags_menu_item(w));
			menu_add(menu, w, "Tags…", "tags", TRUE);
		}
		GMount *m = n == 1 ? mount_at(e->file) : NULL;
		if (m) {
			menu_sep(menu);
			menu_add(menu, w, "Eject", "eject", TRUE);
			g_object_unref(m);
		}
	} else if (w->desk) {
		desk_menu(menu, w);
	} else {
		gboolean virt = file_is_virtual(dir);
		menu_add(menu, w, "New Folder", "new-folder", !in_trash && !virt);
		menu_add(menu, w, "New Tab", "new-tab", TRUE);
		menu_add(menu, w, "Get Info", "info", !virt);
		menu_sep(menu);
		menu_add(menu, w, "Paste Items", "paste", !in_trash && !virt && ops_can_paste());
		menu_sep(menu);
		/* View, as the Mac's View menu: the four views, Covers, the preview, the
		 * sidebar, Group By. */
		GtkWidget *sub = gtk_menu_new();
		const char *names[] = {"as Icons", "as List", "as Columns", "as Gallery", "as Covers"};
		const char *acts[] = {"view0", "view1", "view2", "view3", "view4"};
		GSList *group = NULL;
		for (int i = 0; i < N_VIEWS; i++) {
			GtkWidget *mi = gtk_radio_menu_item_new_with_label(group, names[i]);
			group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(mi));
			gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), (int)w->mode == i);
			g_object_set_data(G_OBJECT(mi), "action", (gpointer)acts[i]);
			g_signal_connect(mi, "activate", G_CALLBACK(on_menu_item), w);
			gtk_menu_shell_append(GTK_MENU_SHELL(sub), mi);
		}
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), gtk_separator_menu_item_new());
		GtkWidget *gb = gtk_menu_item_new_with_label("Group By");
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(gb), group_menu(w));
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), gb);
		GtkWidget *pv = gtk_menu_item_new_with_label(w->show_preview[w->mode] ? "Hide Preview" : "Show Preview");
		g_object_set_data(G_OBJECT(pv), "action", (gpointer) "preview");
		g_signal_connect(pv, "activate", G_CALLBACK(on_menu_item), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), pv);
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), gtk_separator_menu_item_new());
		GtkWidget *sbi = gtk_menu_item_new_with_label(gtk_widget_get_visible(w->side) ? "Hide Sidebar" : "Show Sidebar");
		g_object_set_data(G_OBJECT(sbi), "action", (gpointer) "sidebar");
		g_signal_connect(sbi, "activate", G_CALLBACK(on_menu_item), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), sbi);
		GtkWidget *view = gtk_menu_item_new_with_label("View");
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(view), sub);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), view);
		if (g_list_length(frames) > 1 || g_list_length(w->frame->tabs) > 1) {
			GtkWidget *wsub = gtk_menu_new();
			if (g_list_length(frames) > 1)
				menu_add(wsub, w, "Merge All Windows", "merge", TRUE);
			if (g_list_length(w->frame->tabs) > 1)
				menu_add(wsub, w, "Move Tab to New Window", "tab-window", TRUE);
			GtkWidget *wi = gtk_menu_item_new_with_label("Window");
			gtk_menu_item_set_submenu(GTK_MENU_ITEM(wi), wsub);
			gtk_menu_shell_append(GTK_MENU_SHELL(menu), wi);
		}
		GtkWidget *hid = gtk_check_menu_item_new_with_label("Show Hidden Files");
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(hid), w->show_hidden);
		g_object_set_data(G_OBJECT(hid), "action", (gpointer) "hidden");
		g_signal_connect(hid, "activate", G_CALLBACK(on_menu_item), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), hid);
		menu_add(menu, w, "Show View Options", "view-options", TRUE);
		if (in_trash) {
			menu_sep(menu);
			menu_add(menu, w, "Empty Trash…", "empty-trash", TRUE);
		}
		GMount *m = mount_at(dir);
		if (m) {
			menu_sep(menu);
			menu_add(menu, w, "Eject", "eject", TRUE);
			g_object_unref(m);
		}
	}
	g_list_free(sel);
	gtk_widget_show_all(menu);
	return menu;
}

void win_popup_menu(Win *w, GdkEvent *ev, gboolean on_items)
{
	GtkWidget *menu = build_menu(w, on_items);
	gtk_menu_attach_to_widget(GTK_MENU(menu), w->window, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(menu_destroy_later), NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(menu), ev);
}

static void on_share_btn(GtkButton *b, Win *w)
{
	GList *sel = win_selected(w);
	GtkWidget *menu = share_menu(w, sel);
	g_list_free(sel);
	gtk_menu_attach_to_widget(GTK_MENU(menu), w->window, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(menu_destroy_later), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

static void on_action_button(GtkButton *b, Win *w)
{
	GList *sel = win_selected(w);
	GtkWidget *menu = build_menu(w, sel != NULL);
	g_list_free(sel);
	gtk_menu_attach_to_widget(GTK_MENU(menu), w->window, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(menu_destroy_later), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

/* ---- Views ---- */

/* Gallery and the preview pane are made when first wanted: a window opens sooner. */
static void ensure_gallery(Win *w)
{
	if (w->gallery)
		return;
	w->gallery = gallery_new(w);
	gtk_stack_add_named(GTK_STACK(w->stack), gallery_widget(w->gallery), "gallery");
	gtk_widget_show_all(gallery_widget(w->gallery));
	gallery_set_model(w->gallery, w->model);
}

static void ensure_pane(Win *w)
{
	if (w->preview)
		return;
	w->preview = preview_new(w, TRUE);
	w->preview_box = preview_widget(w->preview);
	gtk_widget_set_no_show_all(w->preview_box, TRUE);
	gtk_box_pack_start(GTK_BOX(gtk_widget_get_parent(w->stack)), w->preview_box, FALSE, FALSE, 0);
}

static void view_focus(Win *w)
{
	switch (w->mode) {
	case VIEW_ICONS: grid_focus(w->grid); break;
	case VIEW_LIST: gtk_widget_grab_focus(w->list); break;
	case VIEW_COVERS: gtk_widget_grab_focus(GTK_WIDGET(covers_list(w->covers))); break;
	case VIEW_COLUMNS: columns_focus(w->columns); break;
	case VIEW_GALLERY: gallery_focus(w->gallery); break;
	case N_VIEWS: break;
	}
}

void win_set_mode(Win *w, ViewMode mode)
{
	GList *sel = win_selected_files(w);
	gboolean was_columns = w->mode == VIEW_COLUMNS;
	if (w->mode == VIEW_COLUMNS && mode != VIEW_COLUMNS) {
		/* Leaving Columns where it had gone deeper: show that folder. */
		GFile *d = columns_dir(w->columns);
		if (d && w->location && !g_file_equal(d, w->location)) {
			GFile *dd = g_object_ref(d);
			w->mode = mode;
			columns_set_root(w->columns, NULL, NULL);
			win_go(w, dd, TRUE, NULL);
			g_list_free_full(w->select_after, g_object_unref);
			w->select_after = sel;
			sel = NULL;
			g_object_unref(dd);
		}
	}
	w->mode = mode;
	if (mode == VIEW_GALLERY)
		ensure_gallery(w);
	static const char *names[] = {"icons", "list", "columns", "gallery", "covers"};
	gtk_stack_set_visible_child_name(GTK_STACK(w->stack), names[mode]);
	for (int i = 0; i < 4; i++) {   /* Cover Flow has no button: none is down */
		g_signal_handlers_block_matched(w->view_btn[i], G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->view_btn[i]), i == (int)mode);
		g_signal_handlers_unblock_matched(w->view_btn[i], G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
	}
	if (mode == VIEW_COLUMNS && !was_columns)
		columns_set_root(w->columns, w->model, w->location);
	else if (mode != VIEW_COLUMNS)
		columns_set_root(w->columns, NULL, NULL);
	gtk_widget_set_visible(w->size_scale, mode == VIEW_ICONS && scale_fits(w));
	/* The Mac has no groups in Gallery or Cover Flow. */
	gtk_widget_set_sensitive(w->group_btn, mode != VIEW_GALLERY && mode != VIEW_COVERS);
	preview_place(w);
	if (sel)
		win_select_files(w, sel, TRUE);
	g_list_free_full(sel, g_object_unref);
	view_focus(w);
	win_selection_changed(w);
	if (w->frame)
		frame_menus(w->frame);
}

static void on_view_btn(GtkToggleButton *b, Win *w)
{
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "mode"));
	if (!gtk_toggle_button_get_active(b)) {
		if (i == (int)w->mode) {
			g_signal_handlers_block_matched(b, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
			gtk_toggle_button_set_active(b, TRUE);
			g_signal_handlers_unblock_matched(b, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
		}
		return;
	}
	win_set_mode(w, (ViewMode)i);
}

static void on_search(GtkSearchEntry *e, Win *w)
{
	const char *t = gtk_entry_get_text(GTK_ENTRY(e));
	g_clear_pointer(&w->search_fold, g_free);
	if (*t) {
		char *n = g_utf8_normalize(t, -1, G_NORMALIZE_ALL);
		w->search_fold = g_utf8_casefold(n ? n : t, -1);
		g_free(n);
	}
	GtkTreeModel *m = w->model;
	if (w->search_fold && m && GTK_IS_TREE_MODEL_FILTER(m))
		gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(m));
	else
		set_views_model(w);
	win_selection_changed(w);
}

static void on_search_stop(GtkSearchEntry *e, Win *w)
{
	gtk_entry_set_text(GTK_ENTRY(e), "");
	view_focus(w);
}

/* ---- Keyboard ---- */

static void typeahead(Win *w, gunichar c)
{
	gint64 now = g_get_monotonic_time();
	if (!w->typeahead || now - w->typeahead_time > 1000000) {
		g_free(w->typeahead);
		w->typeahead = g_strdup("");
	}
	w->typeahead_time = now;
	char buf[8];
	buf[g_unichar_to_utf8(c, buf)] = 0;
	char *t = g_strconcat(w->typeahead, buf, NULL);
	g_free(w->typeahead);
	w->typeahead = t;
	char *fold = g_utf8_casefold(t, -1);
	GtkTreeModel *m = w->model;
	if (w->mode == VIEW_COLUMNS)
		m = NULL;
	if (m) {
		GtkTreeIter it;
		gboolean ok = gtk_tree_model_get_iter_first(m, &it);
		Entry *best = NULL;
		while (ok && !best) {
			Entry *e = row_entry(m, &it);
			if (e && !e->dummy && g_str_has_prefix(e->fold, fold))
				best = e;
			ok = gtk_tree_model_iter_next(m, &it);
		}
		if (best) {
			GList *l = g_list_prepend(NULL, best->file);
			win_select_files(w, l, TRUE);
			g_list_free(l);
		}
	}
	g_free(fold);
}

static gboolean not_typing(Win *w)
{
	GtkWidget *f = gtk_window_get_focus(GTK_WINDOW(w->window));
	return !f || !GTK_IS_EDITABLE(f);
}

static gboolean in_views(Win *w)
{
	GtkWidget *f = gtk_window_get_focus(GTK_WINDOW(w->window));
	return !f || (!GTK_IS_EDITABLE(f) && (f == w->stack || gtk_widget_is_ancestor(f, w->stack)));
}

gboolean win_key(Win *w, GdkEventKey *e)
{
	if (w->desk)
		return desk_key(w->desk, e);
	gboolean cmd = (e->state & CMD_MASK) != 0, shift = (e->state & GDK_SHIFT_MASK) != 0;
	guint k = gdk_keyval_to_lower(e->keyval);
	gboolean free_keys = not_typing(w);
	if (cmd) {
		/* These work everywhere, even while typing in the search field. */
		switch (k) {
		case GDK_KEY_w:
			close_tab(w);
			return TRUE;
		case GDK_KEY_q: {
			GList *all = g_list_copy(frames);
			for (GList *l = all; l; l = l->next)
				gtk_widget_destroy(((Frame *)l->data)->window);
			g_list_free(all);
			return TRUE;
		}
		case GDK_KEY_t:
			if (!shift) {
				win_do(w, "new-tab");
				return TRUE;
			}
			break;
		case GDK_KEY_Tab:            /* Control-Tab, Control-Shift-Tab: the next tab, the last */
		case GDK_KEY_ISO_Left_Tab:
		case GDK_KEY_braceright:     /* Cmd-Shift-] and [ as well */
		case GDK_KEY_braceleft:
			if ((e->state & GDK_CONTROL_MASK) || k == GDK_KEY_braceright || k == GDK_KEY_braceleft) {
				next_tab(w, shift && (k == GDK_KEY_ISO_Left_Tab || k == GDK_KEY_Tab) ? -1 : k == GDK_KEY_braceleft ? -1 : 1);
				return TRUE;
			}
			break;
		case GDK_KEY_n:
			win_do(w, shift ? "new-folder" : "new-window");
			return TRUE;
		case GDK_KEY_comma:          /* Files > Preferences… */
			win_do(w, "preferences");
			return TRUE;
		case GDK_KEY_j:              /* View > Show View Options */
			win_do(w, "view-options");
			return TRUE;
		case GDK_KEY_1: case GDK_KEY_2: case GDK_KEY_3: case GDK_KEY_4:
			win_set_mode(w, (ViewMode)(k - GDK_KEY_1));
			return TRUE;
		case GDK_KEY_f:
			if (shift) {   /* Shift-Cmd-F: Recents, as the Mac's Go menu */
				GFile *r = virtual_place(-1);
				win_go(w, r, TRUE, NULL);
				g_object_unref(r);
			} else
				open_search(w);
			return TRUE;
		case GDK_KEY_s:
		case GDK_KEY_ssharp:   /* Option-S, where Option types characters */
			if (e->state & (GDK_MOD1_MASK | GDK_MOD5_MASK)) {
				toggle_sidebar(w);
				return TRUE;
			}
			break;
		case GDK_KEY_p:
		case GDK_KEY_Greek_pi:   /* Option-P, where Option types characters: View > Show Path Bar */
			if (e->state & (GDK_MOD1_MASK | GDK_MOD5_MASK)) {
				win_do(w, "pathbar");
				return TRUE;
			}
			break;
		case GDK_KEY_slash:      /* View > Show Status Bar */
			win_do(w, "statusbar");
			return TRUE;
		case GDK_KEY_bracketleft:
			go_back(w);
			return TRUE;
		case GDK_KEY_bracketright:
			go_forward(w);
			return TRUE;
		case GDK_KEY_Up:
			go_up(w);
			return TRUE;
		}
		if (shift) {
			switch (k) {
			case GDK_KEY_h: go_path(w, g_get_home_dir()); return TRUE;
			case GDK_KEY_d: go_special(w, G_USER_DIRECTORY_DESKTOP); return TRUE;
			case GDK_KEY_o: go_special(w, G_USER_DIRECTORY_DOCUMENTS); return TRUE;
			case GDK_KEY_l: go_special(w, G_USER_DIRECTORY_DOWNLOAD); return TRUE;
			case GDK_KEY_a:
				go_path(w, g_file_test("/Applications", G_FILE_TEST_IS_DIR) ? "/Applications" : "/usr/share/applications");
				return TRUE;
			case GDK_KEY_c: go_path(w, "/"); return TRUE;
			case GDK_KEY_p: win_do(w, "preview"); return TRUE;

			case GDK_KEY_t: {
				GFile *t = g_file_new_for_uri("trash:///");
				win_go(w, t, TRUE, NULL);
				g_object_unref(t);
				return TRUE;
			}
			}
		}
		if (!free_keys)
			return FALSE;
		switch (k) {
		case GDK_KEY_Down:
		case GDK_KEY_o:
			win_do(w, "open");
			return TRUE;
		case GDK_KEY_a:
			win_do(w, "select-all");
			return TRUE;
		case GDK_KEY_i:
			win_do(w, "info");
			return TRUE;
		case GDK_KEY_d:
			win_do(w, "duplicate");
			return TRUE;
		case GDK_KEY_c:
			win_do(w, "copy");
			return TRUE;
		case GDK_KEY_v:
			win_do(w, "paste");
			return TRUE;
		case GDK_KEY_e:
			win_do(w, "eject");
			return TRUE;
		case GDK_KEY_y:
			win_do(w, "quickview");
			return TRUE;
		case GDK_KEY_r:
			win_reload(w);
			return TRUE;
		case GDK_KEY_period:
		case GDK_KEY_greater:
			if (shift) {
				win_do(w, "hidden");
				return TRUE;
			}
			break;
		case GDK_KEY_BackSpace:
		case GDK_KEY_Delete:
			if (shift)
				win_do(w, "empty-trash");
			else
				win_do(w, "trash");
			return TRUE;
		}
		return FALSE;
	}
	if (e->keyval == GDK_KEY_Escape && w->qv) {
		quickview_close(w);
		return TRUE;
	}
	if (!in_views(w))
		return FALSE;
	if (e->state & GDK_MOD1_MASK)
		return FALSE;
	switch (e->keyval) {
	case GDK_KEY_space:
		/* A space while typing a name to find it is part of the name. */
		if (w->typeahead && *w->typeahead && g_get_monotonic_time() - w->typeahead_time < 1000000) {
			typeahead(w, ' ');
			return TRUE;
		}
		quickview_toggle(w);
		return TRUE;
	case GDK_KEY_Escape:
		if (w->qv) {
			quickview_close(w);
			return TRUE;
		}
		if (w->search_fold) {
			gtk_entry_set_text(GTK_ENTRY(w->search), "");
			return TRUE;
		}
		return FALSE;
	case GDK_KEY_Return:
	case GDK_KEY_KP_Enter:
	case GDK_KEY_ISO_Enter:
		win_rename(w);
		return TRUE;
	case GDK_KEY_Left:
	case GDK_KEY_Right:
		if (w->mode == VIEW_COLUMNS)
			return columns_key(w->columns, e);
		if (w->mode == VIEW_COVERS)
			return covers_key(w->covers, e);
		if (w->mode == VIEW_GALLERY)
			return gallery_key(w->gallery, e);
		if (w->mode == VIEW_LIST) {
			GtkTreePath *p = NULL;
			gtk_tree_view_get_cursor(GTK_TREE_VIEW(w->list), &p, NULL);
			if (p) {
				if (e->keyval == GDK_KEY_Right)
					gtk_tree_view_expand_row(GTK_TREE_VIEW(w->list), p, FALSE);
				else if (!gtk_tree_view_collapse_row(GTK_TREE_VIEW(w->list), p) && gtk_tree_path_get_depth(p) > 1) {
					gtk_tree_path_up(p);
					gtk_tree_view_set_cursor(GTK_TREE_VIEW(w->list), p, NULL, FALSE);
				}
				gtk_tree_path_free(p);
			}
			return TRUE;
		}
		return FALSE;
	case GDK_KEY_Tab:
	case GDK_KEY_ISO_Left_Tab:
		return FALSE;
	}
	gunichar c = gdk_keyval_to_unicode(e->keyval);
	if (c && g_unichar_isprint(c) && !(e->state & GDK_CONTROL_MASK)) {
		typeahead(w, c);
		return TRUE;
	}
	return FALSE;
}

/* ---- Sidebar ---- */

typedef struct {
	GFile *file;
	GMount *mount;
	GVolume *volume;
	const char *section;
} Place;

static void place_free(Place *p)
{
	g_clear_object(&p->file);
	g_clear_object(&p->mount);
	g_clear_object(&p->volume);
	g_free(p);
}

char *disk_root_name(void)
{
	/* The startup disk is called by its label, if it has one. */
	static char *name;
	if (name)
		return g_strdup(name);
	char *mi = NULL;
	char *dev = NULL;
	if (g_file_get_contents("/proc/self/mounts", &mi, NULL, NULL)) {
		char **lines = g_strsplit(mi, "\n", -1);
		for (char **l = lines; *l; l++) {
			char **f = g_strsplit(*l, " ", 3);
			if (f[0] && f[1] && !strcmp(f[1], "/") && g_str_has_prefix(f[0], "/dev/")) {
				g_free(dev);
				dev = g_strdup(f[0]);
			}
			g_strfreev(f);
		}
		g_strfreev(lines);
		g_free(mi);
	}
	if (dev) {
		char *real = realpath(dev, NULL);
		GDir *d = g_dir_open("/dev/disk/by-label", 0, NULL);
		const char *n;
		while (d && real && (n = g_dir_read_name(d))) {
			char *p = g_build_filename("/dev/disk/by-label", n, NULL);
			char *t = realpath(p, NULL);
			if (t && !strcmp(t, real)) {
				/* udev escapes spaces as \x20 */
				GString *s = g_string_new(NULL);
				for (const char *c = n; *c; c++) {
					if (c[0] == '\\' && c[1] == 'x' && g_ascii_isxdigit(c[2]) && g_ascii_isxdigit(c[3])) {
						g_string_append_c(s, (char)(g_ascii_xdigit_value(c[2]) * 16 + g_ascii_xdigit_value(c[3])));
						c += 3;
					} else
						g_string_append_c(s, *c);
				}
				name = g_string_free(s, FALSE);
			}
			free(t);
			g_free(p);
		}
		if (d)
			g_dir_close(d);
		free(real);
		g_free(dev);
	}
	if (!name)
		name = g_strdup("G4 Linux HD");
	return g_strdup(name);
}

static void on_eject_clicked(GtkButton *b, Win *w)
{
	GMount *m = g_object_get_data(G_OBJECT(b), "mount");
	if (m)
		ops_eject_mount(GTK_WINDOW(w->window), m);
}

/* Which of the sidebar's line drawings suits a mount or volume, from its icon's names */
static const char *device_glyph(GIcon *icon)
{
	if (G_IS_THEMED_ICON(icon))
		for (const char *const *n = g_themed_icon_get_names(G_THEMED_ICON(icon)); n && *n; n++) {
			if (strstr(*n, "optical") || strstr(*n, "cdrom") || strstr(*n, "dvd"))
				return "disc";
			if (strstr(*n, "network") || strstr(*n, "remote") || strstr(*n, "smb"))
				return "network";
		}
	return "drive";
}

/* A place in the sidebar. The Mac draws them as simple grey line pictures (white when
   chosen): glyph names one of Files' own (main.c); without one, the theme's icon is used. */
static void add_place(Win *w, const char *section, const char *name, GIcon *icon, const char *glyph, GFile *file, GMount *mount,
		      GVolume *vol)
{
	GtkWidget *row = gtk_list_box_row_new();
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *img;
	if (glyph) {
		img = glyph_new(glyph, 16);
		add_class(img, "side-glyph");
	} else
		img = gtk_image_new_from_pixbuf(icon_pixbuf(icon, 16));
	GtkWidget *l = label_new(name, NULL, 0);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(h), img, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(h), l, TRUE, TRUE, 0);
	if (mount && (g_mount_can_eject(mount) || g_mount_can_unmount(mount))) {
		GtkWidget *b = gtk_button_new();
		gtk_container_add(GTK_CONTAINER(b), glyph_new("eject", 11));
		gtk_widget_set_tooltip_text(b, "Eject");
		gtk_widget_set_focus_on_click(b, FALSE);
		g_object_set_data_full(G_OBJECT(b), "mount", g_object_ref(mount), g_object_unref);
		g_signal_connect(b, "clicked", G_CALLBACK(on_eject_clicked), w);
		gtk_box_pack_end(GTK_BOX(h), b, FALSE, FALSE, 0);
	}
	gtk_container_add(GTK_CONTAINER(row), h);
	Place *p = g_new0(Place, 1);
	p->file = file ? g_object_ref(file) : NULL;
	p->mount = mount ? g_object_ref(mount) : NULL;
	p->volume = vol ? g_object_ref(vol) : NULL;
	p->section = section;
	g_object_set_data_full(G_OBJECT(row), "place", p, (GDestroyNotify)place_free);
	gtk_widget_show_all(row);
	gtk_list_box_insert(GTK_LIST_BOX(w->side_list), row, -1);
}

static void add_place_path(Win *w, const char *section, const char *name, const char *path, GIcon *icon, const char *glyph)
{
	if (!path || !g_file_test(path, G_FILE_TEST_IS_DIR))
		return;
	GFile *f = g_file_new_for_path(path);
	GIcon *i = icon ? g_object_ref(icon) : file_place_icon(f, TRUE);
	char *n = name ? g_strdup(name) : g_path_get_basename(path);
	add_place(w, section, n, i, glyph, f, NULL, NULL);
	g_free(n);
	g_object_unref(i);
	g_object_unref(f);
}

static void sidebar_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)u;
	Place *p = g_object_get_data(G_OBJECT(row), "place"), *b = before ? g_object_get_data(G_OBJECT(before), "place") : NULL;
	if (!b || strcmp(b->section, p->section)) {
		if (!gtk_list_box_row_get_header(row)) {
			GtkWidget *h = label_new(p->section, "g4-sidebar-heading", 0);
			gtk_widget_show(h);
			gtk_list_box_row_set_header(row, h);
		}
	} else
		gtk_list_box_row_set_header(row, NULL);
}

static void sidebar_build(Win *w)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w->side_list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);

	/* Favourites first, as the Mac's Finder: Recents, Programs, then the home folders */
	const char *fav = "Favourites", *loc = "Locations", *tagsec = "Tags";
	/* (each one Finder Preferences > Sidebar shows) */
	if (prefs.side & SIDE_RECENTS) {
		GFile *rec = virtual_place(-1);
		GIcon *ri = file_place_icon(rec, TRUE);
		add_place(w, fav, "Recents", ri, "recents", rec, NULL, NULL);
		g_object_unref(ri);
		g_object_unref(rec);
	}
	if ((prefs.side & SIDE_APPS) && g_file_test("/Applications", G_FILE_TEST_IS_DIR)) {
		GIcon *ai = icon_for_names("folder-applications", "applications-other", "folder", NULL);
		add_place_path(w, fav, "Applications", "/Applications", ai, "applications");
		g_object_unref(ai);
	}
	static const GUserDirectory dirs[] = {G_USER_DIRECTORY_DESKTOP, G_USER_DIRECTORY_DOCUMENTS, G_USER_DIRECTORY_DOWNLOAD,
					      G_USER_DIRECTORY_MUSIC, G_USER_DIRECTORY_PICTURES, G_USER_DIRECTORY_VIDEOS};
	static const char *glyphs[] = {"desktop", "documents", "downloads", "music", "pictures", "videos"};
	static const guint32 bits[] = {SIDE_DESKTOP, SIDE_DOCUMENTS, SIDE_DOWNLOADS, SIDE_MUSIC, SIDE_PICTURES, SIDE_VIDEOS};
	for (guint i = 0; i < G_N_ELEMENTS(dirs); i++) {
		const char *d = g_get_user_special_dir(dirs[i]);
		if (d && strcmp(d, g_get_home_dir()) && (prefs.side & bits[i]))
			add_place_path(w, fav, NULL, d, NULL, glyphs[i]);
		if (dirs[i] == G_USER_DIRECTORY_DOWNLOAD && (prefs.side & SIDE_HOME))   /* home after Downloads, as Finder */
			add_place_path(w, fav, g_get_user_name(), g_get_home_dir(), NULL, "home");
	}

	/* Locations: this Mac's disk, then whatever is plugged in or in the drive, and the Trash */
	if (prefs.side & SIDE_HD) {
		GFile *root = g_file_new_for_path("/");
		GIcon *hd = icon_for_names("drive-harddisk", "drive-harddisk-system", NULL);
		char *rn = disk_root_name();
		add_place(w, loc, rn, hd, "drive", root, NULL, NULL);
		g_free(rn);
		g_object_unref(hd);
		g_object_unref(root);
	}
	GList *mounts = g_volume_monitor_get_mounts(vm);
	for (GList *l = mounts; l; l = l->next) {
		GMount *m = l->data;
		int c = mount_class(m);
		if (c == MOUNT_SKIP || !(prefs.side & (c == MOUNT_HARD ? SIDE_HD : c == MOUNT_DISC ? SIDE_DISCS : c == MOUNT_SERVER ? SIDE_SERVERS : SIDE_EXTERNAL)))
			continue;
		GFile *r = g_mount_get_root(m);
		const char *p = g_file_peek_path(r);
		if (!p || strcmp(p, "/")) {
			char *name = g_mount_get_name(m);
			GIcon *icon = g_mount_get_icon(m);
			add_place(w, loc, name, icon, device_glyph(icon), r, m, NULL);
			g_object_unref(icon);
			g_free(name);
		}
		g_object_unref(r);
	}
	g_list_free_full(mounts, g_object_unref);
	GList *vols = g_volume_monitor_get_volumes(vm);
	for (GList *l = vols; l; l = l->next) {
		GVolume *v = l->data;
		GMount *m = g_volume_get_mount(v);
		GIcon *vi = g_volume_get_icon(v);
		gboolean shown = (prefs.side & (!strcmp(device_glyph(vi), "disc") ? SIDE_DISCS : SIDE_EXTERNAL)) != 0;
		g_object_unref(vi);
		if (!m && shown && g_volume_can_mount(v)) {
			char *name = g_volume_get_name(v);
			GIcon *icon = g_volume_get_icon(v);
			add_place(w, loc, name, icon, device_glyph(icon), NULL, NULL, v);
			g_object_unref(icon);
			g_free(name);
		}
		g_clear_object(&m);
	}
	g_list_free_full(vols, g_object_unref);
	if (prefs.side & SIDE_TRASH) {
		GFile *trash = g_file_new_for_uri("trash:///");
		GIcon *ti = icon_for_names(trash_full ? "user-trash-full" : "user-trash", "user-trash", NULL);
		add_place(w, loc, "Trash", ti, "trash", trash, NULL, NULL);
		g_object_unref(ti);
		g_object_unref(trash);
	}

	/* Tags: each colour, its items found under home (search.c): those Preferences shows */
	for (int i = 0; i < N_TAGS && (prefs.side & SIDE_TAGS); i++) {
		if (!(prefs.tags_side & (1 << i)))
			continue;
		GFile *t = virtual_place(i);
		GIcon *gi = file_place_icon(t, TRUE);
		char glyph[8];
		snprintf(glyph, sizeof glyph, "tag:%d", i);
		add_place(w, tagsec, tag_names[i], gi, g_intern_string(glyph), t, NULL, NULL);
		g_object_unref(gi);
		g_object_unref(t);
	}
	sidebar_sync(w);
}

static void sidebar_sync(Win *w)
{
	if (!w->side_list)
		return;
	GtkListBoxRow *match = NULL;
	for (int i = 0;; i++) {
		GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w->side_list), i);
		if (!r)
			break;
		Place *p = g_object_get_data(G_OBJECT(r), "place");
		if (p->file && w->location && g_file_equal(p->file, w->location))
			match = r;
	}
	w->updating_sidebar = TRUE;
	if (match)
		gtk_list_box_select_row(GTK_LIST_BOX(w->side_list), match);
	else
		gtk_list_box_unselect_all(GTK_LIST_BOX(w->side_list));
	w->updating_sidebar = FALSE;
}

static void on_volume_mounted(GObject *src, GAsyncResult *res, gpointer p)
{
	Win *w = p;
	GError *err = NULL;
	GVolume *v = G_VOLUME(src);
	if (!g_volume_mount_finish(v, res, &err)) {
		if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED) && g_list_find(windows, w))
			show_error(GTK_WINDOW(w->window), "The disk couldn’t be opened.", err->message);
		g_clear_error(&err);
		return;
	}
	GMount *m = g_volume_get_mount(v);
	if (m && g_list_find(windows, w)) {
		GFile *r = g_mount_get_root(m);
		win_go(w, r, TRUE, NULL);
		g_object_unref(r);
	}
	g_clear_object(&m);
}

static void on_place_activated(GtkListBox *lb, GtkListBoxRow *row, Win *w)
{
	(void)lb;
	if (w->updating_sidebar)
		return;
	Place *p = g_object_get_data(G_OBJECT(row), "place");
	if (p->volume) {
		GMountOperation *op = gtk_mount_operation_new(GTK_WINDOW(w->window));
		g_volume_mount(p->volume, G_MOUNT_MOUNT_NONE, op, NULL, on_volume_mounted, w);
		g_object_unref(op);
		return;
	}
	if (p->file) {
		GdkModifierType mods = 0;
		gtk_get_current_event_state(&mods);
		if (mods & CMD_MASK) {   /* Cmd-click: in a new tab */
			win_new_tab(w, p->file, TRUE);
			sidebar_sync(w);
		} else if (w->mode == VIEW_COLUMNS || !w->location || !g_file_equal(p->file, w->location))
			win_go(w, p->file, TRUE, NULL);
	}
}

static void on_place_new_window(GtkMenuItem *mi, Win *w)
{
	win_new(g_object_get_data(G_OBJECT(mi), "file"), w->mode);
}

static void on_place_new_tab(GtkMenuItem *mi, Win *w)
{
	win_new_tab(w, g_object_get_data(G_OBJECT(mi), "file"), TRUE);
}

static void on_place_empty(GtkMenuItem *mi, Win *w)
{
	(void)mi;
	ops_empty_trash(GTK_WINDOW(w->window));
}

static gboolean on_side_press(GtkWidget *lb, GdkEventButton *ev, Win *w)
{
	if ((ev->button != 3 && ev->button != 2) || ev->type != GDK_BUTTON_PRESS)
		return FALSE;
	GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(lb), (int)ev->y);
	Place *p = row ? g_object_get_data(G_OBJECT(row), "place") : NULL;
	if (!p || !p->file)
		return FALSE;
	if (ev->button == 2) {   /* a middle click: in a new tab */
		win_new_tab(w, p->file, TRUE);
		return TRUE;
	}
	GtkWidget *menu = gtk_menu_new();
	GtkWidget *nt = gtk_menu_item_new_with_label("Open in New Tab");
	g_signal_connect(nt, "activate", G_CALLBACK(on_place_new_tab), w);
	g_object_set_data_full(G_OBJECT(nt), "file", g_object_ref(p->file), g_object_unref);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), nt);
	GtkWidget *mi = gtk_menu_item_new_with_label("Open in New Window");
	g_signal_connect(mi, "activate", G_CALLBACK(on_place_new_window), w);
	g_object_set_data_full(G_OBJECT(mi), "file", g_object_ref(p->file), g_object_unref);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	if (file_is_trash(p->file)) {
		GtkWidget *e = gtk_menu_item_new_with_label("Empty Trash…");
		g_signal_connect(e, "activate", G_CALLBACK(on_place_empty), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), e);
	}
	if (p->mount && (g_mount_can_eject(p->mount) || g_mount_can_unmount(p->mount))) {
		GtkWidget *e = gtk_menu_item_new_with_label("Eject");
		g_object_set_data_full(G_OBJECT(e), "mount", g_object_ref(p->mount), g_object_unref);
		g_signal_connect(e, "activate", G_CALLBACK(on_eject_clicked), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), e);
	}
	gtk_widget_show_all(menu);
	gtk_menu_attach_to_widget(GTK_MENU(menu), w->window, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(menu_destroy_later), NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)ev);
	return TRUE;
}

static GFile *side_drop_dest(GtkWidget *lb, int x, int y, gpointer data)
{
	(void)x;
	(void)data;
	GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(lb), y);
	Place *p = row ? g_object_get_data(G_OBJECT(row), "place") : NULL;
	/* Onto a tag tags them (ops.c); Recents takes nothing. */
	if (!p || !p->file || (file_is_virtual(p->file) && virtual_tag(p->file) < 0))
		return NULL;
	return g_object_ref(p->file);
}

static void side_drop_hl(GtkWidget *lb, int x, int y, gboolean on, gpointer data)
{
	(void)x;
	(void)data;
	GtkListBoxRow *row = on ? gtk_list_box_get_row_at_y(GTK_LIST_BOX(lb), y) : NULL;
	if (row)
		gtk_list_box_drag_highlight_row(GTK_LIST_BOX(lb), row);
	else
		gtk_list_box_drag_unhighlight_row(GTK_LIST_BOX(lb));
}

static void rebuild_sidebars(void)
{
	for (GList *l = windows; l; l = l->next)
		sidebar_build(l->data);
}

static void on_mount_removed(GVolumeMonitor *m, GMount *mount, gpointer u)
{
	(void)m;
	(void)u;
	GFile *root = g_mount_get_root(mount);
	for (GList *l = windows; l; l = l->next) {
		Win *w = l->data;
		if (w->location && (g_file_equal(w->location, root) || g_file_has_prefix(w->location, root))) {
			GFile *home = g_file_new_for_path(g_get_home_dir());
			win_go(w, home, TRUE, NULL);
			g_object_unref(home);
		}
	}
	g_object_unref(root);
	rebuild_sidebars();
}

static void on_trash_count(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	GFileInfo *i = g_file_query_info_finish(G_FILE(src), res, NULL);
	if (!i)
		return;
	gboolean full = g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_TRASH_ITEM_COUNT) > 0;
	g_object_unref(i);
	if (full != trash_full) {
		trash_full = full;
		rebuild_sidebars();
	}
}

static void check_trash(void)
{
	GFile *t = g_file_new_for_uri("trash:///");
	g_file_query_info_async(t, G_FILE_ATTRIBUTE_TRASH_ITEM_COUNT, 0, G_PRIORITY_LOW, NULL, on_trash_count, NULL);
	g_object_unref(t);
}

static void on_trash_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent ev, gpointer u)
{
	(void)m;
	(void)f;
	(void)o;
	(void)ev;
	(void)u;
	check_trash();
}

static void watch_devices(void)
{
	if (vm)
		return;
	vm = g_volume_monitor_get();
	const char *sigs[] = {"mount-added", "mount-changed", "volume-added", "volume-removed", "volume-changed"};
	for (guint i = 0; i < G_N_ELEMENTS(sigs); i++)
		g_signal_connect_swapped(vm, sigs[i], G_CALLBACK(rebuild_sidebars), NULL);
	g_signal_connect(vm, "mount-removed", G_CALLBACK(on_mount_removed), NULL);
	GFile *t = g_file_new_for_uri("trash:///");
	trash_monitor = g_file_monitor_directory(t, G_FILE_MONITOR_NONE, NULL, NULL);
	if (trash_monitor)
		g_signal_connect(trash_monitor, "changed", G_CALLBACK(on_trash_changed), NULL);
	g_object_unref(t);
	check_trash();
}

/* ---- Path bar ---- */

static void on_crumb(GtkButton *b, Win *w)
{
	GFile *f = g_object_get_data(G_OBJECT(b), "file");
	if (!f)
		return;
	if (g_object_get_data(G_OBJECT(b), "is-file"))
		return;
	GFile *keep = g_object_ref(f);
	win_go(w, keep, TRUE, NULL);
	g_object_unref(keep);
}

static GFile *crumb_drop_dest(GtkWidget *b, int x, int y, gpointer d)
{
	(void)x;
	(void)y;
	(void)d;
	GFile *f = g_object_get_data(G_OBJECT(b), "file");
	return f && !g_object_get_data(G_OBJECT(b), "is-file") ? g_object_ref(f) : NULL;
}

static void crumb_set(GtkWidget *b, GFile *f, const char *name, GIcon *icon, gboolean is_file)
{
	GtkWidget *h = gtk_bin_get_child(GTK_BIN(b));
	GList *kids = gtk_container_get_children(GTK_CONTAINER(h));
	gtk_image_set_from_pixbuf(GTK_IMAGE(kids->data), icon_pixbuf(icon, 16));
	gtk_label_set_text(GTK_LABEL(kids->next->data), name);
	g_list_free(kids);
	g_object_set_data_full(G_OBJECT(b), "file", g_object_ref(f), g_object_unref);
	g_object_set_data(G_OBJECT(b), "is-file", GINT_TO_POINTER(is_file));
}

/* The path bar and the status bar, shown or not as View says (prefs). */
static void bars_apply(Win *w)
{
	if (!w->pathbar_sw || w->closing)
		return;
	gtk_widget_set_visible(w->pathbar_sw, prefs.path_bar);
	gtk_widget_set_visible(w->status, prefs.status_bar);
	if (prefs.path_bar)
		pathbar_update(w);
	win_update_status(w);
}

static void pathbar_update(Win *w)
{
	if (!w->pathbar || w->closing || !prefs.path_bar)   /* (hidden: made when it's shown) */
		return;
	GList *sel = win_selected(w);
	Entry *one = g_list_length(sel) == 1 ? sel->data : NULL;
	g_list_free(sel);
	GFile *target = one ? one->file : (w->mode == VIEW_COLUMNS ? columns_path_file(w->columns) : NULL);
	if (!target)
		target = w->location;
	if (!target)
		return;
	/* Another item in the same folder: only the last part changes. */
	GFile *shown = g_object_get_data(G_OBJECT(w->pathbar), "target");
	GFile *tp = g_file_get_parent(target), *sp = shown ? g_file_get_parent(shown) : NULL;
	gboolean sibling = shown && one && tp && sp && g_file_equal(tp, sp) && !g_file_equal(shown, target) &&
			   g_object_get_data(G_OBJECT(w->pathbar), "last-is-item");
	g_clear_object(&tp);
	g_clear_object(&sp);
	if (shown && g_file_equal(shown, target) && (one != NULL) == (g_object_get_data(G_OBJECT(w->pathbar), "last-is-item") != NULL))
		return;
	g_object_set_data_full(G_OBJECT(w->pathbar), "target", g_object_ref(target), g_object_unref);
	g_object_set_data(G_OBJECT(w->pathbar), "last-is-item", GINT_TO_POINTER(one != NULL));
	if (sibling) {
		GList *kids = gtk_container_get_children(GTK_CONTAINER(w->pathbar));
		GtkWidget *last = g_list_last(kids)->data;
		g_list_free(kids);
		crumb_set(last, one->file, one->name, one->icon, !one->is_dir);
		return;
	}
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w->pathbar));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	GList *chain = NULL;
	for (GFile *f = g_object_ref(target); f;) {
		chain = g_list_prepend(chain, f);
		f = file_is_virtual(f) ? NULL : g_file_get_parent(f);
	}
	int n = g_list_length(chain);
	for (GList *c = chain; c; c = c->next) {
		GFile *f = c->data;
		gboolean last = !c->next, is_file = last && one && !one->is_dir;
		char *name;
		GIcon *icon;
		const char *p = g_file_peek_path(f);
		if (p && !strcmp(p, "/")) {
			name = disk_root_name();
			icon = icon_for_names("drive-harddisk", NULL);
		} else if (last && one) {
			name = g_strdup(one->name);
			icon = g_object_ref(one->icon);
		} else {
			name = file_display_name(f);
			icon = file_place_icon(f, TRUE);
		}
		GtkWidget *b = gtk_button_new();
		GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
		gtk_box_pack_start(GTK_BOX(h), gtk_image_new_from_pixbuf(icon_pixbuf(icon, 16)), FALSE, FALSE, 0);
		GtkWidget *l = gtk_label_new(name);
		gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
		gtk_label_set_max_width_chars(GTK_LABEL(l), last ? 40 : (n > 5 ? 10 : 18));
		gtk_box_pack_start(GTK_BOX(h), l, TRUE, TRUE, 0);
		gtk_container_add(GTK_CONTAINER(b), h);
		gtk_widget_set_focus_on_click(b, FALSE);
		g_object_set_data_full(G_OBJECT(b), "file", g_object_ref(f), g_object_unref);
		if (is_file)
			g_object_set_data(G_OBJECT(b), "is-file", GINT_TO_POINTER(1));
		g_signal_connect(b, "clicked", G_CALLBACK(on_crumb), w);
		drop_setup(b, crumb_drop_dest, NULL, w);
		gtk_box_pack_start(GTK_BOX(w->pathbar), b, FALSE, FALSE, 0);
		if (!last) {
			GtkWidget *sep = label_new("▸", "sep", .5);
			gtk_box_pack_start(GTK_BOX(w->pathbar), sep, FALSE, FALSE, 0);
		}
		g_free(name);
		g_object_unref(icon);
	}
	g_list_free_full(chain, g_object_unref);
	gtk_widget_show_all(w->pathbar);
}

/* ---- Narrow windows ----
 * A window can be snapped into a third of a 1024-pixel screen (about 340 pixels), as
 * the Mac's Finder can. The toolbar sits in a scrolled window that never scrolls,
 * so it asks for no width of its own; when it is given less than it needs, it folds:
 * first the search field becomes a button (which opens the field again when clicked),
 * then Tags, the action menu, Group By and the view buttons go, right to left, into a
 * » menu at the end. The sidebar hides itself below SIDE_HIDE_BELOW pixels and comes
 * back from SIDE_SHOW_FROM; View > Hide Sidebar (Option-Cmd-S) decides for it. The
 * preview pane steps aside below PANE_HIDE_BELOW. The path bar scrolls to show its
 * last part, and the status line loses the icon size. */

#define WINDOW_MIN_W 320
#define SIDE_HIDE_BELOW 560
#define SIDE_SHOW_FROM 620
#define PANE_HIDE_BELOW 600
#define SCALE_HIDE_BELOW 470
#define SEARCH_FULL 180
#define SEARCH_OPEN 130
#define TOOL_GAP 10
#define TOOL_PAD 20     /* the toolbar's own padding, left and right */

enum { SIDE_AUTO, SIDE_HIDDEN, SIDE_SHOWN };

/* GTK measures a hidden widget as nothing: each item's width is noted while it shows.
 * The search and » buttons are made like the Tags button, so until they have shown
 * they are taken to be as wide as it. */
static int item_width(GtkWidget *wd, GtkWidget *like)
{
	if (gtk_widget_get_visible(wd)) {
		int m = 0, n = 0;
		gtk_widget_get_preferred_width(wd, &m, &n);
		g_object_set_data(G_OBJECT(wd), "g4-width", GINT_TO_POINTER(MAX(m, n)));
		return MAX(m, n);
	}
	int k = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(wd), "g4-width"));
	if (!k && like && like != wd)
		k = item_width(like, NULL);
	return k ? k : 40;
}

#define N_FOLD 5
static int n_fold = 4;          /* the groups that fold: Share's too, where Mail is */

static int total(int nav, const int *width, const gboolean *show, int entry_w, int more)
{
	int t = nav + TOOL_GAP + entry_w + (more ? TOOL_GAP + more : 0);
	for (int i = 0; i < n_fold; i++)
		if (show[i])
			t += TOOL_GAP + width[i];
	return t;
}

static gboolean search_wanted(Win *w)
{
	return w->search_open || *gtk_entry_get_text(GTK_ENTRY(w->search)) || gtk_widget_has_focus(w->search);
}

static void toolbar_fold_now(Win *w)
{
	if (w->closing || w->tb_width <= 0)
		return;
	int avail = w->tb_width - TOOL_PAD;
	/* Right to left, the order they fold in (Share only where Mail is). */
	GtkWidget *items[N_FOLD] = {w->tool_tags, w->tool_share, w->tool_act, w->tool_group, w->tool_views};
	if (!have_mail)
		memmove(items + 1, items + 2, sizeof items[0] * (N_FOLD - 2));
	n_fold = have_mail ? N_FOLD : N_FOLD - 1;
	int width[N_FOLD];
	gboolean show[N_FOLD];
	for (int i = 0; i < n_fold; i++) {
		width[i] = item_width(items[i], NULL);
		show[i] = TRUE;
	}
	int nav = item_width(w->tool_nav, NULL), sbtn = item_width(w->search_btn, w->tool_tags), more = item_width(w->more_btn, w->tool_tags);
	gboolean entry = TRUE, folded = FALSE;
	int entry_w = SEARCH_FULL;
#define TOOL_TOTAL() total(nav, width, show, entry_w, folded ? more : 0)
	if (TOOL_TOTAL() > avail) {
		if (search_wanted(w))
			entry_w = SEARCH_OPEN;
		else {
			entry = FALSE;
			entry_w = sbtn;
		}
	}
	for (int i = 0; i < n_fold && TOOL_TOTAL() > avail; i++) {
		show[i] = FALSE;
		folded = TRUE;
	}
	if (entry && TOOL_TOTAL() > avail)   /* an open search field gives way last, down to a little */
		entry_w = MAX(70, entry_w - (TOOL_TOTAL() - avail));
#undef TOOL_TOTAL
	for (int i = 0; i < n_fold; i++)
		gtk_widget_set_visible(items[i], show[i]);
	gtk_widget_set_visible(w->more_btn, folded);
	gtk_widget_set_visible(w->search_btn, !entry);
	if (entry)
		gtk_widget_set_size_request(w->search, entry_w, -1);
	gtk_widget_set_visible(w->search, entry);
}

static gboolean toolbar_fold(gpointer p)
{
	Win *w = p;
	w->fold_id = 0;
	toolbar_fold_now(w);
	return G_SOURCE_REMOVE;
}

static void queue_fold(Win *w)
{
	if (!w->fold_id && !w->closing)
		w->fold_id = g_idle_add_full(G_PRIORITY_HIGH_IDLE + 15, toolbar_fold, w, NULL);
}

/* Mail installed or removed while Files is open: every toolbar lays itself out again. */
void win_apps_changed(void)
{
	for (GList *l = windows; l; l = l->next) {
		Win *w = l->data;
		if (!have_mail)
			gtk_widget_hide(w->tool_share);
		else if (!gtk_widget_get_visible(w->tool_share))
			gtk_widget_show(w->tool_share);   /* (folded again into » if it doesn't fit) */
		queue_fold(w);
	}
}

static void on_toolbar_size(GtkWidget *sw, GdkRectangle *r, Win *w)
{
	(void)sw;
	if (r->width != w->tb_width) {
		w->tb_width = r->width;
		queue_fold(w);
	}
}

static gboolean pane_fits(Win *w)
{
	return w->page_width <= 0 || w->page_width >= PANE_HIDE_BELOW;
}

static void sidebar_apply(Win *w)
{
	int W = w->page_width;
	gboolean narrow = W < SIDE_HIDE_BELOW, wide = W >= SIDE_SHOW_FROM, show = gtk_widget_get_visible(w->side);
	switch (w->side_pref) {
	case SIDE_HIDDEN:
		show = FALSE;
		break;
	case SIDE_SHOWN:
		show = TRUE;
		if (wide)
			w->side_pref = SIDE_AUTO;
		break;
	default:
		if (narrow)
			show = FALSE;
		else if (wide)
			show = TRUE;
	}
	if (show != gtk_widget_get_visible(w->side))
		gtk_widget_set_visible(w->side, show);
	gboolean scale = w->mode == VIEW_ICONS && W >= SCALE_HIDE_BELOW;
	if (scale != gtk_widget_get_visible(w->size_scale))
		gtk_widget_set_visible(w->size_scale, scale);
	if (w->pane_fitted != pane_fits(w)) {
		w->pane_fitted = pane_fits(w);
		preview_place(w);
	}
}

static gboolean scale_fits(Win *w)
{
	return w->page_width <= 0 || w->page_width >= SCALE_HIDE_BELOW;
}

static gboolean layout_idle(gpointer p)
{
	Win *w = p;
	w->layout_id = 0;
	if (!w->closing)
		sidebar_apply(w);
	return G_SOURCE_REMOVE;
}

static void on_page_size(GtkWidget *page, GdkRectangle *r, Win *w)
{
	(void)page;
	if (r->width != w->page_width) {
		w->page_width = r->width;
		if (!w->layout_id && !w->closing)
			w->layout_id = g_idle_add_full(G_PRIORITY_HIGH_IDLE + 15, layout_idle, w, NULL);
	}
}

static void toggle_sidebar(Win *w)
{
	if (gtk_widget_get_visible(w->side))
		w->side_pref = SIDE_HIDDEN;
	else
		w->side_pref = w->page_width < SIDE_SHOW_FROM ? SIDE_SHOWN : SIDE_AUTO;
	gtk_widget_set_visible(w->side, w->side_pref != SIDE_HIDDEN);
	if (w->frame)
		frame_menus(w->frame);
}

/* The search button: the field comes back, taking room from what folds. */
static void open_search(Win *w)
{
	w->search_open = TRUE;
	toolbar_fold_now(w);
	gtk_widget_grab_focus(w->search);
}

static void on_search_btn(GtkButton *b, Win *w)
{
	(void)b;
	open_search(w);
}

static gboolean on_search_focus_out(GtkWidget *e, GdkEvent *ev, Win *w)
{
	(void)ev;
	if (!*gtk_entry_get_text(GTK_ENTRY(e))) {
		w->search_open = FALSE;
		queue_fold(w);
	}
	return FALSE;
}

static void on_more_view(GtkMenuItem *mi, Win *w)
{
	if (gtk_check_menu_item_get_active(GTK_CHECK_MENU_ITEM(mi)))
		win_set_mode(w, (ViewMode)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(mi), "mode")));
}

static void on_more_sidebar(GtkMenuItem *mi, Win *w)
{
	(void)mi;
	toggle_sidebar(w);
}

static void on_more(GtkButton *b, Win *w)
{
	GtkWidget *menu = gtk_menu_new();
	if (!gtk_widget_get_visible(w->tool_views)) {
		const char *names[] = {"as Icons", "as List", "as Columns", "as Gallery", "as Covers"};
		GSList *group = NULL;
		for (int i = 0; i < N_VIEWS; i++) {
			GtkWidget *mi = gtk_radio_menu_item_new_with_label(group, names[i]);
			group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(mi));
			gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), (int)w->mode == i);
			g_object_set_data(G_OBJECT(mi), "mode", GINT_TO_POINTER(i));
			g_signal_connect(mi, "activate", G_CALLBACK(on_more_view), w);
			gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
		}
		menu_sep(menu);
	}
	if (!gtk_widget_get_visible(w->tool_group)) {
		GtkWidget *mi = gtk_menu_item_new_with_label("Group By");
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi), group_menu(w));
		gtk_widget_set_sensitive(mi, gtk_widget_get_sensitive(w->group_btn));
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	}
	if (!gtk_widget_get_visible(w->tool_act)) {
		GList *sel = win_selected(w);
		GtkWidget *sub = build_menu(w, sel != NULL);
		g_list_free(sel);
		GtkWidget *mi = gtk_menu_item_new_with_label("Action");
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi), sub);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	}
	if (have_mail && !gtk_widget_get_visible(w->tool_share)) {
		GList *sel = win_selected(w);
		GtkWidget *mi = gtk_menu_item_new_with_label("Share");
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi), share_menu(w, sel));
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
		g_list_free(sel);
	}
	if (!gtk_widget_get_visible(w->tool_tags)) {
		GList *sel = win_selected(w);
		menu_add(menu, w, "Tags…", "tags", sel != NULL);
		g_list_free(sel);
	}
	menu_sep(menu);
	GtkWidget *sb = gtk_menu_item_new_with_label(gtk_widget_get_visible(w->side) ? "Hide Sidebar" : "Show Sidebar");
	g_signal_connect(sb, "activate", G_CALLBACK(on_more_sidebar), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), sb);
	gtk_widget_show_all(menu);
	gtk_menu_attach_to_widget(GTK_MENU(menu), w->window, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(menu_destroy_later), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_EAST, GDK_GRAVITY_NORTH_EAST, NULL);
}

/* A bar that may be narrower than what it holds: a scrolled window that never shows a
 * scroll bar, so it asks for no width of its own. */
static GtkWidget *bar_holder(GtkWidget *bar)
{
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
	gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(sw), TRUE);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(sw), GTK_SHADOW_NONE);
	add_class(sw, "bar-holder");
	GtkWidget *vp = gtk_viewport_new(NULL, NULL);
	gtk_viewport_set_shadow_type(GTK_VIEWPORT(vp), GTK_SHADOW_NONE);
	gtk_container_add(GTK_CONTAINER(vp), bar);
	gtk_container_add(GTK_CONTAINER(sw), vp);
	return sw;
}

/* The path bar, when it is too long: its last part (where you are) shows. */
static gboolean pathbar_to_end(gpointer p)
{
	Win *w = p;
	if (!g_list_find(windows, w) || !w->pathbar_sw)
		return G_SOURCE_REMOVE;
	GtkAdjustment *a = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(w->pathbar_sw));
	gtk_adjustment_set_value(a, gtk_adjustment_get_upper(a) - gtk_adjustment_get_page_size(a));
	return G_SOURCE_REMOVE;
}

static void on_pathbar_size(GtkWidget *sw, GdkRectangle *r, Win *w)
{
	(void)sw;
	(void)r;
	g_idle_add(pathbar_to_end, w);
}

/* ---- The preview pane: at the views' right in Icons, List and Cover Flow; Columns
 * and Gallery have it in their own places ---- */

static void preview_place(Win *w)
{
	gboolean fits = pane_fits(w);
	gboolean side = (w->mode == VIEW_ICONS || w->mode == VIEW_LIST || w->mode == VIEW_COVERS) && w->show_preview[w->mode] && fits;
	if (side)
		ensure_pane(w);
	if (w->preview_box)
		gtk_widget_set_visible(w->preview_box, side);
	columns_show_preview(w->columns, w->show_preview[VIEW_COLUMNS]);
	if (w->gallery)
		gallery_show_pane(w->gallery, w->show_preview[VIEW_GALLERY] && fits);
	win_selection_changed(w);
}

/* ---- Group By in the List view ----
 * GtkTreeView rows can't have titles between them, so while grouping the List view
 * shows a list of its own: the store's rows in order with a title row before each
 * group. It is made again (in an idle) when the store's rows change; meanwhile rows
 * that go are taken out of it at once, and new ones put in, so it never points at an
 * Entry that has been freed. grouped_map[i] is where the store's i-th row is in it. */

static void heads_free(GPtrArray *heads)
{
	for (guint i = 0; heads && i < heads->len; i++) {
		Entry *h = heads->pdata[i];
		g_free(h->name);
		g_free(h);
	}
	if (heads)
		g_ptr_array_free(heads, TRUE);
}

static void grouped_unhook(Win *w)
{
	if (w->grouped_src) {
		for (int i = 0; i < 4; i++)
			g_signal_handler_disconnect(w->grouped_src, w->grouped_sig[i]);
		g_clear_object(&w->grouped_src);
	}
}

static gboolean grouped_iter(Win *w, int pos, GtkTreeIter *it)
{
	return w->grouped && gtk_tree_model_iter_nth_child(GTK_TREE_MODEL(w->grouped), it, NULL, pos);
}

static void on_src_inserted(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, Win *w)
{
	if (gtk_tree_path_get_depth(p) != 1 || !w->grouped_map)
		return;
	int i = gtk_tree_path_get_indices(p)[0], n = w->grouped_map->len;
	int pos = i < n ? g_array_index(w->grouped_map, int, i)
			: n ? g_array_index(w->grouped_map, int, n - 1) + 1 : gtk_tree_model_iter_n_children(GTK_TREE_MODEL(w->grouped), NULL);
	gtk_list_store_insert_with_values(w->grouped, NULL, pos, COL_ENTRY, row_entry(m, it), -1);
	g_array_insert_val(w->grouped_map, MIN(i, n), pos);
	for (guint k = MIN(i, n) + 1; k < w->grouped_map->len; k++)
		g_array_index(w->grouped_map, int, k)++;
	grouped_queue(w);
}

static void on_src_deleted(GtkTreeModel *m, GtkTreePath *p, Win *w)
{
	(void)m;
	if (gtk_tree_path_get_depth(p) != 1 || !w->grouped_map)
		return;
	int i = gtk_tree_path_get_indices(p)[0];
	if (i >= (int)w->grouped_map->len)
		return;
	GtkTreeIter it;
	if (grouped_iter(w, g_array_index(w->grouped_map, int, i), &it))
		gtk_list_store_remove(w->grouped, &it);
	g_array_remove_index(w->grouped_map, i);
	for (guint k = i; k < w->grouped_map->len; k++)
		g_array_index(w->grouped_map, int, k)--;
	grouped_queue(w);
}

static void on_src_changed(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, Win *w)
{
	if (gtk_tree_path_get_depth(p) != 1 || !w->grouped_map)
		return;
	int i = gtk_tree_path_get_indices(p)[0];
	GtkTreeIter git;
	if (i < (int)w->grouped_map->len && grouped_iter(w, g_array_index(w->grouped_map, int, i), &git))
		gtk_list_store_set(w->grouped, &git, COL_ENTRY, row_entry(m, it), -1);
}

static void on_src_reordered(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, gpointer o, Win *w)
{
	(void)m;
	(void)it;
	(void)o;
	if (gtk_tree_path_get_depth(p) == 0)
		grouped_queue(w);
}

static gboolean grouped_rebuild(gpointer data)
{
	Win *w = data;
	if (w->grouped_id)
		g_source_remove(w->grouped_id);
	w->grouped_id = 0;
	if (w->closing)
		return G_SOURCE_REMOVE;
	GtkTreeView *tv = GTK_TREE_VIEW(w->list);
	GList *sel = w->mode == VIEW_LIST ? win_selected_files(w) : NULL;
	double v = gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(tv)));
	GtkListStore *old = w->grouped;
	GPtrArray *old_heads = w->group_heads;
	GArray *old_map = w->grouped_map;
	grouped_unhook(w);
	w->grouped = NULL;
	w->group_heads = NULL;
	w->grouped_map = NULL;
	if (!w->group || !w->model) {
		gtk_tree_view_set_model(tv, w->model);
	} else {
		w->grouped = gtk_list_store_new(N_COLS, G_TYPE_POINTER);
		w->group_heads = g_ptr_array_new();
		w->grouped_map = g_array_new(FALSE, FALSE, sizeof(int));
		GtkTreeIter it;
		gboolean ok = gtk_tree_model_get_iter_first(w->model, &it);
		int rank = 0, pos = 0;
		while (ok) {
			Entry *e = row_entry(w->model, &it);
			if (e && !e->dummy) {
				int r = group_rank(e, w->group);
				if (!w->group_heads->len || r != rank) {
					Entry *h = g_new0(Entry, 1);
					h->dummy = h->header = 1;
					h->name = g_strdup(group_title(e, w->group));
					h->base = h->key = h->fold = (char *)"";
					h->kind = h->type = "";
					g_ptr_array_add(w->group_heads, h);
					gtk_list_store_insert_with_values(w->grouped, NULL, -1, COL_ENTRY, h, -1);
					pos++;
					rank = r;
				}
			}
			gtk_list_store_insert_with_values(w->grouped, NULL, -1, COL_ENTRY, e, -1);
			g_array_append_val(w->grouped_map, pos);
			pos++;
			ok = gtk_tree_model_iter_next(w->model, &it);
		}
		gtk_tree_view_set_model(tv, GTK_TREE_MODEL(w->grouped));
		w->grouped_src = g_object_ref(w->model);
		w->grouped_sig[0] = g_signal_connect(w->model, "row-inserted", G_CALLBACK(on_src_inserted), w);
		w->grouped_sig[1] = g_signal_connect(w->model, "row-deleted", G_CALLBACK(on_src_deleted), w);
		w->grouped_sig[2] = g_signal_connect(w->model, "row-changed", G_CALLBACK(on_src_changed), w);
		w->grouped_sig[3] = g_signal_connect(w->model, "rows-reordered", G_CALLBACK(on_src_reordered), w);
	}
	g_clear_object(&old);
	heads_free(old_heads);
	if (old_map)
		g_array_unref(old_map);
	if (sel)
		tree_select(tv, sel, FALSE);
	g_list_free_full(sel, g_object_unref);
	gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(tv)), v);
	return G_SOURCE_REMOVE;
}

/* Made again soon; at once when the list may still show rows of a store that is going. */
static void grouped_queue(Win *w)
{
	if (!w->group && !w->grouped)
		return;
	if (!w->grouped || w->grouped_src != w->model) {
		grouped_rebuild(w);
		return;
	}
	if (!w->grouped_id)
		w->grouped_id = g_timeout_add(60, grouped_rebuild, w);
}

/* ---- Tabs ----
 * A Frame is a window; its tabs are Wins, each a page of its stack. The tab bar shows
 * under the active tab's toolbar when there are two or more. */

static Win *tab_new(Frame *f, GFile *location, ViewMode mode, Win *like);

gboolean win_is_shown(Win *w)
{
	return w->frame && w->frame->active == w;
}

static void win_set_title(Win *w, const char *title)
{
	if (g_strcmp0(w->title, title)) {
		g_free(w->title);
		w->title = g_strdup(title);
		frame_tabs_changed(w);
	}
	if (win_is_shown(w))
		gtk_window_set_title(GTK_WINDOW(w->window), title);
}

static void frame_switch(Frame *f, Win *w)
{
	if (!w || f->active == w)
		return;
	if (f->active)
		quickview_close(f->active);
	f->active = w;
	gtk_stack_set_visible_child(GTK_STACK(f->stack), w->page);
	g_object_set_data(G_OBJECT(f->window), "win", w);
	gtk_window_set_title(GTK_WINDOW(f->window), w->title ? w->title : "Files");
	frame_tabs_changed(w);
	view_focus(w);
	frame_menus(f);
}

void win_present(Win *w)
{
	frame_switch(w->frame, w);
	gtk_window_present(GTK_WINDOW(w->window));
}

static void next_tab(Win *w, int step)
{
	Frame *f = w->frame;
	int n = g_list_length(f->tabs), i = g_list_index(f->tabs, w);
	if (n > 1)
		frame_switch(f, g_list_nth_data(f->tabs, (i + step + n) % n));
}

static void on_tab_clicked(GtkButton *b, Win *t)
{
	(void)b;
	frame_switch(t->frame, t);
}

static void on_tab_close(GtkButton *b, Win *t)
{
	(void)b;
	close_tab(t);
}

static void on_tab_new(GtkButton *b, Win *w)
{
	(void)b;
	win_do(w, "new-tab");
}

static void on_tab_menu_item(GtkMenuItem *mi, Win *t)
{
	const char *a = g_object_get_data(G_OBJECT(mi), "action");
	if (!strcmp(a, "close-others")) {
		GList *all = g_list_copy(t->frame->tabs);
		for (GList *l = all; l; l = l->next)
			if (l->data != t)
				close_tab(l->data);
		g_list_free(all);
	} else
		win_do(t, a);
}

static gboolean on_tab_press(GtkWidget *b, GdkEventButton *ev, Win *t)
{
	if (ev->type != GDK_BUTTON_PRESS)
		return FALSE;
	if (ev->button == 2) {   /* a middle click closes it, as in a browser */
		close_tab(t);
		return TRUE;
	}
	if (ev->button != 3)
		return FALSE;
	GtkWidget *menu = gtk_menu_new();
	const char *labels[] = {"Close Tab", "Close Other Tabs", "Move Tab to New Window", "Merge All Windows"};
	const char *acts[] = {"close-tab", "close-others", "tab-window", "merge"};
	for (int i = 0; i < 4; i++) {
		if (i == 3 && g_list_length(frames) < 2)
			continue;
		GtkWidget *mi = gtk_menu_item_new_with_label(labels[i]);
		g_object_set_data(G_OBJECT(mi), "action", (gpointer)acts[i]);
		g_signal_connect(mi, "activate", G_CALLBACK(on_tab_menu_item), t);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	}
	gtk_widget_show_all(menu);
	gtk_menu_attach_to_widget(GTK_MENU(menu), b, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(menu_destroy_later), NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)ev);
	return TRUE;
}

/* Files dragged onto a tab go to the folder it shows; held there, the tab comes forward. */
static GFile *tab_drop_dest(GtkWidget *b, int x, int y, gpointer data)
{
	(void)b;
	(void)x;
	(void)y;
	Win *t = g_list_find(windows, data) ? data : NULL;
	return t && t->location ? g_object_ref(t->location) : NULL;
}

static gboolean tab_spring(gpointer data)
{
	GtkWidget *b = data;   /* the tab's button: it is made again when the tab comes forward */
	Win *t = g_object_get_data(G_OBJECT(b), "tab");
	g_object_set_data(G_OBJECT(b), "spring", NULL);
	if (t && g_list_find(windows, t))
		frame_switch(t->frame, t);
	return G_SOURCE_REMOVE;
}

static void tab_drop_hl(GtkWidget *b, int x, int y, gboolean on, gpointer data)
{
	(void)x;
	(void)y;
	Win *t = data;
	GtkStyleContext *sc = gtk_widget_get_style_context(b);
	guint id = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(b), "spring"));
	if (on) {
		gtk_style_context_add_class(sc, "drop-row");
		if (!id && g_list_find(windows, t) && !win_is_shown(t))
			g_object_set_data(G_OBJECT(b), "spring", GUINT_TO_POINTER(g_timeout_add(700, tab_spring, b)));
	} else {
		gtk_style_context_remove_class(sc, "drop-row");
		if (id)
			g_source_remove(id);
		g_object_set_data(G_OBJECT(b), "spring", NULL);
	}
}

static void on_tab_destroy(GtkWidget *b, gpointer u)
{
	(void)u;
	guint id = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(b), "spring"));
	if (id)
		g_source_remove(id);
}

/* The active tab's tab bar, made again: a tab a tab (each with ×), then +. */
static void frame_tabs_changed(Win *w)
{
	Frame *f = w ? w->frame : NULL;
	if (!f || !f->active || f->active->closing)
		return;
	Win *a = f->active;
	int n = g_list_length(f->tabs);
	if (!a->tabbar) {
		if (n < 2)
			return;
		a->tabbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
		add_class(a->tabbar, "tabbar");
		gtk_widget_set_no_show_all(a->tabbar, TRUE);
		GtkWidget *holder = bar_holder(a->tabbar);
		gtk_box_pack_start(GTK_BOX(a->page), holder, FALSE, FALSE, 0);
		gtk_box_reorder_child(GTK_BOX(a->page), holder, 1);   /* under the toolbar */
		gtk_widget_show_all(holder);
	}
	GList *kids = gtk_container_get_children(GTK_CONTAINER(a->tabbar));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	gtk_widget_set_visible(a->tabbar, n > 1);
	if (n < 2)
		return;
	GtkWidget *tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_set_homogeneous(GTK_BOX(tabs), TRUE);
	for (GList *l = f->tabs; l; l = l->next) {
		Win *t = l->data;
		GtkWidget *b = gtk_button_new();
		add_class(b, "tab");
		if (t == a)
			add_class(b, "current");
		gtk_widget_set_focus_on_click(b, FALSE);
		GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
		GtkWidget *x = gtk_button_new();
		add_class(x, "close");
		gtk_container_add(GTK_CONTAINER(x), label_new("×", NULL, .5));
		gtk_widget_set_tooltip_text(x, "Close Tab (Cmd-W)");
		gtk_widget_set_focus_on_click(x, FALSE);
		g_signal_connect(x, "clicked", G_CALLBACK(on_tab_close), t);
		gtk_box_pack_start(GTK_BOX(h), x, FALSE, FALSE, 0);
		GtkWidget *lab = label_new(t->title ? t->title : "", NULL, .5);
		gtk_label_set_ellipsize(GTK_LABEL(lab), PANGO_ELLIPSIZE_END);
		gtk_label_set_width_chars(GTK_LABEL(lab), 1);
		gtk_box_pack_start(GTK_BOX(h), lab, TRUE, TRUE, 0);
		gtk_box_pack_start(GTK_BOX(h), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0), FALSE, FALSE, 9);  /* balances the × */
		gtk_container_add(GTK_CONTAINER(b), h);
		g_signal_connect(b, "clicked", G_CALLBACK(on_tab_clicked), t);
		g_signal_connect(b, "button-press-event", G_CALLBACK(on_tab_press), t);
		g_signal_connect(b, "destroy", G_CALLBACK(on_tab_destroy), NULL);
		g_object_set_data(G_OBJECT(b), "tab", t);
		drop_setup(b, tab_drop_dest, tab_drop_hl, t);
		gtk_box_pack_start(GTK_BOX(tabs), b, TRUE, TRUE, 0);
	}
	gtk_box_pack_start(GTK_BOX(a->tabbar), tabs, TRUE, TRUE, 0);
	GtkWidget *plus = gtk_button_new();
	add_class(plus, "new-tab");
	gtk_container_add(GTK_CONTAINER(plus), label_new("+", NULL, .5));
	gtk_widget_set_tooltip_text(plus, "New Tab (Cmd-T)");
	gtk_widget_set_focus_on_click(plus, FALSE);
	g_signal_connect(plus, "clicked", G_CALLBACK(on_tab_new), a);
	gtk_box_pack_end(GTK_BOX(a->tabbar), plus, FALSE, FALSE, 4);
	gtk_widget_show_all(tabs);   /* (the bar itself is not shown with its window) */
	gtk_widget_show_all(plus);
}

static void close_tab(Win *w)
{
	Frame *f = w->frame;
	if (g_list_length(f->tabs) <= 1) {
		gtk_widget_destroy(f->window);
		return;
	}
	GList *link = g_list_find(f->tabs, w);
	Win *next = link->next ? link->next->data : link->prev->data;
	f->tabs = g_list_remove(f->tabs, w);
	gboolean was_active = f->active == w;
	tab_free(w);
	gtk_widget_destroy(w->page);
	if (was_active) {
		f->active = NULL;
		frame_switch(f, next);
	} else
		frame_tabs_changed(f->active);
}

static void on_frame_destroy(GtkWidget *wid, Frame *f)
{
	(void)wid;
	GList *all = f->tabs;
	f->tabs = NULL;
	f->active = NULL;
	for (GList *l = all; l; l = l->next)
		tab_free(l->data);
	g_list_free(all);
	frames = g_list_remove(frames, f);
	/* The Frame stays allocated (a few bytes), as Wins do, for any late callback. */
}

static gboolean on_frame_key(GtkWidget *wid, GdkEventKey *e, Frame *f)
{
	(void)wid;
	return f->active ? win_key(f->active, e) : FALSE;
}

static gboolean on_frame_focus(GtkWidget *wid, GdkEvent *e, Frame *f)
{
	(void)wid;
	(void)e;
	if (f->active)
		gtk_widget_queue_draw(f->active->stack);
	return FALSE;
}


/* --fps: when the window first shows, from the program's start. */
static gboolean first_frame(GtkWidget *wd, cairo_t *cr, gpointer u)
{
	(void)cr;
	(void)u;
	if (debug_fps)
		g_printerr("window: first frame %.1f ms after starting\n", (g_get_monotonic_time() - g4_t_start) / 1000.0);
	g_signal_handlers_disconnect_by_func(wd, first_frame, u);
	return FALSE;
}

/* ---- The menu bar's menus (g4menu.h): each item an action of the window's (win.*), for its tab in front ---- */

/* Those win_do does by the same name */
static void act_do(GSimpleAction *a, GVariant *v, gpointer f)
{
	(void)v;
	if (((Frame *)f)->active)
		win_do(((Frame *)f)->active, g_action_get_name(G_ACTION(a)));
}

static void act_find(GSimpleAction *a, GVariant *v, gpointer f) { (void)a; (void)v; if (((Frame *)f)->active) open_search(((Frame *)f)->active); }
static void act_back(GSimpleAction *a, GVariant *v, gpointer f) { (void)a; (void)v; if (((Frame *)f)->active) go_back(((Frame *)f)->active); }
static void act_forward(GSimpleAction *a, GVariant *v, gpointer f) { (void)a; (void)v; if (((Frame *)f)->active) go_forward(((Frame *)f)->active); }
static void act_up(GSimpleAction *a, GVariant *v, gpointer f) { (void)a; (void)v; if (((Frame *)f)->active) go_up(((Frame *)f)->active); }
static void act_prev_tab(GSimpleAction *a, GVariant *v, gpointer f) { (void)a; (void)v; if (((Frame *)f)->active) next_tab(((Frame *)f)->active, -1); }
static void act_next_tab(GSimpleAction *a, GVariant *v, gpointer f) { (void)a; (void)v; if (((Frame *)f)->active) next_tab(((Frame *)f)->active, 1); }

/* Go's places, by name (as win_key's keys go to them); NULL for one it doesn't know */
GFile *files_place(const char *p)
{
	GUserDirectory u = !strcmp(p, "documents") ? G_USER_DIRECTORY_DOCUMENTS : !strcmp(p, "desktop") ? G_USER_DIRECTORY_DESKTOP
			 : G_USER_DIRECTORY_DOWNLOAD;
	if (!strcmp(p, "recents"))
		return virtual_place(-1);
	if (!strcmp(p, "trash"))
		return g_file_new_for_uri("trash:///");
	if (!strcmp(p, "documents") || !strcmp(p, "desktop") || !strcmp(p, "downloads")) {
		const char *s = g_get_user_special_dir(u);
		return g_file_new_for_path(s ? s : g_get_home_dir());
	}
	if (!strcmp(p, "home"))
		return g_file_new_for_path(g_get_home_dir());
	if (!strcmp(p, "computer"))
		return g_file_new_for_path("/");
	if (!strcmp(p, "applications"))
		return g_file_new_for_path(g_file_test("/Applications", G_FILE_TEST_IS_DIR) ? "/Applications" : "/usr/share/applications");
	return NULL;
}

/* Go: the places with their own keys (win_key's) */
static void act_go(GSimpleAction *a, GVariant *v, gpointer f)
{
	(void)a;
	Win *w = ((Frame *)f)->active;
	GFile *place = w ? files_place(g_variant_get_string(v, NULL)) : NULL;
	if (place) {
		win_go(w, place, TRUE, NULL);
		g_object_unref(place);
	}
}

/* View > as Icons... and the ticks: the tab in front's */
static void act_view(GSimpleAction *a, GVariant *v, gpointer f)
{
	(void)a;
	int m = g_variant_get_int32(v);
	if (((Frame *)f)->active && m >= 0 && m < 4)
		win_set_mode(((Frame *)f)->active, (ViewMode)m);
}

static void act_toggle(GSimpleAction *a, GVariant *v, gpointer f)
{
	(void)v;
	if (((Frame *)f)->active)
		win_do(((Frame *)f)->active, g_action_get_name(G_ACTION(a)));   /* (sidebar, preview, hidden) */
}

/* Edit: a field's text while typing in one (the search), else the files */
static void act_edit(GSimpleAction *a, GVariant *v, gpointer f)
{
	(void)v;
	Win *w = ((Frame *)f)->active;
	const char *n = g_action_get_name(G_ACTION(a));
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(((Frame *)f)->window));
	if (focus && GTK_IS_EDITABLE(focus)) {
		GtkEditable *e = GTK_EDITABLE(focus);
		if (!strcmp(n, "cut"))
			gtk_editable_cut_clipboard(e);
		else if (!strcmp(n, "copy"))
			gtk_editable_copy_clipboard(e);
		else if (!strcmp(n, "paste"))
			gtk_editable_paste_clipboard(e);
		else
			gtk_editable_select_region(e, 0, -1);
	} else if (w && strcmp(n, "cut"))
		win_do(w, n);   /* (copy, paste, select-all: Files has no Cut of files, as Finder hasn't) */
}

static const GActionEntry frame_actions[] = {
	{"new-window", act_do, NULL, NULL, NULL, {0}}, {"new-folder", act_do, NULL, NULL, NULL, {0}},
	{"new-tab", act_do, NULL, NULL, NULL, {0}}, {"open", act_do, NULL, NULL, NULL, {0}},
	{"close-tab", act_do, NULL, NULL, NULL, {0}}, {"info", act_do, NULL, NULL, NULL, {0}},
	{"rename", act_do, NULL, NULL, NULL, {0}}, {"compress", act_do, NULL, NULL, NULL, {0}},
	{"duplicate", act_do, NULL, NULL, NULL, {0}}, {"quickview", act_do, NULL, NULL, NULL, {0}},
	{"trash", act_do, NULL, NULL, NULL, {0}}, {"eject", act_do, NULL, NULL, NULL, {0}},
	{"tags", act_do, NULL, NULL, NULL, {0}}, {"preferences", act_do, NULL, NULL, NULL, {0}},
	{"empty-trash", act_do, NULL, NULL, NULL, {0}}, {"view-options", act_do, NULL, NULL, NULL, {0}},
	{"merge", act_do, NULL, NULL, NULL, {0}}, {"tab-window", act_do, NULL, NULL, NULL, {0}},
	{"find", act_find, NULL, NULL, NULL, {0}},
	{"cut", act_edit, NULL, NULL, NULL, {0}}, {"copy", act_edit, NULL, NULL, NULL, {0}},
	{"paste", act_edit, NULL, NULL, NULL, {0}}, {"select-all", act_edit, NULL, NULL, NULL, {0}},
	{"view", NULL, "i", "0", act_view, {0}},
	{"sidebar", NULL, NULL, "true", act_toggle, {0}}, {"preview", NULL, NULL, "false", act_toggle, {0}},
	{"hidden", NULL, NULL, "false", act_toggle, {0}},
	{"pathbar", NULL, NULL, "false", act_toggle, {0}}, {"statusbar", NULL, NULL, "false", act_toggle, {0}},
	{"back", act_back, NULL, NULL, NULL, {0}}, {"forward", act_forward, NULL, NULL, NULL, {0}},
	{"enclosing", act_up, NULL, NULL, NULL, {0}}, {"go", act_go, "s", NULL, NULL, {0}},
	{"previous-tab", act_prev_tab, NULL, NULL, NULL, {0}}, {"next-tab", act_next_tab, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Files", NULL, NULL},
	{"Preferences…", "win.preferences", "<Primary>comma"}, {"-", NULL, NULL},
	{"Empty Trash…", "win.empty-trash", "<Primary><Shift>BackSpace"}, {"-", NULL, NULL},
	{"Hide Files", "app.hide", "<Primary>h"},
	{"File", NULL, NULL},
	{"New Window", "win.new-window", "<Primary>n"}, {"New Folder", "win.new-folder", "<Primary><Shift>n"},
	{"New Tab", "win.new-tab", "<Primary>t"}, {"Open", "win.open", "<Primary>o"},
	{"Close Window", "win.close-tab", "<Primary>w"}, {"-", NULL, NULL},
	{"Get Info", "win.info", "<Primary>i"}, {"Rename", "win.rename", NULL}, {"Compress", "win.compress", NULL},
	{"Duplicate", "win.duplicate", "<Primary>d"}, {"Quick Look", "win.quickview", "<Primary>y"},
	{"-", NULL, NULL}, {"Move to Trash", "win.trash", "<Primary>BackSpace"}, {"-", NULL, NULL},
	{"Eject", "win.eject", "<Primary>e"}, {"-", NULL, NULL}, {"Find", "win.find", "<Primary>f"},
	{"-", NULL, NULL}, {"Tags…", "win.tags", NULL},
	{"Edit", NULL, NULL},
	{"Cut", "win.cut", "<Primary>x"}, {"Copy", "win.copy", "<Primary>c"}, {"Paste", "win.paste", "<Primary>v"},
	{"Select All", "win.select-all", "<Primary>a"},
	{"View", NULL, NULL},
	{"as Icons", "win.view(0)", "<Primary>1"}, {"as List", "win.view(1)", "<Primary>2"},
	{"as Columns", "win.view(2)", "<Primary>3"}, {"as Gallery", "win.view(3)", "<Primary>4"}, {"-", NULL, NULL},
	{"Use Stacks", "win.use-stacks", NULL}, {"Clean Up", "win.clean-up", NULL}, {"-", NULL, NULL},
	{"Show Path Bar", "win.pathbar", "<Primary><Alt>p"}, {"Show Status Bar", "win.statusbar", "<Primary>slash"},
	{"-", NULL, NULL},
	{"Show Sidebar", "win.sidebar", "<Primary><Alt>s"}, {"Show Preview", "win.preview", "<Primary><Shift>p"},
	{"Show Hidden Files", "win.hidden", "<Primary><Shift>period"}, {"-", NULL, NULL},
	{"Show View Options", "win.view-options", "<Primary>j"},
	{"Go", NULL, NULL},
	{"Back", "win.back", "<Primary>bracketleft"}, {"Forward", "win.forward", "<Primary>bracketright"},
	{"Enclosing Folder", "win.enclosing", "<Primary>Up"}, {"-", NULL, NULL},
	{"Recents", "win.go::recents", "<Primary><Shift>f"}, {"Documents", "win.go::documents", "<Primary><Shift>o"},
	{"Desktop", "win.go::desktop", "<Primary><Shift>d"}, {"Downloads", "win.go::downloads", "<Primary><Shift>l"},
	{"Home", "win.go::home", "<Primary><Shift>h"}, {"Computer", "win.go::computer", "<Primary><Shift>c"},
	{"Applications", "win.go::applications", "<Primary><Shift>a"}, {"-", NULL, NULL},
	{"Trash", "win.go::trash", "<Primary><Shift>t"},
	{"Window", NULL, NULL},
	{"Minimise", "app.minimise", "<Primary>m"}, {"Zoom", "app.zoom", NULL}, {"-", NULL, NULL},
	{"Show Previous Tab", "win.previous-tab", "<Primary><Shift>Tab"}, {"Show Next Tab", "win.next-tab", "<Primary>Tab"},
	{"-", NULL, NULL},
	{"Move Tab to New Window", "win.tab-window", NULL}, {"Merge All Windows", "win.merge", NULL},
};

/* The menus' ticks, as the window's tab in front is */
static void frame_menus(Frame *f)
{
	Win *w = f->active;
	if (!w || !f->window)
		return;
	GActionMap *m = G_ACTION_MAP(f->window);
	GAction *a;
	if ((a = g_action_map_lookup_action(m, "view")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(w->mode));
	if ((a = g_action_map_lookup_action(m, "sidebar")) && w->side)
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(gtk_widget_get_visible(w->side)));
	if ((a = g_action_map_lookup_action(m, "preview")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(w->show_preview[w->mode]));
	if ((a = g_action_map_lookup_action(m, "hidden")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(w->show_hidden));
	if ((a = g_action_map_lookup_action(m, "pathbar")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(prefs.path_bar));
	if ((a = g_action_map_lookup_action(m, "statusbar")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(prefs.status_bar));
}

/* (once, for every window: the menu bar's model is the program's) */
void files_menus_install(void)
{
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
}

/* g4-wm draws the title bar in the toolbar's colour, with no line between: one band. */
static void on_frame_realize(GtkWidget *win, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(win), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"unified", 7);
}

static Frame *frame_new(void)
{
	Frame *f = g_new0(Frame, 1);
	f->window = gtk_application_window_new(app);
	g_action_map_add_action_entries(G_ACTION_MAP(f->window), frame_actions, G_N_ELEMENTS(frame_actions), f);
	add_class(f->window, "g4-files");
	int ww = 880, wh = 540;
	first_window_size(&ww, &wh);
	gtk_window_set_default_size(GTK_WINDOW(f->window), ww, wh);
	gtk_window_set_icon_name(GTK_WINDOW(f->window), "g4-files");
	g_signal_connect(f->window, "destroy", G_CALLBACK(on_frame_destroy), f);
	g_signal_connect(f->window, "realize", G_CALLBACK(on_frame_realize), NULL);
	g_signal_connect(f->window, "key-press-event", G_CALLBACK(on_frame_key), f);
	g_signal_connect(f->window, "focus-in-event", G_CALLBACK(on_frame_focus), f);
	g_signal_connect(f->window, "focus-out-event", G_CALLBACK(on_frame_focus), f);
	g_signal_connect(f->window, "draw", G_CALLBACK(first_frame), NULL);
	/* Frosted glass for its tabs' sidebars (each tab's is added as it's made) and its menus. */
	g4_glass_attach(GTK_WINDOW(f->window), NULL);
	g4_glass_add(GTK_WINDOW(f->window), NULL);
	f->stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(f->stack), GTK_STACK_TRANSITION_TYPE_NONE);
	gtk_container_add(GTK_CONTAINER(f->window), f->stack);
	gtk_widget_show(f->stack);
	frames = g_list_append(frames, f);
	return f;
}

/* A tab moved into another window (Merge All Windows, Move Tab to New Window). */
static void frame_adopt(Frame *to, Win *w)
{
	Frame *from = w->frame;
	if (from == to)
		return;
	quickview_close(w);
	g_object_ref(w->page);
	gtk_container_remove(GTK_CONTAINER(from->stack), w->page);
	from->tabs = g_list_remove(from->tabs, w);
	if (from->active == w)
		from->active = NULL;
	gtk_container_add(GTK_CONTAINER(to->stack), w->page);
	g_object_unref(w->page);
	w->frame = to;
	w->window = to->window;
	g4_glass_add(GTK_WINDOW(w->window), w->side);   /* (its sidebar's glass in its new window) */
	to->tabs = g_list_append(to->tabs, w);
	if (!from->tabs)
		gtk_widget_destroy(from->window);
	else if (!from->active)
		frame_switch(from, from->tabs->data);
	else
		frame_tabs_changed(from->active);
}

static void frames_merge(Win *w)
{
	Frame *f = w->frame;
	GList *all = g_list_copy(frames);
	for (GList *l = all; l; l = l->next) {
		Frame *o = l->data;
		if (o == f)
			continue;
		GList *tabs = g_list_copy(o->tabs);
		for (GList *t = tabs; t; t = t->next)
			frame_adopt(f, t->data);
		g_list_free(tabs);
	}
	g_list_free(all);
	frame_tabs_changed(f->active);
	gtk_window_present(GTK_WINDOW(f->window));
}

static void tab_to_window(Win *w)
{
	if (g_list_length(w->frame->tabs) < 2)
		return;
	Frame *f = frame_new();
	frame_adopt(f, w);
	frame_switch(f, w);
	gtk_widget_show(f->window);
	gtk_window_present(GTK_WINDOW(f->window));
}

/* ---- Making a window ---- */

static GtkWidget *tool_button(const char *glyph, const char *tip, gboolean toggle)
{
	GtkWidget *b = toggle ? gtk_toggle_button_new() : gtk_button_new();
	gtk_container_add(GTK_CONTAINER(b), glyph_new(glyph, 16));
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	return b;
}

/* A tool button with a ▾ beside its picture: it opens a menu. */
static GtkWidget *menu_button(const char *glyph, const char *tip)
{
	GtkWidget *b = gtk_button_new();
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
	gtk_box_pack_start(GTK_BOX(h), glyph_new(glyph, 16), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(h), glyph_new("arrow-down", 9), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(b), h);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	return b;
}

/* A tab is closing (or its window): what it holds is let go. Its widgets go with the
 * page; nothing of theirs may call back here. */
static void tab_free(Win *w)
{
	if (w->closing)
		return;
	w->closing = TRUE;
	quickview_close(w);
	view_options_forget(w);
	windows = g_list_remove(windows, w);
	if (w->status_id)
		g_source_remove(w->status_id);
	if (w->fold_id)
		g_source_remove(w->fold_id);
	if (w->layout_id)
		g_source_remove(w->layout_id);
	if (w->grouped_id)
		g_source_remove(w->grouped_id);
	w->status_id = w->fold_id = w->layout_id = w->grouped_id = 0;
	if (w->fs_cancel) {
		g_cancellable_cancel(w->fs_cancel);
		g_object_unref(w->fs_cancel);
		w->fs_cancel = NULL;
	}
	g_object_set_data(G_OBJECT(w->page), "pending-loader", NULL);
	grid_set_model(w->grid, NULL);
	grouped_unhook(w);
	gtk_tree_view_set_model(GTK_TREE_VIEW(w->list), NULL);
	g_clear_object(&w->grouped);
	heads_free(w->group_heads);
	w->group_heads = NULL;
	if (w->grouped_map)
		g_array_unref(w->grouped_map);
	w->grouped_map = NULL;
	covers_set_model(w->covers, NULL);
	covers_free(w->covers);
	if (w->gallery)
		gallery_free(w->gallery);
	columns_set_root(w->columns, NULL, NULL);
	grid_free(w->grid);
	loader_free(w->loader);
	w->loader = NULL;
	g_clear_object(&w->model);
	g_clear_object(&w->store);
	g_clear_object(&w->location);
	g_list_free_full(w->back, g_object_unref);
	g_list_free_full(w->fwd, g_object_unref);
	g_list_free_full(w->select_after, g_object_unref);
	w->back = w->fwd = w->select_after = NULL;
	g_free(w->search_fold);
	g_free(w->typeahead);
	if (w->list_defer_path)
		gtk_tree_path_free(w->list_defer_path);
	/* Columns and Covers keep what they need for their last callbacks; the Win stays
	 * allocated (a few hundred bytes) so late idle callbacks find it closed. */
}

static void on_back(GtkButton *b, Win *w)
{
	(void)b;
	go_back(w);
}

static void on_fwd(GtkButton *b, Win *w)
{
	(void)b;
	go_forward(w);
}

static guint size_id;

static gboolean apply_icon_size(gpointer p)
{
	Win *w = p;
	size_id = 0;
	if (!g_list_find(windows, w))
		return G_SOURCE_REMOVE;
	int v = (int)gtk_range_get_value(GTK_RANGE(w->size_scale));
	v = (v + 4) / 8 * 8;
	if (v != w->icon_size) {
		w->icon_size = v;
		grid_set_icon_size(w->grid, v);
	}
	return G_SOURCE_REMOVE;
}

static void on_size_changed(GtkRange *r, Win *w)
{
	(void)r;
	if (size_id)
		g_source_remove(size_id);
	size_id = g_timeout_add(120, apply_icon_size, w);
}

/* A tab: a page of the window's stack with its own toolbar, sidebar and views; like
 * (if any) gives its settings (view, sorting, groups, hidden files, preview). */
static Win *tab_new(Frame *f, GFile *location, ViewMode mode, Win *like)
{
	gint64 t0 = g_get_monotonic_time();
	watch_devices();
	Win *w = g_new0(Win, 1);
	w->frame = f;
	w->window = f->window;
	w->icon_size = like ? like->icon_size : prefs.icon_size;
	w->spacing = like ? like->spacing : prefs.spacing;
	w->text_px = like ? like->text_px : prefs.text_px;
	w->label_right = like ? like->label_right : prefs.label_right;
	w->previews = like ? like->previews : prefs.previews;
	w->sort = like ? like->sort : SORT_NAME;
	w->order = like ? like->order : GTK_SORT_ASCENDING;
	w->group = like ? like->group : GROUP_NONE;
	w->show_hidden = like ? like->show_hidden : FALSE;
	w->side_pref = like ? like->side_pref : SIDE_AUTO;
	w->mode = mode;
	w->pane_fitted = TRUE;
	if (like)
		memcpy(w->show_preview, like->show_preview, sizeof w->show_preview);
	else {
		/* As the Mac: the preview shows in Columns and Gallery to begin with. */
		w->show_preview[VIEW_COLUMNS] = w->show_preview[VIEW_GALLERY] = TRUE;
	}

	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	w->page = v;
	g_signal_connect(v, "size-allocate", G_CALLBACK(on_page_size), w);
	gtk_widget_set_size_request(v, WINDOW_MIN_W, -1);   /* a third of a 1024-pixel screen fits */

	/* Toolbar: in a holder that asks for no width, so the window can be narrow; what
	 * doesn't fit folds into » (see "Narrow windows"). */
	GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, TOOL_GAP);
	add_class(tb, "g4-toolbar");
	GtkWidget *tbh = bar_holder(tb);
	g_signal_connect(tbh, "size-allocate", G_CALLBACK(on_toolbar_size), w);
	gtk_box_pack_start(GTK_BOX(v), tbh, FALSE, FALSE, 0);
	GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(nav, "linked");
	w->back_btn = tool_button("back", "Back (Cmd-[)", FALSE);
	w->fwd_btn = tool_button("forward", "Forward (Cmd-])", FALSE);
	g_signal_connect(w->back_btn, "clicked", G_CALLBACK(on_back), w);
	g_signal_connect(w->fwd_btn, "clicked", G_CALLBACK(on_fwd), w);
	gtk_box_pack_start(GTK_BOX(nav), w->back_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(nav), w->fwd_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), nav, FALSE, FALSE, 0);
	w->tool_nav = nav;
	GtkWidget *views = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(views, "linked");
	add_class(views, "g4-segmented");
	const char *glyphs[] = {"icons", "list", "columns", "gallery"};
	const char *tips[] = {"as Icons (Cmd-1)", "as List (Cmd-2)", "as Columns (Cmd-3)", "as Gallery (Cmd-4)"};
	for (int i = 0; i < 4; i++) {
		w->view_btn[i] = tool_button(glyphs[i], tips[i], TRUE);
		g_object_set_data(G_OBJECT(w->view_btn[i]), "mode", GINT_TO_POINTER(i));
		g_signal_connect(w->view_btn[i], "toggled", G_CALLBACK(on_view_btn), w);
		gtk_box_pack_start(GTK_BOX(views), w->view_btn[i], FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(tb), views, FALSE, FALSE, 0);
	w->tool_views = views;
	w->group_btn = menu_button("group", "Group By");
	g_signal_connect(w->group_btn, "clicked", G_CALLBACK(on_group_btn), w);
	gtk_box_pack_start(GTK_BOX(tb), w->group_btn, FALSE, FALSE, 0);
	w->tool_group = w->group_btn;
	GtkWidget *act = menu_button("gear", "Action");
	g_signal_connect(act, "clicked", G_CALLBACK(on_action_button), w);
	gtk_box_pack_start(GTK_BOX(tb), act, FALSE, FALSE, 0);
	w->tool_act = act;
	/* Share (Mail), where Mail is installed. */
	w->tool_share = tool_button("share", "Share", FALSE);
	g_signal_connect(w->tool_share, "clicked", G_CALLBACK(on_share_btn), w);
	gtk_widget_show_all(w->tool_share);
	gtk_widget_set_no_show_all(w->tool_share, TRUE);
	gtk_widget_set_visible(w->tool_share, have_mail);
	gtk_box_pack_start(GTK_BOX(tb), w->tool_share, FALSE, FALSE, 0);
	w->tags_btn = tool_button("tag", "Tags", FALSE);
	g_signal_connect(w->tags_btn, "clicked", G_CALLBACK(on_tags_btn), w);
	gtk_box_pack_start(GTK_BOX(tb), w->tags_btn, FALSE, FALSE, 0);
	w->tool_tags = w->tags_btn;
	w->more_btn = tool_button("more", "More", FALSE);
	gtk_widget_show(gtk_bin_get_child(GTK_BIN(w->more_btn)));
	g_signal_connect(w->more_btn, "clicked", G_CALLBACK(on_more), w);
	gtk_widget_set_no_show_all(w->more_btn, TRUE);
	gtk_box_pack_end(GTK_BOX(tb), w->more_btn, FALSE, FALSE, 0);
	w->search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(w->search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(w->search), 4);
	gtk_widget_set_size_request(w->search, SEARCH_FULL, -1);
	gtk_widget_set_valign(w->search, GTK_ALIGN_CENTER);
	g_signal_connect(w->search, "search-changed", G_CALLBACK(on_search), w);
	g_signal_connect(w->search, "stop-search", G_CALLBACK(on_search_stop), w);
	g_signal_connect(w->search, "focus-out-event", G_CALLBACK(on_search_focus_out), w);
	gtk_box_pack_end(GTK_BOX(tb), w->search, FALSE, FALSE, 0);
	w->search_btn = tool_button("search", "Search (Cmd-F)", FALSE);
	gtk_widget_show(gtk_bin_get_child(GTK_BIN(w->search_btn)));
	g_signal_connect(w->search_btn, "clicked", G_CALLBACK(on_search_btn), w);
	gtk_widget_set_no_show_all(w->search_btn, TRUE);
	gtk_box_pack_end(GTK_BOX(tb), w->search_btn, FALSE, FALSE, 0);

	/* (The tab bar, under the toolbar, is made when a second tab comes.) */

	/* Sidebar | views */
	GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_box_pack_start(GTK_BOX(v), paned, TRUE, TRUE, 0);
	GtkWidget *side = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(side, 168, -1);
	add_class(side, "g4-sidebar");
	w->side = side;
	g4_glass_add(GTK_WINDOW(w->window), side);
	w->side_list = gtk_list_box_new();
	gtk_list_box_set_header_func(GTK_LIST_BOX(w->side_list), sidebar_header, NULL, NULL);
	gtk_container_add(GTK_CONTAINER(side), w->side_list);
	g_signal_connect(w->side_list, "row-activated", G_CALLBACK(on_place_activated), w);
	g_signal_connect(w->side_list, "button-press-event", G_CALLBACK(on_side_press), w);
	drop_setup(w->side_list, side_drop_dest, side_drop_hl, w);
	/* May shrink: the window's narrowest is then the views', not the sidebar's too. */
	gtk_paned_pack1(GTK_PANED(paned), side, FALSE, TRUE);

	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(right, "g4-content");
	gtk_paned_pack2(GTK_PANED(paned), right, TRUE, FALSE);
	GtkWidget *views_pane = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(right), views_pane, TRUE, TRUE, 0);
	w->stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(w->stack), GTK_STACK_TRANSITION_TYPE_NONE);
	gtk_box_pack_start(GTK_BOX(views_pane), w->stack, TRUE, TRUE, 0);

	w->grid = grid_new(w);
	grid_set_look(w->grid, w->spacing, w->text_px, w->label_right, w->previews);
	gtk_stack_add_named(GTK_STACK(w->stack), grid_widget(w->grid), "icons");

	w->list_sw = gtk_scrolled_window_new(NULL, NULL);
	add_class(w->list_sw, "content");
	w->list = gtk_tree_view_new();
	list_columns_add(w, GTK_TREE_VIEW(w->list), TRUE);
	gtk_container_add(GTK_CONTAINER(w->list_sw), w->list);
	gtk_stack_add_named(GTK_STACK(w->stack), w->list_sw, "list");

	w->columns = columns_new(w);
	gtk_stack_add_named(GTK_STACK(w->stack), columns_widget(w->columns), "columns");

	w->covers = covers_new(w);
	gtk_stack_add_named(GTK_STACK(w->stack), covers_widget(w->covers), "covers");
	sync_sort_headers(w);

	w->pathbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(w->pathbar, "pathbar");
	w->pathbar_sw = bar_holder(w->pathbar);
	g_signal_connect(w->pathbar_sw, "size-allocate", G_CALLBACK(on_pathbar_size), w);
	gtk_box_pack_start(GTK_BOX(right), w->pathbar_sw, FALSE, FALSE, 0);

	w->status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	add_class(w->status, "g4-bottombar");
	w->status_label = label_new("", NULL, .5);
	gtk_label_set_ellipsize(GTK_LABEL(w->status_label), PANGO_ELLIPSIZE_END);
	gtk_box_set_center_widget(GTK_BOX(w->status), w->status_label);
	w->size_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 32, 128, 8);
	gtk_scale_set_draw_value(GTK_SCALE(w->size_scale), FALSE);
	gtk_range_set_value(GTK_RANGE(w->size_scale), w->icon_size);
	gtk_widget_set_size_request(w->size_scale, 90, -1);
	gtk_widget_set_no_show_all(w->size_scale, TRUE);
	gtk_widget_show(w->size_scale);
	gtk_widget_set_tooltip_text(w->size_scale, "Icon size");
	gtk_widget_set_can_focus(w->size_scale, FALSE);
	g_signal_connect(w->size_scale, "value-changed", G_CALLBACK(on_size_changed), w);
	gtk_box_pack_end(GTK_BOX(w->status), w->size_scale, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), w->status, FALSE, FALSE, 0);

	/* Into the window, after the tab it was opened from. */
	GList *at = like ? g_list_find(f->tabs, like) : NULL;
	if (at)
		f->tabs = g_list_insert_before(f->tabs, at->next, w);
	else
		f->tabs = g_list_append(f->tabs, w);
	gtk_container_add(GTK_CONTAINER(f->stack), v);
	windows = g_list_append(windows, w);
	sidebar_build(w);
	gtk_widget_show_all(v);
	gtk_widget_set_no_show_all(w->pathbar_sw, TRUE);
	gtk_widget_set_no_show_all(w->status, TRUE);
	bars_apply(w);
	ViewMode m = w->mode;
	w->mode = VIEW_ICONS;
	win_set_mode(w, m);
	win_go(w, location, FALSE, NULL);
	update_nav_buttons(w);
	if (debug_fps)
		g_printerr("tab: made in %.1f ms\n", (g_get_monotonic_time() - t0) / 1000.0);
	return w;
}

Win *win_new(GFile *location, ViewMode mode)
{
	Frame *f = frame_new();
	Win *w = tab_new(f, location, mode, NULL);
	frame_switch(f, w);
	gtk_widget_show(f->window);
	gtk_window_present(GTK_WINDOW(f->window));
	return w;
}

Win *win_new_tab(Win *from, GFile *location, gboolean show)
{
	Win *w = tab_new(from->frame, location, from->mode == VIEW_COVERS ? VIEW_ICONS : from->mode, from);
	if (show)
		frame_switch(from->frame, w);
	else
		frame_tabs_changed(from->frame->active);
	return w;
}
