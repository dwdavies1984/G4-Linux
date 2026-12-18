/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Pictures' windows: the toolbar, the thumbnails down the side, the picture, the Info
 * panel and the status line; going through a folder, full screen and slideshows; and
 * what can be done with a picture (copy it, open it in another program, make it the
 * wallpaper, show it in Files, move it to the Trash, save a rotated copy). */
#include "pictures.h"
#include "imgmarkup.h"
#include "pdf.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"

#include <gmodule.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CMD_MASK (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)

enum { COL_THUMB, COL_NAME, COL_STATE, N_COLS };       /* state: 0 none, 1 asked for, 2 shown */

typedef struct {
	guint id;
	GtkWindow *win;
	GtkWidget *toolbar, *side, *tree, *status, *status_label, *info, *info_box, *bar, *bar_label;
	GtkWidget *b_side, *b_prev, *b_next, *b_zin, *b_zout, *b_fit, *b_actual, *b_info, *b_menu;
	GtkListStore *store;
	View *view;
	GPtrArray *paths;           /* char *: the pictures, in order */
	GHashTable *rows;           /* path -> row number + 1 */
	int index;
	int box;                    /* pictures are decoded to fit a square this big */
	GHashTable *turns;          /* path -> quarter turns, as rotated here */
	GCancellable *full_cancel;
	gboolean full_loading, fullscreen, slideshow, syncing;
	int visible_tries;
	guint slide_id, msg_id, hide_id, visible_id, test_id, refit_id;
	int fit_w, fit_h;           /* the space the pictures either side were last scaled for */
	char **test;
	int test_i;
	/* Markup: its bar, and its canvas in place of the picture while it's on. */
	ImgMarkup *im;
	GtkWidget *b_markup, *mk_revealer, *center;
} Win;

static GHashTable *wins;        /* id -> Win */
static guint next_id = 1;
static GtkCssProvider *css;

Settings settings = {TRUE, FALSE, 4};

static void show_index(Win *w, int i);
static void set_fullscreen(Win *w, gboolean on);
static void win_menus(Win *w);
static void win_actions_add(Win *w);
static void sync_info(Win *w);

/* ---- Settings: ~/.config/g4linux/pictures.conf ---- */

static char *settings_file(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "pictures.conf", NULL);
}

void settings_load(void)
{
	g_autofree char *file = settings_file();
	g_autoptr(GKeyFile) kf = g_key_file_new();
	if (!g_key_file_load_from_file(kf, file, G_KEY_FILE_NONE, NULL))
		return;
	GError *e = NULL;
	gboolean b = g_key_file_get_boolean(kf, "Pictures", "sidebar", &e);
	if (!e)
		settings.sidebar = b;
	g_clear_error(&e);
	b = g_key_file_get_boolean(kf, "Pictures", "info", &e);
	if (!e)
		settings.info = b;
	g_clear_error(&e);
	int n = g_key_file_get_integer(kf, "Pictures", "slideshow-seconds", &e);
	if (!e && n >= 1 && n <= 600)
		settings.slide_seconds = n;
	g_clear_error(&e);
}

void settings_save(void)
{
	g_autofree char *file = settings_file();
	g_autofree char *dir = g_path_get_dirname(file);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) kf = g_key_file_new();
	g_key_file_load_from_file(kf, file, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_boolean(kf, "Pictures", "sidebar", settings.sidebar);
	g_key_file_set_boolean(kf, "Pictures", "info", settings.info);
	g_key_file_set_integer(kf, "Pictures", "slideshow-seconds", settings.slide_seconds);
	g_key_file_save_to_file(kf, file, NULL);
}

/* ---- Small things ---- */

static void add_class(GtkWidget *wd, const char *c)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(wd), c);
}

static const char *cur_path(Win *w)
{
	return w->paths->len ? w->paths->pdata[w->index] : NULL;
}

static int turns_of(Win *w, const char *path)
{
	return path ? GPOINTER_TO_INT(g_hash_table_lookup(w->turns, path)) : 0;
}

static char *display_name(const char *path)
{
	g_autofree char *base = g_path_get_basename(path);
	return g_filename_display_name(base);
}

static Win *win_by_id(guint id)
{
	return wins ? g_hash_table_lookup(wins, GUINT_TO_POINTER(id)) : NULL;
}

static void error_dialog(Win *w, const char *primary, const char *secondary)
{
	GtkWidget *d = gtk_message_dialog_new(w ? w->win : NULL, GTK_DIALOG_DESTROY_WITH_PARENT | (w ? GTK_DIALOG_MODAL : 0),
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", primary);
	if (secondary)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", secondary);
	gtk_window_set_title(GTK_WINDOW(d), "Pictures");
	g_signal_connect(d, "response", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_widget_show(d);
}

/* ---- The status line ---- */

static void sync_status(Win *w)
{
	if (w->msg_id)
		return;
	if (!w->paths->len) {
		gtk_label_set_text(GTK_LABEL(w->status_label), "No pictures");
		return;
	}
	const char *vp = view_path(w->view);
	g_autofree char *where = g_strdup_printf("%d of %u", w->index + 1, w->paths->len);
	GString *s = g_string_new(where);
	if (vp && !strcmp(vp, cur_path(w))) {
		int pw = 0, ph = 0;
		view_picture_size(w->view, &pw, &ph);
		if (pw)
			g_string_append_printf(s, "   —   %d × %d", pw, ph);
		g_string_append_printf(s, "   —   %.0f%%", view_scale(w->view) * 100);
	}
	gtk_label_set_text(GTK_LABEL(w->status_label), s->str);
	g_string_free(s, TRUE);
}

static gboolean msg_done(gpointer data)
{
	Win *w = data;
	w->msg_id = 0;
	sync_status(w);
	return G_SOURCE_REMOVE;
}

static void status_message(Win *w, const char *text)
{
	if (w->msg_id)
		g_source_remove(w->msg_id);
	gtk_label_set_text(GTK_LABEL(w->status_label), text);
	w->msg_id = g_timeout_add_seconds(4, msg_done, w);
}

static void sync_buttons(Win *w)
{
	gtk_widget_set_sensitive(w->b_prev, w->index > 0);
	gtk_widget_set_sensitive(w->b_next, w->index + 1 < (int)w->paths->len);
	gboolean any = view_path(w->view) != NULL;
	gtk_widget_set_sensitive(w->b_zin, any);
	gtk_widget_set_sensitive(w->b_zout, any);
	gtk_widget_set_sensitive(w->b_actual, any);
	w->syncing = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_fit), view_is_fit(w->view));
	w->syncing = FALSE;
}

/* The note under the toolbar while a picture is shown rotated. */
static void sync_bar(Win *w)
{
	gboolean turned = turns_of(w, cur_path(w)) != 0 && !w->fullscreen;
	gtk_widget_set_visible(w->bar, turned);
}

/* ---- The thumbnails ---- */

static gboolean request_visible(gpointer data)
{
	Win *w = data;
	w->visible_id = 0;
	GtkTreePath *a = NULL, *b = NULL;
	if (!gtk_widget_get_visible(w->side))
		return G_SOURCE_REMOVE;
	if (!gtk_tree_view_get_visible_range(GTK_TREE_VIEW(w->tree), &a, &b)) {
		/* Not laid out yet (its rows just changed): again shortly. */
		if (w->paths->len && ++w->visible_tries < 20)
			w->visible_id = g_timeout_add(100, request_visible, w);
		return G_SOURCE_REMOVE;
	}
	w->visible_tries = 0;
	int from = MAX(0, gtk_tree_path_get_indices(a)[0] - 2);
	int to = MIN((int)w->paths->len - 1, gtk_tree_path_get_indices(b)[0] + 3);
	gtk_tree_path_free(a);
	gtk_tree_path_free(b);
	/* Asked for last to first: the newest asked for are made first, so the top ones
	 * appear first. */
	for (int i = to; i >= from; i--) {
		GtkTreeIter it;
		int state = 0;
		if (!gtk_tree_model_iter_nth_child(GTK_TREE_MODEL(w->store), &it, NULL, i))
			continue;
		gtk_tree_model_get(GTK_TREE_MODEL(w->store), &it, COL_STATE, &state, -1);
		if (state == 0) {
			gtk_list_store_set(w->store, &it, COL_STATE, 1, -1);
			thumb_request(w->id, w->paths->pdata[i]);
		}
	}
	return G_SOURCE_REMOVE;
}

static void queue_visible(Win *w)
{
	if (!w->visible_id)
		w->visible_id = g_timeout_add(60, request_visible, w);
}

static void on_thumb(guint owner, const char *path, GdkPixbuf *thumb)
{
	Win *w = win_by_id(owner);
	int row = w ? GPOINTER_TO_INT(g_hash_table_lookup(w->rows, path)) - 1 : -1;
	GtkTreeIter it;
	if (row < 0 || !gtk_tree_model_iter_nth_child(GTK_TREE_MODEL(w->store), &it, NULL, row))
		return;
	gtk_list_store_set(w->store, &it, COL_STATE, 2, -1);
	if (thumb)
		gtk_list_store_set(w->store, &it, COL_THUMB, thumb, -1);
}

static GdkPixbuf *row_thumb(Win *w, int i)
{
	GtkTreeIter it;
	GdkPixbuf *pb = NULL;
	if (gtk_tree_model_iter_nth_child(GTK_TREE_MODEL(w->store), &it, NULL, i))
		gtk_tree_model_get(GTK_TREE_MODEL(w->store), &it, COL_THUMB, &pb, -1);
	return pb;
}

static void select_row(Win *w)
{
	if (w->index < 0 || w->index >= (int)w->paths->len)
		return;
	GtkTreePath *tp = gtk_tree_path_new_from_indices(w->index, -1);
	w->syncing = TRUE;
	gtk_tree_view_set_cursor(GTK_TREE_VIEW(w->tree), tp, NULL, FALSE);
	if (gtk_widget_get_mapped(w->tree)) {
		/* Into view: in the middle if it is out of sight, else no further than needed. */
		GtkTreePath *a = NULL, *b = NULL;
		gboolean far = !gtk_tree_view_get_visible_range(GTK_TREE_VIEW(w->tree), &a, &b) ||
			       gtk_tree_path_compare(tp, a) < 0 || gtk_tree_path_compare(tp, b) > 0;
		gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(w->tree), tp, NULL, far, .5, 0);
		if (a)
			gtk_tree_path_free(a);
		if (b)
			gtk_tree_path_free(b);
	}
	w->syncing = FALSE;
	gtk_tree_path_free(tp);
}

static gboolean select_later(gpointer data)
{
	Win *w = win_by_id(GPOINTER_TO_UINT(data));
	if (w)
		select_row(w);
	return G_SOURCE_REMOVE;
}

static void on_tree_map(GtkWidget *wd, Win *w)
{
	(void)wd;
	g_idle_add(select_later, GUINT_TO_POINTER(w->id));
}

static void on_cursor(GtkTreeView *tv, Win *w)
{
	if (w->syncing)
		return;
	GtkTreePath *tp = NULL;
	gtk_tree_view_get_cursor(tv, &tp, NULL);
	if (tp) {
		int i = gtk_tree_path_get_indices(tp)[0];
		gtk_tree_path_free(tp);
		if (i != w->index)
			show_index(w, i);
	}
}

static void fill_store(Win *w)
{
	gtk_tree_view_set_model(GTK_TREE_VIEW(w->tree), NULL);
	gtk_list_store_clear(w->store);
	g_hash_table_remove_all(w->rows);
	for (guint i = 0; i < w->paths->len; i++) {
		g_autofree char *name = display_name(w->paths->pdata[i]);
		gtk_list_store_insert_with_values(w->store, NULL, -1, COL_NAME, name, COL_STATE, 0, -1);
		g_hash_table_insert(w->rows, w->paths->pdata[i], GINT_TO_POINTER(i + 1));
	}
	gtk_tree_view_set_model(GTK_TREE_VIEW(w->tree), GTK_TREE_MODEL(w->store));
}

static void set_sidebar(Win *w, gboolean on)
{
	gtk_widget_set_visible(w->side, on);
	w->syncing = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_side), on);
	w->syncing = FALSE;
	if (on) {
		select_row(w);
		queue_visible(w);
	}
}

/* ---- The Info panel ---- */

static void info_row(GtkWidget *grid, int *row, const char *key, const char *value)
{
	if (!value || !*value)
		return;
	GtkWidget *k = gtk_label_new(key);
	add_class(k, "key");
	gtk_label_set_xalign(GTK_LABEL(k), 1);
	gtk_label_set_yalign(GTK_LABEL(k), 0);
	GtkWidget *v = gtk_label_new(value);
	gtk_label_set_xalign(GTK_LABEL(v), 0);
	gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
	gtk_label_set_line_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_max_width_chars(GTK_LABEL(v), 18);
	gtk_label_set_selectable(GTK_LABEL(v), TRUE);
	gtk_widget_set_can_focus(v, FALSE);
	gtk_grid_attach(GTK_GRID(grid), k, 0, *row, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), v, 1, *row, 1, 1);
	(*row)++;
}

static void sync_info(Win *w)
{
	if (!gtk_widget_get_visible(w->info))
		return;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w->info_box));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	const char *path = cur_path(w);
	if (!path)
		return;
	g_autofree char *name = display_name(path);
	GtkWidget *title = gtk_label_new(name);
	add_class(title, "name");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_label_set_line_wrap(GTK_LABEL(title), TRUE);
	gtk_label_set_line_wrap_mode(GTK_LABEL(title), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_max_width_chars(GTK_LABEL(title), 22);
	gtk_box_pack_start(GTK_BOX(w->info_box), title, FALSE, FALSE, 0);

	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
	gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
	gtk_box_pack_start(GTK_BOX(w->info_box), grid, FALSE, FALSE, 0);
	int row = 0;

	g_autoptr(GFile) f = g_file_new_for_path(path);
	g_autoptr(GFileInfo) fi = g_file_query_info(f, "standard::content-type,standard::size,time::modified", 0, NULL, NULL);
	const char *ctype = fi ? g_file_info_get_content_type(fi) : NULL;
	g_autofree char *kind = ctype ? g_content_type_get_description(ctype) : NULL;
	info_row(grid, &row, "Kind", kind);

	Pic *p = pic_cached(path, w->box);
	int pw = 0, ph = 0;
	if (p) {
		pw = p->width;
		ph = p->height;
		pic_unref(p);
	} else {
		gdk_pixbuf_get_file_info(path, &pw, &ph);
	}
	if (pw > 0) {
		g_autofree char *dims = g_strdup_printf("%d × %d pixels", pw, ph);
		info_row(grid, &row, "Size", dims);
		if (pw * (double)ph >= 100000) {
			g_autofree char *mp = g_strdup_printf("%.1f megapixels", pw * (double)ph / 1e6);
			info_row(grid, &row, "", mp);
		}
	}
	if (fi) {
		g_autofree char *size = g_format_size(g_file_info_get_size(fi));
		info_row(grid, &row, "File size", size);
		g_autoptr(GDateTime) mt = g_file_info_get_modification_date_time(fi);
		if (mt) {
			g_autoptr(GDateTime) local = g_date_time_to_local(mt);
			g_autofree char *day = g_date_time_format(local, "%-d %B %Y");
			int h = g_date_time_get_hour(local);
			g_autofree char *when = g_strdup_printf("%s, %d:%02d %s", day, h % 12 ? h % 12 : 12,
								g_date_time_get_minute(local), h < 12 ? "am" : "pm");
			info_row(grid, &row, "Modified", when);
		}
	}
	g_autofree char *dir = g_path_get_dirname(path);
	g_autofree char *dir_shown = g_filename_display_name(dir);
	const char *home = g_get_home_dir();
	g_autofree char *where = g_str_has_prefix(dir_shown, home) ? g_strconcat("~", dir_shown + strlen(home), NULL) : g_strdup(dir_shown);
	info_row(grid, &row, "Where", where);

	g_autofree char *mime = ctype ? g_content_type_get_mime_type(ctype) : NULL;
	GPtrArray *ex = mime && !strcmp(mime, "image/jpeg") ? exif_read(path) : NULL;
	if (ex) {
		GtkWidget *h = gtk_label_new("Camera");
		add_class(h, "section");
		gtk_label_set_xalign(GTK_LABEL(h), 0);
		gtk_box_pack_start(GTK_BOX(w->info_box), h, FALSE, FALSE, 0);
		GtkWidget *g2 = gtk_grid_new();
		gtk_grid_set_column_spacing(GTK_GRID(g2), 8);
		gtk_grid_set_row_spacing(GTK_GRID(g2), 4);
		gtk_box_pack_start(GTK_BOX(w->info_box), g2, FALSE, FALSE, 0);
		int r2 = 0;
		for (guint i = 0; i + 1 < ex->len; i += 2)
			info_row(g2, &r2, ex->pdata[i], ex->pdata[i + 1]);
		/* The labels line up across both lists. */
		GtkSizeGroup *sg = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
		for (int r = 0; r < row; r++)
			gtk_size_group_add_widget(sg, gtk_grid_get_child_at(GTK_GRID(grid), 0, r));
		for (int r = 0; r < r2; r++)
			gtk_size_group_add_widget(sg, gtk_grid_get_child_at(GTK_GRID(g2), 0, r));
		g_object_unref(sg);
		g_ptr_array_unref(ex);
	}
	gtk_widget_show_all(w->info_box);
}

static void set_info(Win *w, gboolean on)
{
	gtk_widget_set_visible(w->info, on);
	w->syncing = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_info), on);
	w->syncing = FALSE;
	sync_info(w);
}

/* ---- Showing a picture ---- */

static void run_test(Win *w);

static void present(Win *w, Pic *p)
{
	view_show(w->view, p, turns_of(w, p->path));
	sync_status(w);
	sync_buttons(w);
	sync_bar(w);
	sync_info(w);
	/* Once a process: how long the first picture took, and the tests. */
	static gboolean shown_once;
	if (!shown_once) {
		shown_once = TRUE;
		if (g_getenv("G4_PICTURES_TIMING"))
			g_printerr("g4-pictures: first picture %.0f ms after starting\n", (g_get_monotonic_time() - pics_started) / 1000.0);
		run_test(w);
	}
}

static void on_pic(const char *path, Pic *p, const char *error, gpointer data)
{
	Win *w = win_by_id(GPOINTER_TO_UINT(data));
	if (!w || g_strcmp0(path, cur_path(w)))
		return;
	if (p) {
		present(w, p);
	} else {
		g_autofree char *name = display_name(path);
		g_autofree char *text = g_strdup_printf("“%s” can't be opened.\n%s", name, error ? error : "");
		view_message(w->view, text);
		sync_buttons(w);
		sync_bar(w);
		sync_info(w);
	}
}

/* The space a picture is shown in, to scale it for in the background (0 x 0 until the
 * window is on screen, or in full screen while it changes). */
static void fit_space(Win *w, int *fw, int *fh)
{
	GtkWidget *da = view_widget(w->view);
	*fw = *fh = 0;
	if (gtk_widget_get_allocated_width(da) > 50) {
		*fw = gtk_widget_get_allocated_width(da);
		*fh = gtk_widget_get_allocated_height(da);
	}
}

static void preload_around(Win *w, int i, int dir)
{
	int n = w->paths->len, fw, fh;
	int order[] = {i + dir, i - dir, i + 2 * dir};
	fit_space(w, &fw, &fh);
	for (int k = 0; k < 3; k++)
		if (order[k] >= 0 && order[k] < n && order[k] != i)
			pic_preload(w->paths->pdata[order[k]], w->box, fw, fh);
}

static void show_index(Win *w, int i)
{
	if (!w->paths->len) {
		view_message(w->view, "There are no pictures here.");
		gtk_window_set_title(w->win, "Pictures");
		sync_status(w);
		sync_buttons(w);
		return;
	}
	i = CLAMP(i, 0, (int)w->paths->len - 1);
	int dir = i >= w->index ? 1 : -1;
	w->index = i;
	const char *path = cur_path(w);
	if (w->full_cancel)
		g_cancellable_cancel(w->full_cancel);
	g_clear_object(&w->full_cancel);
	w->full_loading = FALSE;

	g_autofree char *name = display_name(path);
	gtk_window_set_title(w->win, name);
	select_row(w);

	Pic *p = pic_cached(path, w->box);
	if (p) {
		present(w, p);
		pic_unref(p);
	} else {
		/* Its thumbnail, scaled up, until it is decoded. */
		GdkPixbuf *thumb = row_thumb(w, i);
		int pw = 0, ph = 0;
		if (thumb && gdk_pixbuf_get_file_info(path, &pw, &ph)) {
			double ta = (double)gdk_pixbuf_get_width(thumb) / gdk_pixbuf_get_height(thumb);
			double fa = (double)pw / ph;
			if ((ta > 1) != (fa > 1) && fabs(ta - 1) > .05) {
				int t = pw;
				pw = ph;
				ph = t;
			}
		}
		view_placeholder(w->view, thumb, pw, ph);
		g_clear_object(&thumb);
		int fw, fh;
		fit_space(w, &fw, &fh);
		pic_request(path, w->box, fw, fh, on_pic, GUINT_TO_POINTER(w->id));
		sync_buttons(w);
		sync_bar(w);
		sync_info(w);
		gtk_label_set_text(GTK_LABEL(w->status_label), "Opening…");
	}
	preload_around(w, i, dir);
}

static void go(Win *w, int delta)
{
	int n = w->paths->len, i = w->index + delta;
	if (!n)
		return;
	if (w->slideshow)
		i = (i % n + n) % n;
	if (i < 0 || i >= n)
		return;
	show_index(w, i);
}

/* ---- Slideshows and full screen ---- */

static gboolean slide_next(gpointer data)
{
	Win *w = data;
	go(w, 1);
	return G_SOURCE_CONTINUE;
}

static void slide_restart(Win *w)
{
	if (w->slide_id)
		g_source_remove(w->slide_id);
	w->slide_id = w->slideshow ? g_timeout_add_seconds(settings.slide_seconds, slide_next, w) : 0;
}

static void set_slideshow(Win *w, gboolean on)
{
	w->slideshow = on;
	win_menus(w);
	if (on)
		set_fullscreen(w, TRUE);
	slide_restart(w);
}

static void show_cursor(Win *w, gboolean on)
{
	GdkWindow *gw = gtk_widget_get_window(GTK_WIDGET(w->win));
	if (!gw)
		return;
	GdkCursor *c = on ? NULL : gdk_cursor_new_for_display(gdk_window_get_display(gw), GDK_BLANK_CURSOR);
	gdk_window_set_cursor(gw, c);
	if (c)
		g_object_unref(c);
}

static gboolean hide_cursor(gpointer data)
{
	Win *w = data;
	w->hide_id = 0;
	show_cursor(w, FALSE);
	return G_SOURCE_REMOVE;
}

static void set_fullscreen(Win *w, gboolean on)
{
	if (on == w->fullscreen)
		return;
	w->fullscreen = on;
	win_menus(w);
	gtk_widget_set_visible(w->toolbar, !on);
	gtk_widget_set_visible(w->status, !on);
	gtk_widget_set_visible(w->side, !on && settings.sidebar && w->paths->len > 1);
	gtk_widget_set_visible(w->info, !on && settings.info);
	view_set_dark(w->view, on);
	if (on) {
		gtk_window_fullscreen(w->win);
		if (w->hide_id)
			g_source_remove(w->hide_id);
		w->hide_id = g_timeout_add(1500, hide_cursor, w);
	} else {
		w->slideshow = FALSE;
		slide_restart(w);
		gtk_window_unfullscreen(w->win);
		if (w->hide_id)
			g_source_remove(w->hide_id);
		w->hide_id = 0;
		show_cursor(w, TRUE);
		sync_info(w);
		if (gtk_widget_get_visible(w->side))
			select_row(w);
	}
	sync_bar(w);
	gtk_widget_grab_focus(view_widget(w->view));
}

static gboolean on_state(GtkWidget *wd, GdkEventWindowState *e, Win *w)
{
	(void)wd;
	/* Left full screen some other way (the window manager). */
	if ((e->changed_mask & GDK_WINDOW_STATE_FULLSCREEN) && !(e->new_window_state & GDK_WINDOW_STATE_FULLSCREEN) && w->fullscreen)
		set_fullscreen(w, FALSE);
	return FALSE;
}

/* ---- Rotating ---- */

static void turn(Win *w, int quarters)
{
	const char *path = view_path(w->view);
	if (!path)
		return;
	int t = (turns_of(w, path) + quarters) & 3;
	if (t)
		g_hash_table_insert(w->turns, g_strdup(path), GINT_TO_POINTER(t));
	else
		g_hash_table_remove(w->turns, path);
	view_turn(w->view, quarters);
	sync_bar(w);
}

typedef struct {
	guint win;
	char *path, *dest, *format;
	int quarters;
} SaveJob;

static void save_job_free(SaveJob *j)
{
	g_free(j->path);
	g_free(j->dest);
	g_free(j->format);
	g_free(j);
}

static void save_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	(void)c;
	SaveJob *j = data;
	GError *err = NULL;
	GdkPixbuf *pb = pic_decode_now(j->path, j->quarters, &err);
	gboolean ok = pb != NULL;
	if (ok) {
		if (!strcmp(j->format, "jpeg"))
			ok = gdk_pixbuf_save(pb, j->dest, "jpeg", &err, "quality", "92", NULL);
		else
			ok = gdk_pixbuf_save(pb, j->dest, j->format, &err, NULL);
		g_object_unref(pb);
	}
	if (ok)
		g_task_return_boolean(task, TRUE);
	else
		g_task_return_error(task, err);
}

static void saved(GObject *src, GAsyncResult *r, gpointer data)
{
	(void)src;
	(void)data;
	SaveJob *j = g_task_get_task_data(G_TASK(r));
	Win *w = win_by_id(j->win);
	GError *err = NULL;
	gboolean ok = g_task_propagate_boolean(G_TASK(r), &err);
	if (!w) {
		g_clear_error(&err);
		return;
	}
	gdk_window_set_cursor(gtk_widget_get_window(GTK_WIDGET(w->win)), NULL);
	if (!ok) {
		error_dialog(w, "The rotated copy couldn't be saved.", err ? err->message : NULL);
		g_clear_error(&err);
		return;
	}
	g_autofree char *name = display_name(j->dest);
	g_autofree char *msg = g_strdup_printf("Saved “%s”.", name);
	status_message(w, msg);
}

/* The format to save NAME in, from its extension: a format GdkPixbuf can write. */
static char *format_for(const char *name)
{
	const char *dot = strrchr(name, '.');
	char *found = NULL;
	if (!dot)
		return NULL;
	GSList *formats = gdk_pixbuf_get_formats();
	for (GSList *l = formats; l && !found; l = l->next) {
		if (!gdk_pixbuf_format_is_writable(l->data))
			continue;
		char **ext = gdk_pixbuf_format_get_extensions(l->data);
		for (int i = 0; ext && ext[i] && !found; i++)
			if (!g_ascii_strcasecmp(ext[i], dot + 1))
				found = gdk_pixbuf_format_get_name(l->data);
		g_strfreev(ext);
	}
	g_slist_free(formats);
	return found;
}

static void save_rotated(Win *w)
{
	const char *path = view_path(w->view);
	int q = turns_of(w, path);
	if (!path || !q)
		return;
	GtkWidget *d = gtk_file_chooser_dialog_new("Save Rotated Copy", w->win, GTK_FILE_CHOOSER_ACTION_SAVE,
						   "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
	gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d), TRUE);
	g_autofree char *dir = g_path_get_dirname(path);
	g_autofree char *base = g_path_get_basename(path);
	char *dot = strrchr(base, '.');
	g_autofree char *ext = dot ? g_strdup(dot) : g_strdup(".png");
	if (dot)
		*dot = 0;
	g_autofree char *fmt0 = format_for(ext);
	if (!fmt0) {
		g_free(ext);
		ext = g_strdup(".png");
	}
	g_autofree char *suggest = g_strdup_printf("%s rotated%s", base, ext);
	gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), dir);
	gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d), suggest);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		char *dest = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
		char *fmt = format_for(dest);
		if (!fmt) {
			/* No extension it knows: PNG. */
			char *withext = g_strconcat(dest, ".png", NULL);
			g_free(dest);
			dest = withext;
			fmt = g_strdup("png");
		}
		SaveJob *j = g_new0(SaveJob, 1);
		j->win = w->id;
		j->path = g_strdup(path);
		j->dest = dest;
		j->format = fmt;
		j->quarters = q;
		GdkCursor *c = gdk_cursor_new_from_name(gtk_widget_get_display(GTK_WIDGET(w->win)), "progress");
		gdk_window_set_cursor(gtk_widget_get_window(GTK_WIDGET(w->win)), c);
		g_clear_object(&c);
		gtk_label_set_text(GTK_LABEL(w->status_label), "Saving…");
		GTask *t = g_task_new(NULL, NULL, saved, NULL);
		g_task_set_task_data(t, j, (GDestroyNotify)save_job_free);
		g_task_run_in_thread(t, save_thread);
		g_object_unref(t);
	}
	gtk_widget_destroy(d);
}

/* ---- Copy ---- */

typedef struct {
	char *path;
	int quarters;
} Clip;

enum { CLIP_URIS = 1, CLIP_GNOME, CLIP_TEXT, CLIP_IMAGE };

static void clip_get(GtkClipboard *cb, GtkSelectionData *sd, guint info, gpointer data)
{
	(void)cb;
	Clip *c = data;
	g_autofree char *uri = g_filename_to_uri(c->path, NULL, NULL);
	if (info == CLIP_URIS) {
		char *uris[] = {uri, NULL};
		gtk_selection_data_set_uris(sd, uris);
	} else if (info == CLIP_GNOME) {
		g_autofree char *s = g_strconcat("copy\n", uri, NULL);
		gtk_selection_data_set(sd, gtk_selection_data_get_target(sd), 8, (const guchar *)s, strlen(s));
	} else if (info == CLIP_TEXT) {
		gtk_selection_data_set_text(sd, c->path, -1);
	} else {
		GdkPixbuf *pb = pic_decode_now(c->path, c->quarters, NULL);
		if (pb) {
			gtk_selection_data_set_pixbuf(sd, pb);
			g_object_unref(pb);
		}
	}
}

static void clip_clear(GtkClipboard *cb, gpointer data)
{
	(void)cb;
	Clip *c = data;
	g_free(c->path);
	g_free(c);
}

static void copy_picture(Win *w)
{
	const char *path = view_path(w->view);
	if (!path)
		return;
	static const GtkTargetEntry files[] = {{"text/uri-list", 0, CLIP_URIS}, {"x-special/gnome-copied-files", 0, CLIP_GNOME}};
	GtkTargetList *tl = gtk_target_list_new(files, G_N_ELEMENTS(files));
	gtk_target_list_add_image_targets(tl, CLIP_IMAGE, TRUE);
	gtk_target_list_add_text_targets(tl, CLIP_TEXT);
	int n = 0;
	GtkTargetEntry *t = gtk_target_table_new_from_list(tl, &n);
	Clip *c = g_new0(Clip, 1);
	c->path = g_strdup(path);
	c->quarters = turns_of(w, path);
	GtkClipboard *cb = gtk_clipboard_get_for_display(gtk_widget_get_display(GTK_WIDGET(w->win)), GDK_SELECTION_CLIPBOARD);
	if (!gtk_clipboard_set_with_data(cb, t, n, clip_get, clip_clear, c))
		clip_clear(cb, c);
	else
		status_message(w, "Copied.");
	gtk_target_table_free(t, n);
	gtk_target_list_unref(tl);
}

/* ---- Other programs ---- */

static void spawn(Win *w, const char *const *argv)
{
	GError *err = NULL;
	if (!g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, &err)) {
		error_dialog(w, "That couldn't be done.", err->message);
		g_error_free(err);
	}
}

static void set_wallpaper(Win *w)
{
	const char *path = view_path(w->view);
	if (!path)
		return;
	const char *argv[] = {"g4-shell", "--wallpaper", path, NULL};
	spawn(w, argv);
	g_autofree char *name = display_name(path);
	g_autofree char *msg = g_strdup_printf("“%s” is now the wallpaper.", name);
	status_message(w, msg);
}

static void show_in_files(Win *w)
{
	const char *path = cur_path(w);
	if (!path)
		return;
	g_autofree char *files = g_find_program_in_path("g4-files");
	if (files) {
		const char *argv[] = {files, path, NULL};
		spawn(w, argv);
		return;
	}
	g_autofree char *dir = g_path_get_dirname(path);
	g_autofree char *uri = g_filename_to_uri(dir, NULL, NULL);
	g_app_info_launch_default_for_uri(uri, NULL, NULL);
}

static void launch_with(GAppInfo *app, Win *w)
{
	const char *path = cur_path(w);
	if (!path)
		return;
	GFile *f = g_file_new_for_path(path);
	GList *l = g_list_prepend(NULL, f);
	GdkAppLaunchContext *ctx = gdk_display_get_app_launch_context(gtk_widget_get_display(GTK_WIDGET(w->win)));
	GError *err = NULL;
	if (!g_app_info_launch(app, l, G_APP_LAUNCH_CONTEXT(ctx), &err)) {
		error_dialog(w, "The program couldn't be opened.", err->message);
		g_error_free(err);
	}
	g_object_unref(ctx);
	g_list_free(l);
	g_object_unref(f);
}

static void on_open_with(GtkMenuItem *mi, Win *w)
{
	launch_with(g_object_get_data(G_OBJECT(mi), "app"), w);
}

static void on_chooser(GtkDialog *d, int response, Win *w)
{
	if (response == GTK_RESPONSE_OK) {
		GAppInfo *app = gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(d));
		if (app) {
			launch_with(app, w);
			g_object_unref(app);
		}
	}
	gtk_widget_destroy(GTK_WIDGET(d));
}

static void on_open_other(GtkMenuItem *mi, Win *w)
{
	(void)mi;
	const char *path = cur_path(w);
	if (!path)
		return;
	g_autoptr(GFile) f = g_file_new_for_path(path);
	GtkWidget *d = gtk_app_chooser_dialog_new(w->win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, f);
	g_signal_connect(d, "response", G_CALLBACK(on_chooser), w);
	gtk_widget_show(d);
}

/* ---- The Trash ---- */

static void move_to_trash(Win *w)
{
	const char *path = cur_path(w);
	if (!path)
		return;
	g_autoptr(GFile) f = g_file_new_for_path(path);
	GError *err = NULL;
	if (!g_file_trash(f, NULL, &err)) {
		g_autofree char *name = display_name(path);
		g_autofree char *msg = g_strdup_printf("“%s” couldn't be moved to the Trash.", name);
		error_dialog(w, msg, err->message);
		g_error_free(err);
		return;
	}
	pic_forget(path);
	g_hash_table_remove(w->turns, path);
	int i = w->index;
	/* Its row goes, and the others keep their thumbnails. */
	GtkTreeIter it;
	w->syncing = TRUE;
	if (gtk_tree_model_iter_nth_child(GTK_TREE_MODEL(w->store), &it, NULL, i))
		gtk_list_store_remove(w->store, &it);
	w->syncing = FALSE;
	g_hash_table_remove(w->rows, path);
	g_ptr_array_remove_index(w->paths, i);
	for (guint k = i; k < w->paths->len; k++)
		g_hash_table_insert(w->rows, w->paths->pdata[k], GINT_TO_POINTER(k + 1));
	if (!w->paths->len) {
		gtk_widget_destroy(GTK_WIDGET(w->win));
		return;
	}
	w->index = -1;
	show_index(w, MIN(i, (int)w->paths->len - 1));
	queue_visible(w);
	status_message(w, "Moved to the Trash.");
}

/* ---- Menus ---- */

typedef void (*WinFunc)(Win *w);

static void on_item(GtkMenuItem *mi, Win *w)
{
	WinFunc f = (WinFunc)g_object_get_data(G_OBJECT(mi), "func");
	f(w);
}

static GtkWidget *item(GtkWidget *menu, const char *label, WinFunc f, Win *w, guint key, GdkModifierType mods, gboolean on)
{
	GtkWidget *mi = gtk_menu_item_new_with_label(label);
	if (key)
		gtk_accel_label_set_accel(GTK_ACCEL_LABEL(gtk_bin_get_child(GTK_BIN(mi))), key, mods);
	if (f) {
		g_object_set_data(G_OBJECT(mi), "func", (gpointer)f);
		g_signal_connect(mi, "activate", G_CALLBACK(on_item), w);
	}
	gtk_widget_set_sensitive(mi, on);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	return mi;
}

static void sep(GtkWidget *menu)
{
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
}

static void open_dialog(Win *w)
{
	pics_open_dialog(w->win);
}

static void rotate_left(Win *w)
{
	turn(w, 3);
}

static void rotate_right(Win *w)
{
	turn(w, 1);
}

static void slideshow(Win *w)
{
	set_slideshow(w, TRUE);
}

static GtkWidget *open_with_menu(Win *w)
{
	GtkWidget *sub = gtk_menu_new();
	const char *path = cur_path(w);
	g_autoptr(GFile) f = path ? g_file_new_for_path(path) : NULL;
	g_autoptr(GFileInfo) fi = f ? g_file_query_info(f, "standard::content-type", 0, NULL, NULL) : NULL;
	const char *ctype = fi ? g_file_info_get_content_type(fi) : NULL;
	GList *apps = ctype ? g_app_info_get_all_for_type(ctype) : NULL;
	int n = 0;
	for (GList *l = apps; l && n < 12; l = l->next) {
		GAppInfo *app = l->data;
		const char *id = g_app_info_get_id(app);
		if (id && !strcmp(id, "g4-pictures.desktop"))
			continue;
		GtkWidget *mi = gtk_menu_item_new_with_label(g_app_info_get_display_name(app));
		g_object_set_data_full(G_OBJECT(mi), "app", g_object_ref(app), g_object_unref);
		g_signal_connect(mi, "activate", G_CALLBACK(on_open_with), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), mi);
		n++;
	}
	g_list_free_full(apps, g_object_unref);
	if (n)
		sep(sub);
	GtkWidget *other = gtk_menu_item_new_with_label("Other…");
	g_signal_connect(other, "activate", G_CALLBACK(on_open_other), w);
	gtk_widget_set_sensitive(other, path != NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(sub), other);
	return sub;
}

static GtkWidget *action_menu(Win *w)
{
	GtkWidget *m = gtk_menu_new();
	gboolean any = view_path(w->view) != NULL;
	gboolean here = cur_path(w) != NULL;
	add_class(m, "g4-pictures-menu");
	item(m, "Open…", open_dialog, w, GDK_KEY_o, GDK_CONTROL_MASK, TRUE);
	GtkWidget *ow = item(m, "Open With", NULL, w, 0, 0, here);
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(ow), open_with_menu(w));
	sep(m);
	item(m, "Copy", copy_picture, w, GDK_KEY_c, GDK_CONTROL_MASK, any);
	g_autofree char *shell = g_find_program_in_path("g4-shell");
	item(m, "Set as Wallpaper", set_wallpaper, w, 0, 0, any && shell);
	item(m, "Show in Files", show_in_files, w, 0, 0, here);
	sep(m);
	item(m, "Rotate Left", rotate_left, w, GDK_KEY_l, GDK_CONTROL_MASK, any);
	item(m, "Rotate Right", rotate_right, w, GDK_KEY_r, GDK_CONTROL_MASK, any);
	item(m, "Save Rotated Copy…", save_rotated, w, GDK_KEY_s, GDK_CONTROL_MASK, any && turns_of(w, view_path(w->view)));
	sep(m);
	item(m, "Slideshow", slideshow, w, GDK_KEY_F5, 0, any);
	sep(m);
	item(m, "Move to Trash", move_to_trash, w, GDK_KEY_Delete, 0, here);
	gtk_widget_show_all(m);
	gtk_menu_attach_to_widget(GTK_MENU(m), GTK_WIDGET(w->win), NULL);
	return m;
}

static gboolean destroy_later(gpointer data)
{
	gtk_widget_destroy(data);
	return G_SOURCE_REMOVE;
}

static void on_menu_gone(GtkMenuShell *m, gpointer data)
{
	(void)data;
	/* After the chosen item has run. */
	g_idle_add(destroy_later, m);
}

static GtkWidget *popup_menu(Win *w)
{
	GtkWidget *m = action_menu(w);
	g_signal_connect(m, "deactivate", G_CALLBACK(on_menu_gone), NULL);
	return m;
}

static void on_menu_button(GtkButton *b, Win *w)
{
	GtkWidget *m = popup_menu(w);
	GdkEvent *e = gtk_get_current_event();
	gtk_menu_popup_at_widget(GTK_MENU(m), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_EAST, GDK_GRAVITY_NORTH_EAST, e);
	if (e)
		gdk_event_free(e);
}

/* ---- The view's events ---- */

/* The window has a new size (or full screen): scale the pictures either side again,
 * once it has stopped changing. */
static gboolean refit_later(gpointer data)
{
	Win *w = data;
	w->refit_id = 0;
	int fw, fh;
	fit_space(w, &fw, &fh);
	if (fw && (fw != w->fit_w || fh != w->fit_h) && w->paths->len) {
		w->fit_w = fw;
		w->fit_h = fh;
		preload_around(w, w->index, 1);
	}
	return G_SOURCE_REMOVE;
}

static void on_full(GObject *src, GAsyncResult *r, gpointer data)
{
	(void)src;
	Win *w = win_by_id(GPOINTER_TO_UINT(data));
	GError *err = NULL;
	Pic *p = pic_load_full_finish(r, &err);
	if (w && p) {
		w->full_loading = FALSE;
		view_set_full(w->view, p);
	}
	pic_unref(p);
	g_clear_error(&err);
}

static void on_view(int what, GdkEvent *e, gpointer data)
{
	Win *w = data;
	switch (what) {
	case VIEW_CHANGED:
		sync_status(w);
		sync_buttons(w);
		if (cur_path(w)) {
			/* Those on their way: scale them for the space there is now. */
			int fw, fh;
			fit_space(w, &fw, &fh);
			for (int i = MAX(0, w->index - 2); i <= w->index + 2 && i < (int)w->paths->len; i++)
				pic_hint_fit(w->paths->pdata[i], w->box, fw, fh);
		}
		if (!w->refit_id)
			w->refit_id = g_timeout_add(400, refit_later, w);
		break;
	case VIEW_WANT_FULL:
		if (!w->full_loading && view_path(w->view)) {
			w->full_loading = TRUE;
			w->full_cancel = g_cancellable_new();
			pic_load_full(view_path(w->view), w->full_cancel, on_full, GUINT_TO_POINTER(w->id));
		}
		break;
	case VIEW_DOUBLE_CLICK:
		set_fullscreen(w, !w->fullscreen);
		break;
	case VIEW_MENU: {
		GtkWidget *m = popup_menu(w);
		gtk_menu_popup_at_pointer(GTK_MENU(m), e);
		break;
	}
	case VIEW_MOTION:
		if (w->fullscreen) {
			show_cursor(w, TRUE);
			if (w->hide_id)
				g_source_remove(w->hide_id);
			w->hide_id = g_timeout_add(1500, hide_cursor, w);
		}
		break;
	}
}

/* ---- Keys ---- */

/* ---- Markup ---- */

static void set_markup(Win *w, gboolean on);
static GPtrArray *pictures_for(GPtrArray *files, int *index);
static void set_list(Win *w, GPtrArray *paths, int index);

static void markup_done(gpointer data, const char *saved)
{
	Win *w = data;
	g_autofree char *dest = g_strdup(saved);
	set_markup(w, FALSE);
	if (!dest)
		return;
	pic_forget(dest);
	gboolean itself = !g_strcmp0(dest, cur_path(w));
	/* Shown afresh among the folder's pictures, with new thumbnails (a copy is new). */
	GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
	g_ptr_array_add(files, g_file_new_for_path(dest));
	int index = 0;
	GPtrArray *paths = pictures_for(files, &index);
	g_ptr_array_unref(files);
	if (paths)
		set_list(w, paths, index);
	g_autofree char *base = g_path_get_basename(dest);
	g_autofree char *msg = itself ? g_strdup("Saved.") : g_strdup_printf("Saved a copy, “%s”.", base);
	status_message(w, msg);
}

static void set_markup(Win *w, gboolean on)
{
	if (on == (w->im != NULL)) {
		w->syncing = TRUE;
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_markup), on);
		w->syncing = FALSE;
		return;
	}
	if (on) {
		const char *path = cur_path(w);
		GError *e = NULL;
		if (w->slideshow)
			set_slideshow(w, FALSE);
		w->im = path ? imgmarkup_new(w->win, path, markup_done, w, &e) : NULL;
		if (!w->im) {
			error_dialog(w, "This picture can’t be marked up.", e ? e->message : NULL);
			g_clear_error(&e);
			on = FALSE;
		} else {
			gtk_container_add(GTK_CONTAINER(w->mk_revealer), imgmarkup_bar(w->im));
			gtk_stack_add_named(GTK_STACK(w->center), imgmarkup_canvas(w->im), "markup");
			gtk_widget_show(imgmarkup_canvas(w->im));
			gtk_stack_set_visible_child_name(GTK_STACK(w->center), "markup");
			gtk_revealer_set_reveal_child(GTK_REVEALER(w->mk_revealer), TRUE);
			gtk_widget_grab_focus(imgmarkup_canvas(w->im));
		}
	} else {
		if (imgmarkup_busy(w->im))
			return;
		gtk_revealer_set_reveal_child(GTK_REVEALER(w->mk_revealer), FALSE);
		gtk_stack_set_visible_child_name(GTK_STACK(w->center), "picture");
		gtk_container_remove(GTK_CONTAINER(w->mk_revealer), imgmarkup_bar(w->im));
		gtk_container_remove(GTK_CONTAINER(w->center), imgmarkup_canvas(w->im));
		imgmarkup_free(w->im);
		w->im = NULL;
		gtk_widget_grab_focus(view_widget(w->view));
	}
	w->syncing = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_markup), on);
	w->syncing = FALSE;
	gtk_widget_set_sensitive(w->b_prev, !on && w->paths->len > 1);
	gtk_widget_set_sensitive(w->b_next, !on && w->paths->len > 1);
}

static void on_markup_btn(GtkToggleButton *b, Win *w)
{
	if (!w->syncing)
		set_markup(w, gtk_toggle_button_get_active(b));
}

static gboolean draw_markup_glyph(GtkWidget *wd, cairo_t *cr, gpointer data)
{
	(void)data;
	GdkRGBA c;
	GtkWidget *b = gtk_widget_get_parent(wd);
	gtk_style_context_get_color(gtk_widget_get_style_context(b), gtk_widget_get_state_flags(b), &c);
	if (!gtk_widget_is_sensitive(b))
		c.alpha *= .4;
	gdk_cairo_set_source_rgba(cr, &c);
	double sz = MIN(gtk_widget_get_allocated_width(wd), gtk_widget_get_allocated_height(wd));
	cairo_translate(cr, (gtk_widget_get_allocated_width(wd) - sz) / 2, (gtk_widget_get_allocated_height(wd) - sz) / 2);
	cairo_scale(cr, sz / 16, sz / 16);
	cairo_set_line_width(cr, 1.2);
	cairo_arc(cr, 8, 8, 6.6, 0, 2 * G_PI);
	cairo_stroke(cr);
	cairo_move_to(cr, 5.2, 11.6); cairo_line_to(cr, 8, 4.2); cairo_line_to(cr, 10.8, 11.6);
	cairo_move_to(cr, 6.3, 8.8); cairo_line_to(cr, 9.7, 8.8);
	cairo_stroke(cr);
	return TRUE;
}

static gboolean on_key(GtkWidget *wd, GdkEventKey *e, Win *w)
{
	(void)wd;
	if (w->im) {
		/* Markup has the keys, but for these. */
		guint kk = gdk_keyval_to_lower(e->keyval);
		if ((e->state & CMD_MASK) && (e->state & GDK_SHIFT_MASK) && kk == GDK_KEY_a) {
			set_markup(w, FALSE);
			return TRUE;
		}
		if ((e->state & CMD_MASK) && kk == GDK_KEY_w) {
			gtk_widget_destroy(GTK_WIDGET(w->win));
			return TRUE;
		}
		return FALSE;
	}
	guint k = gdk_keyval_to_lower(e->keyval);
	GdkModifierType m = e->state & gtk_accelerator_get_default_mod_mask();
	gboolean cmd = (e->state & CMD_MASK) != 0, shift = (m & GDK_SHIFT_MASK) != 0, alt = (m & GDK_MOD1_MASK) != 0;
	if (alt)
		return FALSE;
	if (cmd) {
		switch (k) {
		case GDK_KEY_plus: case GDK_KEY_equal: case GDK_KEY_KP_Add:
			view_zoom_in(w->view);
			return TRUE;
		case GDK_KEY_minus: case GDK_KEY_KP_Subtract:
			view_zoom_out(w->view);
			return TRUE;
		case GDK_KEY_0: case GDK_KEY_KP_0:
			view_actual(w->view);
			return TRUE;
		case GDK_KEY_9: case GDK_KEY_KP_9:
			view_fit(w->view);
			return TRUE;
		case GDK_KEY_l:
			turn(w, 3);
			return TRUE;
		case GDK_KEY_r:
			turn(w, 1);
			return TRUE;
		case GDK_KEY_i:
			settings.info = !gtk_widget_get_visible(w->info);
			set_info(w, settings.info);
			settings_save();
			return TRUE;
		case GDK_KEY_c:
			copy_picture(w);
			return TRUE;
		case GDK_KEY_a:
			if (!shift)
				return FALSE;
			set_markup(w, TRUE);
			return TRUE;
		case GDK_KEY_o:
			pics_open_dialog(w->win);
			return TRUE;
		case GDK_KEY_s:
			save_rotated(w);
			return TRUE;
		case GDK_KEY_f:
			if (shift) {
				set_fullscreen(w, !w->fullscreen);
				return TRUE;
			}
			return FALSE;
		case GDK_KEY_w:
			gtk_widget_destroy(GTK_WIDGET(w->win));
			return TRUE;
		case GDK_KEY_q:
			g_application_quit(G_APPLICATION(pics_app));
			return TRUE;
		case GDK_KEY_BackSpace: case GDK_KEY_Delete:
			move_to_trash(w);
			return TRUE;
		}
		return FALSE;
	}
	switch (k) {
	case GDK_KEY_Left: case GDK_KEY_Up: case GDK_KEY_Page_Up: case GDK_KEY_BackSpace:
		go(w, -1);
		slide_restart(w);
		return TRUE;
	case GDK_KEY_Right: case GDK_KEY_Down: case GDK_KEY_Page_Down: case GDK_KEY_space:
		go(w, shift && k == GDK_KEY_space ? -1 : 1);
		slide_restart(w);
		return TRUE;
	case GDK_KEY_Home:
		show_index(w, 0);
		return TRUE;
	case GDK_KEY_End:
		show_index(w, w->paths->len - 1);
		return TRUE;
	case GDK_KEY_f: case GDK_KEY_F11:
		set_fullscreen(w, !w->fullscreen);
		return TRUE;
	case GDK_KEY_F5:
		set_slideshow(w, !w->slideshow);
		return TRUE;
	case GDK_KEY_F9:
		settings.sidebar = !gtk_widget_get_visible(w->side);
		set_sidebar(w, settings.sidebar);
		settings_save();
		return TRUE;
	case GDK_KEY_Escape:
		if (w->fullscreen)
			set_fullscreen(w, FALSE);
		return TRUE;
	case GDK_KEY_plus: case GDK_KEY_equal: case GDK_KEY_KP_Add:
		view_zoom_in(w->view);
		return TRUE;
	case GDK_KEY_minus: case GDK_KEY_KP_Subtract:
		view_zoom_out(w->view);
		return TRUE;
	case GDK_KEY_1:
		view_actual(w->view);
		return TRUE;
	case GDK_KEY_0:
		view_fit(w->view);
		return TRUE;
	case GDK_KEY_Delete:
		move_to_trash(w);
		return TRUE;
	case GDK_KEY_Menu: {
		GtkWidget *mn = popup_menu(w);
		gtk_menu_popup_at_widget(GTK_MENU(mn), view_widget(w->view), GDK_GRAVITY_CENTER, GDK_GRAVITY_NORTH_WEST, (GdkEvent *)e);
		return TRUE;
	}
	}
	return FALSE;
}

/* ---- Tests: G4_PICTURES_TEST="next zoom-in info ..." runs those, 1.5 s apart ---- */

static gboolean test_step(gpointer data)
{
	Win *w = data;
	if (!w->test || !w->test[w->test_i]) {
		w->test_id = 0;
		return G_SOURCE_REMOVE;
	}
	const char *c = w->test[w->test_i++];
	g_printerr("g4-pictures: test: %s\n", c);
	if (!strcmp(c, "next"))
		go(w, 1);
	else if (!strcmp(c, "prev"))
		go(w, -1);
	else if (!strcmp(c, "zoom-in"))
		view_zoom_in(w->view);
	else if (!strcmp(c, "zoom-out"))
		view_zoom_out(w->view);
	else if (!strcmp(c, "fit"))
		view_fit(w->view);
	else if (!strcmp(c, "actual"))
		view_actual(w->view);
	else if (!strcmp(c, "left"))
		turn(w, 3);
	else if (!strcmp(c, "right"))
		turn(w, 1);
	else if (!strcmp(c, "info"))
		set_info(w, !gtk_widget_get_visible(w->info));
	else if (!strcmp(c, "sidebar"))
		set_sidebar(w, !gtk_widget_get_visible(w->side));
	else if (!strcmp(c, "full"))
		set_fullscreen(w, !w->fullscreen);
	else if (!strcmp(c, "slideshow"))
		set_slideshow(w, !w->slideshow);
	else if (!strcmp(c, "copy"))
		copy_picture(w);
	else if (!strcmp(c, "wallpaper"))
		set_wallpaper(w);
	else if (!strcmp(c, "trash"))
		move_to_trash(w);
	else if (!strcmp(c, "menu"))
		on_menu_button(GTK_BUTTON(w->b_menu), w);
	else if (!strcmp(c, "quit"))
		gtk_widget_destroy(GTK_WIDGET(w->win));
	else if (!strcmp(c, "markup"))
		set_markup(w, !w->im);
	else if (w->im && g_str_has_prefix(c, "mk-")) {
		/* mk-pen=X0:Y0:X1:Y1 (in the picture's pixels), mk-rotate, mk-crop=FRACTIONS... */
		static const char *tools[] = {"select", "pen", "highlight", "rect", "oval", "line", "arrow", "text", "sign"};
		double a, b, cc, d;
		gboolean drawn = FALSE;
		for (guint t = 0; t < G_N_ELEMENTS(tools) && !drawn; t++) {
			size_t n = strlen(tools[t]);
			if (!strncmp(c + 3, tools[t], n) && c[3 + n] == '=' &&
			    sscanf(c + 4 + n, "%lf:%lf:%lf:%lf", &a, &b, &cc, &d) == 4) {
				imgmarkup_test_drag(w->im, t, a, b, cc, d);
				drawn = TRUE;
			}
		}
		if (!drawn)
			imgmarkup_test(w->im, c + 3);
	}
	return G_SOURCE_CONTINUE;
}

static void run_test(Win *w)
{
	const char *t = g_getenv("G4_PICTURES_TEST");
	if (!t || !*t || w->test)
		return;
	w->test = g_strsplit_set(t, " ,", -1);
	w->test_id = g_timeout_add(1500, test_step, w);
}

/* ---- Building the window ---- */

/* The Info button's "i" in a circle (icon themes draw "information" all sorts of ways). */
static gboolean draw_info_glyph(GtkWidget *wd, cairo_t *cr, gpointer data)
{
	(void)data;
	GdkRGBA c;
	GtkWidget *b = gtk_widget_get_parent(wd);
	gtk_style_context_get_color(gtk_widget_get_style_context(b), gtk_widget_get_state_flags(b), &c);
	if (!gtk_widget_is_sensitive(b))
		c.alpha *= .4;
	gdk_cairo_set_source_rgba(cr, &c);
	double s = MIN(gtk_widget_get_allocated_width(wd), gtk_widget_get_allocated_height(wd));
	cairo_translate(cr, (gtk_widget_get_allocated_width(wd) - s) / 2, (gtk_widget_get_allocated_height(wd) - s) / 2);
	cairo_scale(cr, s, s);
	cairo_set_line_width(cr, .07);
	cairo_arc(cr, .5, .5, .44, 0, 2 * G_PI);
	cairo_stroke(cr);
	cairo_arc(cr, .5, .3, .06, 0, 2 * G_PI);
	cairo_fill(cr);
	cairo_rectangle(cr, .455, .43, .09, .32);
	cairo_fill(cr);
	return TRUE;
}

static GtkWidget *tool_button(const char *icon, const char *tip, gboolean toggle)
{
	GtkWidget *b = toggle ? gtk_toggle_button_new() : gtk_button_new();
	if (!strcmp(icon, "info")) {
		GtkWidget *d = gtk_drawing_area_new();
		gtk_widget_set_size_request(d, 16, 16);
		g_signal_connect(d, "draw", G_CALLBACK(draw_info_glyph), NULL);
		gtk_container_add(GTK_CONTAINER(b), d);
	} else {
		gtk_container_add(GTK_CONTAINER(b), gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU));
	}
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	return b;
}

static GtkWidget *linked(GtkWidget *a, GtkWidget *b)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(box, "linked");
	gtk_box_pack_start(GTK_BOX(box), a, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
	return box;
}

static void on_prev(GtkButton *b, Win *w) { (void)b; go(w, -1); slide_restart(w); }
static void on_next(GtkButton *b, Win *w) { (void)b; go(w, 1); slide_restart(w); }
static void on_zin(GtkButton *b, Win *w) { (void)b; view_zoom_in(w->view); }
static void on_zout(GtkButton *b, Win *w) { (void)b; view_zoom_out(w->view); }
static void on_actual(GtkButton *b, Win *w) { (void)b; view_actual(w->view); }
static void on_left(GtkButton *b, Win *w) { (void)b; turn(w, 3); }
static void on_right(GtkButton *b, Win *w) { (void)b; turn(w, 1); }
static void on_full_btn(GtkButton *b, Win *w) { (void)b; set_fullscreen(w, TRUE); }
static void on_slides_btn(GtkButton *b, Win *w) { (void)b; set_slideshow(w, TRUE); }
static void on_save_btn(GtkButton *b, Win *w) { (void)b; save_rotated(w); }

static void on_fit(GtkToggleButton *b, Win *w)
{
	if (w->syncing)
		return;
	if (gtk_toggle_button_get_active(b))
		view_fit(w->view);
	else
		view_actual(w->view);
}

static void on_side_btn(GtkToggleButton *b, Win *w)
{
	if (w->syncing)
		return;
	settings.sidebar = gtk_toggle_button_get_active(b);
	set_sidebar(w, settings.sidebar);
	settings_save();
}

static void on_info_btn(GtkToggleButton *b, Win *w)
{
	if (w->syncing)
		return;
	settings.info = gtk_toggle_button_get_active(b);
	set_info(w, settings.info);
	settings_save();
}

static void on_scrolled(GtkAdjustment *a, Win *w)
{
	(void)a;
	queue_visible(w);
}

static void on_tree_size(GtkWidget *wd, GdkRectangle *r, Win *w)
{
	(void)wd;
	(void)r;
	queue_visible(w);
}

/* Files dropped on the window take its place. */
static GPtrArray *pictures_for(GPtrArray *files, int *index);

static void set_list(Win *w, GPtrArray *paths, int index)
{
	g_ptr_array_unref(w->paths);
	w->paths = paths;
	g_hash_table_remove_all(w->turns);
	fill_store(w);
	w->index = -1;
	gtk_widget_set_visible(w->side, !w->fullscreen && settings.sidebar && paths->len > 1);
	w->syncing = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_side), gtk_widget_get_visible(w->side));
	w->syncing = FALSE;
	show_index(w, index);
	queue_visible(w);
}

static void on_drop(GtkWidget *wd, GdkDragContext *ctx, int x, int y, GtkSelectionData *sd, guint info, guint time, Win *w)
{
	(void)wd;
	(void)x;
	(void)y;
	(void)info;
	char **uris = gtk_selection_data_get_uris(sd);
	GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
	for (int i = 0; uris && uris[i]; i++)
		g_ptr_array_add(files, g_file_new_for_uri(uris[i]));
	g_strfreev(uris);
	int index = 0;
	GPtrArray *paths = files->len ? pictures_for(files, &index) : NULL;
	if (paths && paths->len)
		set_list(w, paths, index);
	else if (paths)
		g_ptr_array_unref(paths);
	g_ptr_array_unref(files);
	gtk_drag_finish(ctx, paths != NULL, FALSE, time);
}

static void on_destroy(GtkWidget *wd, Win *w)
{
	(void)wd;
	owner_alive(w->id, FALSE);
	g_hash_table_remove(wins, GUINT_TO_POINTER(w->id));
	guint *ids[] = {&w->slide_id, &w->msg_id, &w->hide_id, &w->visible_id, &w->test_id, &w->refit_id};
	for (guint i = 0; i < G_N_ELEMENTS(ids); i++)
		if (*ids[i])
			g_source_remove(*ids[i]);
	if (w->full_cancel)
		g_cancellable_cancel(w->full_cancel);
	g_clear_object(&w->full_cancel);
	if (w->im) {
		gtk_container_remove(GTK_CONTAINER(w->mk_revealer), imgmarkup_bar(w->im));
		gtk_container_remove(GTK_CONTAINER(w->center), imgmarkup_canvas(w->im));
		imgmarkup_free(w->im);
	}
	g_ptr_array_unref(w->paths);
	g_hash_table_unref(w->rows);
	g_hash_table_unref(w->turns);
	g_object_unref(w->store);
	g_strfreev(w->test);
	g_free(w);
}

static int screen_box(GtkWidget *wd)
{
	GdkDisplay *d = gtk_widget_get_display(wd);
	GdkMonitor *m = gdk_display_get_primary_monitor(d);
	if (!m)
		m = gdk_display_get_monitor(d, 0);
	GdkRectangle r = {0, 0, 1024, 768};
	if (m)
		gdk_monitor_get_geometry(m, &r);
	return MAX(640, MAX(r.width, r.height));
}

static Win *win_new(GPtrArray *paths, int index)
{
	Win *w = g_new0(Win, 1);
	w->id = next_id++;
	if (!wins)
		wins = g_hash_table_new(NULL, NULL);
	g_hash_table_insert(wins, GUINT_TO_POINTER(w->id), w);
	owner_alive(w->id, TRUE);
	w->paths = g_ptr_array_new_with_free_func(g_free);
	w->rows = g_hash_table_new(g_str_hash, g_str_equal);
	w->turns = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	w->store = gtk_list_store_new(N_COLS, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_INT);

	GtkWidget *win = gtk_application_window_new(pics_app);
	w->win = GTK_WINDOW(win);
	add_class(win, "g4-pictures");
	gtk_window_set_icon_name(w->win, "g4-pictures");
	gtk_window_set_title(w->win, "Pictures");
	w->box = screen_box(win);
	GdkRectangle wa = {0, 0, 1024, 740};
	GdkMonitor *mon = gdk_display_get_primary_monitor(gtk_widget_get_display(win));
	if (mon)
		gdk_monitor_get_workarea(mon, &wa);
	/* Clear of the Dock along the bottom of a 1024 x 768 screen. */
	gtk_window_set_default_size(w->win, MIN(940, wa.width * 88 / 100), MIN(720, wa.height * 80 / 100));
	g_signal_connect(win, "destroy", G_CALLBACK(on_destroy), w);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), w);
	g_signal_connect(win, "window-state-event", G_CALLBACK(on_state), w);
	static const GtkTargetEntry uri_target[] = {{"text/uri-list", 0, 0}};
	gtk_drag_dest_set(win, GTK_DEST_DEFAULT_ALL, uri_target, 1, GDK_ACTION_COPY);
	g_signal_connect(win, "drag-data-received", G_CALLBACK(on_drop), w);

	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), v);

	/* Toolbar */
	GtkWidget *tb = w->toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	add_class(tb, "toolbar");
	gtk_box_pack_start(GTK_BOX(v), tb, FALSE, FALSE, 0);
	w->b_side = tool_button("sidebar-show-symbolic", "Thumbnails (F9)", TRUE);
	g_signal_connect(w->b_side, "toggled", G_CALLBACK(on_side_btn), w);
	gtk_box_pack_start(GTK_BOX(tb), w->b_side, FALSE, FALSE, 0);
	w->b_prev = tool_button("go-previous-symbolic", "Previous (Left arrow)", FALSE);
	w->b_next = tool_button("go-next-symbolic", "Next (Right arrow or Space)", FALSE);
	g_signal_connect(w->b_prev, "clicked", G_CALLBACK(on_prev), w);
	g_signal_connect(w->b_next, "clicked", G_CALLBACK(on_next), w);
	gtk_box_pack_start(GTK_BOX(tb), linked(w->b_prev, w->b_next), FALSE, FALSE, 0);
	w->b_zout = tool_button("zoom-out-symbolic", "Zoom Out (Cmd-minus)", FALSE);
	w->b_zin = tool_button("zoom-in-symbolic", "Zoom In (Cmd-plus)", FALSE);
	g_signal_connect(w->b_zout, "clicked", G_CALLBACK(on_zout), w);
	g_signal_connect(w->b_zin, "clicked", G_CALLBACK(on_zin), w);
	gtk_box_pack_start(GTK_BOX(tb), linked(w->b_zout, w->b_zin), FALSE, FALSE, 0);
	w->b_fit = tool_button("zoom-fit-best-symbolic", "Fit in Window (Cmd-9)", TRUE);
	w->b_actual = tool_button("zoom-original-symbolic", "Actual Size (Cmd-0)", FALSE);
	g_signal_connect(w->b_fit, "toggled", G_CALLBACK(on_fit), w);
	g_signal_connect(w->b_actual, "clicked", G_CALLBACK(on_actual), w);
	gtk_box_pack_start(GTK_BOX(tb), linked(w->b_fit, w->b_actual), FALSE, FALSE, 0);
	GtkWidget *bl = tool_button("object-rotate-left-symbolic", "Rotate Left (Cmd-L)", FALSE);
	GtkWidget *br = tool_button("object-rotate-right-symbolic", "Rotate Right (Cmd-R)", FALSE);
	g_signal_connect(bl, "clicked", G_CALLBACK(on_left), w);
	g_signal_connect(br, "clicked", G_CALLBACK(on_right), w);
	gtk_box_pack_start(GTK_BOX(tb), linked(bl, br), FALSE, FALSE, 0);

	w->b_menu = tool_button("open-menu-symbolic", "Share, Open With, Trash…", FALSE);
	g_signal_connect(w->b_menu, "clicked", G_CALLBACK(on_menu_button), w);
	gtk_box_pack_end(GTK_BOX(tb), w->b_menu, FALSE, FALSE, 0);
	w->b_markup = gtk_toggle_button_new();
	GtkWidget *mg = gtk_drawing_area_new();
	gtk_widget_set_size_request(mg, 16, 16);
	g_signal_connect(mg, "draw", G_CALLBACK(draw_markup_glyph), NULL);
	gtk_container_add(GTK_CONTAINER(w->b_markup), mg);
	gtk_widget_set_tooltip_text(w->b_markup, "Markup: draw, write and sign on it, crop, turn and size it (Cmd-Shift-A)");
	gtk_widget_set_focus_on_click(w->b_markup, FALSE);
	gtk_widget_set_valign(w->b_markup, GTK_ALIGN_CENTER);
	g_signal_connect(w->b_markup, "toggled", G_CALLBACK(on_markup_btn), w);
	gtk_box_pack_end(GTK_BOX(tb), w->b_markup, FALSE, FALSE, 0);
	w->b_info = tool_button("info", "Info (Cmd-I)", TRUE);
	g_signal_connect(w->b_info, "toggled", G_CALLBACK(on_info_btn), w);
	gtk_box_pack_end(GTK_BOX(tb), w->b_info, FALSE, FALSE, 0);
	GtkWidget *bfull = tool_button("view-fullscreen-symbolic", "Full Screen (F)", FALSE);
	GtkWidget *bslides = tool_button("media-playback-start-symbolic", "Slideshow (F5)", FALSE);
	g_signal_connect(bfull, "clicked", G_CALLBACK(on_full_btn), w);
	g_signal_connect(bslides, "clicked", G_CALLBACK(on_slides_btn), w);
	gtk_box_pack_end(GTK_BOX(tb), linked(bslides, bfull), FALSE, FALSE, 0);

	/* Markup's bar, under the toolbar while Markup is on. */
	w->mk_revealer = gtk_revealer_new();
	gtk_revealer_set_transition_type(GTK_REVEALER(w->mk_revealer), GTK_REVEALER_TRANSITION_TYPE_NONE);
	add_class(w->mk_revealer, "g4-markup");
	gtk_box_pack_start(GTK_BOX(v), w->mk_revealer, FALSE, FALSE, 0);

	/* The note while a picture is shown rotated */
	w->bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	add_class(w->bar, "note");
	w->bar_label = gtk_label_new("This picture is shown rotated. The file itself hasn't changed.");
	gtk_label_set_ellipsize(GTK_LABEL(w->bar_label), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(w->bar), w->bar_label, FALSE, FALSE, 0);
	GtkWidget *save = gtk_button_new_with_label("Save Rotated Copy…");
	gtk_widget_set_focus_on_click(save, FALSE);
	g_signal_connect(save, "clicked", G_CALLBACK(on_save_btn), w);
	gtk_box_pack_end(GTK_BOX(w->bar), save, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), w->bar, FALSE, FALSE, 0);

	/* Thumbnails | picture | Info */
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(v), h, TRUE, TRUE, 0);
	w->side = gtk_scrolled_window_new(NULL, NULL);
	add_class(w->side, "sidebar");
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(w->side), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(w->side, THUMB_W + 40, -1);
	w->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(w->store));
	gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(w->tree), FALSE);
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(w->tree), FALSE);
	GtkCellArea *area = gtk_cell_area_box_new();
	gtk_orientable_set_orientation(GTK_ORIENTABLE(area), GTK_ORIENTATION_VERTICAL);
	GtkTreeViewColumn *col = gtk_tree_view_column_new_with_area(area);
	gtk_tree_view_column_set_sizing(col, GTK_TREE_VIEW_COLUMN_FIXED);
	gtk_tree_view_column_set_fixed_width(col, THUMB_W + 24);
	GtkCellRenderer *pr = gtk_cell_renderer_pixbuf_new();
	gtk_cell_renderer_set_fixed_size(pr, THUMB_W + 8, THUMB_H + 10);
	gtk_tree_view_column_pack_start(col, pr, FALSE);
	gtk_tree_view_column_add_attribute(col, pr, "pixbuf", COL_THUMB);
	GtkCellRenderer *tr = gtk_cell_renderer_text_new();
	g_object_set(tr, "ellipsize", PANGO_ELLIPSIZE_MIDDLE, "xalign", .5, "alignment", PANGO_ALIGN_CENTER,
		     "scale", .85, "ypad", 0, NULL);
	gtk_cell_renderer_text_set_fixed_height_from_font(GTK_CELL_RENDERER_TEXT(tr), 1);
	gtk_tree_view_column_pack_start(col, tr, FALSE);
	gtk_tree_view_column_add_attribute(col, tr, "text", COL_NAME);
	gtk_tree_view_append_column(GTK_TREE_VIEW(w->tree), col);
	gtk_tree_view_set_fixed_height_mode(GTK_TREE_VIEW(w->tree), TRUE);
	g_signal_connect(w->tree, "cursor-changed", G_CALLBACK(on_cursor), w);
	g_signal_connect(w->tree, "size-allocate", G_CALLBACK(on_tree_size), w);
	g_signal_connect(w->tree, "map", G_CALLBACK(on_tree_map), w);
	g_signal_connect(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(w->side)), "value-changed", G_CALLBACK(on_scrolled), w);
	gtk_container_add(GTK_CONTAINER(w->side), w->tree);
	gtk_box_pack_start(GTK_BOX(h), w->side, FALSE, FALSE, 0);

	w->view = view_new(on_view, w);
	w->center = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(w->center), view_widget(w->view), "picture");
	gtk_box_pack_start(GTK_BOX(h), w->center, TRUE, TRUE, 0);

	w->info = gtk_scrolled_window_new(NULL, NULL);
	add_class(w->info, "info");
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(w->info), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(w->info, 232, -1);
	w->info_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_add(GTK_CONTAINER(w->info), w->info_box);
	gtk_box_pack_end(GTK_BOX(h), w->info, FALSE, FALSE, 0);

	/* Status */
	w->status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	add_class(w->status, "status");
	w->status_label = gtk_label_new("");
	gtk_label_set_ellipsize(GTK_LABEL(w->status_label), PANGO_ELLIPSIZE_END);
	gtk_box_set_center_widget(GTK_BOX(w->status), w->status_label);
	gtk_box_pack_start(GTK_BOX(v), w->status, FALSE, FALSE, 0);

	gtk_widget_show_all(v);
	gtk_widget_hide(w->bar);
	gtk_widget_set_visible(w->info, settings.info);
	w->syncing = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->b_info), settings.info);
	w->syncing = FALSE;
	gtk_widget_grab_focus(view_widget(w->view));
	win_actions_add(w);
	set_list(w, paths, index);
	return w;
}

/* ---- Opening ---- */

typedef struct {
	char *key, *path;
} Sorted;

static int by_key(const void *a, const void *b)
{
	return strcmp(((const Sorted *)a)->key, ((const Sorted *)b)->key);
}

/* The pictures in DIR, in name order (as Files sorts them: "2" before "10"). */
static GPtrArray *folder_pictures(GFile *dir)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	GFileEnumerator *en = g_file_enumerate_children(dir, "standard::name,standard::type", G_FILE_QUERY_INFO_NONE, NULL, NULL);
	if (!en)
		return out;
	GArray *items = g_array_new(FALSE, FALSE, sizeof(Sorted));
	GFileInfo *fi;
	while ((fi = g_file_enumerator_next_file(en, NULL, NULL))) {
		const char *name = g_file_info_get_name(fi);
		if (name[0] != '.' && g_file_info_get_file_type(fi) == G_FILE_TYPE_REGULAR && is_picture_name(name)) {
			g_autofree char *shown = g_filename_display_name(name);
			g_autofree char *folded = g_utf8_casefold(shown, -1);
			Sorted s = {g_utf8_collate_key_for_filename(folded, -1), g_build_filename(g_file_peek_path(dir), name, NULL)};
			g_array_append_val(items, s);
		}
		g_object_unref(fi);
	}
	g_object_unref(en);
	qsort(items->data, items->len, sizeof(Sorted), by_key);
	for (guint i = 0; i < items->len; i++) {
		Sorted *s = &g_array_index(items, Sorted, i);
		g_ptr_array_add(out, s->path);
		g_free(s->key);
	}
	g_array_free(items, TRUE);
	return out;
}

/* What a window shows for FILES, and which to show first. */
static GPtrArray *pictures_for(GPtrArray *files, int *index)
{
	*index = 0;
	if (files->len == 1) {
		GFile *f = files->pdata[0];
		if (!g_file_peek_path(f))
			return NULL;
		if (g_file_query_file_type(f, 0, NULL) == G_FILE_TYPE_DIRECTORY)
			return folder_pictures(f);
		g_autoptr(GFile) dir = g_file_get_parent(f);
		GPtrArray *paths = dir ? folder_pictures(dir) : g_ptr_array_new_with_free_func(g_free);
		const char *want = g_file_peek_path(f);
		for (guint i = 0; i < paths->len; i++)
			if (!strcmp(paths->pdata[i], want)) {
				*index = i;
				return paths;
			}
		/* Not a name it knows as a picture's (or hidden): show it all the same. */
		g_ptr_array_insert(paths, 0, g_strdup(want));
		return paths;
	}
	GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
	for (guint i = 0; i < files->len; i++) {
		const char *p = g_file_peek_path(files->pdata[i]);
		if (p && g_file_test(p, G_FILE_TEST_IS_REGULAR))
			g_ptr_array_add(paths, g_strdup(p));
	}
	return paths;
}

/* ---- PDFs: the module, loaded the first time one is opened ---- */

gboolean is_pdf(const char *path)
{
	if (!path)
		return FALSE;
	g_autofree char *low = g_ascii_strdown(path, -1);
	return g_str_has_suffix(low, ".pdf");
}

static const PdfModule *loaded;

const PdfModule *pdf_module(GError **error)
{
	if (loaded)
		return loaded;
	const char *file = g_getenv("G4_PICTURES_PDF_MODULE");
	GModule *m = g_module_open(file && *file ? file : PDF_MODULE_PATH, G_MODULE_BIND_LAZY | G_MODULE_BIND_LOCAL);
	gpointer entry = NULL;
	if (!m || !g_module_symbol(m, PDF_MODULE_ENTRY, &entry) || !entry) {
		g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_NOENT, "Pictures’ PDF part couldn’t be loaded: %s", g_module_error());
		if (m)
			g_module_close(m);
		return NULL;
	}
	const PdfModule *mod = ((PdfModuleEntry)entry)();
	if (!mod || mod->api != PDF_MODULE_API) {
		g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "Pictures’ PDF part is from another version.");
		g_module_close(m);
		return NULL;
	}
	g_module_make_resident(m);
	loaded = mod;
	if (g_getenv("G4_PICTURES_TIMING"))
		g_printerr("g4-pictures: PDF part loaded %.0f ms after starting\n", (g_get_monotonic_time() - pics_started) / 1000.0);
	return loaded;
}

static void open_pdf(const char *path, gboolean markup)
{
	GError *e = NULL;
	const PdfModule *mod = pdf_module(&e);
	if (!mod || !mod->open(pics_app, path, markup, &e)) {
		error_dialog(NULL, "The PDF can’t be opened.", e ? e->message : NULL);
		g_clear_error(&e);
	}
}

void pics_open(GPtrArray *files, gboolean fullscreen, gboolean slides, gboolean markup)
{
	if (!files->len) {
		pics_open_dialog(NULL);
		return;
	}
	/* PDFs open in windows of their own, as Preview's. */
	GPtrArray *rest = g_ptr_array_new_with_free_func(g_object_unref);
	for (guint i = 0; i < files->len; i++) {
		const char *p = g_file_peek_path(files->pdata[i]);
		if (p && is_pdf(p) && g_file_test(p, G_FILE_TEST_IS_REGULAR))
			open_pdf(p, markup);
		else
			g_ptr_array_add(rest, g_object_ref(files->pdata[i]));
	}
	if (!rest->len) {
		g_ptr_array_unref(rest);
		return;
	}
	files = rest;
	/* Already open, on its own: bring that window forward. */
	if (files->len == 1 && wins) {
		const char *want = g_file_peek_path(files->pdata[0]);
		GHashTableIter it;
		gpointer k, val;
		g_hash_table_iter_init(&it, wins);
		while (want && g_hash_table_iter_next(&it, &k, &val)) {
			Win *o = val;
			if (!g_strcmp0(cur_path(o), want) && !fullscreen && !slides) {
				gtk_window_present(o->win);
				return;
			}
		}
	}
	int index = 0;
	GPtrArray *paths = pictures_for(files, &index);
	if (!paths)
		paths = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_unref(rest);
	Win *w = win_new(paths, index);
	gtk_window_present(w->win);
	if (markup)
		set_markup(w, TRUE);
	else if (slides)
		set_slideshow(w, TRUE);
	else if (fullscreen)
		set_fullscreen(w, TRUE);
}

static void on_open_response(GtkDialog *d, int response, gpointer data)
{
	(void)data;
	if (response == GTK_RESPONSE_ACCEPT) {
		GSList *list = gtk_file_chooser_get_files(GTK_FILE_CHOOSER(d));
		GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
		for (GSList *l = list; l; l = l->next)
			g_ptr_array_add(files, l->data);
		g_slist_free(list);
		gtk_widget_destroy(GTK_WIDGET(d));
		if (files->len)
			pics_open(files, FALSE, FALSE, FALSE);
		g_ptr_array_unref(files);
	} else {
		gtk_widget_destroy(GTK_WIDGET(d));
	}
	g_application_release(G_APPLICATION(pics_app));
}

void pics_open_dialog(GtkWindow *parent)
{
	GtkWidget *d = gtk_file_chooser_dialog_new("Open", parent, GTK_FILE_CHOOSER_ACTION_OPEN,
						   "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
	gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(d), TRUE);
	GtkFileFilter *f = gtk_file_filter_new();
	gtk_file_filter_set_name(f, "Pictures and PDFs");
	gtk_file_filter_add_pixbuf_formats(f);
	gtk_file_filter_add_mime_type(f, "application/pdf");
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), f);
	GtkFileFilter *all = gtk_file_filter_new();
	gtk_file_filter_set_name(all, "All Files");
	gtk_file_filter_add_pattern(all, "*");
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), all);
	const char *pics = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
	if (!parent && pics && g_file_test(pics, G_FILE_TEST_IS_DIR))
		gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), pics);
	/* Keep Pictures running while it is open, even with no windows. */
	g_application_hold(G_APPLICATION(pics_app));
	g_signal_connect(d, "response", G_CALLBACK(on_open_response), NULL);
	gtk_window_present(GTK_WINDOW(d));
}

gboolean pics_has_windows(void)
{
	return (wins && g_hash_table_size(wins) > 0) || (loaded && loaded->has_windows());
}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win. */
static void g4_colour_fallback(void)
{
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		gboolean have = g_file_test(f, G_FILE_TEST_EXISTS);
		if (have) {
			GtkCssProvider *p = gtk_css_provider_new();
			if (gtk_css_provider_load_from_path(p, f, NULL))
				gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
									  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
			g_object_unref(p);
		}
		g_free(f);
		if (have)
			return;
	}
}

/* ---- Look ---- */

/* (in the theme's colours, g4_*: Light and Dark both) */
static const char CSS[] =
	"window.g4-pictures { background: @g4_window; }"
	".g4-pictures label, .g4-pictures button, .g4-pictures treeview { font-family: Inter; font-size: 13px; color: @g4_text; }"
	".g4-pictures .toolbar { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-bottom: 1px solid @g4_toolbar_line; padding: 6px 10px 7px; }"
	".g4-pictures .toolbar button { min-height: 22px; min-width: 26px; padding: 0 7px; border-radius: 5px; border: 1px solid @g4_border;"
	"  background-image: linear-gradient(@g4_control, shade(@g4_control, 0.95)); box-shadow: 0 1px @g4_shadow; color: mix(@g4_text_secondary, @g4_text, 0.3); outline: none; }"
	".g4-pictures .toolbar button image { color: mix(@g4_text_secondary, @g4_text, 0.3); }"
	".g4-pictures .toolbar button:hover { background-image: linear-gradient(@g4_control_hover, shade(@g4_control_hover, 0.95)); }"
	".g4-pictures .toolbar button:active, .g4-pictures .toolbar button:checked { background-image: linear-gradient(shade(@g4_control_active, 0.95), @g4_control_active); color: @g4_text; }"
	".g4-pictures .toolbar button:disabled { background-image: linear-gradient(@g4_control_disabled, @g4_control_disabled); }"
	".g4-pictures .toolbar button:disabled image { color: @g4_text_disabled; }"
	".g4-pictures .toolbar .linked button { border-radius: 0; border-right-width: 0; }"
	".g4-pictures .toolbar .linked button:first-child { border-radius: 5px 0 0 5px; }"
	".g4-pictures .toolbar .linked button:last-child { border-radius: 0 5px 5px 0; border-right-width: 1px; }"
	".g4-pictures .note { background: @g4_warning_bg; border-bottom: 1px solid alpha(#f7821b, 0.4); padding: 3px 10px; }"
	".g4-pictures .note label { font-size: 12px; color: @g4_text; }"
	".g4-pictures .note button { min-height: 20px; padding: 0 8px; border-radius: 5px; border: 1px solid @g4_border;"
	"  background-image: linear-gradient(@g4_control, shade(@g4_control, 0.95)); box-shadow: none; font-size: 12px; }"
	".g4-pictures .sidebar, .g4-pictures .sidebar treeview { background-color: @g4_sidebar; }"
	".g4-pictures .sidebar { border-right: 1px solid @g4_separator; }"
	".g4-pictures .sidebar treeview.view { padding: 2px 0; }"
	".g4-pictures .sidebar treeview.view:selected { background-color: @g4_accent; color: #ffffff; border-radius: 6px; }"
	".g4-pictures .sidebar treeview.view:selected:backdrop { background-color: @g4_unfocused_selection; color: @g4_text; }"
	".g4-pictures .info { background: mix(@g4_window, @g4_content, 0.4); border-left: 1px solid @g4_separator; }"
	".g4-pictures .info > viewport > box { padding: 14px 14px; }"
	".g4-pictures .info .name { font-weight: 600; font-size: 14px; }"
	".g4-pictures .info .section { font-weight: 600; font-size: 12px; color: @g4_text_secondary; margin-top: 8px; }"
	".g4-pictures .info label { font-size: 12px; }"
	".g4-pictures .info .key { color: @g4_text_secondary; }"
	".g4-pictures .status { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-top: 1px solid @g4_toolbar_line; min-height: 22px; padding: 0 10px; }"
	".g4-pictures .status label { font-size: 12px; color: @g4_text_secondary; }"
	".g4-pictures .markup-bar { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-bottom: 1px solid @g4_toolbar_line; padding: 4px 10px; }"
	".g4-pictures .markup-bar button { min-height: 22px; min-width: 24px; padding: 0 6px; }"
	".g4-pictures .markup-bar button.more { min-width: 12px; padding: 0 2px; }"
	".g4-pictures .markup-bar button.suggested-action { padding: 0 12px; color: #ffffff; }"
	".g4-pictures .markup-bar button.suggested-action label { color: #ffffff; }";

/* ---- The menu bar's menus (g4menu.h): each item an action of the window's (win.*); a PDF's window has
 * its own of the same names (pdfwin.c), and what one hasn't is dimmed there ---- */

#define WIN_ACTION(name, ...) \
	static void a_##name(GSimpleAction *a, GVariant *v, gpointer data) { (void)a; (void)v; Win *w = data; __VA_ARGS__; }
WIN_ACTION(close, gtk_widget_destroy(GTK_WIDGET(w->win)))
WIN_ACTION(save, save_rotated(w))
WIN_ACTION(copy, copy_picture(w))
WIN_ACTION(trash, move_to_trash(w))
WIN_ACTION(actual, view_actual(w->view))
WIN_ACTION(fit, view_fit(w->view))
WIN_ACTION(zoom_in, view_zoom_in(w->view))
WIN_ACTION(zoom_out, view_zoom_out(w->view))
WIN_ACTION(previous, go(w, -1); slide_restart(w))
WIN_ACTION(next, go(w, 1); slide_restart(w))
WIN_ACTION(first, show_index(w, 0))
WIN_ACTION(last, show_index(w, (int)w->paths->len - 1))
WIN_ACTION(rotate_left, turn(w, 3))
WIN_ACTION(rotate_right, turn(w, 1))
WIN_ACTION(slideshow, set_slideshow(w, !w->slideshow))
WIN_ACTION(fullscreen, set_fullscreen(w, !w->fullscreen))
WIN_ACTION(markup, set_markup(w, w->im == NULL))
WIN_ACTION(sidebar, settings.sidebar = !gtk_widget_get_visible(w->side); set_sidebar(w, settings.sidebar); settings_save())
WIN_ACTION(inspector, settings.info = !gtk_widget_get_visible(w->info); set_info(w, settings.info); settings_save())

static const GActionEntry win_actions[] = {
	{"close", a_close, NULL, NULL, NULL, {0}},
	{"save", a_save, NULL, NULL, NULL, {0}}, {"copy", a_copy, NULL, NULL, NULL, {0}},
	{"trash", a_trash, NULL, NULL, NULL, {0}},
	{"actual-size", a_actual, NULL, NULL, NULL, {0}}, {"zoom-to-fit", a_fit, NULL, NULL, NULL, {0}},
	{"zoom-in", a_zoom_in, NULL, NULL, NULL, {0}}, {"zoom-out", a_zoom_out, NULL, NULL, NULL, {0}},
	{"previous", a_previous, NULL, NULL, NULL, {0}}, {"next", a_next, NULL, NULL, NULL, {0}},
	{"first", a_first, NULL, NULL, NULL, {0}}, {"last", a_last, NULL, NULL, NULL, {0}},
	{"rotate-left", a_rotate_left, NULL, NULL, NULL, {0}}, {"rotate-right", a_rotate_right, NULL, NULL, NULL, {0}},
	{"slideshow", NULL, NULL, "false", a_slideshow, {0}}, {"fullscreen", NULL, NULL, "false", a_fullscreen, {0}},
	{"markup", NULL, NULL, "false", a_markup, {0}}, {"sidebar", NULL, NULL, "false", a_sidebar, {0}},
	{"inspector", NULL, NULL, "false", a_inspector, {0}},
};

static const G4Menu menu[] = {
	{"Pictures", NULL, NULL},
	{"Hide Pictures", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Pictures", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"Open…", "app.open", "<Primary>o"}, {"-", NULL, NULL}, {"Close", "win.close", "<Primary>w"},
	{"Save", "win.save", "<Primary>s"}, {"-", NULL, NULL}, {"Print…", "win.print", "<Primary>p"},
	{"Edit", NULL, NULL},
	{"Undo", "win.undo", "<Primary>z"}, {"-", NULL, NULL}, {"Copy", "win.copy", "<Primary>c"},
	{"-", NULL, NULL}, {"Move to Trash", "win.trash", "<Primary>BackSpace"}, {"-", NULL, NULL},
	{"{Find", NULL, NULL},
	{"Find…", "win.find", "<Primary>f"}, {"Find Next", "win.find-next", "<Primary>g"},
	{"Find Previous", "win.find-previous", "<Primary><Shift>g"},
	{"}", NULL, NULL},
	{"View", NULL, NULL},
	{"Sidebar", "win.sidebar", "F9"}, {"-", NULL, NULL},
	{"Actual Size", "win.actual-size", "<Primary>0"}, {"Zoom to Fit", "win.zoom-to-fit", "<Primary>9"},
	{"Zoom to Width", "win.zoom-to-width", "<Primary>8"}, {"Zoom In", "win.zoom-in", "<Primary>plus"},
	{"Zoom Out", "win.zoom-out", "<Primary>minus"}, {"-", NULL, NULL},
	{"Slideshow", "win.slideshow", "F5"}, {"Full Screen", "win.fullscreen", "<Primary><Shift>f"},
	{"Go", NULL, NULL},
	{"Previous", "win.previous", "Left"}, {"Next", "win.next", "Right"}, {"-", NULL, NULL},
	{"First", "win.first", "Home"}, {"Last", "win.last", "End"},
	{"Tools", NULL, NULL},
	{"Show Inspector", "win.inspector", "<Primary>i"}, {"-", NULL, NULL},
	{"Rotate Left", "win.rotate-left", "<Primary>l"}, {"Rotate Right", "win.rotate-right", "<Primary>r"},
	{"-", NULL, NULL}, {"Show Markup Toolbar", "win.markup", "<Primary><Shift>a"},
};

static void win_actions_add(Win *w)
{
	g_action_map_add_action_entries(G_ACTION_MAP(w->win), win_actions, G_N_ELEMENTS(win_actions), w);
	/* (the ticks follow the toolbar's buttons, which the keys and clicks keep in step) */
	g_signal_connect_swapped(w->b_side, "toggled", G_CALLBACK(win_menus), w);
	g_signal_connect_swapped(w->b_info, "toggled", G_CALLBACK(win_menus), w);
	g_signal_connect_swapped(w->b_markup, "toggled", G_CALLBACK(win_menus), w);
	win_menus(w);
}

/* File > Open…: Pictures' own (a PDF's window as well), over the window in front */
static void a_app_open(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a; (void)v; (void)u;
	pics_open_dialog(gtk_application_get_active_window(pics_app));
}

/* The menus' ticks, as the window is */
static void win_menus(Win *w)
{
	GActionMap *m = G_ACTION_MAP(w->win);
	const struct { const char *name; gboolean on; } now[] = {
		{"sidebar", w->side && gtk_widget_get_visible(w->side)}, {"inspector", w->info && gtk_widget_get_visible(w->info)},
		{"markup", w->im != NULL}, {"slideshow", w->slideshow}, {"fullscreen", w->fullscreen},
	};
	for (guint i = 0; i < G_N_ELEMENTS(now); i++) {
		GAction *a = g_action_map_lookup_action(m, now[i].name);
		if (a)
			g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(now[i].on));
	}
}

void pics_startup(void)
{
	static const GActionEntry app_actions[] = {{"open", a_app_open, NULL, NULL, NULL, {0}}};
	g_action_map_add_action_entries(G_ACTION_MAP(pics_app), app_actions, G_N_ELEMENTS(app_actions), NULL);
	g4_menus_set(pics_app, menu, G_N_ELEMENTS(menu));
	thumbs_init(on_thumb);
	g4_colour_fallback();
	css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}
