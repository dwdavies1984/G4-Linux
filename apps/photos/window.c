/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Photos' window, laid out as the Mac's: a toolbar (back, the zoom, Years Months Days
 * All Photos, Info, Share, the heart, Rotate, Search), the sidebar (Library: Photos,
 * Favourites, Imports, Recently Deleted; any camera's card; Albums), and the grid, or one
 * photo, or Import, in the rest.
 */
#include "photos.h"
#include "db.h"
#include "g4menu.h"
#include "g4glass.h"
#include "g4frame.h"
#include "g4print.h"

#include <glib/gstdio.h>
#include <string.h>
#include <time.h>

GtkApplication *app;
GtkWidget *main_window;
gint64 timing_from;
PSettings pset;

typedef enum { S_LIBRARY, S_FAVOURITES, S_IMPORTS, S_DELETED, S_ALBUM, S_CARD, S_SEARCH } Source;

static GtkWidget *stack, *side_list, *status_label, *status_bar, *back_btn, *zoom, *views_box, *title_label,
	*info_btn, *share_btn, *fav_btn, *rot_btn, *search, *empty_label;
static GtkWidget *view_btn[4];
static Grid *grid;
static GPtrArray *library;     /* every photo, oldest first (owns them) */
static GHashTable *by_id;
static GPtrArray *shown;       /* what the grid shows (borrowed, or owned: Recently Deleted's) */
static GPtrArray *imports;
static Source source = S_LIBRARY;
static gint64 album_id;
static char *album_name;
static char *card;
static gboolean setting, first_load = TRUE, dark;

static void show_source(void);
static void rebuild_sidebar(void);

/* ---- Colours ---- */

void theme_rgb(const char *name, double c[3])
{
	GdkRGBA v = {0.5, 0.5, 0.5, 1};
	if (main_window)
		gtk_style_context_lookup_color(gtk_widget_get_style_context(main_window), name, &v);
	c[0] = v.red;
	c[1] = v.green;
	c[2] = v.blue;
}

gboolean window_dark(void)
{
	return dark;
}

static void update_dark(void)
{
	double bg[3];
	theme_rgb("theme_base_color", bg);
	dark = 0.299 * bg[0] + 0.587 * bg[1] + 0.114 * bg[2] < 0.5;
}

/* ---- Settings ---- */

static char *settings_file(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "photos.ini", NULL);
}

void pset_load(void)
{
	pset = (PSettings){960, 640, G_ALL, 0.55, 0.45, TRUE};
	g_autofree char *f = settings_file();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
		return;
	int w = g_key_file_get_integer(k, "Photos", "width", NULL), h = g_key_file_get_integer(k, "Photos", "height", NULL);
	if (w >= 500 && h >= 360) {
		pset.width = w;
		pset.height = h;
	}
	g_autofree char *v = g_key_file_get_string(k, "Photos", "view", NULL);
	static const char *const names[] = {"years", "months", "days", "all"};
	for (int i = 0; v && i < 4; i++)
		if (!strcmp(v, names[i]))
			pset.view = i;
	if (g_key_file_has_key(k, "Photos", "zoom-all", NULL))
		pset.zoom_all = CLAMP(g_key_file_get_double(k, "Photos", "zoom-all", NULL), 0, 1);
	if (g_key_file_has_key(k, "Photos", "zoom-days", NULL))
		pset.zoom_days = CLAMP(g_key_file_get_double(k, "Photos", "zoom-days", NULL), 0, 1);
}

void pset_save(void)
{
	g_autofree char *f = settings_file();
	g_autofree char *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_autoptr(GKeyFile) k = g_key_file_new();
	static const char *const names[] = {"years", "months", "days", "all"};
	g_key_file_set_integer(k, "Photos", "width", pset.width);
	g_key_file_set_integer(k, "Photos", "height", pset.height);
	g_key_file_set_string(k, "Photos", "view", names[CLAMP(pset.view, 0, 3)]);
	g_key_file_set_double(k, "Photos", "zoom-all", pset.zoom_all);
	g_key_file_set_double(k, "Photos", "zoom-days", pset.zoom_days);
	g_key_file_save_to_file(k, f, NULL);
}

/* ---- The library ---- */

GPtrArray *window_library(void)
{
	return library;
}

Photo *library_find(gint64 id)
{
	return by_id ? g_hash_table_lookup(by_id, &id) : NULL;
}

static void load_library(void)
{
	GPtrArray *old = library;
	gint64 t0 = g_get_monotonic_time();
	library = db_library();
	if (timing_from)
		g_printerr("g4-photos: the library of %u read in %d ms (%d ms after starting)\n", library->len,
			   (int)((g_get_monotonic_time() - t0) / 1000), (int)((g_get_monotonic_time() - timing_from) / 1000));
	if (by_id)
		g_hash_table_destroy(by_id);
	by_id = g_hash_table_new(g_int64_hash, g_int64_equal);
	for (guint i = 0; i < library->len; i++) {
		Photo *p = library->pdata[i];
		g_hash_table_insert(by_id, &p->id, p);
	}
	if (imports)
		g_ptr_array_unref(imports);
	imports = db_imports();
	/* (the old photos live on while the viewer or a borrowed list holds them) */
	if (old)
		g_ptr_array_unref(old);
}

void window_progress(int done, int total)
{
	if (!status_label)
		return;
	gboolean on = total > 0;
	gtk_widget_set_visible(status_label, on);
	gtk_widget_set_visible(status_bar, on);
	if (on) {
		g_autofree char *t = g_strdup_printf("Adding photos: %d of %d", done, total);
		gtk_label_set_text(GTK_LABEL(status_label), t);
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(status_bar), (double)done / total);
	}
}

void window_library_changed(void)
{
	/* Keep the place: at the end (the newest) if it was there, else the photo at the
	 * top of the view, found again by its row. */
	gboolean at_end = grid_at_end(grid) || first_load;
	const Photo *top = grid_top_photo(grid);
	gint64 top_id = top ? top->id : 0;
	load_library();
	show_source();
	if (at_end && (source == S_LIBRARY || source == S_IMPORTS))
		grid_scroll_to_end(grid);
	else if (top_id && library_find(top_id))
		grid_scroll_to_photo_top(grid, library_find(top_id));
	if (!scan_running())
		thumbs_background(library);
}

/* ---- What the grid shows ---- */

/* A list of some of the library's photos: each held, so they outlive a reload of the
 * library while the list's still in use (the viewer's, a turn's...). */
static GPtrArray *borrow(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)photo_free);
}

static void hold(GPtrArray *a, Photo *p)
{
	g_ptr_array_add(a, photo_ref(p));
}

static int by_import(gconstpointer a, gconstpointer b)
{
	const Photo *x = *(Photo *const *)a, *y = *(Photo *const *)b;
	if (x->import_id != y->import_id)
		return (x->import_id > y->import_id) - (x->import_id < y->import_id);
	return (x->taken > y->taken) - (x->taken < y->taken);
}

static char *range_words(GPtrArray *a)
{
	if (!a->len)
		return NULL;
	static const char *const M[] = {"January", "February", "March", "April", "May", "June", "July", "August",
					"September", "October", "November", "December"};
	gint64 lo = G_MAXINT64, hi = G_MININT64;
	for (guint i = 0; i < a->len; i++) {
		const Photo *p = a->pdata[i];
		lo = MIN(lo, p->taken);
		hi = MAX(hi, p->taken);
	}
	struct tm A, B;
	time_t ta = (time_t)lo, tb = (time_t)hi;
	localtime_r(&ta, &A);
	localtime_r(&tb, &B);
	g_autofree char *n = a->len == 1 ? g_strdup("1 Photo") : g_strdup_printf("%u Photos", a->len);
	if (A.tm_year == B.tm_year && A.tm_mon == B.tm_mon)
		return g_strdup_printf("%s %d      %s", M[A.tm_mon], A.tm_year + 1900, n);
	return g_strdup_printf("%s %d – %s %d      %s", M[A.tm_mon], A.tm_year + 1900, M[B.tm_mon], B.tm_year + 1900, n);
}

static void set_shown(GPtrArray *a)
{
	GPtrArray *old = shown;
	shown = a;
	if (old)
		g_ptr_array_unref(old);
}

static const char *const SLIDES[] = {"Slideshow", NULL};
static const char *const DELETED_LINKS[] = {"Recover All", "Delete All", NULL};

static void update_toolbar(void)
{
	gboolean viewer = !g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "viewer");
	gboolean lib = source == S_LIBRARY && !viewer;
	gtk_widget_set_visible(views_box, lib);
	gtk_widget_set_visible(title_label, !lib);
	gtk_widget_set_visible(back_btn, viewer);
	gboolean zoomable = !viewer && source != S_CARD && !(lib && (pset.view == G_YEARS || pset.view == G_MONTHS));
	/* (kept in place when it doesn't apply, so the toolbar doesn't change height) */
	gtk_widget_set_visible(zoom, TRUE);
	gtk_widget_set_sensitive(zoom, zoomable);
	gtk_widget_set_opacity(zoom, zoomable ? 1 : 0);
	if (viewer) {
		Photo *p = viewer_photo();
		if (p) {
			time_t t = (time_t)p->taken;
			struct tm tm;
			localtime_r(&t, &tm);
			char buf[64];
			strftime(buf, sizeof buf, "%-d %B %Y  %-I:%M %p", &tm);
			gtk_label_set_text(GTK_LABEL(title_label), buf);
		}
	}
	window_set_viewer_buttons();
}

static void show_source(void)
{
	if (!library)
		return;
	GridStyle style = G_FIT;
	const char *title = NULL;
	g_autofree char *sub = NULL;
	const char *const *links = NULL;
	gboolean keep_end = FALSE;
	switch (source) {
	case S_LIBRARY:
	case S_SEARCH: {
		const char *q = gtk_entry_get_text(GTK_ENTRY(search));
		if (*q) {
			g_autofree char *fold = g_utf8_casefold(q, -1);
			GPtrArray *a = borrow();
			for (guint i = 0; i < library->len; i++) {
				Photo *p = library->pdata[i];
				g_autofree char *n = g_utf8_casefold(photo_name(p), -1);
				char when[48];
				time_t t = (time_t)p->taken;
				struct tm tm;
				localtime_r(&t, &tm);
				strftime(when, sizeof when, "%B %Y %-d %A", &tm);
				g_autofree char *w = g_utf8_casefold(when, -1);
				if (strstr(n, fold) || strstr(w, fold))
					hold(a, p);
			}
			set_shown(a);
			style = G_FIT;
			g_autofree char *t = g_strdup_printf("Results for “%s”", q);
			sub = range_words(a);
			grid_set(grid, shown, style, t, sub ? sub : "No photos found");
			grid_set_zoom(grid, pset.zoom_all);
			source = S_SEARCH;
			gtk_label_set_text(GTK_LABEL(title_label), "Search");
			update_toolbar();
			return;
		}
		source = S_LIBRARY;
		set_shown(g_ptr_array_ref(library));
		style = (GridStyle)pset.view;
		keep_end = TRUE;
		break;
	}
	case S_FAVOURITES: {
		GPtrArray *a = borrow();
		for (guint i = 0; i < library->len; i++)
			if (((Photo *)library->pdata[i])->fav)
				hold(a, library->pdata[i]);
		set_shown(a);
		title = "Favourites";
		links = SLIDES;
		break;
	}
	case S_IMPORTS: {
		GPtrArray *a = borrow();
		for (guint i = 0; i < library->len; i++)
			if (((Photo *)library->pdata[i])->import_id)
				hold(a, library->pdata[i]);
		g_ptr_array_sort(a, by_import);
		set_shown(a);
		title = "Imports";
		style = G_IMPORTS;
		grid_set_imports(grid, imports);
		break;
	}
	case S_DELETED: {
		GPtrArray *a = db_deleted();
		g_autofree char *tdir = g_build_filename(g_get_user_data_dir(), "Trash", "files", NULL);
		GPtrArray *keep = g_ptr_array_new_with_free_func((GDestroyNotify)photo_free);
		for (guint i = 0; i < a->len; i++) {
			Photo *p = a->pdata[i];
			g_autofree char *in = p->trash ? g_build_filename(tdir, p->trash, NULL) : NULL;
			if (in && g_file_test(in, G_FILE_TEST_EXISTS)) {
				/* (shown from the Trash: that's where it is) */
				g_free(p->path);
				p->path = g_steal_pointer(&in);
				a->pdata[i] = NULL;
				g_ptr_array_add(keep, p);
			} else
				db_forget(p->id);   /* the Trash was emptied since */
		}
		g_ptr_array_unref(a);
		set_shown(keep);
		title = "Recently Deleted";
		links = keep->len ? DELETED_LINKS : NULL;
		break;
	}
	case S_ALBUM: {
		GPtrArray *a = borrow();
		GArray *ids = db_album_photos(album_id);
		for (guint i = 0; i < ids->len; i++) {
			Photo *p = library_find(g_array_index(ids, gint64, i));
			if (p)
				hold(a, p);
		}
		g_array_unref(ids);
		set_shown(a);
		title = album_name;
		links = SLIDES;
		break;
	}
	case S_CARD:
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "import");
		gtk_label_set_text(GTK_LABEL(title_label), "Import");
		update_toolbar();
		return;
	}
	if (title) {
		sub = range_words(shown);
		if (!sub)
			sub = g_strdup(source == S_DELETED ? "Photos you delete stay here until the Trash is emptied."
				       : source == S_FAVOURITES ? "No favourites yet: the heart makes one."
				       : source == S_IMPORTS ? "Photos you import from a camera are kept together here."
				       : "No photos in this album yet: Add to Album, from a photo’s menu.");
		gtk_label_set_text(GTK_LABEL(title_label), title);
	}
	grid_set(grid, shown, style, title, sub);
	grid_set_links(grid, links);
	grid_set_zoom(grid, style == G_DAYS ? pset.zoom_days : pset.zoom_all);
	setting = TRUE;
	gtk_range_set_value(GTK_RANGE(zoom), style == G_DAYS ? pset.zoom_days : pset.zoom_all);
	setting = FALSE;
	if (keep_end && first_load && library->len) {
		first_load = FALSE;
		grid_scroll_to_end(grid);
	}
	gboolean nothing = source == S_LIBRARY && !library->len;
	const char *page = nothing ? "empty" : "grid";
	if (g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "viewer"))
		gtk_stack_set_visible_child_name(GTK_STACK(stack), page);
	if (nothing)
		gtk_label_set_markup(GTK_LABEL(empty_label),
				     scan_running() ? "<span size='x-large' weight='bold'>Adding Photos…</span>\n\nThe pictures in your "
						      "Pictures folder appear here as they’re found."
						    : "<span size='x-large' weight='bold'>No Photos</span>\n\nPictures in your Pictures "
						      "folder appear here. To bring in a camera’s, connect it or put in its card.");
	update_toolbar();
}

/* ---- The views ---- */

static void on_view(GtkToggleButton *b, gpointer u)
{
	if (setting || !gtk_toggle_button_get_active(b))
		return;
	pset.view = GPOINTER_TO_INT(u);
	gtk_entry_set_text(GTK_ENTRY(search), "");
	source = S_LIBRARY;
	first_load = TRUE;
	show_source();
	grid_focus(grid);
}

static void set_view(int v)
{
	setting = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(view_btn[v]), TRUE);
	setting = FALSE;
	pset.view = v;
	GAction *a = g_action_map_lookup_action(G_ACTION_MAP(app), "view");   /* (View's tick) */
	if (a)
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(v));
}

/* Years: a year opens Months there; Months: a month opens Days. */
static void on_picked(Grid *g, gint64 t, GridStyle from)
{
	(void)g;
	set_view(from == G_YEARS ? G_MONTHS : G_DAYS);
	first_load = FALSE;
	show_source();
	grid_scroll_to_time(grid, t);
}

static void on_zoom(GtkRange *r, gpointer u)
{
	(void)u;
	if (setting)
		return;
	double z = gtk_range_get_value(r);
	if (source == S_LIBRARY && pset.view == G_DAYS)
		pset.zoom_days = z;
	else
		pset.zoom_all = z;
	grid_set_zoom(grid, z);
}

/* ---- One photo ---- */

void window_show_photo(Photo *p)
{
	int i = grid_index_of(grid, p);
	if (i < 0)
		return;
	gtk_stack_set_visible_child_name(GTK_STACK(stack), "viewer");
	viewer_show(shown, (guint)i);
	update_toolbar();
}

static void on_open(Grid *g, Photo *p)
{
	(void)g;
	window_show_photo(p);
}

void window_back_to_grid(void)
{
	Photo *p = viewer_photo();
	gtk_stack_set_visible_child_name(GTK_STACK(stack), source == S_LIBRARY && !library->len ? "empty" : "grid");
	if (p) {
		g_autoptr(GPtrArray) one = g_ptr_array_new();
		g_ptr_array_add(one, p);
		grid_select_these(grid, one);
		grid_scroll_to_photo(grid, p);
	}
	update_toolbar();
	grid_focus(grid);
}

static void on_back(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	window_back_to_grid();
}

/* What the buttons act on: the photo shown, or the chosen ones. */
static GPtrArray *targets(void)
{
	if (!g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "viewer")) {
		GPtrArray *a = g_ptr_array_new();
		if (viewer_photo())
			g_ptr_array_add(a, viewer_photo());
		return a;
	}
	return grid_selection(grid);
}

void window_set_viewer_buttons(void)
{
	if (!fav_btn)
		return;
	g_autoptr(GPtrArray) t = targets();
	gboolean any = t->len > 0, deleted = source == S_DELETED;
	gboolean all_fav = any;
	for (guint i = 0; i < t->len; i++)
		all_fav &= ((Photo *)t->pdata[i])->fav;
	gtk_widget_set_sensitive(fav_btn, any && !deleted);
	g_object_set_data(G_OBJECT(fav_btn), "full", GINT_TO_POINTER(all_fav));
	gtk_widget_queue_draw(fav_btn);
	gtk_widget_set_tooltip_text(fav_btn, all_fav ? "Unfavourite" : "Favourite");
	gtk_widget_set_sensitive(info_btn, t->len == 1);
	gtk_widget_set_sensitive(share_btn, any && !deleted);
	gboolean rot = any && !deleted;
	for (guint i = 0; i < t->len; i++)
		rot &= can_rotate(t->pdata[i]);
	gtk_widget_set_sensitive(rot_btn, rot);
	if (!g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "viewer") && title_label) {
		Photo *p = viewer_photo();
		if (p) {
			time_t tt = (time_t)p->taken;
			struct tm tm;
			localtime_r(&tt, &tm);
			char buf[64];
			strftime(buf, sizeof buf, "%-d %B %Y  %-I:%M %p", &tm);
			gtk_label_set_text(GTK_LABEL(title_label), buf);
		}
	}
}

static void on_sel_changed(Grid *g)
{
	(void)g;
	window_set_viewer_buttons();
}

/* ---- Doing things ---- */

static void favourite(void)
{
	g_autoptr(GPtrArray) t = targets();
	if (!t->len || source == S_DELETED)
		return;
	gboolean all = TRUE;
	for (guint i = 0; i < t->len; i++)
		all &= ((Photo *)t->pdata[i])->fav;
	for (guint i = 0; i < t->len; i++) {
		Photo *p = t->pdata[i];
		p->fav = !all;
		db_set_favourite(p->id, p->fav);
	}
	window_set_viewer_buttons();
	if (source == S_FAVOURITES && all && g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "viewer"))
		show_source();
	else
		grid_redraw(grid);
}

static void on_fav(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	favourite();
}

typedef struct {
	GPtrArray *paths;
	GPtrArray *photos;
	GString *errors;
} Turn;

static void turn_thread(GTask *t, gpointer s, gpointer data, GCancellable *c)
{
	(void)s; (void)c;
	Turn *j = data;
	for (guint i = 0; i < j->paths->len; i++) {
		GError *err = NULL;
		if (!rotate_file(j->paths->pdata[i], &err)) {
			g_autofree char *name = g_path_get_basename(j->paths->pdata[i]);
			g_string_append_printf(j->errors, "%s%s: %s", j->errors->len ? "\n" : "", name, err ? err->message : "");
			((char **)j->paths->pdata)[i][0] = 0;   /* (not turned) */
		}
		g_clear_error(&err);
	}
	g_task_return_boolean(t, TRUE);
}

static void turn_free(Turn *j)
{
	g_ptr_array_unref(j->paths);
	g_ptr_array_unref(j->photos);
	g_string_free(j->errors, TRUE);
	g_free(j);
}

static void turned(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)o; (void)u;
	Turn *j = g_task_get_task_data(G_TASK(r));
	for (guint i = 0; i < j->photos->len; i++) {
		Photo *p = j->photos->pdata[i];
		if (!*(char *)j->paths->pdata[i])
			continue;
		thumbs_forget_photo(p);
		db_update_after_turn(p);
	}
	if (j->errors->len)
		window_toast(j->errors->str);
	gtk_widget_set_sensitive(rot_btn, TRUE);
	/* (the library from the index again: the turned ones' new times and sizes, in
	 * whichever copy of the list the window has now) */
	window_library_changed();
	viewer_reload();
}

static void rotate(void)
{
	g_autoptr(GPtrArray) t = targets();
	if (!t->len || source == S_DELETED)
		return;
	Turn *j = g_new0(Turn, 1);
	j->paths = g_ptr_array_new_with_free_func(g_free);
	j->photos = g_ptr_array_new_with_free_func((GDestroyNotify)photo_free);
	j->errors = g_string_new("");
	for (guint i = 0; i < t->len; i++) {
		Photo *p = t->pdata[i];
		if (!can_rotate(p))
			continue;
		g_ptr_array_add(j->paths, g_strdup(p->path));
		g_ptr_array_add(j->photos, photo_ref(p));   /* (held: a reload may come meanwhile) */
	}
	gtk_widget_set_sensitive(rot_btn, FALSE);
	GTask *task = g_task_new(NULL, NULL, turned, NULL);
	g_task_set_task_data(task, j, (GDestroyNotify)turn_free);
	g_task_run_in_thread(task, turn_thread);
	g_object_unref(task);
}

static void on_rotate(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	rotate();
}

static void spawn(const char *const *argv)
{
	GError *err = NULL;
	if (!g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &err)) {
		window_toast(err->message);
		g_error_free(err);
	}
}

static void share_mail(void)
{
	g_autoptr(GPtrArray) t = targets();
	if (!t->len)
		return;
	GPtrArray *argv = g_ptr_array_new();
	g_ptr_array_add(argv, "g4-mail");
	g_ptr_array_add(argv, "--attach");
	for (guint i = 0; i < t->len; i++)
		g_ptr_array_add(argv, ((Photo *)t->pdata[i])->path);
	g_ptr_array_add(argv, NULL);
	spawn((const char *const *)argv->pdata);
	g_ptr_array_unref(argv);
}

/* Print: the photo shown, or those chosen, one to a page, as large as the paper allows (g4print.h: GTK's
 * print dialog, whose Print to File makes a PDF). */
static void print_photos(void)
{
	g_autoptr(GPtrArray) t = targets();
	if (!t->len)
		return;
	g_autoptr(GPtrArray) files = g_ptr_array_new();
	for (guint i = 0; i < t->len; i++)
		g_ptr_array_add(files, ((Photo *)t->pdata[i])->path);
	g_autofree char *name = t->len == 1 ? g_strdup(photo_name(t->pdata[0])) : g_strdup_printf("%u Photos", t->len);
	g4_print_pictures(GTK_WINDOW(main_window), name, files);
}

static void edit_in_pictures(void)
{
	g_autoptr(GPtrArray) t = targets();
	if (!t->len)
		return;
	const char *argv[] = {"g4-pictures", "--markup", ((Photo *)t->pdata[0])->path, NULL};
	spawn(argv);
}

/* ---- Deleting: to the Trash ---- */

/* Its name in the Trash: the newest .trashinfo there for its path. */
static char *trash_name_of(const char *path)
{
	g_autofree char *dir = g_build_filename(g_get_user_data_dir(), "Trash", "info", NULL);
	g_autofree char *base = g_path_get_basename(path);
	const char *dot = strrchr(base, '.');
	g_autofree char *stem = g_strndup(base, dot ? (gsize)(dot - base) : strlen(base));
	GDir *d = g_dir_open(dir, 0, NULL);
	if (!d)
		return NULL;
	char *best = NULL;
	g_autofree char *best_date = NULL;
	const char *n;
	while ((n = g_dir_read_name(d))) {
		if (!g_str_has_prefix(n, stem) || !g_str_has_suffix(n, ".trashinfo"))
			continue;
		g_autofree char *f = g_build_filename(dir, n, NULL);
		g_autoptr(GKeyFile) k = g_key_file_new();
		if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
			continue;
		g_autofree char *p = g_key_file_get_string(k, "Trash Info", "Path", NULL);
		g_autofree char *date = g_key_file_get_string(k, "Trash Info", "DeletionDate", NULL);
		g_autofree char *un = p ? g_uri_unescape_string(p, NULL) : NULL;
		if (un && !strcmp(un, path) && (!best_date || g_strcmp0(date, best_date) > 0)) {
			g_free(best);
			best = g_strndup(n, strlen(n) - strlen(".trashinfo"));
			g_free(best_date);
			best_date = g_strdup(date);
		}
	}
	g_dir_close(d);
	return best;
}

static gboolean ask(const char *title, const char *text, const char *yes)
{
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s", title);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", text);
	gtk_dialog_add_button(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL);
	g_autofree char *mn = g_strconcat("_", yes, NULL);   /* (Alt and its first letter) */
	GtkWidget *b = gtk_dialog_add_button(GTK_DIALOG(d), mn, GTK_RESPONSE_ACCEPT);
	gtk_style_context_add_class(gtk_widget_get_style_context(b), "destructive-action");
	gboolean ok = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT;
	gtk_widget_destroy(d);
	return ok;
}

static void delete_photos(void)
{
	g_autoptr(GPtrArray) t = targets();
	if (!t->len || source == S_DELETED || source == S_CARD)
		return;
	g_autofree char *title = t->len == 1 ? g_strdup("Delete this photo?") : g_strdup_printf("Delete these %u photos?", t->len);
	if (!ask(title, "They go to the Trash, and stay in Recently Deleted until it’s emptied.", "Delete"))
		return;
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	GString *errors = g_string_new("");
	gboolean viewer = !g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "viewer");
	for (guint i = 0; i < t->len; i++) {
		Photo *p = t->pdata[i];
		GFile *f = g_file_new_for_path(p->path);
		GError *err = NULL;
		if (g_file_trash(f, NULL, &err)) {
			g_autofree char *name = trash_name_of(p->path);
			if (name)
				db_set_deleted(p->id, name, now);
			else
				db_forget(p->id);   /* (another disk's Trash: Files can put it back) */
		} else {
			g_string_append_printf(errors, "%s%s: %s", errors->len ? "\n" : "", photo_name(p), err->message);
			g_error_free(err);
		}
		g_object_unref(f);
	}
	if (errors->len)
		window_toast(errors->str);
	g_string_free(errors, TRUE);
	if (viewer)
		window_back_to_grid();
	grid_select_none(grid);
	window_library_changed();
}

static void recover(GPtrArray *these)
{
	g_autofree char *info_dir = g_build_filename(g_get_user_data_dir(), "Trash", "info", NULL);
	for (guint i = 0; i < these->len; i++) {
		Photo *p = these->pdata[i];
		Photo *orig = db_photo(db_main(), p->id);
		if (!orig)
			continue;
		GFile *from = g_file_new_for_path(p->path), *to = g_file_new_for_path(orig->path);
		g_autofree char *dir = g_path_get_dirname(orig->path);
		g_mkdir_with_parents(dir, 0755);
		GError *err = NULL;
		if (g_file_move(from, to, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL, NULL, &err)) {
			g_autofree char *info = g_strdup_printf("%s/%s.trashinfo", info_dir, p->trash);
			g_remove(info);
			db_set_deleted(p->id, NULL, 0);
		} else {
			window_toast(err->message);
			g_error_free(err);
		}
		g_object_unref(from);
		g_object_unref(to);
		photo_free(orig);
	}
	window_library_changed();
}

static void delete_for_good(GPtrArray *these)
{
	g_autofree char *title = these->len == 1 ? g_strdup("Delete this photo for good?")
						 : g_strdup_printf("Delete these %u photos for good?", these->len);
	if (!ask(title, "They’re taken out of the Trash. This can’t be undone.", "Delete"))
		return;
	g_autofree char *info_dir = g_build_filename(g_get_user_data_dir(), "Trash", "info", NULL);
	for (guint i = 0; i < these->len; i++) {
		Photo *p = these->pdata[i];
		if (g_remove(p->path) == 0 || !g_file_test(p->path, G_FILE_TEST_EXISTS)) {
			g_autofree char *info = g_strdup_printf("%s/%s.trashinfo", info_dir, p->trash);
			g_remove(info);
			db_forget(p->id);
		}
	}
	show_source();
}

/* ---- Albums ---- */

static char *ask_name(const char *title, const char *now)
{
	GtkWidget *d = gtk_dialog_new_with_buttons(title, GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e), now ? now : "");
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(e), 28);
	GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(box), 12);
	gtk_box_pack_start(GTK_BOX(box), e, FALSE, FALSE, 0);
	gtk_widget_show_all(d);
	char *r = NULL;
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		r = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(e))));
		if (!*r)
			g_clear_pointer(&r, g_free);
	}
	gtk_widget_destroy(d);
	return r;
}

static void add_to_album(gint64 id)
{
	g_autoptr(GPtrArray) t = targets();
	for (guint i = 0; i < t->len; i++)
		db_album_add(id, ((Photo *)t->pdata[i])->id);
	rebuild_sidebar();
	g_autofree char *msg = g_strdup_printf("%u photo%s added.", t->len, t->len == 1 ? "" : "s");
	window_toast(msg);
}

static void on_add_album(GtkMenuItem *m, gpointer u)
{
	(void)m;
	add_to_album(*(gint64 *)u);
}

static void new_album(gboolean with_chosen)
{
	g_autofree char *name = ask_name("New Album", "Untitled Album");
	if (!name)
		return;
	gint64 id = db_album_new(name);
	if (with_chosen)
		add_to_album(id);
	rebuild_sidebar();
}

static void on_new_album(GtkMenuItem *m, gpointer u)
{
	(void)m;
	new_album(GPOINTER_TO_INT(u));
}

static void remove_from_album(void)
{
	g_autoptr(GPtrArray) t = targets();
	for (guint i = 0; i < t->len; i++)
		db_album_remove(album_id, ((Photo *)t->pdata[i])->id);
	rebuild_sidebar();
	show_source();
}

/* ---- Menus ---- */

static void act(GtkMenuItem *m, gpointer u)
{
	(void)m;
	const char *what = u;
	g_autoptr(GPtrArray) t = targets();
	if (!strcmp(what, "open") && t->len)
		window_show_photo(t->pdata[0]);
	else if (!strcmp(what, "fav"))
		favourite();
	else if (!strcmp(what, "rotate"))
		rotate();
	else if (!strcmp(what, "edit"))
		edit_in_pictures();
	else if (!strcmp(what, "mail"))
		share_mail();
	else if (!strcmp(what, "print"))
		print_photos();
	else if (!strcmp(what, "delete"))
		delete_photos();
	else if (!strcmp(what, "remove"))
		remove_from_album();
	else if (!strcmp(what, "recover"))
		recover(t);
	else if (!strcmp(what, "forget"))
		delete_for_good(t);
	else if (!strcmp(what, "slides")) {
		int i = t->len ? grid_index_of(grid, t->pdata[0]) : 0;
		slideshow_start(shown, (guint)MAX(0, i));
	}
}

static GtkWidget *item(GtkWidget *menu, const char *label, const char *what, gboolean on)
{
	GtkWidget *m = gtk_menu_item_new_with_label(label);
	gtk_widget_set_sensitive(m, on);
	g_signal_connect(m, "activate", G_CALLBACK(act), (gpointer)what);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), m);
	return m;
}

static GtkWidget *album_menu(void)
{
	GtkWidget *sub = gtk_menu_new();
	g_autoptr(GPtrArray) albums = db_albums();
	static gint64 ids[256];
	for (guint i = 0; i < albums->len && i < 256; i++) {
		Album *a = albums->pdata[i];
		ids[i] = a->id;
		GtkWidget *m = gtk_menu_item_new_with_label(a->name);
		g_signal_connect(m, "activate", G_CALLBACK(on_add_album), &ids[i]);
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), m);
	}
	if (albums->len)
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), gtk_separator_menu_item_new());
	GtkWidget *m = gtk_menu_item_new_with_label("New Album…");
	g_signal_connect(m, "activate", G_CALLBACK(on_new_album), GINT_TO_POINTER(1));
	gtk_menu_shell_append(GTK_MENU_SHELL(sub), m);
	return sub;
}

static void on_menu(Grid *g, GdkEventButton *e)
{
	(void)g;
	g_autoptr(GPtrArray) t = targets();
	GtkWidget *menu = gtk_menu_new();
	gboolean any = t->len > 0;
	if (source == S_DELETED) {
		item(menu, "Recover", "recover", any);
		item(menu, "Delete for Good…", "forget", any);
	} else {
		item(menu, "Open", "open", t->len == 1);
		item(menu, "Slideshow", "slides", shown && shown->len);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
		gboolean all_fav = any;
		for (guint i = 0; i < t->len; i++)
			all_fav &= ((Photo *)t->pdata[i])->fav;
		item(menu, all_fav ? "Unfavourite" : "Favourite", "fav", any);
		gboolean rot = any;
		for (guint i = 0; i < t->len; i++)
			rot &= can_rotate(t->pdata[i]);
		item(menu, "Rotate Left", "rotate", rot);
		item(menu, "Edit in Pictures", "edit", t->len == 1);
		item(menu, "Share in Mail", "mail", any);
		item(menu, "Print…", "print", any);
		GtkWidget *add = gtk_menu_item_new_with_label("Add to Album");
		gtk_widget_set_sensitive(add, any);
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(add), album_menu());
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), add);
		if (source == S_ALBUM)
			item(menu, "Remove from Album", "remove", any);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
		item(menu, t->len > 1 ? "Delete Photos…" : "Delete Photo…", "delete", any);
	}
	gtk_widget_show_all(menu);
	gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)e);
}

static void on_link(Grid *g, int which)
{
	(void)g;
	if (source == S_DELETED) {
		if (which == 0)
			recover(shown);
		else
			delete_for_good(shown);
		return;
	}
	slideshow_start(shown, 0);
}

/* ---- Info ---- */

static void info_row(GtkWidget *gr, int row, const char *k, const char *v)
{
	if (!v || !*v)
		return;
	GtkWidget *a = gtk_label_new(k), *b = gtk_label_new(v);
	gtk_label_set_xalign(GTK_LABEL(a), 1);
	gtk_label_set_xalign(GTK_LABEL(b), 0);
	gtk_label_set_line_wrap(GTK_LABEL(b), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(b), 34);
	gtk_style_context_add_class(gtk_widget_get_style_context(a), "dim-label");
	gtk_grid_attach(GTK_GRID(gr), a, 0, row, 1, 1);
	gtk_grid_attach(GTK_GRID(gr), b, 1, row, 1, 1);
}

static void on_info(GtkButton *b, gpointer u)
{
	(void)u;
	g_autoptr(GPtrArray) t = targets();
	if (t->len != 1)
		return;
	Photo *p = t->pdata[0];
	Exif x;
	db_details(p->id, &x);
	GtkWidget *pop = gtk_popover_new(GTK_WIDGET(b));
	GtkWidget *gr = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(gr), 5);
	gtk_grid_set_column_spacing(GTK_GRID(gr), 10);
	gtk_container_set_border_width(GTK_CONTAINER(gr), 14);
	int r = 0;
	GtkWidget *name = gtk_label_new(photo_name(p));
	gtk_style_context_add_class(gtk_widget_get_style_context(name), "info-title");
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_MIDDLE);
	gtk_label_set_max_width_chars(GTK_LABEL(name), 40);
	gtk_grid_attach(GTK_GRID(gr), name, 0, r++, 2, 1);
	time_t tt = (time_t)p->taken;
	struct tm tm;
	localtime_r(&tt, &tm);
	char when[80];
	strftime(when, sizeof when, "%A, %-d %B %Y at %-I:%M %p", &tm);
	info_row(gr, r++, "Taken", when);
	g_autofree char *camera = *x.model ? (*x.make && !g_str_has_prefix(x.model, x.make) ? g_strdup_printf("%s %s", x.make, x.model)
										     : g_strdup(x.model))
				  : NULL;
	info_row(gr, r++, "Camera", camera);
	info_row(gr, r++, "Lens", x.lens);
	GString *ex = g_string_new("");
	g_autofree char *exp = exif_exposure_words(x.exposure);
	if (exp)
		g_string_append(ex, exp);
	if (x.fnumber > 0)
		g_string_append_printf(ex, "%sƒ/%.1f", ex->len ? "   " : "", x.fnumber);
	if (x.iso > 0)
		g_string_append_printf(ex, "%sISO %d", ex->len ? "   " : "", x.iso);
	if (x.focal > 0)
		g_string_append_printf(ex, "%s%.0f mm", ex->len ? "   " : "", x.focal);
	info_row(gr, r++, "Exposure", ex->str);
	g_string_free(ex, TRUE);
	g_autofree char *size = p->w > 0 ? g_strdup_printf("%d × %d   %.1f MP", p->w, p->h, p->w * (double)p->h / 1e6) : NULL;
	info_row(gr, r++, "Size", size);
	g_autofree char *bytes = g_format_size((guint64)p->size);
	info_row(gr, r++, "File", bytes);
	g_autofree char *place = x.has_gps ? exif_place_words(x.lat, x.lon) : NULL;
	if (place && x.alt != 0) {
		g_autofree char *with = g_strdup_printf("%s\n%.0f m above the sea", place, x.alt);
		info_row(gr, r++, "Place", with);
	} else
		info_row(gr, r++, "Place", place);
	g_autofree char *where = g_path_get_dirname(p->path);
	info_row(gr, r++, "Folder", where);
	info_row(gr, r++, "Favourite", p->fav ? "Yes" : NULL);
	gtk_container_add(GTK_CONTAINER(pop), gr);
	gtk_widget_show_all(gr);
	gtk_popover_popup(GTK_POPOVER(pop));
	g_signal_connect(pop, "closed", G_CALLBACK(gtk_widget_destroy), NULL);
}

/* ---- A note at the bottom (errors, "added") ---- */

static GtkWidget *toast, *toast_label;
static guint toast_id;

static gboolean toast_off(gpointer u)
{
	(void)u;
	gtk_revealer_set_reveal_child(GTK_REVEALER(toast), FALSE);
	toast_id = 0;
	return G_SOURCE_REMOVE;
}

void window_toast(const char *text)
{
	if (!toast)
		return;
	gtk_label_set_text(GTK_LABEL(toast_label), text);
	gtk_revealer_set_reveal_child(GTK_REVEALER(toast), TRUE);
	if (toast_id)
		g_source_remove(toast_id);
	toast_id = g_timeout_add_seconds(4, toast_off, NULL);
}

/* ---- The sidebar ---- */

typedef struct {
	Source src;
	gint64 album;
	char *name, *card;
	const char *heading;
} Row;

static void row_free(Row *r)
{
	g_free(r->name);
	g_free(r->card);
	g_free(r);
}

static GtkWidget *side_row(const char *icon, const char *label, Row *r)
{
	GtkWidget *row = gtk_list_box_row_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *img = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU);
	gtk_image_set_pixel_size(GTK_IMAGE(img), 16);
	GtkWidget *l = gtk_label_new(label);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(box), img, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), l, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(row), box);
	g_object_set_data_full(G_OBJECT(row), "row", r, (GDestroyNotify)row_free);
	gtk_container_add(GTK_CONTAINER(side_list), row);
	return row;
}

static void side_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)u;
	Row *r = g_object_get_data(G_OBJECT(row), "row");
	Row *b = before ? g_object_get_data(G_OBJECT(before), "row") : NULL;
	if (r && r->heading && (!b || g_strcmp0(b->heading, r->heading))) {
		GtkWidget *h = gtk_label_new(r->heading);
		gtk_label_set_xalign(GTK_LABEL(h), 0);
		gtk_style_context_add_class(gtk_widget_get_style_context(h), "g4-sidebar-heading");
		gtk_list_box_row_set_header(row, h);
	} else
		gtk_list_box_row_set_header(row, NULL);
}

static Row *new_row(Source s, const char *heading)
{
	Row *r = g_new0(Row, 1);
	r->src = s;
	r->heading = heading;
	return r;
}

static void select_current(void)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(side_list));
	for (GList *k = kids; k; k = k->next) {
		Row *r = g_object_get_data(k->data, "row");
		Source s = source == S_SEARCH ? S_LIBRARY : source;
		if (r && r->src == s && (s != S_ALBUM || r->album == album_id) && (s != S_CARD || !g_strcmp0(r->card, card))) {
			setting = TRUE;
			gtk_list_box_select_row(GTK_LIST_BOX(side_list), k->data);
			setting = FALSE;
		}
	}
	g_list_free(kids);
}

static void rebuild_sidebar(void)
{
	setting = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(side_list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	side_row("camera-photo-symbolic", "Photos", new_row(S_LIBRARY, "Library"));
	side_row("emblem-favorite-symbolic", "Favourites", new_row(S_FAVOURITES, "Library"));
	side_row("document-save-symbolic", "Imports", new_row(S_IMPORTS, "Library"));
	side_row("user-trash-symbolic", "Recently Deleted", new_row(S_DELETED, "Library"));
	g_autoptr(GPtrArray) cards = import_cards();
	for (guint i = 0; i < cards->len; i++) {
		Row *r = new_row(S_CARD, "Devices");
		r->card = g_strdup(cards->pdata[i]);
		g_autofree char *base = g_path_get_basename(cards->pdata[i]);
		side_row("media-flash-symbolic", base, r);
	}
	g_autoptr(GPtrArray) albums = db_albums();
	for (guint i = 0; i < albums->len; i++) {
		Album *a = albums->pdata[i];
		Row *r = new_row(S_ALBUM, "Albums");
		r->album = a->id;
		r->name = g_strdup(a->name);
		side_row("folder-pictures-symbolic", a->name, r);
	}
	Row *nr = new_row(S_ALBUM, "Albums");
	nr->album = -1;
	side_row("list-add-symbolic", "New Album…", nr);
	gtk_widget_show_all(side_list);
	setting = FALSE;
	select_current();
}

static void on_side(GtkListBox *l, GtkListBoxRow *row, gpointer u)
{
	(void)l; (void)u;
	if (setting || !row)
		return;
	Row *r = g_object_get_data(G_OBJECT(row), "row");
	if (!r)
		return;
	if (r->src == S_ALBUM && r->album == -1) {
		new_album(FALSE);
		return;
	}
	source = r->src;
	gtk_entry_set_text(GTK_ENTRY(search), "");
	source = r->src;
	if (r->src == S_ALBUM) {
		album_id = r->album;
		g_free(album_name);
		album_name = g_strdup(r->name);
	}
	if (r->src == S_CARD) {
		g_free(card);
		card = g_strdup(r->card);
		import_open(card);
	}
	if (r->src == S_LIBRARY)
		first_load = TRUE;
	if (!g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "viewer"))
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "grid");
	show_source();
}

static void on_album_action(GtkMenuItem *m, gpointer u)
{
	Row *r = u;
	if (!strcmp(gtk_menu_item_get_label(m), "Rename…")) {
		g_autofree char *name = ask_name("Rename Album", r->name);
		if (name) {
			db_album_rename(r->album, name);
			if (source == S_ALBUM && album_id == r->album) {
				g_free(album_name);
				album_name = g_strdup(name);
				show_source();
			}
		}
	} else if (ask("Delete this album?", "Its photos stay in your library.", "Delete Album")) {
		db_album_delete(r->album);
		if (source == S_ALBUM && album_id == r->album) {
			source = S_LIBRARY;
			show_source();
		}
	}
	rebuild_sidebar();
}

static gboolean on_side_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (e->button != 3)
		return FALSE;
	GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(side_list), (int)e->y);
	Row *r = row ? g_object_get_data(G_OBJECT(row), "row") : NULL;
	if (!r || r->src != S_ALBUM || r->album <= 0)
		return FALSE;
	GtkWidget *menu = gtk_menu_new();
	const char *labels[] = {"Rename…", "Delete Album…"};
	for (int i = 0; i < 2; i++) {
		GtkWidget *m = gtk_menu_item_new_with_label(labels[i]);
		g_signal_connect(m, "activate", G_CALLBACK(on_album_action), r);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), m);
	}
	gtk_widget_show_all(menu);
	gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)e);
	return TRUE;
}

static void cards_changed(void)
{
	rebuild_sidebar();
}

void window_after_import(gint64 import_id)
{
	(void)import_id;
	load_library();
	source = S_IMPORTS;
	rebuild_sidebar();
	show_source();
	grid_scroll_to_end(grid);
	scan_start();   /* (anything else new meanwhile) */
}

/* ---- Keys ---- */

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	guint k = e->keyval;
	gboolean ctrl = (e->state & GDK_CONTROL_MASK) != 0;
	gboolean viewer = !g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "viewer");
	if (gtk_widget_has_focus(search) && !(ctrl && k == GDK_KEY_f) && k != GDK_KEY_Escape)
		return FALSE;
	if (ctrl && k == GDK_KEY_f) {
		gtk_widget_grab_focus(search);
		return TRUE;
	}
	if (ctrl && (k == GDK_KEY_q || k == GDK_KEY_w)) {
		gtk_window_close(GTK_WINDOW(main_window));
		return TRUE;
	}
	if (viewer) {
		if (k == GDK_KEY_Left || k == GDK_KEY_Right) {
			viewer_step(k == GDK_KEY_Left ? -1 : 1);
			update_toolbar();
			return TRUE;
		}
		if (k == GDK_KEY_Escape || k == GDK_KEY_space || k == GDK_KEY_Return) {
			window_back_to_grid();
			return TRUE;
		}
	}
	if (k == GDK_KEY_Escape && gtk_widget_has_focus(search)) {
		gtk_entry_set_text(GTK_ENTRY(search), "");
		grid_focus(grid);
		return TRUE;
	}
	if (k == GDK_KEY_period && !ctrl) {
		favourite();
		return TRUE;
	}
	if (ctrl && (k == GDK_KEY_r || k == GDK_KEY_R)) {
		rotate();
		return TRUE;
	}
	if (ctrl && k == GDK_KEY_i) {
		on_info(GTK_BUTTON(info_btn), NULL);
		return TRUE;
	}
	if (k == GDK_KEY_Delete || k == GDK_KEY_BackSpace) {
		delete_photos();
		return TRUE;
	}
	if (ctrl && k >= GDK_KEY_1 && k <= GDK_KEY_4) {
		source = S_LIBRARY;
		gtk_entry_set_text(GTK_ENTRY(search), "");
		set_view((int)(k - GDK_KEY_1));
		first_load = TRUE;
		if (viewer)
			gtk_stack_set_visible_child_name(GTK_STACK(stack), "grid");
		show_source();
		select_current();
		return TRUE;
	}
	if (ctrl && (k == GDK_KEY_equal || k == GDK_KEY_plus || k == GDK_KEY_minus)) {
		gtk_range_set_value(GTK_RANGE(zoom), gtk_range_get_value(GTK_RANGE(zoom)) + (k == GDK_KEY_minus ? -0.1 : 0.1));
		return TRUE;
	}
	if (ctrl && k == GDK_KEY_n) {
		new_album(FALSE);
		return TRUE;
	}
	return FALSE;
}

/* ---- The menu bar's menus (g4menu.h): each item an action of Photos' ---- */

/* Those the right-click menu has (act), by its names: open, fav, rotate, edit, mail, remove, delete, slides */
static void a_do(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	act(NULL, (gpointer)g_variant_get_string(v, NULL));
}

static void a_quit(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_window_close(GTK_WINDOW(main_window)); }
static void a_new_album(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; new_album(FALSE); }
static void a_find(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_grab_focus(search); }
static void a_info(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_info(GTK_BUTTON(info_btn), NULL); }

static void a_zoom(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	gtk_range_set_value(GTK_RANGE(zoom), gtk_range_get_value(GTK_RANGE(zoom)) + g_variant_get_int32(v) * 0.1);
}

/* View > Years... All Photos: the Library's, as Command-1 to 4 */
static void a_view(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	int k = g_variant_get_int32(v);
	if (k < 0 || k > 3)
		return;
	source = S_LIBRARY;
	gtk_entry_set_text(GTK_ENTRY(search), "");
	set_view(k);
	first_load = TRUE;
	if (!g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "viewer"))
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "grid");
	show_source();
	select_current();
}

static const GActionEntry actions[] = {
	{"quit", a_quit, NULL, NULL, NULL, {0}}, {"close", a_quit, NULL, NULL, NULL, {0}},
	{"new-album", a_new_album, NULL, NULL, NULL, {0}}, {"find", a_find, NULL, NULL, NULL, {0}},
	{"info", a_info, NULL, NULL, NULL, {0}}, {"zoom", a_zoom, "i", NULL, NULL, {0}},
	{"view", NULL, "i", "0", a_view, {0}}, {"do", a_do, "s", NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Photos", NULL, NULL},
	{"Hide Photos", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Photos", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Album…", "app.new-album", "<Primary>n"}, {"-", NULL, NULL},
	{"Play Slideshow", "app.do::slides", NULL}, {"Share in Mail", "app.do::mail", NULL}, {"-", NULL, NULL},
	{"Close", "app.close", "<Primary>w"}, {"-", NULL, NULL}, {"Print…", "app.do::print", "<Primary>p"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Delete Photo…", "app.do::delete", "BackSpace"}, {"Select All", "app.select-all", "<Primary>a"},
	{"-", NULL, NULL}, {"Find", "app.find", "<Primary>f"},
	{"Image", NULL, NULL},
	{"Open", "app.do::open", NULL}, {"-", NULL, NULL},
	{"Favourite", "app.do::fav", "period"}, {"Rotate Left", "app.do::rotate", "<Primary>r"}, {"-", NULL, NULL},
	{"Edit in Pictures", "app.do::edit", NULL}, {"Remove from Album", "app.do::remove", NULL},
	{"View", NULL, NULL},
	{"Years", "app.view(0)", "<Primary>1"}, {"Months", "app.view(1)", "<Primary>2"},
	{"Days", "app.view(2)", "<Primary>3"}, {"All Photos", "app.view(3)", "<Primary>4"}, {"-", NULL, NULL},
	{"Zoom In", "app.zoom(1)", "<Primary>plus"}, {"Zoom Out", "app.zoom(-1)", "<Primary>minus"}, {"-", NULL, NULL},
	{"Show Info", "app.info", "<Primary>i"},
};

static void menus_install(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "view")),
				  g_variant_new_int32(pset.view));
}

static void on_grid_key(Grid *g, GdkEventKey *e)
{
	(void)g;
	on_key(main_window, e, NULL);
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)e; (void)u;
	if (source != S_LIBRARY && source != S_SEARCH)
		source = S_LIBRARY;
	if (!*gtk_entry_get_text(GTK_ENTRY(search)))
		first_load = TRUE;
	if (!g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "viewer"))
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "grid");
	show_source();
	select_current();
}

/* ---- The window ---- */

/* Photos' own look, on the theme's shared one (base.css, "Modern": .g4-toolbar and its buttons, .g4-segmented,
 * .g4-sidebar and its headings, .g4-content). Nothing here sizes or colours what the theme already does, as this
 * comes after it whatever the selector. */
static const char CSS[] =
	".g4photos .tb-title { font-weight: 600; }"
	".g4photos .g4-sidebar .status { font-size: 11px; color: @g4_text_secondary; padding: 2px 12px; }"
	".g4photos .g4-sidebar progressbar { padding: 2px 12px 10px; }"
	".g4photos .g4-sidebar row { min-height: 26px; }"
	".g4photos .empty { color: @g4_text_secondary; background: @g4_content; }"
	".g4photos .import-bar { padding: 8px 14px; background: @g4_content; border-bottom: 1px solid @g4_separator; }"
	".g4photos .viewer-bg { background: @g4_content; }"
	".g4photos .info-title { font-weight: 700; font-size: 14px; }"
	".g4photos .toast { padding: 6px 14px; border-radius: 8px; background: alpha(#000000, 0.72); color: #ffffff; margin-bottom: 16px; }";

static gboolean draw_heart(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	GdkRGBA c;
	gtk_style_context_get_color(gtk_widget_get_style_context(w), gtk_widget_get_state_flags(w), &c);
	gboolean full = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(fav_btn), "full"));
	double s = 14, x = 1, y = 2;
	cairo_move_to(cr, x + s / 2, y + s * .88);
	cairo_curve_to(cr, x - s * .12, y + s * .42, x + s * .05, y - s * .08, x + s / 2, y + s * .24);
	cairo_curve_to(cr, x + s * .95, y - s * .08, x + s * 1.12, y + s * .42, x + s / 2, y + s * .88);
	cairo_close_path(cr);
	gdk_cairo_set_source_rgba(cr, &c);
	if (full)
		cairo_fill(cr);
	else {
		cairo_set_line_width(cr, 1.3);
		cairo_stroke(cr);
	}
	return TRUE;
}

static gboolean draw_info(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	GdkRGBA c;
	gtk_style_context_get_color(gtk_widget_get_style_context(w), gtk_widget_get_state_flags(w), &c);
	gdk_cairo_set_source_rgba(cr, &c);
	cairo_set_line_width(cr, 1.3);
	cairo_arc(cr, 8, 8, 6.8, 0, 2 * G_PI);
	cairo_stroke(cr);
	cairo_arc(cr, 8, 4.9, 1.05, 0, 2 * G_PI);
	cairo_fill(cr);
	cairo_rectangle(cr, 7.2, 6.9, 1.6, 5.2);
	cairo_fill(cr);
	return TRUE;
}

static GtkWidget *tool_icon(const char *icon, const char *tip)
{
	GtkWidget *b = gtk_button_new();
	/* (this theme's name for it, or the usual one) */
	const char *names[] = {icon, !strcmp(icon, "info-symbolic") ? "dialog-information-symbolic" : icon, NULL};
	GIcon *gi = g_themed_icon_new_from_names((char **)names, -1);
	gtk_button_set_image(GTK_BUTTON(b), gtk_image_new_from_gicon(gi, GTK_ICON_SIZE_BUTTON));
	g_object_unref(gi);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_can_focus(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	return b;
}

static void on_style(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	update_dark();
	if (grid)
		grid_redraw(grid);
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)e; (void)u;
	if (!(gdk_window_get_state(gtk_widget_get_window(w)) & (GDK_WINDOW_STATE_MAXIMIZED | GDK_WINDOW_STATE_FULLSCREEN)))
		gtk_window_get_size(GTK_WINDOW(w), &pset.width, &pset.height);
	pset_save();
	return FALSE;
}

static gint64 last_focus_scan;

static gboolean on_focus(GtkWidget *w, GdkEventFocus *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	/* Back to the window a while later: anything new in Pictures meanwhile. */
	gint64 now = g_get_monotonic_time();
	if (now - last_focus_scan > 60 * G_USEC_PER_SEC) {
		last_focus_scan = now;
		scan_start();
	}
	return FALSE;
}

static void mail_clicked(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	share_mail();
}

static void edit_clicked(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	edit_in_pictures();
}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win,
 * and under any other theme no window of ours goes black for want of a name. */
static void g4_colour_fallback(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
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

void window_new(void)
{
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);

	menus_install();
	main_window = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(main_window), "Photos");
	gtk_window_set_icon_name(GTK_WINDOW(main_window), "g4-photos");
	gtk_window_set_default_size(GTK_WINDOW(main_window), pset.width, pset.height);
	gtk_style_context_add_class(gtk_widget_get_style_context(main_window), "g4photos");
	g_signal_connect(main_window, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(main_window, "delete-event", G_CALLBACK(on_delete), NULL);
	g_signal_connect(main_window, "style-updated", G_CALLBACK(on_style), NULL);
	g_signal_connect(main_window, "focus-in-event", G_CALLBACK(on_focus), NULL);

	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(main_window), outer);

	/* The toolbar. */
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "g4-toolbar");
	/* (room for the lights: the window has no title bar, they sit at this row's left; g4frame.h) */
	GtkWidget *lights = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_size_request(lights, 62, -1);
	gtk_box_pack_start(GTK_BOX(bar), lights, FALSE, FALSE, 0);
	back_btn = tool_icon("go-previous-symbolic", "Back to the photos");
	g_signal_connect(back_btn, "clicked", G_CALLBACK(on_back), NULL);
	gtk_widget_set_no_show_all(back_btn, TRUE);
	gtk_box_pack_start(GTK_BOX(bar), back_btn, FALSE, FALSE, 0);
	zoom = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 0.05);
	gtk_scale_set_draw_value(GTK_SCALE(zoom), FALSE);
	gtk_widget_set_size_request(zoom, 110, -1);
	gtk_widget_set_tooltip_text(zoom, "Smaller or larger");
	gtk_widget_set_can_focus(zoom, FALSE);
	gtk_widget_set_no_show_all(zoom, TRUE);
	g_signal_connect(zoom, "value-changed", G_CALLBACK(on_zoom), NULL);
	gtk_box_pack_start(GTK_BOX(bar), zoom, FALSE, FALSE, 0);
	GtkWidget *center = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	views_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(views_box), "linked");
	gtk_style_context_add_class(gtk_widget_get_style_context(views_box), "g4-segmented");
	static const char *const names[4] = {"Years", "Months", "Days", "All Photos"};
	GSList *group = NULL;
	for (int i = 0; i < 4; i++) {
		view_btn[i] = gtk_radio_button_new_with_label(group, names[i]);
		group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(view_btn[i]));
		gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(view_btn[i]), FALSE);
		gtk_widget_set_can_focus(view_btn[i], FALSE);
		gtk_box_pack_start(GTK_BOX(views_box), view_btn[i], FALSE, FALSE, 0);
	}
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(view_btn[pset.view]), TRUE);
	for (int i = 0; i < 4; i++)
		g_signal_connect(view_btn[i], "toggled", G_CALLBACK(on_view), GINT_TO_POINTER(i));
	gtk_widget_show_all(views_box);
	gtk_widget_set_no_show_all(views_box, TRUE);
	title_label = gtk_label_new("");
	gtk_style_context_add_class(gtk_widget_get_style_context(title_label), "tb-title");
	gtk_widget_set_no_show_all(title_label, TRUE);
	gtk_box_pack_start(GTK_BOX(center), views_box, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(center), title_label, FALSE, FALSE, 0);
	gtk_widget_set_valign(center, GTK_ALIGN_CENTER);
	gtk_box_set_center_widget(GTK_BOX(bar), center);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(search), 14);
	gtk_widget_set_valign(search, GTK_ALIGN_CENTER);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_end(GTK_BOX(bar), search, FALSE, FALSE, 0);
	rot_btn = tool_icon("object-rotate-left-symbolic", "Rotate left (Ctrl+R)");
	g_signal_connect(rot_btn, "clicked", G_CALLBACK(on_rotate), NULL);
	/* The heart: drawn, an outline, or full for a favourite. */
	fav_btn = gtk_button_new();
	gtk_widget_set_tooltip_text(fav_btn, "Favourite (.)");
	gtk_widget_set_can_focus(fav_btn, FALSE);
	gtk_widget_set_valign(fav_btn, GTK_ALIGN_CENTER);
	GtkWidget *hd = gtk_drawing_area_new();
	gtk_widget_set_size_request(hd, 16, 16);
	g_signal_connect(hd, "draw", G_CALLBACK(draw_heart), NULL);
	gtk_container_add(GTK_CONTAINER(fav_btn), hd);
	g_signal_connect(fav_btn, "clicked", G_CALLBACK(on_fav), NULL);
	share_btn = gtk_menu_button_new();
	gtk_button_set_image(GTK_BUTTON(share_btn), gtk_image_new_from_icon_name("send-to-symbolic", GTK_ICON_SIZE_BUTTON));
	gtk_widget_set_tooltip_text(share_btn, "Share");
	gtk_widget_set_can_focus(share_btn, FALSE);
	gtk_widget_set_valign(share_btn, GTK_ALIGN_CENTER);
	GtkWidget *smenu = gtk_menu_new();
	GtkWidget *mi = gtk_menu_item_new_with_label("Mail");
	g_signal_connect(mi, "activate", G_CALLBACK(mail_clicked), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(smenu), mi);
	mi = gtk_menu_item_new_with_label("Edit in Pictures");
	g_signal_connect(mi, "activate", G_CALLBACK(edit_clicked), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(smenu), mi);
	gtk_widget_show_all(smenu);
	gtk_menu_button_set_popup(GTK_MENU_BUTTON(share_btn), smenu);
	/* Info: a circled i, drawn (themes' "information" icons vary: a bulb, a balloon...). */
	info_btn = gtk_button_new();
	gtk_widget_set_tooltip_text(info_btn, "Info (Ctrl+I)");
	gtk_widget_set_can_focus(info_btn, FALSE);
	gtk_widget_set_valign(info_btn, GTK_ALIGN_CENTER);
	GtkWidget *id = gtk_drawing_area_new();
	gtk_widget_set_size_request(id, 16, 16);
	g_signal_connect(id, "draw", G_CALLBACK(draw_info), NULL);
	gtk_container_add(GTK_CONTAINER(info_btn), id);
	g_signal_connect(info_btn, "clicked", G_CALLBACK(on_info), NULL);
	gtk_box_pack_end(GTK_BOX(bar), rot_btn, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bar), fav_btn, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bar), share_btn, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bar), info_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), bar, FALSE, FALSE, 0);

	GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(outer), body, TRUE, TRUE, 0);

	/* The sidebar. */
	GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(side), "g4-sidebar");
	gtk_widget_set_size_request(side, 186, -1);
	side_list = gtk_list_box_new();
	gtk_list_box_set_header_func(GTK_LIST_BOX(side_list), side_header, NULL, NULL);
	g_signal_connect(side_list, "row-selected", G_CALLBACK(on_side), NULL);
	g_signal_connect(side_list, "button-press-event", G_CALLBACK(on_side_press), NULL);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(sw), side_list);
	gtk_box_pack_start(GTK_BOX(side), sw, TRUE, TRUE, 0);
	status_label = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(status_label), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(status_label), "status");
	gtk_widget_set_no_show_all(status_label, TRUE);
	status_bar = gtk_progress_bar_new();
	gtk_widget_set_no_show_all(status_bar, TRUE);
	gtk_box_pack_start(GTK_BOX(side), status_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(side), status_bar, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(body), side, FALSE, FALSE, 0);

	/* The grid, one photo, Import; a note over them. */
	GtkWidget *overlay = gtk_overlay_new();
	stack = gtk_stack_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(stack), "g4-content");
	grid = grid_new();
	GridCalls calls = {.open = on_open, .picked = on_picked, .changed = on_sel_changed, .menu = on_menu, .link = on_link,
			   .key = on_grid_key};
	grid_set_calls(grid, &calls);
	gtk_stack_add_named(GTK_STACK(stack), grid_widget(grid), "grid");
	GtkWidget *v = viewer_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "viewer-bg");
	gtk_stack_add_named(GTK_STACK(stack), v, "viewer");
	gtk_stack_add_named(GTK_STACK(stack), import_page(), "import");
	empty_label = gtk_label_new("");
	gtk_label_set_justify(GTK_LABEL(empty_label), GTK_JUSTIFY_CENTER);
	gtk_label_set_line_wrap(GTK_LABEL(empty_label), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(empty_label), 44);
	GtkWidget *ebox = gtk_event_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(ebox), "empty");
	gtk_container_add(GTK_CONTAINER(ebox), empty_label);
	gtk_stack_add_named(GTK_STACK(stack), ebox, "empty");
	gtk_container_add(GTK_CONTAINER(overlay), stack);
	toast = gtk_revealer_new();
	gtk_revealer_set_transition_type(GTK_REVEALER(toast), GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
	gtk_widget_set_halign(toast, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(toast, GTK_ALIGN_END);
	toast_label = gtk_label_new("");
	gtk_label_set_line_wrap(GTK_LABEL(toast_label), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(toast_label), "toast");
	gtk_container_add(GTK_CONTAINER(toast), toast_label);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), toast);
	gtk_box_pack_start(GTK_BOX(body), overlay, TRUE, TRUE, 0);

	/* Frosted glass behind the sidebar, when the compositor draws it (g4glass.h) */
	g4_glass_attach(GTK_WINDOW(main_window), side);
	g4_frame_integrate(GTK_WINDOW(main_window), bar, 38);
	gtk_widget_show_all(outer);
	update_dark();
	load_library();
	rebuild_sidebar();
	show_source();
	import_watch(cards_changed);
	gtk_window_present(GTK_WINDOW(main_window));
	grid_focus(grid);
	last_focus_scan = g_get_monotonic_time();
	scan_start();
	if (library->len)
		thumbs_background(library);
}

/* Import, from main.c's --import. */
void window_import(const char *folder)
{
	g_free(card);
	card = g_strdup(folder);
	source = S_CARD;
	import_open(folder);
	show_source();
}
