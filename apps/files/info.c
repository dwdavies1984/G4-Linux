/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Get Info: a window about one item. Its tags under its name, then General (kind,
 * size, where, dates), Mac File (a classic Mac file's type, creator and resource fork,
 * from its "._" companion), Name, Open with, Preview, and Sharing & Permissions. A folder's
 * size is added up in a thread, item by item through GIO, while the window shows it
 * growing.
 */
#include "files.h"
#include <pwd.h>
#include <grp.h>
#include <string.h>
#include <unistd.h>

typedef struct {
	GFile *file;
	GCancellable *cancel;
	volatile gint64 bytes;
	volatile gint items;
	volatile gint done;
	GtkWidget *label;    /* weak: NULL once the window is gone */
	guint timer;
} SizeJob;

#define INFO_ATTRS "standard::*,time::*,unix::*,owner::*,access::*,trash::*,id::filesystem"

static void walk(SizeJob *j, GFile *dir)
{
	GFileEnumerator *en = g_file_enumerate_children(dir, "standard::name,standard::type,standard::size,standard::allocated-size",
							G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, j->cancel, NULL);
	GFileInfo *ci;
	GFile *child;
	while (en && !g_cancellable_is_cancelled(j->cancel) && g_file_enumerator_iterate(en, &ci, &child, j->cancel, NULL) && ci) {
		if (!name_is_appledouble(g_file_info_get_name(ci)))   /* part of its file, not an item */
			g_atomic_int_inc(&j->items);
		if (g_file_info_get_file_type(ci) == G_FILE_TYPE_DIRECTORY)
			walk(j, child);
		else
			j->bytes += g_file_info_get_size(ci);
	}
	g_clear_object(&en);
}

static gpointer size_thread(gpointer p)
{
	SizeJob *j = p;
	walk(j, j->file);
	g_atomic_int_set(&j->done, 1);
	return NULL;
}

static void size_text(SizeJob *j, gboolean final)
{
	if (!j->label)
		return;
	char *s = format_size_long((guint64)j->bytes);
	int n = g_atomic_int_get(&j->items);
	char *t = final ? g_strdup_printf("%s for %d %s", s, n, n == 1 ? "item" : "items")
			: g_strdup_printf("Calculating… %s so far", s);
	gtk_label_set_text(GTK_LABEL(j->label), t);
	g_free(t);
	g_free(s);
}

static gboolean size_tick(gpointer p)
{
	SizeJob *j = p;
	gboolean done = g_atomic_int_get(&j->done);
	if (!g_cancellable_is_cancelled(j->cancel))
		size_text(j, done);
	if (!done)
		return G_SOURCE_CONTINUE;
	if (j->label)
		g_object_remove_weak_pointer(G_OBJECT(j->label), (gpointer *)&j->label);
	g_object_unref(j->file);
	g_object_unref(j->cancel);
	g_free(j);
	return G_SOURCE_REMOVE;
}

static void size_start(GFile *f, GtkWidget *label, GtkWidget *win)
{
	SizeJob *j = g_new0(SizeJob, 1);
	j->file = g_object_ref(f);
	j->cancel = g_cancellable_new();
	j->label = label;
	g_object_add_weak_pointer(G_OBJECT(label), (gpointer *)&j->label);
	g_signal_connect_swapped(win, "destroy", G_CALLBACK(g_cancellable_cancel), j->cancel);
	gtk_label_set_text(GTK_LABEL(label), "Calculating…");
	g_thread_unref(g_thread_new("files-size", size_thread, j));
	j->timer = g_timeout_add(300, size_tick, j);
}

/* ---- Pieces ---- */

static void kv(GtkGrid *g, int *row, const char *k, const char *v)
{
	GtkWidget *kl = label_new(k, "key", 1), *vl = label_new(v && *v ? v : "--", NULL, 0);
	gtk_widget_set_valign(kl, GTK_ALIGN_START);
	gtk_label_set_line_wrap(GTK_LABEL(vl), TRUE);
	gtk_label_set_line_wrap_mode(GTK_LABEL(vl), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_selectable(GTK_LABEL(vl), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(vl), 28);
	gtk_widget_set_can_focus(vl, FALSE);
	gtk_grid_attach(g, kl, 0, *row, 1, 1);
	gtk_grid_attach(g, vl, 1, *row, 1, 1);
	(*row)++;
}

static GtkWidget *kv_label(GtkGrid *g, int *row, const char *k)
{
	kv(g, row, k, " ");
	return gtk_grid_get_child_at(g, 1, *row - 1);
}

static GtkWidget *section(GtkWidget *box, const char *title, gboolean open, GtkWidget **content)
{
	GtkWidget *ex = gtk_expander_new(title);
	gtk_expander_set_expanded(GTK_EXPANDER(ex), open);
	GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_widget_set_margin_start(inner, 14);
	gtk_widget_set_margin_top(inner, 6);
	gtk_widget_set_margin_bottom(inner, 6);
	gtk_container_add(GTK_CONTAINER(ex), inner);
	gtk_box_pack_start(GTK_BOX(box), ex, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
	*content = inner;
	return ex;
}

static GtkWidget *kv_grid(GtkWidget *box)
{
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(g), 8);
	gtk_grid_set_row_spacing(GTK_GRID(g), 3);
	gtk_box_pack_start(GTK_BOX(box), g, FALSE, FALSE, 0);
	return g;
}

static char *date_of(GFileInfo *i, const char *attr)
{
	if (!g_file_info_has_attribute(i, attr))
		return NULL;
	return format_date((gint64)g_file_info_get_attribute_uint64(i, attr));
}

static const char *privilege(guint32 mode, int shift)
{
	gboolean r = (mode >> shift) & 4, w = (mode >> shift) & 2;
	return r && w ? "Read & Write" : r ? "Read only" : w ? "Write only (Drop Box)" : "No Access";
}

/* A four-character code as the Mac shows it, ‘TEXT’, with what it means when known. */
static char *mac_code(const char *code, const char *meaning)
{
	char *u = g_convert(code, 4, "UTF-8", "MACINTOSH", NULL, NULL, NULL);
	if (!u) {
		u = g_strndup(code, 4);
		for (char *p = u; *p; p++)
			if ((unsigned char)*p >= 0x80)
				*p = '?';
	}
	for (char *p = u; *p; p++)
		if ((unsigned char)*p < 0x20)
			*p = ' ';
	char *s = meaning ? g_strdup_printf("‘%s’ (%s)", u, meaning) : g_strdup_printf("‘%s’", u);
	g_free(u);
	return s;
}

static const char *mac_type_name(const char *t)
{
	static const char *const TYPES[][2] = {
		{"APPL", "application"}, {"TEXT", "text"}, {"PICT", "PICT picture"}, {"INIT", "system extension"},
		{"cdev", "control panel"}, {"FFIL", "font suitcase"}, {"rsrc", "resources"}, {"SIT!", "StuffIt archive"},
		{"shlb", "shared library"}, {"appe", "background application"}, {"zsys", "System file"},
		{"ttro", "read-only text"}, {"PDF ", "PDF document"}, {"JPEG", "JPEG picture"}, {"GIFf", "GIF picture"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(TYPES); i++)
		if (!memcmp(t, TYPES[i][0], 4))
			return TYPES[i][1];
	return NULL;
}

static const char *mac_creator_name(const char *c)
{
	static const char *const CREATORS[][2] = {
		{"ttxt", "SimpleText"}, {"MSWD", "Microsoft Word"}, {"XCEL", "Microsoft Excel"},
		{"PPT3", "Microsoft PowerPoint"}, {"8BIM", "Adobe Photoshop"}, {"ARTZ", "Adobe Illustrator"},
		{"CARO", "Adobe Acrobat"}, {"MOSS", "Netscape Navigator"}, {"MSIE", "Internet Explorer"},
		{"R*ch", "BBEdit"}, {"SIT!", "StuffIt"}, {"MACS", "the Finder"}, {"TVOD", "QuickTime Player"},
		{"ogle", "PictureViewer"}, {"CWIE", "CodeWarrior"}, {"ToyS", "Script Editor"},
		{"BOBO", "ClarisWorks"}, {"MWII", "MacWrite II"}, {"MPNT", "MacPaint"}, {"FMPR", "FileMaker Pro"},
		{"XPR3", "QuarkXPress"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(CREATORS); i++)
		if (!memcmp(c, CREATORS[i][0], 4))
			return CREATORS[i][1];
	return NULL;
}

static void on_name_activate(GtkEntry *e, gpointer p)
{
	GtkWidget *win = p;
	GFile *f = g_object_get_data(G_OBJECT(win), "file");
	const char *t = gtk_entry_get_text(e);
	const char *old = g_object_get_data(G_OBJECT(e), "old");
	if (*t && g_strcmp0(t, old)) {
		ops_rename(GTK_WINDOW(win), f, t);
		/* The window now describes something renamed: close it, as a fresh one shows the new name. */
		gtk_widget_destroy(win);
	}
}

static void on_change_all(GtkButton *b, gpointer p)
{
	GtkWidget *chooser = p;
	GAppInfo *app = gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(chooser));
	const char *type = g_object_get_data(G_OBJECT(chooser), "type");
	if (!app || !type)
		return;
	GtkWindow *win = GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(b)));
	GtkWidget *d = gtk_message_dialog_new(win, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
					      "Are you sure you want to change all similar documents to open with “%s”?",
					      g_app_info_get_name(app));
	char *desc = g_content_type_get_description(type);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "This change applies to every %s.", desc);
	g_free(desc);
	gtk_dialog_add_button(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL);
	gtk_dialog_add_button(GTK_DIALOG(d), "Continue", GTK_RESPONSE_OK);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
		GError *err = NULL;
		if (!g_app_info_set_as_default_for_type(app, type, &err)) {
			show_error(win, "The change couldn’t be made.", err->message);
			g_error_free(err);
		}
	}
	gtk_widget_destroy(d);
	g_object_unref(app);
}

static gboolean on_info_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)u;
	if ((e->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)) && gdk_keyval_to_lower(e->keyval) == GDK_KEY_w) {
		gtk_widget_destroy(w);
		return TRUE;
	}
	if (e->keyval == GDK_KEY_Escape) {
		gtk_widget_destroy(w);
		return TRUE;
	}
	return FALSE;
}

void info_show(GtkWindow *parent, GFile *file)
{
	(void)parent;
	GError *err = NULL;
	GFileInfo *i = g_file_query_info(file, INFO_ATTRS, 0, NULL, &err);
	if (!i) {
		show_error(parent, "Information about this item couldn’t be read.", err->message);
		g_error_free(err);
		return;
	}
	gboolean trash = file_is_trash(file);
	GFileType ft = g_file_info_get_file_type(i);
	gboolean dir = ft == G_FILE_TYPE_DIRECTORY;
	const char *type = g_file_info_get_content_type(i);
	if (!type)
		type = dir ? "inode/directory" : "application/octet-stream";
	char *name = trash && g_file_peek_path(file) == NULL && !g_file_info_get_display_name(i) ? g_strdup("Trash")
		     : g_strdup(g_file_info_get_display_name(i));
	{
		char *uri = g_file_get_uri(file);
		if (!strcmp(uri, "trash:///")) {
			g_free(name);
			name = g_strdup("Trash");
		}
		g_free(uri);
	}
	GDesktopAppInfo *dapp = NULL;
	const char *path = g_file_peek_path(file);
	if (path && g_str_has_suffix(path, ".desktop"))
		dapp = g_desktop_app_info_new_from_filename(path);
	GIcon *icon = dapp && g_app_info_get_icon(G_APP_INFO(dapp)) ? g_object_ref(g_app_info_get_icon(G_APP_INFO(dapp)))
		     : dir ? file_place_icon(file, TRUE) : NULL;
	if (!icon && g_file_info_get_icon(i))
		icon = g_object_ref(g_file_info_get_icon(i));
	if (!icon)
		icon = g_content_type_get_icon(type);
	const char *kind = dapp ? "Application" : dir ? "Folder" : kind_for_type(type);
	if (g_file_info_get_is_symlink(i))
		kind = "Alias";
	gint64 mtime = (gint64)g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_TIME_MODIFIED);

	GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	add_class(win, "g4-files-aux");
	add_class(win, "info");
	char *title = g_strdup_printf("%s Info", dapp ? g_app_info_get_name(G_APP_INFO(dapp)) : name);
	gtk_window_set_title(GTK_WINDOW(win), title);
	g_free(title);
	gtk_window_set_default_size(GTK_WINDOW(win), 320, 600);
	gtk_window_set_icon_name(GTK_WINDOW(win), "g4-files");
	gtk_application_add_window(app, GTK_WINDOW(win));
	g_object_set_data_full(G_OBJECT(win), "file", g_object_ref(file), g_object_unref);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_info_key), NULL);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(win), sw);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_widget_set_margin_start(box, 12);
	gtk_widget_set_margin_end(box, 12);
	gtk_widget_set_margin_top(box, 12);
	gtk_widget_set_margin_bottom(box, 12);
	gtk_container_add(GTK_CONTAINER(sw), box);

	/* Header */
	GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	GdkPixbuf *thumb = !dir && path ? thumbs_load_now(file, type, mtime, 128) : NULL;
	GdkPixbuf *hp = icon_pixbuf(icon, 48);
	if (thumb) {
		int w = gdk_pixbuf_get_width(thumb), h = gdk_pixbuf_get_height(thumb);
		double k = 48.0 / MAX(w, h);
		hp = gdk_pixbuf_scale_simple(thumb, MAX(1, (int)(w * k)), MAX(1, (int)(h * k)), GDK_INTERP_BILINEAR);
	} else
		g_object_ref(hp);
	gtk_box_pack_start(GTK_BOX(hdr), gtk_image_new_from_pixbuf(hp), FALSE, FALSE, 0);
	g_object_unref(hp);
	GtkWidget *hv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_valign(hv, GTK_ALIGN_CENTER);
	GtkWidget *nl = label_new(dapp ? g_app_info_get_name(G_APP_INFO(dapp)) : name, "name", 0);
	gtk_label_set_ellipsize(GTK_LABEL(nl), PANGO_ELLIPSIZE_MIDDLE);
	gtk_box_pack_start(GTK_BOX(hv), nl, FALSE, FALSE, 0);
	char *hsize = dir ? NULL : g_format_size(g_file_info_get_size(i));
	GtkWidget *hs = label_new(hsize ? hsize : "", "small", 0);
	g_free(hsize);
	gtk_box_pack_start(GTK_BOX(hv), hs, FALSE, FALSE, 0);
	char *md = format_date(mtime), *ml = g_strdup_printf("Modified: %s", md);
	gtk_box_pack_start(GTK_BOX(hv), label_new(ml, "small", 0), FALSE, FALSE, 0);
	g_free(md);
	g_free(ml);
	gtk_box_pack_start(GTK_BOX(hdr), hv, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), hdr, FALSE, FALSE, 6);
	if (path && !trash) {
		/* Tags, under the name, as Catalina's Get Info has them: a dot a colour. */
		GtkWidget *th = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		gtk_box_pack_start(GTK_BOX(th), label_new("Tags:", "key", 0), FALSE, FALSE, 0);
		GList *one = g_list_prepend(NULL, file);
		gtk_box_pack_start(GTK_BOX(th), tags_editor(NULL, one), FALSE, FALSE, 0);
		g_list_free(one);
		gtk_box_pack_start(GTK_BOX(box), th, FALSE, FALSE, 2);
	}
	gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);

	/* General */
	GtkWidget *c;
	section(box, "General:", TRUE, &c);
	GtkWidget *g = kv_grid(c);
	int row = 0;
	kv(GTK_GRID(g), &row, "Kind:", kind);
	if (dir) {
		GtkWidget *sl = kv_label(GTK_GRID(g), &row, "Size:");
		size_start(file, sl, win);
	} else {
		char *s = format_size_long(g_file_info_get_size(i));
		kv(GTK_GRID(g), &row, "Size:", s);
		g_free(s);
	}
	GFile *parent_dir = g_file_get_parent(file);
	char *where = trash ? g_strdup("Trash") : parent_dir ? file_display_path(parent_dir) : g_strdup("--");
	kv(GTK_GRID(g), &row, "Where:", where);
	g_free(where);
	g_clear_object(&parent_dir);
	if (trash) {
		const char *orig = g_file_info_get_attribute_byte_string(i, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
		if (orig) {
			char *o = g_filename_display_name(orig);
			kv(GTK_GRID(g), &row, "Came from:", o);
			g_free(o);
		}
		const char *del = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_TRASH_DELETION_DATE);
		if (del)
			kv(GTK_GRID(g), &row, "Deleted:", del);
	}
	char *created = date_of(i, G_FILE_ATTRIBUTE_TIME_CREATED), *modified = date_of(i, G_FILE_ATTRIBUTE_TIME_MODIFIED),
	     *opened = date_of(i, G_FILE_ATTRIBUTE_TIME_ACCESS);
	kv(GTK_GRID(g), &row, "Created:", created);
	kv(GTK_GRID(g), &row, "Modified:", modified);
	kv(GTK_GRID(g), &row, "Last opened:", opened);
	g_free(created);
	g_free(modified);
	g_free(opened);
	if (g_file_info_get_is_symlink(i)) {
		const char *t = g_file_info_get_symlink_target(i);
		kv(GTK_GRID(g), &row, "Original:", t);
	}
	if (dapp) {
		const char *d = g_app_info_get_description(G_APP_INFO(dapp));
		if (d)
			kv(GTK_GRID(g), &row, "About:", d);
	}
	if (dir && path) {
		GFileInfo *fs = g_file_query_filesystem_info(file, "filesystem::size,filesystem::free", NULL, NULL);
		if (fs) {
			char *cap = g_format_size(g_file_info_get_attribute_uint64(fs, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE));
			char *fr = g_format_size(g_file_info_get_attribute_uint64(fs, G_FILE_ATTRIBUTE_FILESYSTEM_FREE));
			char *disk = g_strdup_printf("%s available of %s", fr, cap);
			kv(GTK_GRID(g), &row, "Disk:", disk);
			g_free(disk);
			g_free(cap);
			g_free(fr);
			g_object_unref(fs);
		}
	}

	/* Mac File: the classic Mac's type and creator, and the resource fork, from its
	 * "._" companion (as Archive Utility writes them). */
	MacInfo mi;
	if (path && !trash && appledouble_read(file, &mi)) {
		section(box, "Mac File:", TRUE, &c);
		GtkWidget *mg = kv_grid(c);
		int mr = 0;
		if (mi.type[0] || mi.creator[0]) {
			char *t = mac_code(mi.type, mac_type_name(mi.type)), *cr = mac_code(mi.creator, mac_creator_name(mi.creator));
			kv(GTK_GRID(mg), &mr, "Type:", t);
			kv(GTK_GRID(mg), &mr, "Creator:", cr);
			g_free(t);
			g_free(cr);
		}
		char *rs = mi.rsrc ? format_size_long(mi.rsrc) : g_strdup("None");
		kv(GTK_GRID(mg), &mr, "Resource fork:", rs);
		g_free(rs);
		if (mi.flags & 0x4000)
			kv(GTK_GRID(mg), &mr, "On the Mac:", "Invisible");
	}

	/* Name */
	section(box, "Name & Extension:", TRUE, &c);
	GtkWidget *ne = gtk_entry_new();
	const char *edit = g_file_info_get_edit_name(i);
	gtk_entry_set_text(GTK_ENTRY(ne), edit ? edit : name);
	g_object_set_data_full(G_OBJECT(ne), "old", g_strdup(edit ? edit : name), g_free);
	gboolean can_rename = !trash && g_file_info_get_attribute_boolean(i, G_FILE_ATTRIBUTE_ACCESS_CAN_RENAME) && path && strcmp(path, "/");
	gtk_widget_set_sensitive(ne, can_rename);
	g_signal_connect(ne, "activate", G_CALLBACK(on_name_activate), win);
	gtk_box_pack_start(GTK_BOX(c), ne, FALSE, FALSE, 0);

	/* Open with */
	if (!dir && !dapp && !trash) {
		section(box, "Open with:", TRUE, &c);
		GtkWidget *ch = gtk_app_chooser_button_new(type);
		gtk_app_chooser_button_set_show_default_item(GTK_APP_CHOOSER_BUTTON(ch), TRUE);
		g_object_set_data_full(G_OBJECT(ch), "type", g_strdup(type), g_free);
		gtk_box_pack_start(GTK_BOX(c), ch, FALSE, FALSE, 0);
		GtkWidget *hint = label_new("Use this application to open all documents like this one.", "small", 0);
		gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
		gtk_label_set_max_width_chars(GTK_LABEL(hint), 34);
		gtk_box_pack_start(GTK_BOX(c), hint, FALSE, FALSE, 0);
		GtkWidget *all = gtk_button_new_with_label("Change All…");
		gtk_widget_set_halign(all, GTK_ALIGN_START);
		g_signal_connect(all, "clicked", G_CALLBACK(on_change_all), ch);
		gtk_box_pack_start(GTK_BOX(c), all, FALSE, FALSE, 0);
	}

	/* Preview */
	section(box, "Preview:", TRUE, &c);
	GdkPixbuf *pv = thumb ? g_object_ref(thumb) : g_object_ref(icon_pixbuf(icon, 128));
	GtkWidget *pimg = gtk_image_new_from_pixbuf(pv);
	g_object_unref(pv);
	gtk_box_pack_start(GTK_BOX(c), pimg, FALSE, FALSE, 4);
	g_clear_object(&thumb);

	/* Sharing & Permissions */
	if (g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_UNIX_MODE)) {
		section(box, "Sharing & Permissions:", TRUE, &c);
		gboolean cr = g_file_info_get_attribute_boolean(i, G_FILE_ATTRIBUTE_ACCESS_CAN_READ);
		gboolean cw = g_file_info_get_attribute_boolean(i, G_FILE_ATTRIBUTE_ACCESS_CAN_WRITE);
		GtkWidget *you = label_new(cr && cw ? "You can read and write" : cr ? "You can only read" : cw ? "You can only write" : "You have no access",
					   "small", 0);
		gtk_box_pack_start(GTK_BOX(c), you, FALSE, FALSE, 0);
		GtkWidget *pg = kv_grid(c);
		int pr = 0;
		guint32 mode = g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_UNIX_MODE);
		guint32 uid = g_file_info_get_attribute_uint32(i, G_FILE_ATTRIBUTE_UNIX_UID);
		const char *user = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_OWNER_USER);
		const char *group = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_OWNER_GROUP);
		GtkWidget *hn = label_new("Name", "key", 0), *hp2 = label_new("Privilege", "key", 0);
		gtk_grid_attach(GTK_GRID(pg), hn, 0, pr, 1, 1);
		gtk_grid_attach(GTK_GRID(pg), hp2, 1, pr++, 1, 1);
		char *un = g_strdup_printf("%s%s", user ? user : "owner", uid == getuid() ? " (Me)" : "");
		gtk_grid_attach(GTK_GRID(pg), label_new(un, NULL, 0), 0, pr, 1, 1);
		gtk_grid_attach(GTK_GRID(pg), label_new(privilege(mode, 6), NULL, 0), 1, pr++, 1, 1);
		g_free(un);
		gtk_grid_attach(GTK_GRID(pg), label_new(group ? group : "group", NULL, 0), 0, pr, 1, 1);
		gtk_grid_attach(GTK_GRID(pg), label_new(privilege(mode, 3), NULL, 0), 1, pr++, 1, 1);
		gtk_grid_attach(GTK_GRID(pg), label_new("everyone", NULL, 0), 0, pr, 1, 1);
		gtk_grid_attach(GTK_GRID(pg), label_new(privilege(mode, 0), NULL, 0), 1, pr++, 1, 1);
		char *oct = g_strdup_printf("%c%c%c%c%c%c%c%c%c%c  (%04o)", dir ? 'd' : '-', mode & 0400 ? 'r' : '-', mode & 0200 ? 'w' : '-',
					    mode & 0100 ? 'x' : '-', mode & 040 ? 'r' : '-', mode & 020 ? 'w' : '-', mode & 010 ? 'x' : '-',
					    mode & 04 ? 'r' : '-', mode & 02 ? 'w' : '-', mode & 01 ? 'x' : '-', mode & 07777);
		GtkWidget *ol = label_new(oct, "small", 0);
		gtk_style_context_add_class(gtk_widget_get_style_context(ol), "key");
		gtk_box_pack_start(GTK_BOX(c), ol, FALSE, FALSE, 2);
		g_free(oct);
	}

	gtk_widget_show_all(win);
	gtk_window_present(GTK_WINDOW(win));
	g_clear_object(&dapp);
	g_object_unref(icon);
	g_free(name);
	g_object_unref(i);
}
