/* Notes' window: the folders on the left, the folder's notes in the middle (pinned
 * first), and the note on the right, with a toolbar over them as the Mac has it. A
 * note is saved a moment after each change, and when another is chosen or Notes
 * closes. */
#include "notes.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
	GtkWindow *win;
	GtkWidget *menubar, *side, *outer, *inner;
	GtkWidget *folders, *notes, *list_stack, *list_empty;
	GtkWidget *search, *date, *editor, *editor_stack;
	GtkWidget *b_sidebar, *b_delete, *b_new, *b_style, *b_check, *b_picture;
	GtkWidget *m_undo, *m_redo, *m_pin, *m_sort[3], *m_sidebar, *m_export[2];
	gint64 folder;          /* the folder shown, or FOLDER_DELETED */
	gint64 note;            /* the note shown, or 0 */
	gboolean dirty, filling, sidebar;
	guint save_id;
	Sort sort;
} Win;

static Win w;
GtkApplication *notes_app;

static void show_note(gint64 id);
static void fill_notes(gint64 select);
static void fill_folders(void);

/* ---- Small things ---- */

static void set_id(gpointer obj, gint64 id)
{
	gint64 *p = g_new(gint64, 1);
	*p = id;
	g_object_set_data_full(G_OBJECT(obj), "notes-id", p, g_free);
}

static gint64 get_id(gpointer obj)
{
	gint64 *p = obj ? g_object_get_data(G_OBJECT(obj), "notes-id") : NULL;
	return p ? *p : 0;
}

static void add_class(GtkWidget *wd, const char *c) { gtk_style_context_add_class(gtk_widget_get_style_context(wd), c); }

static void tell(const char *what, const char *why)
{
	GtkWidget *m = gtk_message_dialog_new(w.win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", what);
	if (why)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", why);
	gtk_window_set_title(GTK_WINDOW(m), "Notes");
	gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
}

static gboolean confirm(const char *what, const char *why, const char *yes)
{
	GtkWidget *m = gtk_message_dialog_new(w.win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s", what);
	if (why)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", why);
	gtk_window_set_title(GTK_WINDOW(m), "Notes");
	gtk_dialog_add_button(GTK_DIALOG(m), "_Cancel", GTK_RESPONSE_CANCEL);
	GtkWidget *b = gtk_dialog_add_button(GTK_DIALOG(m), yes, GTK_RESPONSE_ACCEPT);
	add_class(b, "destructive-action");
	gtk_dialog_set_default_response(GTK_DIALOG(m), GTK_RESPONSE_ACCEPT);
	int r = gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
	return r == GTK_RESPONSE_ACCEPT;
}

/* A name asked for (a folder's), or NULL. */
static char *ask_name(const char *title, const char *label, const char *initial, const char *ok)
{
	GtkWidget *d = gtk_dialog_new_with_buttons(title, w.win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "_Cancel", GTK_RESPONSE_CANCEL, ok, GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(box), 14);
	GtkWidget *l = gtk_label_new(label);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e), initial);
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(e), 28);
	gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), e, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), box);
	gtk_widget_show_all(box);
	char *out = NULL;
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		out = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(e))));
		if (!*out)
			g_clear_pointer(&out, g_free);
	}
	gtk_widget_destroy(d);
	return out;
}

/* When a note was last changed, as the list says it: the time today, "Yesterday",
 * the day this past week, else the date. */
static char *short_date(gint64 t)
{
	g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(t);
	g_autoptr(GDateTime) n = g_date_time_new_now_local();
	if (!d || !n)
		return g_strdup("");
	int days = g_date_time_get_day_of_year(n) - g_date_time_get_day_of_year(d) +
		   (g_date_time_get_year(n) - g_date_time_get_year(d)) * 365;
	if (days <= 0)
		return g_date_time_format(d, "%-l:%M %p");
	if (days == 1)
		return g_strdup("Yesterday");
	if (days < 7)
		return g_date_time_format(d, "%A");
	return g_date_time_format(d, "%x");
}

static char *long_date(gint64 t)
{
	g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(t);
	return d ? g_date_time_format(d, "%-e %B %Y at %-l:%M %p") : g_strdup("");
}

static gboolean searching(void) { return *gtk_entry_get_text(GTK_ENTRY(w.search)) != 0; }

/* ---- Settings: ~/.config/g4linux/notes.ini ---- */

static int set_w = 900, set_h = 600, set_side = 170, set_list = 250;
static gint64 set_folder = FOLDER_NOTES, set_note;

static char *settings_path(void) { return g_build_filename(g_get_user_config_dir(), "g4linux", "notes.ini", NULL); }

static void get_int(GKeyFile *k, const char *key, int lo, int hi, int *out)
{
	GError *e = NULL;
	int v = g_key_file_get_integer(k, "Notes", key, &e);
	if (!e && v >= lo && v <= hi)
		*out = v;
	g_clear_error(&e);
}

static void settings_load(void)
{
	g_autofree char *path = settings_path();
	g_autoptr(GKeyFile) k = g_key_file_new();
	w.sidebar = TRUE;
	w.sort = SORT_EDITED;
	if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL))
		return;
	int sort = w.sort, side = 1;
	get_int(k, "width", 400, 4000, &set_w);
	get_int(k, "height", 300, 4000, &set_h);
	get_int(k, "folders-width", 100, 600, &set_side);
	get_int(k, "list-width", 150, 800, &set_list);
	get_int(k, "sort", 0, 2, &sort);
	get_int(k, "show-folders", 0, 1, &side);
	w.sort = sort;
	w.sidebar = side;
	set_folder = g_key_file_get_int64(k, "Notes", "folder", NULL);
	set_note = g_key_file_get_int64(k, "Notes", "note", NULL);
	if (!set_folder)
		set_folder = FOLDER_NOTES;
}

static void settings_save(void)
{
	g_autofree char *path = settings_path();
	g_autofree char *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) k = g_key_file_new();
	int ww, hh;
	gtk_window_get_size(w.win, &ww, &hh);
	g_key_file_set_integer(k, "Notes", "width", ww);
	g_key_file_set_integer(k, "Notes", "height", hh);
	if (w.sidebar)
		g_key_file_set_integer(k, "Notes", "folders-width", gtk_paned_get_position(GTK_PANED(w.outer)));
	else
		g_key_file_set_integer(k, "Notes", "folders-width", set_side);
	g_key_file_set_integer(k, "Notes", "list-width", gtk_paned_get_position(GTK_PANED(w.inner)));
	g_key_file_set_integer(k, "Notes", "sort", w.sort);
	g_key_file_set_integer(k, "Notes", "show-folders", w.sidebar);
	g_key_file_set_int64(k, "Notes", "folder", w.folder);
	g_key_file_set_int64(k, "Notes", "note", w.note);
	g_key_file_save_to_file(k, path, NULL);
}

/* ---- Saving the note ---- */

static GtkListBoxRow *row_of_note(gint64 id)
{
	for (int i = 0;; i++) {
		GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.notes), i);
		if (!r || get_id(r) == id)
			return r;
	}
}

static void row_fill(GtkListBoxRow *row, NoteInfo *n);

static void save_now(void)
{
	if (w.save_id) {
		g_source_remove(w.save_id);
		w.save_id = 0;
	}
	if (!w.dirty || !w.note)
		return;
	w.dirty = FALSE;
	g_autofree char *plain = NULL, *title = NULL, *snippet = NULL;
	g_autoptr(GPtrArray) pics = g_ptr_array_new_with_free_func(g_free);
	g_autofree char *body = editor_save(w.editor, &plain, &title, &snippet, pics);
	store_note_save(w.note, body, plain, title, snippet, pics);
	/* Its row says the new title, and (sorted by when edited) moves to the top. */
	NoteInfo *n = store_note_info(w.note);
	GtkListBoxRow *row = row_of_note(w.note);
	if (n && row) {
		row_fill(row, n);
		if (w.sort == SORT_EDITED && !n->pinned && !searching()) {
			int top = 0;
			for (GtkListBoxRow *r; (r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.notes), top)) &&
					       g_object_get_data(G_OBJECT(r), "pinned");)
				top++;
			if (gtk_list_box_row_get_index(row) != top) {
				w.filling = TRUE;
				g_object_ref(row);
				gtk_container_remove(GTK_CONTAINER(w.notes), GTK_WIDGET(row));
				gtk_list_box_insert(GTK_LIST_BOX(w.notes), GTK_WIDGET(row), top);
				gtk_list_box_select_row(GTK_LIST_BOX(w.notes), row);
				g_object_unref(row);
				w.filling = FALSE;
			}
		}
		g_autofree char *when = long_date(n->modified);
		gtk_label_set_text(GTK_LABEL(w.date), when);
	}
	note_info_free(n);
}

static gboolean save_later(gpointer u)
{
	(void)u;
	w.save_id = 0;
	save_now();
	return G_SOURCE_REMOVE;
}

static void on_changed(GtkTextBuffer *b, gpointer u)
{
	(void)b; (void)u;
	if (!w.note || w.filling)
		return;
	w.dirty = TRUE;
	if (w.save_id)
		g_source_remove(w.save_id);
	w.save_id = g_timeout_add(700, save_later, NULL);
}

/* ---- The list of notes ---- */

static void row_fill(GtkListBoxRow *row, NoteInfo *n)
{
	GtkWidget *old = gtk_bin_get_child(GTK_BIN(row));
	if (old)
		gtk_widget_destroy(old);
	g_object_set_data(G_OBJECT(row), "pinned", GINT_TO_POINTER(n->pinned && !n->deleted));
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *t = gtk_label_new(*n->title ? n->title : "New Note");
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_END);
	add_class(t, "note-title");
	GtkWidget *meta = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	g_autofree char *when = short_date(w.sort == SORT_CREATED ? n->created : n->modified);
	GtkWidget *d = gtk_label_new(when);
	add_class(d, "note-date");
	const char *line = *n->snippet ? n->snippet : n->picture ? "1 picture" : "No additional text";
	GtkWidget *s = gtk_label_new(line);
	gtk_label_set_xalign(GTK_LABEL(s), 0);
	gtk_label_set_ellipsize(GTK_LABEL(s), PANGO_ELLIPSIZE_END);
	add_class(s, "note-snippet");
	gtk_box_pack_start(GTK_BOX(meta), d, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(meta), s, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(v), t, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), meta, FALSE, FALSE, 0);
	if (searching() || w.folder == FOLDER_DELETED) {
		/* Found anywhere: where it is. */
		g_autofree char *fname = n->deleted ? g_strdup("Recently Deleted") : store_folder_name(n->folder);
		GtkWidget *f = gtk_label_new(fname);
		gtk_label_set_xalign(GTK_LABEL(f), 0);
		add_class(f, "note-folder");
		gtk_box_pack_start(GTK_BOX(v), f, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(h), v, TRUE, TRUE, 0);
	if (n->picture) {
		g_autoptr(GdkPixbuf) thumb = picture_thumbnail(n->picture, 40);
		if (thumb) {
			GtkWidget *img = gtk_image_new_from_pixbuf(thumb);
			add_class(img, "note-thumb");
			gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
			gtk_box_pack_end(GTK_BOX(h), img, FALSE, FALSE, 0);
		}
	}
	gtk_container_add(GTK_CONTAINER(row), h);
	gtk_widget_show_all(h);
}

static void notes_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)u;
	gboolean pinned = g_object_get_data(G_OBJECT(row), "pinned") != NULL;
	gboolean was = before && g_object_get_data(G_OBJECT(before), "pinned") != NULL;
	GtkWidget *cur = gtk_list_box_row_get_header(row);
	const char *want = NULL;
	if (pinned && !before)
		want = "Pinned";
	else if (!pinned && was)
		want = "Notes";
	if (!want) {
		if (cur)
			gtk_list_box_row_set_header(row, NULL);
		return;
	}
	if (cur && !g_strcmp0(gtk_label_get_text(GTK_LABEL(cur)), want))
		return;
	GtkWidget *l = gtk_label_new(want);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	add_class(l, "list-heading");
	gtk_list_box_row_set_header(row, l);
}

static void fill_notes(gint64 select)
{
	save_now();
	w.filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w.notes));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	const char *q = gtk_entry_get_text(GTK_ENTRY(w.search));
	g_autoptr(GPtrArray) notes = store_notes(w.folder, q, w.sort);
	GtkListBoxRow *pick = NULL;
	for (guint i = 0; i < notes->len; i++) {
		NoteInfo *n = notes->pdata[i];
		GtkWidget *row = gtk_list_box_row_new();
		set_id(row, n->id);
		row_fill(GTK_LIST_BOX_ROW(row), n);
		gtk_widget_show(row);
		gtk_list_box_insert(GTK_LIST_BOX(w.notes), row, -1);
		/* The note asked for, else the first. */
		if (!pick || n->id == select)
			pick = GTK_LIST_BOX_ROW(row);
	}
	gtk_label_set_text(GTK_LABEL(w.list_empty), searching() ? "No Results" : "No Notes");
	gtk_stack_set_visible_child_name(GTK_STACK(w.list_stack), notes->len ? "list" : "empty");
	if (pick)
		gtk_list_box_select_row(GTK_LIST_BOX(w.notes), pick);
	w.filling = FALSE;
	show_note(pick ? get_id(pick) : 0);
}

static void on_note_selected(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb; (void)u;
	if (w.filling)
		return;
	if (row && get_id(row) == w.note)
		return;
	save_now();
	show_note(row ? get_id(row) : 0);
}

static void update_buttons(void)
{
	gboolean have = w.note != 0, deleted = w.folder == FOLDER_DELETED && !searching();
	gtk_widget_set_sensitive(w.b_delete, have);
	gtk_widget_set_sensitive(w.b_style, have && !deleted);
	gtk_widget_set_sensitive(w.b_check, have && !deleted);
	gtk_widget_set_sensitive(w.b_picture, have && !deleted);
	gtk_widget_set_sensitive(w.b_new, TRUE);
	for (int i = 0; i < 2; i++)
		gtk_widget_set_sensitive(w.m_export[i], have);
}

static void show_note(gint64 id)
{
	if (w.save_id)
		save_now();
	w.note = id;
	NoteInfo *n = id ? store_note_info(id) : NULL;
	if (!n) {
		w.note = 0;
		gtk_stack_set_visible_child_name(GTK_STACK(w.editor_stack), "none");
		update_buttons();
		return;
	}
	g_autofree char *body = store_note_body(id);
	w.filling = TRUE;
	editor_load(w.editor, body);
	w.filling = FALSE;
	w.dirty = FALSE;
	g_autofree char *when = long_date(n->modified);
	gtk_label_set_text(GTK_LABEL(w.date), when);
	/* A deleted note is for reading; put back, it can be changed again. */
	gtk_text_view_set_editable(GTK_TEXT_VIEW(w.editor), !n->deleted);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(w.editor), !n->deleted);
	gtk_stack_set_visible_child_name(GTK_STACK(w.editor_stack), "note");
	note_info_free(n);
	update_buttons();
}

/* ---- Folders ---- */

static GtkWidget *folder_row(gint64 id, const char *name, int count, const char *icon)
{
	GtkWidget *row = gtk_list_box_row_new();
	set_id(row, id);
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
	GtkWidget *img = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU);
	add_class(img, "folder-icon");
	GtkWidget *l = gtk_label_new(name);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	char num[16];
	g_snprintf(num, sizeof num, "%d", count);
	GtkWidget *c = gtk_label_new(num);
	add_class(c, "folder-count");
	gtk_box_pack_start(GTK_BOX(h), img, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(h), l, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(h), c, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(row), h);
	gtk_widget_show_all(row);
	return row;
}

static void fill_folders(void)
{
	w.filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w.folders));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	g_autoptr(GPtrArray) fs = store_folders();
	GtkWidget *pick = NULL;
	for (guint i = 0; i < fs->len; i++) {
		Folder *f = fs->pdata[i];
		GtkWidget *row = folder_row(f->id, f->name, f->count, "folder-symbolic");
		gtk_list_box_insert(GTK_LIST_BOX(w.folders), row, -1);
		if (f->id == w.folder)
			pick = row;
	}
	int deleted = store_deleted_count();
	if (deleted || w.folder == FOLDER_DELETED) {
		GtkWidget *row = folder_row(FOLDER_DELETED, "Recently Deleted", deleted, "user-trash-symbolic");
		gtk_list_box_insert(GTK_LIST_BOX(w.folders), row, -1);
		if (w.folder == FOLDER_DELETED)
			pick = row;
	}
	if (!pick) {
		w.folder = FOLDER_NOTES;
		pick = GTK_WIDGET(gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.folders), 0));
	}
	if (pick)
		gtk_list_box_select_row(GTK_LIST_BOX(w.folders), GTK_LIST_BOX_ROW(pick));
	w.filling = FALSE;
}

static void folder_heading(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)u;
	if (before || gtk_list_box_row_get_header(row))
		return;
	GtkWidget *l = gtk_label_new("On My Mac");
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	add_class(l, "list-heading");
	gtk_list_box_row_set_header(row, l);
}

static void on_folder_selected(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb; (void)u;
	if (w.filling || !row)
		return;
	gint64 id = get_id(row);
	if (id == w.folder && !searching())
		return;
	w.folder = id;
	if (searching()) {
		w.filling = TRUE;
		gtk_entry_set_text(GTK_ENTRY(w.search), "");
		w.filling = FALSE;
	}
	fill_notes(0);
}

/* ---- Commands ---- */

static void cmd_new_note(void)
{
	save_now();
	gint64 folder = w.folder == FOLDER_DELETED ? FOLDER_NOTES : w.folder;
	gint64 id = store_note_new(folder);
	if (!id)
		return;
	w.folder = folder;
	w.filling = TRUE;
	gtk_entry_set_text(GTK_ENTRY(w.search), "");
	w.filling = FALSE;
	fill_folders();
	fill_notes(id);
	gtk_widget_grab_focus(w.editor);
}

void notes_new_note(void) { cmd_new_note(); }

/* Choose the note after (or before) the one going, once it's gone. */
static gint64 neighbour(gint64 id)
{
	GtkListBoxRow *r = row_of_note(id);
	if (!r)
		return 0;
	int i = gtk_list_box_row_get_index(r);
	GtkListBoxRow *n = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.notes), i + 1);
	if (!n && i > 0)
		n = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.notes), i - 1);
	return n ? get_id(n) : -1;
}

static void cmd_delete_note(void)
{
	if (!w.note)
		return;
	save_now();
	NoteInfo *n = store_note_info(w.note);
	if (!n)
		return;
	gint64 next = neighbour(w.note);
	if (n->deleted) {
		g_autofree char *what = g_strdup_printf("Delete “%s” for good?", *n->title ? n->title : "New Note");
		if (!confirm(what, "It can’t be put back.", "_Delete")) {
			note_info_free(n);
			return;
		}
		store_note_destroy(n->id);
	} else {
		store_note_trash(n->id);
	}
	note_info_free(n);
	w.note = 0;
	fill_folders();
	fill_notes(next);
}

static void cmd_pin(void)
{
	if (!w.note)
		return;
	save_now();
	NoteInfo *n = store_note_info(w.note);
	if (!n || n->deleted) {
		note_info_free(n);
		return;
	}
	store_note_pin(n->id, !n->pinned);
	gint64 id = n->id;
	note_info_free(n);
	fill_notes(id);
}

static void cmd_new_folder(void)
{
	g_autofree char *name = ask_name("New Folder", "Name of the new folder:", "New Folder", "_Make");
	if (!name)
		return;
	gint64 id = store_folder_new(name);
	if (!id)
		return;
	w.folder = id;
	fill_folders();
	fill_notes(0);
}

static void cmd_rename_folder(gint64 id)
{
	if (id <= 0 || id == FOLDER_NOTES)
		return;
	g_autofree char *old = store_folder_name(id);
	g_autofree char *name = ask_name("Rename Folder", "New name for the folder:", old, "_Rename");
	if (!name)
		return;
	store_folder_rename(id, name);
	fill_folders();
}

static void cmd_delete_folder(gint64 id)
{
	if (id <= 0 || id == FOLDER_NOTES)
		return;
	g_autofree char *name = store_folder_name(id);
	g_autofree char *what = g_strdup_printf("Delete the folder “%s”?", name);
	if (!confirm(what, "Its notes go to Recently Deleted, where they wait 30 days.", "_Delete"))
		return;
	save_now();
	store_folder_delete(id);
	if (w.folder == id)
		w.folder = FOLDER_NOTES;
	fill_folders();
	fill_notes(0);
}

static void cmd_recover(gint64 id)
{
	store_note_restore(id);
	fill_folders();
	fill_notes(-1);
}

static void cmd_move(gint64 note, gint64 folder)
{
	save_now();
	store_note_move(note, folder);
	fill_folders();
	fill_notes(-1);
}

static void export_note(gboolean html)
{
	if (!w.note)
		return;
	save_now();
	NoteInfo *n = store_note_info(w.note);
	if (!n)
		return;
	g_autofree char *body = store_note_body(w.note);
	g_autofree char *safe = g_strdup(*n->title ? n->title : "Note");
	g_strdelimit(safe, "/\\:", '-');
	g_autofree char *name = g_strconcat(safe, html ? ".html" : ".txt", NULL);
	GtkWidget *d = gtk_file_chooser_dialog_new(html ? "Export as Web Page" : "Export as Text", w.win,
						   GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel", GTK_RESPONSE_CANCEL,
						   "_Export", GTK_RESPONSE_ACCEPT, NULL);
	gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d), TRUE);
	gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d), name);
	const char *docs = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
	gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), docs ? docs : g_get_home_dir());
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
		g_autofree char *out = html ? export_html(body, n->title) : export_text(body);
		GError *e = NULL;
		if (path && !g_file_set_contents(path, out, -1, &e)) {
			tell("The note couldn’t be exported.", e->message);
			g_clear_error(&e);
		}
	}
	gtk_widget_destroy(d);
	note_info_free(n);
}

static void cmd_export_text(void) { export_note(FALSE); }
static void cmd_export_html(void) { export_note(TRUE); }

static void cmd_picture(void)
{
	if (!w.note || !gtk_text_view_get_editable(GTK_TEXT_VIEW(w.editor)))
		return;
	GtkWidget *d = gtk_file_chooser_dialog_new("Add a Picture", w.win, GTK_FILE_CHOOSER_ACTION_OPEN,
						   "_Cancel", GTK_RESPONSE_CANCEL, "_Add", GTK_RESPONSE_ACCEPT, NULL);
	gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(d), TRUE);
	GtkFileFilter *f = gtk_file_filter_new();
	gtk_file_filter_set_name(f, "Pictures");
	gtk_file_filter_add_pixbuf_formats(f);
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), f);
	const char *pics = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
	gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), pics ? pics : g_get_home_dir());
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(d));
		gtk_widget_destroy(d);
		d = NULL;
		for (GSList *l = files; l; l = l->next) {
			GError *e = NULL;
			if (!editor_insert_picture(w.editor, l->data, &e)) {
				tell("The picture couldn’t be added.", e ? e->message : NULL);
				g_clear_error(&e);
			}
		}
		g_slist_free_full(files, g_free);
	}
	if (d)
		gtk_widget_destroy(d);
	gtk_widget_grab_focus(w.editor);
}

static gboolean editing(void)
{
	return w.note && gtk_text_view_get_editable(GTK_TEXT_VIEW(w.editor));
}

static void para(Para p)
{
	if (!editing())
		return;
	editor_set_para(w.editor, p);
	gtk_widget_grab_focus(w.editor);
}

static void cmd_title(void) { para(P_TITLE); }
static void cmd_heading(void) { para(P_HEADING); }
static void cmd_subheading(void) { para(P_SUBHEADING); }
static void cmd_body(void) { para(P_BODY); }
static void cmd_mono(void) { para(P_MONO); }
static void cmd_bullets(void) { para(P_BULLET); }
static void cmd_dashes(void) { para(P_DASH); }
static void cmd_numbers(void) { para(P_NUMBER); }
static void cmd_checklist(void) { para(P_CHECK); }

static void cmd_checked(void)
{
	if (editing())
		editor_toggle_checked(w.editor);
}

static void inl(int f)
{
	if (editing())
		editor_toggle_inline(w.editor, f);
}

static void cmd_bold(void) { inl(F_BOLD); }
static void cmd_italic(void) { inl(F_ITALIC); }
static void cmd_underline(void) { inl(F_UNDERLINE); }
static void cmd_strike(void) { inl(F_STRIKE); }

static void cmd_indent(void)
{
	if (editing())
		editor_indent(w.editor, 1);
}

static void cmd_outdent(void)
{
	if (editing())
		editor_indent(w.editor, -1);
}

static void cmd_undo(void)
{
	if (editing())
		editor_undo(w.editor);
}

static void cmd_redo(void)
{
	if (editing())
		editor_redo(w.editor);
}

static GtkWidget *focus_widget(void) { return gtk_window_get_focus(w.win); }

static void cmd_cut(void) { if (GTK_IS_WIDGET(focus_widget())) g_signal_emit_by_name(focus_widget(), "cut-clipboard"); }
static void cmd_copy(void) { if (GTK_IS_WIDGET(focus_widget())) g_signal_emit_by_name(focus_widget(), "copy-clipboard"); }

static void cmd_paste(void)
{
	GtkWidget *f = focus_widget();
	if (f == w.editor && editing()) {
		/* A picture copied elsewhere goes in as a picture. */
		GtkClipboard *cb = gtk_widget_get_clipboard(w.editor, GDK_SELECTION_CLIPBOARD);
		if (!gtk_clipboard_wait_is_text_available(cb) && gtk_clipboard_wait_is_image_available(cb)) {
			g_autoptr(GdkPixbuf) p = gtk_clipboard_wait_for_image(cb);
			if (p)
				editor_insert_pixbuf(w.editor, p);
			return;
		}
	}
	if (f && (GTK_IS_TEXT_VIEW(f) || GTK_IS_ENTRY(f)))
		g_signal_emit_by_name(f, "paste-clipboard");
}

static void cmd_select_all(void)
{
	GtkWidget *f = focus_widget();
	if (f == w.editor)
		g_signal_emit_by_name(f, "select-all", TRUE);
	else if (GTK_IS_ENTRY(f))
		gtk_editable_select_region(GTK_EDITABLE(f), 0, -1);
}

static void cmd_find(void)
{
	gtk_widget_grab_focus(w.search);
}

static void cmd_sidebar(void)
{
	w.sidebar = !w.sidebar;
	if (!w.sidebar)
		set_side = gtk_paned_get_position(GTK_PANED(w.outer));
	gtk_widget_set_visible(w.side, w.sidebar);
	if (w.sidebar)
		gtk_paned_set_position(GTK_PANED(w.outer), set_side);
}

static void set_sort(Sort s)
{
	if (w.sort == s)
		return;
	w.sort = s;
	fill_notes(w.note);
}

static void cmd_close(void)
{
	gtk_window_close(w.win);
}

static void cmd_quit(void)
{
	notes_quit();
}

/* Quit: save, then end (not just close the window, after which Notes would stay
 * running a while: linger.h). */
void notes_quit(void)
{
	if (w.win) {
		save_now();
		settings_save();
	}
	g_application_quit(G_APPLICATION(notes_app));
}

/* ---- Menus ---- */

typedef void (*Cmd)(void);

static GtkWidget *item(GtkWidget *menu, const char *label, guint key, GdkModifierType mods, Cmd cmd)
{
	GtkWidget *i = gtk_menu_item_new_with_mnemonic(label);
	if (key)
		gtk_accel_label_set_accel(GTK_ACCEL_LABEL(gtk_bin_get_child(GTK_BIN(i))), key, mods);
	if (cmd)
		g_signal_connect_swapped(i, "activate", G_CALLBACK(cmd), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	return i;
}

static void line(GtkWidget *menu) { gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new()); }

static GtkWidget *submenu(GtkWidget *menu, const char *label)
{
	GtkWidget *i = gtk_menu_item_new_with_mnemonic(label);
	GtkWidget *sub = gtk_menu_new();
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(i), sub);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	return sub;
}

static void on_sort_item(GtkCheckMenuItem *i, gpointer u)
{
	if (gtk_check_menu_item_get_active(i))
		set_sort(GPOINTER_TO_INT(u));
}

static void on_edit_menu(GtkWidget *m, gpointer u)
{
	(void)m; (void)u;
	gtk_widget_set_sensitive(w.m_undo, editing() && editor_can_undo(w.editor));
	gtk_widget_set_sensitive(w.m_redo, editing() && editor_can_redo(w.editor));
}

static void on_file_menu(GtkWidget *m, gpointer u)
{
	(void)m; (void)u;
	NoteInfo *n = w.note ? store_note_info(w.note) : NULL;
	gtk_menu_item_set_label(GTK_MENU_ITEM(w.m_pin), n && n->pinned ? "Unpin Note" : "Pin Note");
	gtk_widget_set_sensitive(w.m_pin, n && !n->deleted);
	note_info_free(n);
}

#define C GDK_CONTROL_MASK
#define CS (GDK_CONTROL_MASK | GDK_SHIFT_MASK)

static GtkWidget *menus(void)
{
	GtkWidget *bar = gtk_menu_bar_new();
	GtkWidget *m = submenu(bar, "_File");
	g_signal_connect(m, "show", G_CALLBACK(on_file_menu), NULL);
	item(m, "New Note", GDK_KEY_n, C, cmd_new_note);
	item(m, "New Folder", GDK_KEY_n, CS, cmd_new_folder);
	line(m);
	w.m_pin = item(m, "Pin Note", 0, 0, cmd_pin);
	line(m);
	w.m_export[0] = item(m, "Export as Text…", 0, 0, cmd_export_text);
	w.m_export[1] = item(m, "Export as Web Page…", 0, 0, cmd_export_html);
	line(m);
	item(m, "Close", GDK_KEY_w, C, cmd_close);
	item(m, "Quit Notes", GDK_KEY_q, C, cmd_quit);

	m = submenu(bar, "_Edit");
	g_signal_connect(m, "show", G_CALLBACK(on_edit_menu), NULL);
	w.m_undo = item(m, "Undo", GDK_KEY_z, C, cmd_undo);
	w.m_redo = item(m, "Redo", GDK_KEY_z, CS, cmd_redo);
	line(m);
	item(m, "Cut", GDK_KEY_x, C, cmd_cut);
	item(m, "Copy", GDK_KEY_c, C, cmd_copy);
	item(m, "Paste", GDK_KEY_v, C, cmd_paste);
	item(m, "Select All", GDK_KEY_a, C, cmd_select_all);
	line(m);
	item(m, "Add Picture…", 0, 0, cmd_picture);
	item(m, "Delete Note", GDK_KEY_BackSpace, C, cmd_delete_note);
	line(m);
	item(m, "Find…", GDK_KEY_f, C, cmd_find);

	m = submenu(bar, "F_ormat");
	item(m, "Title", GDK_KEY_t, CS, cmd_title);
	item(m, "Heading", GDK_KEY_h, CS, cmd_heading);
	item(m, "Subheading", GDK_KEY_j, CS, cmd_subheading);
	item(m, "Body", GDK_KEY_b, CS, cmd_body);
	item(m, "Monostyled", GDK_KEY_m, CS, cmd_mono);
	line(m);
	item(m, "Bulleted List", GDK_KEY_7, CS, cmd_bullets);
	item(m, "Dashed List", GDK_KEY_8, CS, cmd_dashes);
	item(m, "Numbered List", GDK_KEY_9, CS, cmd_numbers);
	line(m);
	item(m, "Checklist", GDK_KEY_l, CS, cmd_checklist);
	item(m, "Mark as Checked", GDK_KEY_u, CS, cmd_checked);
	line(m);
	GtkWidget *sub = submenu(m, "Font");
	item(sub, "Bold", GDK_KEY_b, C, cmd_bold);
	item(sub, "Italic", GDK_KEY_i, C, cmd_italic);
	item(sub, "Underline", GDK_KEY_u, C, cmd_underline);
	item(sub, "Strikethrough", 0, 0, cmd_strike);
	sub = submenu(m, "Indentation");
	item(sub, "Increase", GDK_KEY_bracketright, C, cmd_indent);
	item(sub, "Decrease", GDK_KEY_bracketleft, C, cmd_outdent);

	m = submenu(bar, "_View");
	sub = submenu(m, "Sort Notes By");
	static const char *sorts[3] = {"Date Edited", "Date Created", "Title"};
	GSList *g = NULL;
	for (int i = 0; i < 3; i++) {
		w.m_sort[i] = gtk_radio_menu_item_new_with_label(g, sorts[i]);
		g = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(w.m_sort[i]));
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(w.m_sort[i]), w.sort == (Sort)i);
		g_signal_connect(w.m_sort[i], "toggled", G_CALLBACK(on_sort_item), GINT_TO_POINTER(i));
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), w.m_sort[i]);
	}
	w.m_sidebar = item(m, "Show or Hide Folders", 0, 0, cmd_sidebar);
	gtk_widget_show_all(bar);
	return bar;
}

/* The styles, from the toolbar's Aa button. */
static void on_style_button(GtkButton *b, gpointer u)
{
	(void)u;
	if (!editing())
		return;
	Para cur = editor_get_para(w.editor);
	GtkWidget *m = gtk_menu_new();
	static const struct { const char *label; Para p; } styles[] = {
		{"Title", P_TITLE}, {"Heading", P_HEADING}, {"Subheading", P_SUBHEADING}, {"Body", P_BODY},
		{"Monostyled", P_MONO}, {NULL, 0}, {"• Bulleted List", P_BULLET}, {"– Dashed List", P_DASH},
		{"1. Numbered List", P_NUMBER},
	};
	static const Cmd cmds[] = {cmd_title, cmd_heading, cmd_subheading, cmd_body, cmd_mono, NULL,
				   cmd_bullets, cmd_dashes, cmd_numbers};
	for (guint i = 0; i < G_N_ELEMENTS(styles); i++) {
		if (!styles[i].label) {
			line(m);
			continue;
		}
		GtkWidget *it = gtk_check_menu_item_new_with_label(styles[i].label);
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(it), styles[i].p == cur);
		g_signal_connect_swapped(it, "activate", G_CALLBACK(cmds[i]), NULL);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	}
	gtk_widget_show_all(m);
	gtk_menu_attach_to_widget(GTK_MENU(m), GTK_WIDGET(b), NULL);
	g_signal_connect(m, "deactivate", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(m), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

/* ---- Right-clicks ---- */

static void popup(GtkWidget *m, GdkEvent *e)
{
	gtk_widget_show_all(m);
	g_signal_connect(m, "deactivate", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(m), e);
}

static void on_move_item(GtkMenuItem *i, gpointer u)
{
	(void)u;
	cmd_move(get_id(g_object_get_data(G_OBJECT(i), "note-row")), get_id(i));
}

static void on_recover_item(GtkMenuItem *i, gpointer u)
{
	(void)u;
	cmd_recover(get_id(i));
}

static gboolean on_notes_press(GtkWidget *lb, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 3)
		return FALSE;
	GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(lb), (int)e->y);
	if (!row)
		return FALSE;
	gtk_list_box_select_row(GTK_LIST_BOX(lb), row);
	NoteInfo *n = store_note_info(get_id(row));
	if (!n)
		return TRUE;
	GtkWidget *m = gtk_menu_new();
	if (n->deleted) {
		GtkWidget *r = item(m, "Put Back", 0, 0, NULL);
		set_id(r, n->id);
		g_signal_connect(r, "activate", G_CALLBACK(on_recover_item), NULL);
		item(m, "Delete for Good…", 0, 0, cmd_delete_note);
	} else {
		item(m, n->pinned ? "Unpin Note" : "Pin Note", 0, 0, cmd_pin);
		GtkWidget *sub = submenu(m, "Move To");
		g_autoptr(GPtrArray) fs = store_folders();
		for (guint i = 0; i < fs->len; i++) {
			Folder *f = fs->pdata[i];
			GtkWidget *it = item(sub, f->name, 0, 0, NULL);
			gtk_widget_set_sensitive(it, f->id != n->folder);
			set_id(it, f->id);
			g_object_set_data(G_OBJECT(it), "note-row", row);
			g_signal_connect(it, "activate", G_CALLBACK(on_move_item), NULL);
		}
		line(m);
		item(m, "Export as Text…", 0, 0, cmd_export_text);
		item(m, "Export as Web Page…", 0, 0, cmd_export_html);
		line(m);
		item(m, "Delete", 0, 0, cmd_delete_note);
	}
	note_info_free(n);
	popup(m, (GdkEvent *)e);
	return TRUE;
}

static void on_rename_folder_item(GtkMenuItem *i, gpointer u) { (void)u; cmd_rename_folder(get_id(i)); }
static void on_delete_folder_item(GtkMenuItem *i, gpointer u) { (void)u; cmd_delete_folder(get_id(i)); }

static gboolean on_folders_press(GtkWidget *lb, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 3)
		return FALSE;
	GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(lb), (int)e->y);
	GtkWidget *m = gtk_menu_new();
	item(m, "New Folder", 0, 0, cmd_new_folder);
	gint64 id = row ? get_id(row) : 0;
	if (id > 0 && id != FOLDER_NOTES) {
		line(m);
		GtkWidget *r = item(m, "Rename Folder…", 0, 0, NULL);
		set_id(r, id);
		g_signal_connect(r, "activate", G_CALLBACK(on_rename_folder_item), NULL);
		GtkWidget *d = item(m, "Delete Folder…", 0, 0, NULL);
		set_id(d, id);
		g_signal_connect(d, "activate", G_CALLBACK(on_delete_folder_item), NULL);
	}
	popup(m, (GdkEvent *)e);
	return TRUE;
}

/* ---- Keys: Control, or Command (the Mac's key, Super here) ---- */

static guint plain_key(GdkEventKey *e)
{
	guint kv = 0;
	GdkKeymap *km = gdk_keymap_get_for_display(gdk_window_get_display(e->window));
	if (!gdk_keymap_translate_keyboard_state(km, e->hardware_keycode, 0, e->group, &kv, NULL, NULL, NULL))
		kv = e->keyval;
	return gdk_keyval_to_lower(kv);
}

static gboolean on_key(GtkWidget *wd, GdkEventKey *e, gpointer u)
{
	(void)wd; (void)u;
	GdkModifierType m = e->state;
	gboolean cmd = (m & (GDK_SUPER_MASK | GDK_MOD4_MASK)) != 0;
	gboolean ctrl = (m & GDK_CONTROL_MASK) != 0, shift = (m & GDK_SHIFT_MASK) != 0;
	GtkWidget *focus = focus_widget();
	gboolean in_field = focus && GTK_IS_ENTRY(focus);
	gboolean in_note = focus == w.editor;

	if (!(cmd || ctrl) || (m & GDK_MOD1_MASK)) {
		/* Delete, in the list, deletes the note; Escape leaves a search. */
		if ((e->keyval == GDK_KEY_Delete || e->keyval == GDK_KEY_BackSpace) && focus &&
		    gtk_widget_is_ancestor(focus, w.notes)) {
			cmd_delete_note();
			return TRUE;
		}
		if (e->keyval == GDK_KEY_Escape && in_field && searching()) {
			gtk_entry_set_text(GTK_ENTRY(w.search), "");
			return TRUE;
		}
		return FALSE;
	}
	switch (plain_key(e)) {
	case GDK_KEY_n: shift ? cmd_new_folder() : cmd_new_note(); break;
	case GDK_KEY_f: cmd_find(); break;
	case GDK_KEY_w: cmd_close(); break;
	case GDK_KEY_q: cmd_quit(); break;
	case GDK_KEY_z:
		if (in_field)
			return FALSE;
		shift ? cmd_redo() : cmd_undo();
		break;
	case GDK_KEY_y:
		if (in_field)
			return FALSE;
		cmd_redo();
		break;
	case GDK_KEY_b: shift ? cmd_body() : cmd_bold(); break;
	case GDK_KEY_i: if (shift) return FALSE; cmd_italic(); break;
	case GDK_KEY_u: shift ? cmd_checked() : cmd_underline(); break;
	case GDK_KEY_t: if (!shift) return FALSE; cmd_title(); break;
	case GDK_KEY_h: if (!shift) return FALSE; cmd_heading(); break;
	case GDK_KEY_j: if (!shift) return FALSE; cmd_subheading(); break;
	case GDK_KEY_m: if (!shift) return FALSE; cmd_mono(); break;
	case GDK_KEY_l: if (!shift) return FALSE; cmd_checklist(); break;
	case GDK_KEY_7: if (!shift) return FALSE; cmd_bullets(); break;
	case GDK_KEY_8: if (!shift) return FALSE; cmd_dashes(); break;
	case GDK_KEY_9: if (!shift) return FALSE; cmd_numbers(); break;
	case GDK_KEY_bracketright: cmd_indent(); break;
	case GDK_KEY_bracketleft: cmd_outdent(); break;
	case GDK_KEY_BackSpace:
		if (in_note || in_field)
			return FALSE;
		cmd_delete_note();
		break;
	case GDK_KEY_v:
		if (shift)
			return FALSE;
		if (!in_note && !(cmd && in_field))
			return FALSE;
		cmd_paste();
		break;
	case GDK_KEY_x:
	case GDK_KEY_c:
	case GDK_KEY_a:
		/* Control's are GTK's own; Command's do the same. */
		if (!cmd || ctrl || shift)
			return FALSE;
		if (plain_key(e) == GDK_KEY_x)
			cmd_cut();
		else if (plain_key(e) == GDK_KEY_c)
			cmd_copy();
		else
			cmd_select_all();
		break;
	default:
		return FALSE;
	}
	return TRUE;
}

/* ---- The window ---- */

static GtkWidget *tool(const char *icon, const char *tip, Cmd cmd)
{
	GtkWidget *b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	if (cmd)
		g_signal_connect_swapped(b, "clicked", G_CALLBACK(cmd), NULL);
	return b;
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)e; (void)u;
	if (w.filling)
		return;
	fill_notes(searching() ? -1 : 0);
}

/* The window has gone, and Notes may stay running a while (linger.h): save what is
 * left to save (its parts are still there while "destroy" runs), then forget it all, so
 * that the next window starts as the first did. */
static void on_win_destroy(GtkWidget *wd, gpointer u)
{
	(void)wd;
	(void)u;
	save_now();
	memset(&w, 0, sizeof w);
}

static gboolean on_delete_event(GtkWidget *wd, GdkEvent *e, gpointer u)
{
	(void)wd; (void)e; (void)u;
	save_now();
	settings_save();
	return FALSE;
}

static const char css[] =
	".notes-window .sidebar { border-right: 1px solid @borders; }\n"
	".notes-window .sidebar list { background-color: transparent; }\n"
	".notes-window .sidebar list row { padding: 4px 10px 4px 14px; margin: 0 6px; border-radius: 6px; }\n"
	".notes-window .sidebar list row:selected { background-color: alpha(@theme_fg_color, .13); color: @theme_fg_color; }\n"
	".notes-window .sidebar list row:selected:focus { background-color: @theme_selected_bg_color; color: @theme_selected_fg_color; }\n"
	".notes-window .folder-icon { color: @theme_selected_bg_color; }\n"
	".notes-window row:selected:focus .folder-icon { color: @theme_selected_fg_color; }\n"
	".notes-window .folder-count { opacity: .55; }\n"
	".notes-window .list-heading { font-size: 85%; font-weight: bold; opacity: .55; padding: 10px 14px 3px; }\n"
	".notes-window .new-folder { margin: 6px; }\n"
	".notes-window .notes-list row { padding: 8px 12px 8px 20px; border-bottom: 1px solid alpha(@borders, .8); }\n"
	".notes-window .notes-list row:selected { background-color: alpha(@theme_fg_color, .1); color: @theme_fg_color; }\n"
	".notes-window .notes-list row:selected:focus { background-color: @theme_selected_bg_color; color: @theme_selected_fg_color; }\n"
	".notes-window .note-title { font-weight: bold; }\n"
	".notes-window .note-date { font-weight: 500; opacity: .85; }\n"
	".notes-window .note-snippet, .notes-window .note-folder { opacity: .6; }\n"
	".notes-window .note-folder { font-size: 90%; }\n"
	".notes-window .note-thumb { border-radius: 4px; }\n"
	".notes-window .list-empty { opacity: .45; font-size: 120%; }\n"
	".notes-window .note-pane { background-color: @theme_base_color; }\n"
	".notes-window .note-when { opacity: .5; font-size: 90%; padding: 8px 0 2px; }\n"
	".notes-window .notes-list-pane { border-right: 1px solid @borders; }\n"
	".notes-window .tools { padding: 5px 8px; }\n"
	".notes-window .tools button { min-width: 18px; padding: 3px 9px; }\n"
	".notes-window .tools .style-button > label { font-weight: 600; }\n"
	".notes-window menubar { padding: 0; box-shadow: none; border-bottom: 1px solid @borders; }\n"
	".notes-window menubar > menuitem { padding: 2px 9px; }\n";

static void build(void)
{
	GtkWidget *win = gtk_application_window_new(notes_app);
	w.win = GTK_WINDOW(win);
	gtk_window_set_title(w.win, "Notes");
	gtk_window_set_default_size(w.win, set_w, set_h);
	gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(win), FALSE);
	add_class(win, "notes-window");

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	w.menubar = menus();
	gtk_box_pack_start(GTK_BOX(box), w.menubar, FALSE, FALSE, 0);

	/* The toolbar: the folders, then delete and new, then the note's styles, then
	 * the search. */
	GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	add_class(tb, "primary-toolbar");
	add_class(tb, "tools");
	w.b_sidebar = tool("sidebar-show-symbolic", "Show or hide the folders", cmd_sidebar);
	w.b_delete = tool("user-trash-symbolic", "Delete the note", cmd_delete_note);
	w.b_new = tool("document-edit-symbolic", "New note", cmd_new_note);
	w.b_style = gtk_button_new_with_label("Aa");
	gtk_widget_set_tooltip_text(w.b_style, "Title, headings and lists");
	gtk_widget_set_focus_on_click(w.b_style, FALSE);
	add_class(w.b_style, "style-button");
	g_signal_connect(w.b_style, "clicked", G_CALLBACK(on_style_button), NULL);
	w.b_check = tool("checkbox-checked-symbolic", "Make a checklist", cmd_checklist);
	w.b_picture = tool("image-x-generic-symbolic", "Add a picture", cmd_picture);
	w.search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(w.search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(w.search), 18);
	g_signal_connect(w.search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_start(GTK_BOX(tb), w.b_sidebar, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0), FALSE, FALSE, 6);
	gtk_box_pack_start(GTK_BOX(tb), w.b_delete, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), w.b_new, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0), FALSE, FALSE, 6);
	gtk_box_pack_start(GTK_BOX(tb), w.b_style, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), w.b_check, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), w.b_picture, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(tb), w.search, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), tb, FALSE, FALSE, 0);

	/* The folders. */
	w.side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(w.side, "sidebar");
	w.folders = gtk_list_box_new();
	gtk_list_box_set_header_func(GTK_LIST_BOX(w.folders), folder_heading, NULL, NULL);
	g_signal_connect(w.folders, "row-selected", G_CALLBACK(on_folder_selected), NULL);
	g_signal_connect(w.folders, "button-press-event", G_CALLBACK(on_folders_press), NULL);
	GtkWidget *fsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(fsw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(fsw), w.folders);
	gtk_box_pack_start(GTK_BOX(w.side), fsw, TRUE, TRUE, 0);
	GtkWidget *nf = gtk_button_new_with_label("New Folder");
	gtk_button_set_image(GTK_BUTTON(nf), gtk_image_new_from_icon_name("list-add-symbolic", GTK_ICON_SIZE_MENU));
	gtk_button_set_always_show_image(GTK_BUTTON(nf), TRUE);
	gtk_button_set_relief(GTK_BUTTON(nf), GTK_RELIEF_NONE);
	gtk_widget_set_halign(nf, GTK_ALIGN_START);
	add_class(nf, "new-folder");
	g_signal_connect_swapped(nf, "clicked", G_CALLBACK(cmd_new_folder), NULL);
	gtk_box_pack_end(GTK_BOX(w.side), nf, FALSE, FALSE, 0);

	/* The notes. */
	w.notes = gtk_list_box_new();
	add_class(w.notes, "notes-list");
	gtk_list_box_set_header_func(GTK_LIST_BOX(w.notes), notes_header, NULL, NULL);
	g_signal_connect(w.notes, "row-selected", G_CALLBACK(on_note_selected), NULL);
	g_signal_connect(w.notes, "button-press-event", G_CALLBACK(on_notes_press), NULL);
	GtkWidget *nsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(nsw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(nsw), w.notes);
	w.list_empty = gtk_label_new("No Notes");
	add_class(w.list_empty, "list-empty");
	w.list_stack = gtk_stack_new();
	add_class(w.list_stack, "notes-list-pane");
	gtk_stack_add_named(GTK_STACK(w.list_stack), nsw, "list");
	GtkWidget *empty_bg = gtk_event_box_new();
	add_class(empty_bg, "view");
	gtk_container_add(GTK_CONTAINER(empty_bg), w.list_empty);
	gtk_stack_add_named(GTK_STACK(w.list_stack), empty_bg, "empty");

	/* The note. */
	GtkWidget *pane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(pane, "note-pane");
	w.date = gtk_label_new("");
	add_class(w.date, "note-when");
	w.editor = editor_new();
	g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(w.editor)), "changed", G_CALLBACK(on_changed), NULL);
	GtkWidget *esw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(esw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(esw), w.editor);
	gtk_box_pack_start(GTK_BOX(pane), w.date, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pane), esw, TRUE, TRUE, 0);
	w.editor_stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(w.editor_stack), pane, "note");
	GtkWidget *none = gtk_event_box_new();
	add_class(none, "note-pane");
	gtk_stack_add_named(GTK_STACK(w.editor_stack), none, "none");

	w.inner = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_paned_pack1(GTK_PANED(w.inner), w.list_stack, FALSE, FALSE);
	gtk_paned_pack2(GTK_PANED(w.inner), w.editor_stack, TRUE, FALSE);
	gtk_paned_set_position(GTK_PANED(w.inner), set_list);
	w.outer = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_paned_pack1(GTK_PANED(w.outer), w.side, FALSE, FALSE);
	gtk_paned_pack2(GTK_PANED(w.outer), w.inner, TRUE, FALSE);
	gtk_paned_set_position(GTK_PANED(w.outer), set_side);
	gtk_box_pack_start(GTK_BOX(box), w.outer, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(win), box);

	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete_event), NULL);
	g_signal_connect(win, "destroy", G_CALLBACK(on_win_destroy), NULL);
	gtk_widget_show_all(box);
	gtk_widget_set_visible(w.side, w.sidebar);
}

/* ---- Tests: G4_NOTES_TEST="step,step,..." a step every 0.7 s ---- */

static char **test_steps;
static int test_at;

static gboolean test_step(gpointer u)
{
	(void)u;
	const char *s = test_steps[test_at];
	if (!s) {
		g_strfreev(test_steps);
		test_steps = NULL;
		return G_SOURCE_REMOVE;
	}
	test_at++;
	g_printerr("test: %s\n", s);
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w.editor));
	if (g_str_has_prefix(s, "folder=")) {
		GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.folders), atoi(s + 7));
		if (r)
			gtk_list_box_select_row(GTK_LIST_BOX(w.folders), r);
	} else if (g_str_has_prefix(s, "note=")) {
		GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.notes), atoi(s + 5));
		if (r)
			gtk_list_box_select_row(GTK_LIST_BOX(w.notes), r);
	} else if (g_str_has_prefix(s, "type=")) {
		g_autofree char *t = g_strcompress(s + 5);
		gtk_widget_grab_focus(w.editor);
		gtk_text_buffer_begin_user_action(b);
		gtk_text_buffer_insert_interactive_at_cursor(b, t, -1, TRUE);
		gtk_text_buffer_end_user_action(b);
	} else if (!strcmp(s, "return")) {
		GdkEvent *ev = gdk_event_new(GDK_KEY_PRESS);
		ev->key.window = g_object_ref(gtk_widget_get_window(w.editor));
		ev->key.keyval = GDK_KEY_Return;
		gtk_widget_event(w.editor, ev);
		gdk_event_free(ev);
	} else if (!strcmp(s, "end")) {
		GtkTextIter e;
		gtk_text_buffer_get_end_iter(b, &e);
		gtk_text_buffer_place_cursor(b, &e);
	} else if (g_str_has_prefix(s, "line=")) {
		GtkTextIter e;
		gtk_text_buffer_get_iter_at_line(b, &e, atoi(s + 5));
		gtk_text_buffer_place_cursor(b, &e);
	} else if (!strcmp(s, "selectline")) {
		GtkTextIter a, e;
		gtk_text_buffer_get_iter_at_mark(b, &a, gtk_text_buffer_get_insert(b));
		gtk_text_iter_set_line_offset(&a, 0);
		e = a;
		gtk_text_iter_forward_to_line_end(&e);
		gtk_text_buffer_select_range(b, &a, &e);
	} else if (!strcmp(s, "title")) cmd_title();
	else if (!strcmp(s, "heading")) cmd_heading();
	else if (!strcmp(s, "body")) cmd_body();
	else if (!strcmp(s, "bullets")) cmd_bullets();
	else if (!strcmp(s, "numbers")) cmd_numbers();
	else if (!strcmp(s, "check")) cmd_checklist();
	else if (!strcmp(s, "checked")) cmd_checked();
	else if (!strcmp(s, "bold")) cmd_bold();
	else if (!strcmp(s, "italic")) cmd_italic();
	else if (!strcmp(s, "indent")) cmd_indent();
	else if (!strcmp(s, "undo")) cmd_undo();
	else if (!strcmp(s, "redo")) cmd_redo();
	else if (!strcmp(s, "new")) cmd_new_note();
	else if (!strcmp(s, "pin")) cmd_pin();
	else if (!strcmp(s, "delete")) cmd_delete_note();
	else if (!strcmp(s, "save")) save_now();
	else if (!strcmp(s, "quit")) cmd_quit();
	else if (!strcmp(s, "stylemenu")) gtk_button_clicked(GTK_BUTTON(w.b_style));
	else if (!strcmp(s, "sidebar")) cmd_sidebar();
	else if (g_str_has_prefix(s, "search=")) gtk_entry_set_text(GTK_ENTRY(w.search), s + 7);
	else if (g_str_has_prefix(s, "newfolder=")) {
		w.folder = store_folder_new(s + 10);
		fill_folders();
		fill_notes(0);
	} else if (!strcmp(s, "scroll")) {
		GtkTextIter e;
		gtk_text_buffer_get_end_iter(b, &e);
		gtk_text_buffer_place_cursor(b, &e);
		gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(w.editor), gtk_text_buffer_get_insert(b), 0, TRUE, 0, 1);
	} else if (!strcmp(s, "focuslist")) {
		GtkListBoxRow *r = gtk_list_box_get_selected_row(GTK_LIST_BOX(w.notes));
		if (r)
			gtk_widget_grab_focus(GTK_WIDGET(r));
	}
	else if (g_str_has_prefix(s, "sort=")) set_sort(atoi(s + 5));
	else if (g_str_has_prefix(s, "picture=")) editor_insert_picture(w.editor, s + 8, NULL);
	else if (g_str_has_prefix(s, "export-text=") || g_str_has_prefix(s, "export-html=")) {
		save_now();
		NoteInfo *n = store_note_info(w.note);
		g_autofree char *body = store_note_body(w.note);
		g_autofree char *out = s[7] == 'h' ? export_html(body, n ? n->title : "") : export_text(body);
		g_file_set_contents(s + 12, out, -1, NULL);
		note_info_free(n);
	} else if (g_str_has_prefix(s, "menu=")) {
		GList *tops = gtk_container_get_children(GTK_CONTAINER(w.menubar));
		GtkWidget *top = g_list_nth_data(tops, (guint)atoi(s + 5));
		if (top)
			gtk_menu_shell_select_item(GTK_MENU_SHELL(w.menubar), top);
		g_list_free(tops);
	} else if (!strcmp(s, "nomenu"))
		gtk_menu_shell_deactivate(GTK_MENU_SHELL(w.menubar));
	else if (g_str_has_prefix(s, "dump=")) {
		g_autofree char *body = editor_save(w.editor, NULL, NULL, NULL, NULL);
		g_file_set_contents(s + 5, body, -1, NULL);
	}
	return G_SOURCE_CONTINUE;
}

/* ---- Starting and stopping ---- */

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

void notes_startup(void)
{
	gdk_set_program_class("Notes");
	gtk_window_set_default_icon_name("g4-notes");
	GError *e = NULL;
	if (!store_open(&e)) {
		GtkWidget *m = gtk_message_dialog_new(NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
						      "Notes can’t open its notes.");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", e ? e->message : "");
		gtk_dialog_run(GTK_DIALOG(m));
		gtk_widget_destroy(m);
		g_clear_error(&e);
		exit(1);
	}
	store_tidy();
	settings_load();
	g4_colour_fallback();
	GtkCssProvider *p = gtk_css_provider_new();
	gtk_css_provider_load_from_data(p, css, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(p);
	build();
	w.folder = set_folder;
	fill_folders();
	fill_notes(set_note ? set_note : 0);
	const char *test = g_getenv("G4_NOTES_TEST");
	if (test && *test) {
		test_steps = g_strsplit(test, ",", -1);
		g_timeout_add(700, test_step, NULL);
	}
}

void notes_activate(void)
{
	/* Its window closed and Notes stayed running (linger.h): a new one, at the folder
	 * and note it was showing. */
	if (!w.win) {
		settings_load();
		build();
		w.folder = set_folder;
		fill_folders();
		fill_notes(set_note ? set_note : 0);
	}
	gtk_window_present(w.win);
}

void notes_shutdown(void)
{
	save_now();
	store_close();
}
