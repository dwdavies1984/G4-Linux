/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Columns view: one column per folder level, each a list read by its own Loader; the
 * last column shows a preview of a chosen file: the preview pane (preview.c), which
 * View > Show Preview turns on and off. Left and Right move between columns, Up and
 * Down within one.
 */
#include "files.h"
#include <string.h>

typedef struct Col {
	Columns *c;
	int index;
	GFile *dir;
	GtkTreeModel *model;
	GtkTreeStore *store;
	Loader *loader;
	GtkWidget *sw, *tv, *sep;
	GtkCellRenderer *name_cell;
	gboolean select_first;
	gulong sel_sig;
} Col;

struct Columns {
	Win *w;
	GtkWidget *scroll, *box;
	GPtrArray *cols;
	Preview *pane;
	GtkWidget *pane_w;
	gboolean show_pane;
	int active;
	gboolean changing;
	guint scroll_id;
};

static void col_sel_changed(GtkTreeSelection *s, Col *col);

static Col *col_at(Columns *c, int i)
{
	return i >= 0 && i < (int)c->cols->len ? c->cols->pdata[i] : NULL;
}

/* ---- Cells ---- */

static void icon_data(GtkTreeViewColumn *tc, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
	(void)tc;
	(void)d;
	Entry *e = row_entry(m, it);
	g_object_set(r, "pixbuf", e && !e->dummy ? icon_pixbuf(e->icon, 16) : NULL, NULL);
}

static void name_data(GtkTreeViewColumn *tc, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
	(void)tc;
	(void)d;
	Entry *e = row_entry(m, it);
	char *label = e ? entry_label(e) : NULL;
	g_object_set(r, "text", label ? label : "", "foreground", e && e->hidden ? "#8e8e93" : NULL, NULL);
	g_free(label);
}

static void arrow_data(GtkTreeViewColumn *tc, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
	(void)tc;
	(void)d;
	Entry *e = row_entry(m, it);
	g_object_set(r, "text", e && e->is_dir ? "▶" : "", NULL);
}

static void dots_data(GtkTreeViewColumn *tc, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
	(void)tc;
	(void)d;
	Entry *e = row_entry(m, it);
	g_object_set(r, "pixbuf", e && !e->dummy ? tags_dots_pixbuf(e->tags) : NULL, NULL);
}

/* ---- Preview: the pane, as the last column ---- */

static void preview_clear(Columns *c)
{
	if (c->pane_w)
		gtk_widget_hide(c->pane_w);
	if (c->pane)
		preview_show(c->pane, NULL);
}

static void preview_put(Columns *c, Entry *e)
{
	if (!c->show_pane)
		return;
	if (!c->pane) {
		c->pane = preview_new(c->w, TRUE);
		c->pane_w = preview_widget(c->pane);
		gtk_widget_set_size_request(c->pane_w, 260, -1);
		gtk_box_pack_end(GTK_BOX(c->box), c->pane_w, FALSE, FALSE, 0);
	}
	GList *l = g_list_prepend(NULL, e);
	preview_show(c->pane, l);
	g_list_free(l);
	gtk_widget_show(c->pane_w);
}

void columns_show_preview(Columns *c, gboolean on)
{
	c->show_pane = on;
	if (!on)
		preview_clear(c);
}

/* ---- Columns ---- */

static void col_free(Col *col)
{
	GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(col->tv));
	g_signal_handlers_disconnect_by_data(s, col);
	if (col->model)
		g_signal_handlers_disconnect_by_data(col->model, col);
	gtk_widget_destroy(col->sw);
	if (col->sep)
		gtk_widget_destroy(col->sep);
	loader_free(col->loader);
	g_clear_object(&col->model);
	g_clear_object(&col->store);
	g_clear_object(&col->dir);
	g_free(col);
}

static void truncate_to(Columns *c, int n)
{
	gboolean was = c->changing;
	c->changing = TRUE;
	preview_clear(c);
	while ((int)c->cols->len > n) {
		Col *col = g_ptr_array_steal_index(c->cols, c->cols->len - 1);
		col_free(col);
	}
	if (c->active >= (int)c->cols->len)
		c->active = (int)c->cols->len - 1;
	c->changing = was;
}

static gboolean scroll_end(gpointer p)
{
	Columns *c = p;
	c->scroll_id = 0;
	GtkAdjustment *a = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(c->scroll));
	gtk_adjustment_set_value(a, gtk_adjustment_get_upper(a) - gtk_adjustment_get_page_size(a));
	return G_SOURCE_REMOVE;
}

static void queue_scroll_end(Columns *c)
{
	if (!c->scroll_id)
		c->scroll_id = g_timeout_add(30, scroll_end, c);
}

static GList *col_selected(Col *col)
{
	GtkTreeModel *m;
	GList *rows = gtk_tree_selection_get_selected_rows(gtk_tree_view_get_selection(GTK_TREE_VIEW(col->tv)), &m), *out = NULL;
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

static void select_first_row(Col *col)
{
	GtkTreePath *p = gtk_tree_path_new_first();
	GtkTreeIter it;
	if (col->model && gtk_tree_model_get_iter(col->model, &it, p))
		gtk_tree_view_set_cursor(GTK_TREE_VIEW(col->tv), p, NULL, FALSE);
	gtk_tree_path_free(p);
}

void win_try_select_after(Win *w);

static void col_loaded(Loader *l, gpointer p)
{
	(void)l;
	Col *col = p;
	if (col->select_first) {
		col->select_first = FALSE;
		select_first_row(col);
	}
	win_try_select_after(col->c->w);
	win_selection_changed(col->c->w);
}

static gboolean col_focus_in(GtkWidget *tv, GdkEvent *e, Col *col)
{
	(void)tv;
	(void)e;
	col->c->active = col->index;
	win_selection_changed(col->c->w);
	return FALSE;
}

static void col_activated(GtkTreeView *tv, GtkTreePath *p, GtkTreeViewColumn *tc, Col *col)
{
	(void)tc;
	GtkTreeIter it;
	GtkTreeModel *m = gtk_tree_view_get_model(tv);
	if (!gtk_tree_model_get_iter(m, &it, p))
		return;
	Entry *e = row_entry(m, &it);
	if (!e || e->dummy)
		return;
	if (e->is_dir) {
		Col *next = col_at(col->c, col->index + 1);
		if (next)
			gtk_widget_grab_focus(next->tv);
		return;
	}
	GList *l = g_list_prepend(NULL, e);
	win_open(col->c->w, l, FALSE);
	g_list_free(l);
}

static void on_col_edited(GtkCellRendererText *r, char *path, char *text, Col *col)
{
	g_object_set(r, "editable", FALSE, NULL);
	GtkTreeIter it;
	if (!col->model || !gtk_tree_model_get_iter_from_string(col->model, &it, path))
		return;
	Entry *e = row_entry(col->model, &it);
	if (e && !e->dummy && text && *text && strcmp(text, e->name)) {
		GFile *f = g_object_ref(e->file);
		ops_rename(GTK_WINDOW(col->c->w->window), f, text);
		g_object_unref(f);
	}
}

static void on_col_edit_canceled(GtkCellRenderer *r, gpointer u)
{
	(void)u;
	g_object_set(r, "editable", FALSE, NULL);
}

static Col *col_add(Columns *c, GFile *dir, GtkTreeModel *model)
{
	Win *w = c->w;
	Col *col = g_new0(Col, 1);
	col->c = c;
	col->index = c->cols->len;
	col->dir = g_object_ref(dir);
	if (model)
		col->model = g_object_ref(model);
	else {
		col->store = store_new(w->sort, w->order, w->group);
		col->model = GTK_TREE_MODEL(g_object_ref(col->store));
		col->loader = loader_new(dir, col->store, NULL, w->show_hidden, col_loaded, col_loaded, col);
	}
	col->sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(col->sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(col->sw, 210, -1);
	add_class(col->sw, "column");
	col->tv = gtk_tree_view_new_with_model(col->model);
	GtkTreeView *tv = GTK_TREE_VIEW(col->tv);
	gtk_tree_view_set_headers_visible(tv, FALSE);
	gtk_tree_view_set_show_expanders(tv, FALSE);
	gtk_tree_view_set_level_indentation(tv, 0);
	gtk_tree_view_set_enable_search(tv, FALSE);
	GtkTreeViewColumn *tc = gtk_tree_view_column_new();
	GtkCellRenderer *ri = gtk_cell_renderer_pixbuf_new();
	g_object_set(ri, "xpad", 3, NULL);
	gtk_tree_view_column_pack_start(tc, ri, FALSE);
	gtk_tree_view_column_set_cell_data_func(tc, ri, icon_data, NULL, NULL);
	GtkCellRenderer *rt = gtk_cell_renderer_text_new();
	g_object_set(rt, "ellipsize", PANGO_ELLIPSIZE_MIDDLE, NULL);
	gtk_tree_view_column_pack_start(tc, rt, TRUE);
	gtk_tree_view_column_set_cell_data_func(tc, rt, name_data, NULL, NULL);
	GtkCellRenderer *rd = gtk_cell_renderer_pixbuf_new();
	g_object_set(rd, "xalign", 1.0, NULL);
	gtk_cell_renderer_set_fixed_size(rd, 30, -1);   /* not measured from the first row, which may have none */
	gtk_tree_view_column_pack_start(tc, rd, FALSE);
	gtk_tree_view_column_set_cell_data_func(tc, rd, dots_data, NULL, NULL);
	g_signal_connect(rt, "edited", G_CALLBACK(on_col_edited), col);
	g_signal_connect(rt, "editing-canceled", G_CALLBACK(on_col_edit_canceled), col);
	col->name_cell = rt;
	GtkCellRenderer *ra = gtk_cell_renderer_text_new();
	g_object_set(ra, "foreground", "#8e8e93", "scale", .7, "xpad", 6, NULL);
	gtk_tree_view_column_pack_end(tc, ra, FALSE);
	gtk_tree_view_column_set_cell_data_func(tc, ra, arrow_data, NULL, NULL);
	gtk_tree_view_column_set_sizing(tc, GTK_TREE_VIEW_COLUMN_FIXED);
	gtk_tree_view_append_column(tv, tc);
	gtk_tree_view_set_fixed_height_mode(tv, TRUE);
	GtkTreeSelection *s = gtk_tree_view_get_selection(tv);
	gtk_tree_selection_set_mode(s, GTK_SELECTION_MULTIPLE);
	col->sel_sig = g_signal_connect(s, "changed", G_CALLBACK(col_sel_changed), col);
	g_signal_connect(tv, "focus-in-event", G_CALLBACK(col_focus_in), col);
	g_signal_connect(tv, "row-activated", G_CALLBACK(col_activated), col);
	g_signal_connect(tv, "button-press-event", G_CALLBACK(list_button_press), w);
	g_signal_connect(tv, "button-release-event", G_CALLBACK(list_button_release), w);
	g_object_set_data_full(G_OBJECT(tv), "dir", g_object_ref(dir), g_object_unref);
	list_attach_dnd(w, col->tv);
	gtk_container_add(GTK_CONTAINER(col->sw), col->tv);
	gtk_box_pack_start(GTK_BOX(c->box), col->sw, FALSE, FALSE, 0);
	gtk_widget_show_all(col->sw);
	g_ptr_array_add(c->cols, col);
	return col;
}

static void col_sel_changed(GtkTreeSelection *s, Col *col)
{
	(void)s;
	Columns *c = col->c;
	if (c->changing)
		return;
	c->changing = TRUE;
	truncate_to(c, col->index + 1);
	c->active = col->index;
	GList *sel = col_selected(col);
	if (g_list_length(sel) == 1) {
		Entry *e = sel->data;
		if (e->is_dir)
			col_add(c, e->file, NULL);
		else
			preview_put(c, e);
		queue_scroll_end(c);
	}
	g_list_free(sel);
	c->changing = FALSE;
	win_selection_changed(c->w);
}

/* ---- What the window asks ---- */

void columns_set_root(Columns *c, GtkTreeModel *model, GFile *root)
{
	truncate_to(c, 0);
	c->active = 0;
	if (model && root)
		col_add(c, root, model);
}

static Col *active_col(Columns *c)
{
	Col *col = col_at(c, c->active);
	return col ? col : col_at(c, 0);
}

GList *columns_selected(Columns *c)
{
	Col *col = active_col(c);
	return col ? col_selected(col) : NULL;
}

GFile *columns_dir(Columns *c)
{
	Col *col = active_col(c);
	return col ? col->dir : NULL;
}

Loader *columns_loader_for(Columns *c, GFile *dir);
Loader *columns_loader_for(Columns *c, GFile *dir)
{
	for (guint i = 0; i < c->cols->len; i++) {
		Col *col = c->cols->pdata[i];
		if (g_file_equal(col->dir, dir))
			return col->loader ? col->loader : c->w->loader;
	}
	return NULL;
}

GFile *columns_path_file(Columns *c)
{
	for (int i = c->cols->len - 1; i >= 0; i--) {
		GList *sel = col_selected(c->cols->pdata[i]);
		if (sel) {
			GFile *f = ((Entry *)sel->data)->file;
			g_list_free(sel);
			return f;
		}
	}
	Col *col = col_at(c, 0);
	return col ? col->dir : NULL;
}

void columns_select(Columns *c, GList *files)
{
	if (!files)
		return;
	GFile *parent = g_file_get_parent(files->data);
	Col *col = NULL;
	for (guint i = 0; parent && i < c->cols->len; i++)
		if (g_file_equal(((Col *)c->cols->pdata[i])->dir, parent))
			col = c->cols->pdata[i];
	g_clear_object(&parent);
	if (!col)
		col = col_at(c, 0);
	if (!col)
		return;
	GtkTreeView *tv = GTK_TREE_VIEW(col->tv);
	GtkTreeSelection *s = gtk_tree_view_get_selection(tv);
	GtkTreeIter it;
	gboolean ok = gtk_tree_model_get_iter_first(col->model, &it), first = TRUE;
	while (ok) {
		Entry *e = row_entry(col->model, &it);
		for (GList *f = files; e && !e->dummy && f; f = f->next)
			if (g_file_equal(f->data, e->file)) {
				GtkTreePath *p = gtk_tree_model_get_path(col->model, &it);
				if (first) {
					gtk_tree_view_set_cursor(tv, p, NULL, FALSE);
					gtk_tree_view_scroll_to_cell(tv, p, NULL, FALSE, 0, 0);
					first = FALSE;
				} else
					gtk_tree_selection_select_path(s, p);
				gtk_tree_path_free(p);
				break;
			}
		ok = gtk_tree_model_iter_next(col->model, &it);
	}
	c->active = col->index;
	gtk_widget_grab_focus(col->tv);
}

void columns_select_all(Columns *c)
{
	Col *col = active_col(c);
	if (col)
		gtk_tree_selection_select_all(gtk_tree_view_get_selection(GTK_TREE_VIEW(col->tv)));
}

void columns_rename(Columns *c)
{
	Col *col = active_col(c);
	if (!col)
		return;
	GtkTreeModel *m;
	GList *rows = gtk_tree_selection_get_selected_rows(gtk_tree_view_get_selection(GTK_TREE_VIEW(col->tv)), &m);
	if (rows && !rows->next) {
		g_object_set(col->name_cell, "editable", TRUE, NULL);
		gtk_tree_view_set_cursor_on_cell(GTK_TREE_VIEW(col->tv), rows->data, gtk_tree_view_get_column(GTK_TREE_VIEW(col->tv), 0),
						 col->name_cell, TRUE);
	}
	g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
}

void columns_focus(Columns *c)
{
	Col *col = active_col(c);
	if (col)
		gtk_widget_grab_focus(col->tv);
}

gboolean columns_key(Columns *c, GdkEventKey *e)
{
	Col *col = active_col(c);
	if (!col)
		return FALSE;
	if (e->keyval == GDK_KEY_Right) {
		GList *sel = col_selected(col);
		gboolean dir = g_list_length(sel) == 1 && ((Entry *)sel->data)->is_dir;
		g_list_free(sel);
		Col *next = col_at(c, col->index + 1);
		if (dir && next) {
			c->active = next->index;
			gtk_widget_grab_focus(next->tv);
			GtkTreeIter it;
			if (next->loader && !next->loader->loaded)
				next->select_first = TRUE;
			else if (gtk_tree_model_get_iter_first(next->model, &it))
				select_first_row(next);
		}
		return TRUE;
	}
	if (e->keyval == GDK_KEY_Left) {
		Col *prev = col_at(c, col->index - 1);
		if (prev) {
			gtk_tree_selection_unselect_all(gtk_tree_view_get_selection(GTK_TREE_VIEW(col->tv)));
			c->active = prev->index;
			gtk_widget_grab_focus(prev->tv);
			queue_scroll_end(c);
		}
		return TRUE;
	}
	return FALSE;
}

void columns_reload(Columns *c)
{
	for (guint i = 0; i < c->cols->len; i++) {
		Col *col = c->cols->pdata[i];
		Loader *l = col->loader ? col->loader : c->w->loader;
		if (l)
			loader_refresh_soon(l);
	}
}

Columns *columns_new(Win *w)
{
	Columns *c = g_new0(Columns, 1);
	c->w = w;
	c->cols = g_ptr_array_new();
	c->show_pane = TRUE;
	c->scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(c->scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
	add_class(c->scroll, "content");
	c->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_container_add(GTK_CONTAINER(c->scroll), c->box);
	return c;
}

GtkWidget *columns_widget(Columns *c)
{
	return c->scroll;
}
