/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The preview pane, as Catalina's Finder has it at the right of its windows: the
 * chosen item's picture (large, for Icons, List, Cover Flow and Columns' last column;
 * small beside its name, for Gallery, whose own picture is large), its name, kind and
 * size; "Information" (Created, Modified, Last opened, a picture's dimensions, a song's
 * or film's length, and with Show More where it is and its exact size); its tags; and
 * at the bottom its quick actions: Rotate Left for pictures that can be turned without
 * loss, Markup for a picture or PDF (in Pictures), and More… (the programs that open it).
 *
 * It keeps none of the views' Entries: what it shows is copied when it is told, and the
 * item is found again by its Loader and key when its big preview arrives. Arrow keys
 * held down change the item many times a second: the name and the first lines change
 * at once (the views call this at most every 80 ms), and the rest (dates from GIO, a
 * picture's size and a song's length from media.c in a thread, the tag dots) only once
 * the choice rests for REST_MS.
 */
#include "files.h"
#include <string.h>

#define REST_MS 150
#define PIC_W 220
#define PIC_H 180
#define TAGS_MAX 200      /* more chosen than this: their tags aren't read for the pane */

enum { ROW_CREATED, ROW_MODIFIED, ROW_OPENED, ROW_DIMS, ROW_LENGTH, ROW_WHERE, ROW_SIZE, N_ROWS };
static const char *row_names[N_ROWS] = {"Created", "Modified", "Last opened", "Dimensions", "Duration", "Where", "Size"};

struct Preview {
	Win *w;
	gboolean big;
	GtkWidget *box, *pic, *name, *kind, *empty, *content, *more_link, *grid, *keys[N_ROWS], *vals[N_ROWS];
	GtkWidget *tags_box, *tags_names, *actions, *rotate_btn, *markup_btn;
	gboolean show_more, have_big;
	/* what it shows */
	GFile *file;
	char *key, *type;
	guint loader;
	int count;
	gboolean is_dir, can_thumb;
	GList *files;           /* GFile, all chosen (for tags) */
	GtkTreeModel *store;
	gulong changed_sig;
	guint rest_id, gen;
	GCancellable *cancel;
};

/* ---- Pieces ---- */

static void set_row(Preview *p, int r, const char *v)
{
	gboolean on = v && *v && (r < ROW_WHERE || p->show_more);
	if (on)
		gtk_label_set_text(GTK_LABEL(p->vals[r]), v);
	gtk_widget_set_visible(p->keys[r], on);
	gtk_widget_set_visible(p->vals[r], on);
	g_object_set_data_full(G_OBJECT(p->vals[r]), "text", v && *v ? g_strdup(v) : NULL, g_free);
}

static void rows_reshow(Preview *p)
{
	for (int r = 0; r < N_ROWS; r++) {
		const char *v = g_object_get_data(G_OBJECT(p->vals[r]), "text");
		gboolean on = v && (r < ROW_WHERE || p->show_more);
		gtk_widget_set_visible(p->keys[r], on);
		gtk_widget_set_visible(p->vals[r], on);
	}
	gtk_button_set_label(GTK_BUTTON(p->more_link), p->show_more ? "Show Less" : "Show More");
}

static void on_more_link(GtkButton *b, Preview *p)
{
	(void)b;
	p->show_more = !p->show_more;
	rows_reshow(p);
}

static GtkWidget *rule(void)
{
	GtkWidget *r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(r, "pane-rule");
	gtk_widget_set_margin_top(r, 8);
	gtk_widget_set_margin_bottom(r, 8);
	return r;
}

static GdkPixbuf *fit(GdkPixbuf *pb, int w, int h)
{
	int pw = gdk_pixbuf_get_width(pb), ph = gdk_pixbuf_get_height(pb);
	if (pw <= w && ph <= h)
		return g_object_ref(pb);
	double k = MIN((double)w / pw, (double)h / ph);
	return gdk_pixbuf_scale_simple(pb, MAX(1, (int)(pw * k + .5)), MAX(1, (int)(ph * k + .5)), GDK_INTERP_BILINEAR);
}

static Entry *current_entry(Preview *p)
{
	Loader *l = p->key ? loader_by_id(p->loader) : NULL;
	return l ? g_hash_table_lookup(l->entries, p->key) : NULL;
}

static void show_picture(Preview *p, Entry *e)
{
	GdkPixbuf *pb;
	if (e && e->big) {
		pb = p->big ? fit(e->big, PIC_W, PIC_H) : fit(e->big, 48, 48);
		p->have_big = TRUE;
	} else
		pb = g_object_ref(icon_pixbuf(e ? e->icon : NULL, p->big ? 128 : 48));
	gtk_image_set_from_pixbuf(GTK_IMAGE(p->pic), pb);
	g_object_unref(pb);
}

/* A big preview arrived: if it is this item's, the picture is made sharp. */
static void on_store_changed(GtkTreeModel *m, GtkTreePath *path, GtkTreeIter *it, Preview *p)
{
	(void)path;
	if (p->have_big)
		return;
	Entry *e = row_entry(m, it);
	if (e && e->big && e == current_entry(p))
		show_picture(p, e);
}

static void let_go(Preview *p)
{
	if (p->rest_id)
		g_source_remove(p->rest_id);
	p->rest_id = 0;
	if (p->cancel) {
		g_cancellable_cancel(p->cancel);
		g_clear_object(&p->cancel);
	}
	if (p->store) {
		g_signal_handler_disconnect(p->store, p->changed_sig);
		g_clear_object(&p->store);
	}
	g_clear_object(&p->file);
	g_clear_pointer(&p->key, g_free);
	g_clear_pointer(&p->type, g_free);
	g_list_free_full(p->files, g_object_unref);
	p->files = NULL;
	p->gen++;
}

/* ---- What takes a moment: read once the choice rests ---- */

typedef struct {
	Preview *p;
	GCancellable *cancel;
	char *path, *type;
	int w, h;
	gint64 ms;
} Req;

static void req_free(Req *r)
{
	g_object_unref(r->cancel);
	g_free(r->path);
	g_free(r->type);
	g_free(r);
}

static void on_times(GObject *src, GAsyncResult *res, gpointer data)
{
	Req *r = data;
	GFileInfo *i = g_file_query_info_finish(G_FILE(src), res, NULL);
	if (i && !g_cancellable_is_cancelled(r->cancel)) {
		Preview *p = r->p;
		GDateTime *cr = g_file_info_get_creation_date_time(i), *ac = g_file_info_get_access_date_time(i);
		char *c = cr ? format_date(g_date_time_to_unix(cr)) : NULL, *a = ac ? format_date(g_date_time_to_unix(ac)) : NULL;
		set_row(p, ROW_CREATED, c);
		set_row(p, ROW_OPENED, a);
		g_free(c);
		g_free(a);
		if (cr)
			g_date_time_unref(cr);
		if (ac)
			g_date_time_unref(ac);
	}
	g_clear_object(&i);
	req_free(r);
}

static void media_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	(void)c;
	Req *r = data;
	if (!media_dimensions(r->path, r->type, &r->w, &r->h))
		r->w = r->h = 0;
	r->ms = media_duration_ms(r->path, r->type);
	g_task_return_boolean(t, TRUE);
}

static void on_media(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)src;
	(void)res;
	Req *r = data;
	if (!g_cancellable_is_cancelled(r->cancel)) {
		Preview *p = r->p;
		if (r->w > 0) {
			char *d = g_strdup_printf("%d × %d", r->w, r->h);
			set_row(p, ROW_DIMS, d);
			g_free(d);
		}
		if (r->ms >= 0) {
			gint64 s = (r->ms + 500) / 1000;
			char *d = s >= 3600 ? g_strdup_printf("%d:%02d:%02d", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60))
					    : g_strdup_printf("%d:%02d", (int)(s / 60), (int)(s % 60));
			set_row(p, ROW_LENGTH, d);
			g_free(d);
		}
	}
	req_free(r);
}

static void tags_fill(Preview *p)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(p->tags_box));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	if (!p->files || p->count > TAGS_MAX) {
		gtk_label_set_text(GTK_LABEL(p->tags_names), p->files ? "Choose fewer items to see their tags." : "");
		return;
	}
	gboolean local = TRUE;
	for (GList *l = p->files; l; l = l->next)
		if (!g_file_peek_path(l->data))
			local = FALSE;
	if (!local) {
		gtk_label_set_text(GTK_LABEL(p->tags_names), "Items here can’t have tags.");
		return;
	}
	GtkWidget *ed = tags_editor(p->w, p->files);
	gtk_box_pack_start(GTK_BOX(p->tags_box), ed, FALSE, FALSE, 0);
	gtk_widget_show_all(ed);
	/* The names of those the item has, under the dots. */
	if (p->count == 1) {
		GFileInfo *i = g_file_query_info(p->file, TAGS_ATTR, 0, NULL, NULL);
		char **names = tags_split(i ? g_file_info_get_attribute_string(i, TAGS_ATTR) : NULL);
		char *joined = g_strjoinv(", ", names);
		gtk_label_set_text(GTK_LABEL(p->tags_names), *joined ? joined : "No tags");
		g_free(joined);
		g_strfreev(names);
		g_clear_object(&i);
	} else
		gtk_label_set_text(GTK_LABEL(p->tags_names), "");
}

static gboolean rested(gpointer data)
{
	Preview *p = data;
	p->rest_id = 0;
	if (!p->file)
		return G_SOURCE_REMOVE;
	Entry *e = current_entry(p);
	if (p->count == 1) {
		if (e && e->can_thumb && !e->big && !e->big_asked)
			thumbs_request(e, TRUE, 256);
		Req *r = g_new0(Req, 1);
		r->p = p;
		r->cancel = g_object_ref(p->cancel);
		g_file_query_info_async(p->file, G_FILE_ATTRIBUTE_TIME_CREATED "," G_FILE_ATTRIBUTE_TIME_CREATED_USEC "," G_FILE_ATTRIBUTE_TIME_ACCESS
				"," G_FILE_ATTRIBUTE_TIME_ACCESS_USEC, 0, G_PRIORITY_DEFAULT, p->cancel, on_times, r);
		const char *path = g_file_peek_path(p->file);
		if (path && p->type && !p->is_dir && (g_str_has_prefix(p->type, "image/") || media_is_timed(p->type))) {
			Req *m = g_new0(Req, 1);
			m->p = p;
			m->cancel = g_object_ref(p->cancel);
			m->path = g_strdup(path);
			m->type = g_strdup(p->type);
			GTask *t = g_task_new(NULL, p->cancel, on_media, m);
			g_task_set_task_data(t, m, NULL);
			g_task_run_in_thread(t, media_thread);
			g_object_unref(t);
		}
	}
	tags_fill(p);
	return G_SOURCE_REMOVE;
}

/* ---- Showing ---- */

void preview_show(Preview *p, GList *entries)
{
	let_go(p);
	p->have_big = FALSE;
	p->count = g_list_length(entries);
	for (int r = 0; r < N_ROWS; r++)
		set_row(p, r, NULL);
	gtk_widget_set_visible(p->empty, p->count == 0);
	gtk_widget_set_visible(p->content, p->count > 0);
	gtk_widget_set_visible(p->actions, p->count > 0);
	if (!p->count)
		return;
	Entry *e = entries->data;
	p->file = g_object_ref(e->file);
	p->type = g_strdup(e->type);
	p->is_dir = e->is_dir;
	p->can_thumb = e->can_thumb;
	for (GList *l = entries; l; l = l->next)
		p->files = g_list_prepend(p->files, g_object_ref(((Entry *)l->data)->file));
	p->files = g_list_reverse(p->files);
	p->cancel = g_cancellable_new();
	if (e->owner) {
		p->loader = e->owner->id;
		p->key = g_strdup(e->base);
		p->store = GTK_TREE_MODEL(g_object_ref(e->owner->store));
		p->changed_sig = g_signal_connect(p->store, "row-changed", G_CALLBACK(on_store_changed), p);
	}
	if (p->count == 1) {
		show_picture(p, e);
		gtk_label_set_text(GTK_LABEL(p->name), e->name);
		char *size = e->is_dir ? NULL : g_format_size(e->size);
		char *k = size ? g_strdup_printf("%s – %s", e->kind, size) : g_strdup(e->kind);
		gtk_label_set_text(GTK_LABEL(p->kind), k);
		g_free(k);
		g_free(size);
		char *mod = format_date(e->mtime);
		set_row(p, ROW_MODIFIED, mod);
		g_free(mod);
		GFile *parent = g_file_get_parent(e->file);
		char *where = parent ? file_display_path(parent) : NULL;
		set_row(p, ROW_WHERE, where);
		g_free(where);
		g_clear_object(&parent);
		if (!e->is_dir) {
			char *exact = format_size_long((guint64)MAX(0, e->size));
			set_row(p, ROW_SIZE, exact);
			g_free(exact);
		}
	} else {
		guint64 total = 0;
		gboolean dirs = FALSE;
		for (GList *l = entries; l; l = l->next) {
			Entry *x = l->data;
			if (x->is_dir)
				dirs = TRUE;
			else
				total += (guint64)MAX(0, x->size);
		}
		GdkPixbuf *pb = icon_pixbuf(dirs ? e->icon : e->icon, p->big ? 128 : 48);
		gtk_image_set_from_pixbuf(GTK_IMAGE(p->pic), pb);
		char *n = g_strdup_printf("%d items", p->count);
		gtk_label_set_text(GTK_LABEL(p->name), n);
		g_free(n);
		char *sz = g_format_size(total);
		char *k = dirs ? g_strdup_printf("%s, and folders", sz) : g_strdup(sz);
		gtk_label_set_text(GTK_LABEL(p->kind), k);
		g_free(k);
		g_free(sz);
	}
	gboolean turn = p->count <= 100;
	for (GList *l = entries; l && turn; l = l->next)
		turn = ops_can_rotate(l->data);
	gtk_widget_set_visible(p->rotate_btn, turn);
	apps_refresh();
	gtk_widget_set_visible(p->markup_btn, p->count == 1 && !file_is_trash(win_target_dir(p->w)) && markup_can(e));
	gtk_label_set_text(GTK_LABEL(p->tags_names), "");
	GList *kids = gtk_container_get_children(GTK_CONTAINER(p->tags_box));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	p->rest_id = g_timeout_add(REST_MS, rested, p);
}

void preview_refresh(Preview *p)
{
	if (!p->file)
		return;
	Entry *e = current_entry(p);
	if (e) {
		GList *l = g_list_prepend(NULL, e);
		if (p->count == 1)
			preview_show(p, l);
		g_list_free(l);
	}
}

/* ---- Quick actions ---- */

static void on_rotate(GtkButton *b, Preview *p)
{
	(void)b;
	GList *sel = win_selected(p->w);
	ops_rotate_left(GTK_WINDOW(p->w->window), sel);
	g_list_free(sel);
}

static void on_markup(GtkButton *b, Preview *p)
{
	(void)b;
	if (p->file)
		markup_open(GTK_WINDOW(p->w->window), p->file);
}

static void on_open_with(GtkMenuItem *mi, Preview *p)
{
	GAppInfo *a = g_object_get_data(G_OBJECT(mi), "app");
	GdkAppLaunchContext *ctx = gdk_display_get_app_launch_context(gtk_widget_get_display(p->box));
	GError *err = NULL;
	if (!g_app_info_launch(a, p->files, G_APP_LAUNCH_CONTEXT(ctx), &err)) {
		show_error(GTK_WINDOW(p->w->window), "The program couldn’t be opened.", err->message);
		g_error_free(err);
	}
	g_object_unref(ctx);
}

void choose_app(GtkWindow *parent, GFile *f);

static void on_other(GtkMenuItem *mi, Preview *p)
{
	(void)mi;
	if (p->file)
		choose_app(GTK_WINDOW(p->w->window), p->file);
}

static void on_tags_item(GtkMenuItem *mi, Preview *p)
{
	(void)mi;
	tags_popover(p->tags_box, p->w, p->files);
}

/* More…: the programs that open it, and the tags. */
static void on_more(GtkButton *b, Preview *p)
{
	if (!p->file)
		return;
	GtkWidget *menu = gtk_menu_new();
	if (!p->is_dir && p->type) {
		GList *apps = g_app_info_get_all_for_type(p->type);
		GAppInfo *def = g_app_info_get_default_for_type(p->type, FALSE);
		int k = 0;
		for (GList *l = apps; l && k < 12; l = l->next, k++) {
			GAppInfo *ai = l->data;
			char *label = def && g_app_info_equal(def, ai) ? g_strdup_printf("Open with %s (default)", g_app_info_get_name(ai))
								  : g_strdup_printf("Open with %s", g_app_info_get_name(ai));
			GtkWidget *mi = gtk_menu_item_new_with_label(label);
			g_free(label);
			g_object_set_data_full(G_OBJECT(mi), "app", g_object_ref(ai), g_object_unref);
			g_signal_connect(mi, "activate", G_CALLBACK(on_open_with), p);
			gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
		}
		GtkWidget *o = gtk_menu_item_new_with_label("Open With Other…");
		g_signal_connect(o, "activate", G_CALLBACK(on_other), p);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), o);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
		g_list_free_full(apps, g_object_unref);
		g_clear_object(&def);
	}
	GtkWidget *t = gtk_menu_item_new_with_label("Tags…");
	g_signal_connect(t, "activate", G_CALLBACK(on_tags_item), p);
	gtk_widget_set_sensitive(t, g_file_peek_path(p->file) != NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), t);
	gtk_widget_show_all(menu);
	gtk_menu_attach_to_widget(GTK_MENU(menu), p->box, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(menu_destroy_later), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(b), GDK_GRAVITY_NORTH, GDK_GRAVITY_SOUTH, NULL);
}

static void on_add_tags(GtkButton *b, Preview *p)
{
	if (p->files)
		tags_popover(GTK_WIDGET(b), p->w, p->files);
}

static GtkWidget *action_button(const char *glyph, const char *text)
{
	GtkWidget *b = gtk_button_new();
	add_class(b, "action");
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	gtk_box_pack_start(GTK_BOX(v), glyph_new(glyph, 20), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), label_new(text, NULL, .5), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(b), v);
	gtk_widget_set_focus_on_click(b, FALSE);
	return b;
}

/* ---- Making it ---- */

static void on_destroy(GtkWidget *wd, Preview *p)
{
	(void)wd;
	let_go(p);
	g_free(p);
}

Preview *preview_new(Win *w, gboolean big)
{
	Preview *p = g_new0(Preview, 1);
	p->w = w;
	p->big = big;
	p->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(p->box, "pane");
	gtk_widget_set_size_request(p->box, 240, -1);
	gtk_widget_set_hexpand(p->box, FALSE);   /* its values spread inside it, not it into the view */
	g_signal_connect(p->box, "destroy", G_CALLBACK(on_destroy), p);

	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_box_pack_start(GTK_BOX(p->box), sw, TRUE, TRUE, 0);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_set_border_width(GTK_CONTAINER(v), 14);
	gtk_container_add(GTK_CONTAINER(sw), v);

	p->empty = label_new("No item chosen", "pane-kind", .5);
	gtk_widget_set_no_show_all(p->empty, TRUE);
	gtk_widget_set_margin_top(p->empty, 40);
	gtk_box_pack_start(GTK_BOX(v), p->empty, FALSE, FALSE, 0);
	p->content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(v), p->content, FALSE, FALSE, 0);

	/* The item: its picture large over its name, or small beside it. */
	p->pic = gtk_image_new();
	p->name = label_new("", "pane-name", big ? .5 : 0);
	gtk_label_set_line_wrap(GTK_LABEL(p->name), TRUE);
	gtk_label_set_line_wrap_mode(GTK_LABEL(p->name), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_lines(GTK_LABEL(p->name), 3);
	gtk_label_set_ellipsize(GTK_LABEL(p->name), PANGO_ELLIPSIZE_MIDDLE);
	gtk_label_set_max_width_chars(GTK_LABEL(p->name), 20);
	gtk_label_set_selectable(GTK_LABEL(p->name), TRUE);
	gtk_widget_set_can_focus(p->name, FALSE);
	p->kind = label_new("", "pane-kind", big ? .5 : 0);
	gtk_label_set_ellipsize(GTK_LABEL(p->kind), PANGO_ELLIPSIZE_END);
	if (big) {
		gtk_label_set_justify(GTK_LABEL(p->name), GTK_JUSTIFY_CENTER);
		gtk_widget_set_size_request(p->pic, -1, PIC_H);
		gtk_box_pack_start(GTK_BOX(p->content), p->pic, FALSE, FALSE, 4);
		gtk_box_pack_start(GTK_BOX(p->content), p->name, FALSE, FALSE, 4);
		gtk_box_pack_start(GTK_BOX(p->content), p->kind, FALSE, FALSE, 0);
	} else {
		GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
		gtk_widget_set_size_request(p->pic, 48, 48);
		gtk_box_pack_start(GTK_BOX(h), p->pic, FALSE, FALSE, 0);
		GtkWidget *nv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
		gtk_widget_set_valign(nv, GTK_ALIGN_CENTER);
		gtk_box_pack_start(GTK_BOX(nv), p->name, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(nv), p->kind, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(h), nv, TRUE, TRUE, 0);
		gtk_box_pack_start(GTK_BOX(p->content), h, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(p->content), rule(), FALSE, FALSE, 0);

	/* Information */
	GtkWidget *ih = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(ih), label_new("Information", "pane-head", 0), TRUE, TRUE, 0);
	p->more_link = gtk_button_new_with_label("Show More");
	add_class(p->more_link, "link");
	gtk_widget_set_focus_on_click(p->more_link, FALSE);
	g_signal_connect(p->more_link, "clicked", G_CALLBACK(on_more_link), p);
	gtk_box_pack_end(GTK_BOX(ih), p->more_link, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p->content), ih, FALSE, FALSE, 0);
	p->grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(p->grid), 4);
	gtk_grid_set_column_spacing(GTK_GRID(p->grid), 10);
	gtk_widget_set_margin_top(p->grid, 6);
	for (int r = 0; r < N_ROWS; r++) {
		p->keys[r] = label_new(row_names[r], "key", 0);
		gtk_widget_set_valign(p->keys[r], GTK_ALIGN_START);
		p->vals[r] = label_new("", "pane-value", 1);
		gtk_widget_set_hexpand(p->vals[r], TRUE);
		gtk_label_set_line_wrap(GTK_LABEL(p->vals[r]), TRUE);
		gtk_label_set_line_wrap_mode(GTK_LABEL(p->vals[r]), PANGO_WRAP_WORD_CHAR);
		gtk_label_set_justify(GTK_LABEL(p->vals[r]), GTK_JUSTIFY_RIGHT);
		gtk_label_set_max_width_chars(GTK_LABEL(p->vals[r]), 22);
		gtk_widget_set_no_show_all(p->keys[r], TRUE);
		gtk_widget_set_no_show_all(p->vals[r], TRUE);
		gtk_grid_attach(GTK_GRID(p->grid), p->keys[r], 0, r, 1, 1);
		gtk_grid_attach(GTK_GRID(p->grid), p->vals[r], 1, r, 1, 1);
	}
	gtk_box_pack_start(GTK_BOX(p->content), p->grid, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p->content), rule(), FALSE, FALSE, 0);

	/* Tags */
	GtkWidget *th = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(th), label_new("Tags", "pane-head", 0), TRUE, TRUE, 0);
	GtkWidget *add = gtk_button_new_with_label("Add Tags…");
	add_class(add, "link");
	gtk_widget_set_focus_on_click(add, FALSE);
	g_signal_connect(add, "clicked", G_CALLBACK(on_add_tags), p);
	gtk_box_pack_end(GTK_BOX(th), add, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p->content), th, FALSE, FALSE, 0);
	p->tags_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_margin_top(p->tags_box, 6);
	gtk_box_pack_start(GTK_BOX(p->content), p->tags_box, FALSE, FALSE, 0);
	p->tags_names = label_new("", "pane-kind", 0);
	gtk_label_set_line_wrap(GTK_LABEL(p->tags_names), TRUE);
	gtk_box_pack_start(GTK_BOX(p->content), p->tags_names, FALSE, FALSE, 4);

	/* Quick actions, at the bottom */
	p->actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	gtk_widget_set_halign(p->actions, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_bottom(p->actions, 8);
	gtk_widget_set_margin_top(p->actions, 6);
	p->rotate_btn = action_button("rotate-left", "Rotate Left");
	gtk_widget_set_tooltip_text(p->rotate_btn, "Turn it a quarter to the left, without losing anything of it");
	g_signal_connect(p->rotate_btn, "clicked", G_CALLBACK(on_rotate), p);
	gtk_widget_set_no_show_all(p->rotate_btn, TRUE);
	gtk_widget_show_all(gtk_bin_get_child(GTK_BIN(p->rotate_btn)));
	gtk_box_pack_start(GTK_BOX(p->actions), p->rotate_btn, FALSE, FALSE, 0);
	p->markup_btn = action_button("markup", "Markup");
	gtk_widget_set_tooltip_text(p->markup_btn, "Draw, write and sign on it, crop and turn it, in Pictures");
	g_signal_connect(p->markup_btn, "clicked", G_CALLBACK(on_markup), p);
	gtk_widget_set_no_show_all(p->markup_btn, TRUE);
	gtk_widget_show_all(gtk_bin_get_child(GTK_BIN(p->markup_btn)));
	gtk_box_pack_start(GTK_BOX(p->actions), p->markup_btn, FALSE, FALSE, 0);
	GtkWidget *more = action_button("more-actions", "More…");
	g_signal_connect(more, "clicked", G_CALLBACK(on_more), p);
	gtk_box_pack_start(GTK_BOX(p->actions), more, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(p->box), p->actions, FALSE, FALSE, 0);
	gtk_widget_show_all(p->box);
	gtk_widget_hide(p->content);
	gtk_widget_hide(p->actions);
	gtk_widget_show(p->empty);
	return p;
}

GtkWidget *preview_widget(Preview *p)
{
	return p->box;
}

void preview_free(Preview *p)
{
	gtk_widget_destroy(p->box);
}
