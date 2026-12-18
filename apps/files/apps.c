/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Files and G4 Linux's other programs: Markup in Pictures for pictures and PDFs
 * (g4-pictures --markup), Share > Mail (g4-mail --attach), and Compress (g4-archive
 * --compress), the new zip chosen once it's there. Each is offered only where its
 * program is installed: looked for at start (a moment's PATH search), and again, at
 * most every few seconds, when a menu or the preview asks, so one installed from the
 * App Store while Files is open shows up. */
#include "files.h"
#include <string.h>

gboolean have_pictures, have_mail, have_archive;
static gint64 looked;

void apps_init(void)
{
	looked = g_get_monotonic_time();
	char *p = g_find_program_in_path("g4-pictures");
	have_pictures = p != NULL;
	g_free(p);
	p = g_find_program_in_path("g4-mail");
	have_mail = p != NULL;
	g_free(p);
	p = g_find_program_in_path("g4-archive");
	have_archive = p != NULL;
	g_free(p);
}

void apps_refresh(void)
{
	if (g_get_monotonic_time() - looked < 3 * G_USEC_PER_SEC)
		return;
	gboolean mail = have_mail;
	apps_init();
	if (mail != have_mail)
		win_apps_changed();     /* the toolbars' Share button */
}

static void run(GtkWindow *parent, GPtrArray *argv, const char *what)
{
	g_ptr_array_add(argv, NULL);
	GError *err = NULL;
	if (!g_spawn_async(NULL, (char **)argv->pdata, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &err)) {
		show_error(parent, what, err->message);
		g_error_free(err);
	}
}

/* ---- Markup ---- */

gboolean markup_can(Entry *e)
{
	if (!have_pictures || !e || e->is_dir || e->is_app || !g_file_peek_path(e->file) || !e->type)
		return FALSE;
	return !strcmp(e->type, "application/pdf") || (g_str_has_prefix(e->type, "image/") && e->can_thumb);
}

/* The thumbnail follows by itself: when Pictures saves, the folder's watch sees the file
 * change, and its row is read again with a new thumbnail. */
void markup_open(GtkWindow *parent, GFile *file)
{
	const char *path = g_file_peek_path(file);
	if (!path)
		return;
	GPtrArray *argv = g_ptr_array_new();
	g_ptr_array_add(argv, (char *)"g4-pictures");
	g_ptr_array_add(argv, (char *)"--markup");
	g_ptr_array_add(argv, (char *)"--");
	g_ptr_array_add(argv, (char *)path);
	run(parent, argv, "Markup couldn’t be opened.");
	g_ptr_array_unref(argv);
}

/* Pictures and PDFs open in Pictures (Quick View's button). */
gboolean pictures_opens(Entry *e)
{
	return have_pictures && e && !e->is_dir && e->type && g_file_peek_path(e->file) &&
	       (!strcmp(e->type, "application/pdf") || g_str_has_prefix(e->type, "image/"));
}

void pictures_open(GtkWindow *parent, GFile *file)
{
	GPtrArray *argv = g_ptr_array_new();
	g_ptr_array_add(argv, (char *)"g4-pictures");
	g_ptr_array_add(argv, (char *)"--");
	g_ptr_array_add(argv, (char *)g_file_peek_path(file));
	run(parent, argv, "Pictures couldn’t be opened.");
	g_ptr_array_unref(argv);
}

/* ---- Share ---- */

/* Mail takes files (not folders: compress those first), on this Mac's disks. */
gboolean share_can(GList *entries)
{
	if (!have_mail || !entries)
		return FALSE;
	for (GList *l = entries; l; l = l->next) {
		Entry *e = l->data;
		if (e->is_dir || !g_file_peek_path(e->file))
			return FALSE;
	}
	return TRUE;
}

void share_mail(GtkWindow *parent, GList *entries)
{
	if (!share_can(entries))
		return;
	GPtrArray *argv = g_ptr_array_new();
	g_ptr_array_add(argv, (char *)"g4-mail");
	g_ptr_array_add(argv, (char *)"--attach");
	for (GList *l = entries; l; l = l->next)
		g_ptr_array_add(argv, (char *)g_file_peek_path(((Entry *)l->data)->file));
	run(parent, argv, "Mail couldn’t be opened.");
	g_ptr_array_unref(argv);
}

static void on_mail_item(GtkMenuItem *mi, Win *w)
{
	(void)mi;
	GList *sel = win_selected(w);
	share_mail(GTK_WINDOW(w->window), sel);
	g_list_free(sel);
}

/* Share's menu: Mail (the toolbar's button, and the context menu's Share). */
GtkWidget *share_menu(Win *w, GList *entries)
{
	GtkWidget *menu = gtk_menu_new();
	GtkWidget *mi = gtk_menu_item_new_with_label("Mail");
	gtk_widget_set_tooltip_text(mi, entries && !share_can(entries) ? "Mail sends files: compress a folder first" : NULL);
	gtk_widget_set_sensitive(mi, share_can(entries));
	g_signal_connect(mi, "activate", G_CALLBACK(on_mail_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	gtk_widget_show_all(menu);
	return menu;
}

/* ---- Compress ---- */

gboolean compress_can(Win *w, GList *entries)
{
	GFile *dir = win_target_dir(w);
	if (!have_archive || !entries || file_is_trash(dir) || file_is_virtual(dir))
		return FALSE;
	for (GList *l = entries; l; l = l->next)
		if (!g_file_peek_path(((Entry *)l->data)->file))
			return FALSE;
	return TRUE;
}

char *compress_label(GList *entries)
{
	guint n = g_list_length(entries);
	return n == 1 ? g_strdup_printf("Compress “%s”", ((Entry *)entries->data)->name)
		      : g_strdup_printf("Compress %u Items", n);
}

/* The name Archive Utility will give the zip: "NAME.zip" for one item, "Archive.zip" for
 * several, numbered ("NAME 2.zip") if that's taken, so it can be chosen once it's there. */
static GFile *zip_to_come(GList *entries)
{
	Entry *first = entries->data;
	GFile *dir = g_file_get_parent(first->file);
	if (!dir)
		return NULL;
	char *stem = entries->next ? g_strdup("Archive") : g_file_get_basename(first->file);
	GFile *out = NULL;
	for (int n = 1; n < 10000 && !out; n++) {
		char *name = n == 1 ? g_strdup_printf("%s.zip", stem) : g_strdup_printf("%s %d.zip", stem, n);
		GFile *f = g_file_get_child(dir, name);
		g_free(name);
		if (!g_file_query_exists(f, NULL))
			out = f;
		else
			g_object_unref(f);
	}
	g_free(stem);
	g_object_unref(dir);
	return out;
}

void compress_items(Win *w, GList *entries)
{
	if (!compress_can(w, entries))
		return;
	GFile *zip = zip_to_come(entries);
	if (zip) {
		g_list_free_full(w->select_after, g_object_unref);
		w->select_after = g_list_prepend(NULL, zip);
		w->rename_after = FALSE;
	}
	GPtrArray *argv = g_ptr_array_new();
	g_ptr_array_add(argv, (char *)"g4-archive");
	g_ptr_array_add(argv, (char *)"--compress");
	g_ptr_array_add(argv, (char *)"--");
	for (GList *l = entries; l; l = l->next)
		g_ptr_array_add(argv, (char *)g_file_peek_path(((Entry *)l->data)->file));
	run(GTK_WINDOW(w->window), argv, "Archive Utility couldn’t be opened.");
	g_ptr_array_unref(argv);
}
