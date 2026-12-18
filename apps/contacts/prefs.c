/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Contacts' settings (~/.config/g4linux/contacts.ini) and their window: General (how
 * names are shown and sorted) and Accounts. */
#include "contacts.h"

static GtkWidget *prefs, *pages;

static char *prefs_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "contacts.ini", NULL);
}

void prefs_load(void)
{
	g_autofree char *path = prefs_path();
	g_autoptr(GKeyFile) k = g_key_file_new();
	sort_by_first = FALSE;
	first_name_last = FALSE;
	if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL))
		return;
	sort_by_first = g_key_file_get_boolean(k, "Contacts", "sort-by-first-name", NULL);
	first_name_last = g_key_file_get_boolean(k, "Contacts", "last-name-first", NULL);
}

void prefs_save(void)
{
	g_autofree char *path = prefs_path();
	g_autofree char *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_load_from_file(k, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_boolean(k, "Contacts", "sort-by-first-name", sort_by_first);
	g_key_file_set_boolean(k, "Contacts", "last-name-first", first_name_last);
	g_key_file_save_to_file(k, path, NULL);
}

static void resort(void)
{
	prefs_save();
	for (guint i = 0; i < books->len; i++) {
		Book *b = books->pdata[i];
		for (guint k = 0; k < b->cards->len; k++)
			contact_refresh(b->cards->pdata[k]);
	}
	window_refresh();
}

static void on_sort(GtkComboBox *c, gpointer u) { (void)u; sort_by_first = gtk_combo_box_get_active(c) == 1; resort(); }
static void on_order(GtkComboBox *c, gpointer u) { (void)u; first_name_last = gtk_combo_box_get_active(c) == 1; resort(); }

static void accounts_changed(const char *id, gpointer u)
{
	(void)id; (void)u;
	store_rescan();
	store_watch(NULL);
	window_reload_books();
	window_sync(TRUE);
}

static GtkWidget *general_page(void)
{
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 10);
	gtk_grid_set_column_spacing(GTK_GRID(g), 12);
	gtk_container_set_border_width(GTK_CONTAINER(g), 22);
	gtk_widget_set_halign(g, GTK_ALIGN_CENTER);
	GtkWidget *l = gtk_label_new("Show first name:");
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	GtkWidget *order = gtk_combo_box_text_new();
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(order), "Before last name");
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(order), "Following last name");
	gtk_combo_box_set_active(GTK_COMBO_BOX(order), first_name_last);
	g_signal_connect(order, "changed", G_CALLBACK(on_order), NULL);
	gtk_grid_attach(GTK_GRID(g), l, 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), order, 1, 0, 1, 1);
	l = gtk_label_new("Sort by:");
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	GtkWidget *sort = gtk_combo_box_text_new();
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(sort), "Last name");
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(sort), "First name");
	gtk_combo_box_set_active(GTK_COMBO_BOX(sort), sort_by_first);
	g_signal_connect(sort, "changed", G_CALLBACK(on_sort), NULL);
	gtk_grid_attach(GTK_GRID(g), l, 0, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), sort, 1, 1, 1, 1);
	GtkWidget *note = gtk_label_new("New cards are written as vCard 3.0, which iCloud, Google, Fastmail and "
					"most programs read. Cards made elsewhere keep the version they came in.");
	gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(note), 48);
	gtk_label_set_xalign(GTK_LABEL(note), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
	gtk_grid_attach(GTK_GRID(g), note, 0, 2, 2, 1);
	return g;
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	prefs = NULL;
}

void prefs_open(GtkWindow *parent, int page)
{
	const char *names[] = {"general", "accounts"};
	if (prefs) {
		gtk_stack_set_visible_child_name(GTK_STACK(pages), names[CLAMP(page, 0, 1)]);
		gtk_window_present(GTK_WINDOW(prefs));
		return;
	}
	prefs = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(prefs), "Contacts Settings");
	gtk_window_set_transient_for(GTK_WINDOW(prefs), parent);
	gtk_window_set_destroy_with_parent(GTK_WINDOW(prefs), TRUE);
	gtk_window_set_resizable(GTK_WINDOW(prefs), FALSE);
	gtk_window_set_type_hint(GTK_WINDOW(prefs), GDK_WINDOW_TYPE_HINT_DIALOG);
	g_signal_connect(prefs, "destroy", G_CALLBACK(on_destroy), NULL);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	pages = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(pages), GTK_STACK_TRANSITION_TYPE_NONE);
	gtk_stack_set_vhomogeneous(GTK_STACK(pages), FALSE);
	gtk_stack_add_titled(GTK_STACK(pages), general_page(), "general", "General");
	gtk_stack_add_titled(GTK_STACK(pages), accounts_pane_new(DAV_CARDDAV, accounts_changed, NULL), "accounts", "Accounts");
	GtkWidget *sw = gtk_stack_switcher_new();
	gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(sw), GTK_STACK(pages));
	gtk_widget_set_halign(sw, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(sw, 10);
	gtk_box_pack_start(GTK_BOX(box), sw, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 6);
	gtk_box_pack_start(GTK_BOX(box), pages, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(prefs), box);
	gtk_widget_show_all(prefs);
	gtk_stack_set_visible_child_name(GTK_STACK(pages), names[CLAMP(page, 0, 1)]);
	gtk_window_present(GTK_WINDOW(prefs));
}
