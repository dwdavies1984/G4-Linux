/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Contacts' window, laid out as Catalina's: the groups down the side (All Contacts, then
 * each account's and On My Mac's), the people in the middle with search above them, and
 * the card on the right. Drag a person onto a group to add them to it. */
#include "contacts.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"

#include <string.h>

GtkApplication *app;
GtkWidget *main_window;

static GtkWidget *side, *people, *search, *count_label, *status_label, *status_spin;
static Book *cur_book;                  /* NULL: every book */
static Contact *cur_group;
static Contact *cur_person;
static gboolean filling, dark;
static guint sync_timer;
static SyncTarget target;

enum { DRAG_UID = 1 };
static const GtkTargetEntry drag_targets[] = {{(char *)"application/x-g4-contact", GTK_TARGET_SAME_APP, DRAG_UID}};

gboolean window_is_dark(void)
{
	return dark;
}

static void update_dark(void)
{
	GdkRGBA bg;
	if (!gtk_style_context_lookup_color(gtk_widget_get_style_context(main_window), "theme_bg_color", &bg))
		bg = (GdkRGBA){1, 1, 1, 1};
	dark = 0.299 * bg.red + 0.587 * bg.green + 0.114 * bg.blue < 0.5;
}

void window_status(const char *msg, gboolean error)
{
	if (!status_label)
		return;
	g_autofree char *first = g_strndup(msg, strcspn(msg, "\n"));
	gtk_label_set_text(GTK_LABEL(status_label), first);
	gtk_widget_set_tooltip_text(status_label, *msg ? msg : NULL);
	GtkStyleContext *sc = gtk_widget_get_style_context(status_label);
	if (error)
		gtk_style_context_add_class(sc, "error");
	else
		gtk_style_context_remove_class(sc, "error");
}

/* ---- The people ---- */

static void people_row_drag(GtkWidget *w, GdkDragContext *ctx, GtkSelectionData *sel, guint info, guint time, gpointer u)
{
	(void)ctx; (void)info; (void)time; (void)u;
	Contact *c = g_object_get_data(G_OBJECT(w), "contact");
	if (c)
		gtk_selection_data_set(sel, gtk_selection_data_get_target(sel), 8, (const guchar *)c->uid, (gint)strlen(c->uid));
}

static gboolean on_person_press(GtkWidget *w, GdkEventButton *e, gpointer u);

void window_refresh(void)
{
	if (!main_window)
		return;
	filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(people));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	const char *words = gtk_entry_get_text(GTK_ENTRY(search));
	g_autoptr(GPtrArray) list = store_people(cur_book, cur_group, words);
	GtkListBoxRow *sel = NULL;
	for (guint i = 0; i < list->len; i++) {
		Contact *c = list->pdata[i];
		GtkWidget *row = gtk_list_box_row_new();
		GtkWidget *ev = gtk_event_box_new();
		GtkWidget *l = gtk_label_new(NULL);
		/* The name, its sorting part in bold, as the Mac shows it. */
		g_autofree char *mk = NULL;
		if (!c->company && c->first && c->last && *c->first && *c->last) {
			const char *a = first_name_last ? c->last : c->first, *b = first_name_last ? c->first : c->last;
			gboolean bold_a = (sort_by_first != 0) == (first_name_last == 0);
			mk = bold_a ? g_markup_printf_escaped("<b>%s</b> %s", a, b) : g_markup_printf_escaped("%s <b>%s</b>", a, b);
		} else {
			mk = g_markup_printf_escaped("<b>%s</b>", c->display);
		}
		gtk_label_set_markup(GTK_LABEL(l), mk);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
		gtk_box_pack_start(GTK_BOX(box), l, TRUE, TRUE, 0);
		if (c->company) {
			GtkWidget *ic = gtk_image_new_from_icon_name("x-office-address-book-symbolic", GTK_ICON_SIZE_MENU);
			gtk_style_context_add_class(gtk_widget_get_style_context(ic), "dim-label");
			gtk_box_pack_end(GTK_BOX(box), ic, FALSE, FALSE, 0);
		}
		gtk_container_add(GTK_CONTAINER(ev), box);
		gtk_container_add(GTK_CONTAINER(row), ev);
		g_object_set_data(G_OBJECT(row), "contact", c);
		g_object_set_data(G_OBJECT(ev), "contact", c);
		gtk_drag_source_set(ev, GDK_BUTTON1_MASK, drag_targets, 1, GDK_ACTION_COPY);
		gtk_drag_source_set_icon_name(ev, "avatar-default");
		g_signal_connect(ev, "drag-data-get", G_CALLBACK(people_row_drag), NULL);
		g_signal_connect_swapped(ev, "button-press-event", G_CALLBACK(on_person_press), row);
		gtk_widget_show_all(row);
		gtk_container_add(GTK_CONTAINER(people), row);
		if (c == cur_person)
			sel = GTK_LIST_BOX_ROW(row);
	}
	g_autofree char *n = g_strdup_printf("%u card%s", list->len, list->len == 1 ? "" : "s");
	gtk_label_set_text(GTK_LABEL(count_label), n);
	if (sel) {
		gtk_list_box_select_row(GTK_LIST_BOX(people), sel);
	} else if (list->len && !card_editing()) {
		GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(people), 0);
		gtk_list_box_select_row(GTK_LIST_BOX(people), first);
		cur_person = list->pdata[0];
	} else if (!list->len) {
		cur_person = NULL;
	}
	filling = FALSE;
	if (!card_editing() || card_contact() != cur_person)
		card_show(cur_person);
}

static void on_person(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb; (void)u;
	if (filling)
		return;
	Contact *c = row ? g_object_get_data(G_OBJECT(row), "contact") : NULL;
	if (c == cur_person)
		return;
	cur_person = c;
	if (card_editing())
		card_edit(FALSE);       /* keep what was typed, as the Mac does; then this one */
	else
		card_show(c);
}

void window_show(Contact *c)
{
	if (!c)
		return;
	cur_person = c;
	if (cur_book && cur_book != c->book) {
		cur_book = NULL;
		cur_group = NULL;
		gtk_list_box_select_row(GTK_LIST_BOX(side), gtk_list_box_get_row_at_index(GTK_LIST_BOX(side), 0));
	}
	if (cur_group && !group_has(cur_group, c))
		cur_group = NULL;
	gtk_entry_set_text(GTK_ENTRY(search), "");
	window_refresh();
}

/* ---- Menus on a person ---- */

static Contact *menu_contact;

static void act_edit(GtkMenuItem *i, gpointer u) { (void)i; (void)u; card_edit(TRUE); }

static void delete_contact(Contact *c)
{
	if (!c || !book_writable(c->book))
		return;
	GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
					      "Delete the card “%s”?", c->display);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), c->book->account ?
		"It's deleted from the server too, and from your other devices." : "This can't be undone.");
	gtk_dialog_add_button(GTK_DIALOG(m), "Cancel", GTK_RESPONSE_CANCEL);
	GtkWidget *d = gtk_dialog_add_button(GTK_DIALOG(m), "Delete", GTK_RESPONSE_ACCEPT);
	gtk_style_context_add_class(gtk_widget_get_style_context(d), "destructive-action");
	int r = gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
	if (r != GTK_RESPONSE_ACCEPT)
		return;
	if (c == cur_person)
		cur_person = NULL;
	GError *err = NULL;
	if (!contact_delete(c, &err)) {
		window_status(err->message, TRUE);
		g_error_free(err);
	}
	window_refresh();
	window_sync(FALSE);
}

static void act_delete(GtkMenuItem *i, gpointer u) { (void)i; (void)u; delete_contact(menu_contact); }

static void export_cards(GPtrArray *cards, const char *name)
{
	GtkFileChooserNative *fc = gtk_file_chooser_native_new("Export vCard", GTK_WINDOW(main_window), GTK_FILE_CHOOSER_ACTION_SAVE,
							       "Export", "Cancel");
	gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(fc), TRUE);
	g_autofree char *file = g_strconcat(name, ".vcf", NULL);
	gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(fc), file);
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
		GError *err = NULL;
		if (!export_vcf(cards, path, &err)) {
			window_status(err->message, TRUE);
			g_error_free(err);
		}
	}
	g_object_unref(fc);
}

static void act_export(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	if (!menu_contact)
		return;
	g_autoptr(GPtrArray) one = g_ptr_array_new();
	g_ptr_array_add(one, menu_contact);
	export_cards(one, menu_contact->display);
}

static void act_add_to(GtkMenuItem *i, gpointer u)
{
	(void)i;
	if (menu_contact) {
		group_add(u, menu_contact);
		window_sync(FALSE);
	}
}

static void act_remove_from(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	if (menu_contact && cur_group) {
		group_remove(cur_group, menu_contact);
		window_refresh();
		window_sync(FALSE);
	}
}

static gboolean on_person_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->button != 3 || e->type != GDK_BUTTON_PRESS)
		return FALSE;
	Contact *c = g_object_get_data(G_OBJECT(w), "contact");
	gtk_list_box_select_row(GTK_LIST_BOX(people), GTK_LIST_BOX_ROW(w));
	menu_contact = c;
	GtkWidget *m = gtk_menu_new();
	gboolean rw = book_writable(c->book);
	GtkWidget *it = gtk_menu_item_new_with_label("Edit Card");
	gtk_widget_set_sensitive(it, rw);
	g_signal_connect(it, "activate", G_CALLBACK(act_edit), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	g_autoptr(GPtrArray) groups = store_groups(c->book);
	if (rw && groups->len) {
		GtkWidget *sub = gtk_menu_new();
		for (guint k = 0; k < groups->len; k++) {
			Contact *g = groups->pdata[k];
			GtkWidget *gi = gtk_check_menu_item_new_with_label(g->display);
			gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(gi), group_has(g, c));
			if (!group_has(g, c))
				g_signal_connect(gi, "activate", G_CALLBACK(act_add_to), g);
			gtk_menu_shell_append(GTK_MENU_SHELL(sub), gi);
		}
		it = gtk_menu_item_new_with_label("Add to Group");
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(it), sub);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	}
	if (rw && cur_group) {
		g_autofree char *t = g_strdup_printf("Remove from “%s”", cur_group->display);
		it = gtk_menu_item_new_with_label(t);
		g_signal_connect(it, "activate", G_CALLBACK(act_remove_from), NULL);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	}
	it = gtk_menu_item_new_with_label("Export vCard…");
	g_signal_connect(it, "activate", G_CALLBACK(act_export), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	if (rw) {
		gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
		it = gtk_menu_item_new_with_label("Delete Card");
		g_signal_connect(it, "activate", G_CALLBACK(act_delete), NULL);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	}
	gtk_widget_show_all(m);
	gtk_menu_attach_to_widget(GTK_MENU(m), w, NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(m), (GdkEvent *)e);
	return TRUE;
}

/* ---- The groups ---- */

/* The sidebar heading an address book comes under (a copy: free it). */
static char *book_heading(Book *b)
{
	if (!b->account)
		return g_strdup("On My Mac");
	g_autoptr(GPtrArray) accs = accounts_load();
	Account *a = account_find(accs, b->account);
	return g_strdup(a ? a->name : b->name);
}

static void side_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)u;
	Book *b = g_object_get_data(G_OBJECT(row), "book");
	Book *pb = before ? g_object_get_data(G_OBJECT(before), "book") : NULL;
	if (!b || b == pb) {
		gtk_list_box_row_set_header(row, NULL);
		return;
	}
	g_autofree char *h = book_heading(b);
	g_autofree char *ph = pb ? book_heading(pb) : NULL;
	if (ph && !strcmp(ph, h) && g_object_get_data(G_OBJECT(row), "group")) {
		gtk_list_box_row_set_header(row, NULL);
		return;
	}
	GtkWidget *l = gtk_label_new(h);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), "heading");
	gtk_list_box_row_set_header(row, l);
}

static void on_side(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb; (void)u;
	if (filling || !row)
		return;
	if (card_editing())
		card_edit(FALSE);
	cur_book = g_object_get_data(G_OBJECT(row), "book");
	cur_group = g_object_get_data(G_OBJECT(row), "group");
	cur_person = NULL;
	window_refresh();
}

static void group_drop(GtkWidget *w, GdkDragContext *ctx, int x, int y, GtkSelectionData *sel, guint info, guint time, gpointer u)
{
	(void)x; (void)y; (void)info; (void)u;
	Contact *g = g_object_get_data(G_OBJECT(w), "group");
	const guchar *data = gtk_selection_data_get_data(sel);
	int len = gtk_selection_data_get_length(sel);
	gboolean ok = FALSE;
	if (g && data && len > 0) {
		g_autofree char *uid = g_strndup((const char *)data, len);
		Contact *c = contact_find(uid);
		if (c && c->book == g->book && book_writable(g->book)) {
			group_add(g, c);
			ok = TRUE;
			g_autofree char *msg = g_strdup_printf("Added %s to “%s”.", c->display, g->display);
			window_status(msg, FALSE);
			window_sync(FALSE);
		}
	}
	gtk_drag_finish(ctx, ok, FALSE, time);
}

static void group_rename(Contact *g)
{
	GtkWidget *d = gtk_dialog_new_with_buttons("Rename Group", GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "Rename", GTK_RESPONSE_OK, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 14);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e), g->display);
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_box_pack_start(GTK_BOX(area), e, FALSE, FALSE, 0);
	gtk_widget_show_all(area);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK && *gtk_entry_get_text(GTK_ENTRY(e))) {
		g_free(g->group_name);
		g->group_name = g_strdup(gtk_entry_get_text(GTK_ENTRY(e)));
		contact_save(g, NULL);
		window_reload_books();
		window_sync(FALSE);
	}
	gtk_widget_destroy(d);
}

static Contact *menu_group;
static void act_rename_group(GtkMenuItem *i, gpointer u) { (void)i; (void)u; group_rename(menu_group); }
static void act_export_group(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	g_autoptr(GPtrArray) list = store_people(menu_group->book, menu_group, NULL);
	export_cards(list, menu_group->display);
}
static void act_delete_group(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
					      "Delete the group “%s”?", menu_group->display);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "The people in it stay in your contacts.");
	gtk_dialog_add_button(GTK_DIALOG(m), "Cancel", GTK_RESPONSE_CANCEL);
	gtk_dialog_add_button(GTK_DIALOG(m), "Delete", GTK_RESPONSE_ACCEPT);
	int r = gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
	if (r != GTK_RESPONSE_ACCEPT)
		return;
	if (cur_group == menu_group)
		cur_group = NULL;
	contact_delete(menu_group, NULL);
	window_reload_books();
	window_sync(FALSE);
}

static gboolean on_side_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	Contact *g = g_object_get_data(G_OBJECT(w), "group");
	if (!g || e->type != GDK_BUTTON_PRESS || e->button != 3 || !book_writable(g->book))
		return FALSE;
	menu_group = g;
	GtkWidget *m = gtk_menu_new();
	GtkWidget *it = gtk_menu_item_new_with_label("Rename Group");
	g_signal_connect(it, "activate", G_CALLBACK(act_rename_group), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	it = gtk_menu_item_new_with_label("Export Group vCard…");
	g_signal_connect(it, "activate", G_CALLBACK(act_export_group), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	it = gtk_menu_item_new_with_label("Delete Group");
	g_signal_connect(it, "activate", G_CALLBACK(act_delete_group), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	gtk_widget_show_all(m);
	gtk_menu_attach_to_widget(GTK_MENU(m), w, NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(m), (GdkEvent *)e);
	return TRUE;
}

static GtkWidget *side_row(const char *text, Book *b, Contact *g, gboolean top)
{
	GtkWidget *row = gtk_list_box_row_new();
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	if (top)
		gtk_style_context_add_class(gtk_widget_get_style_context(row), "all");
	gtk_container_add(GTK_CONTAINER(row), l);
	g_object_set_data(G_OBJECT(row), "book", b);
	g_object_set_data(G_OBJECT(row), "group", g);
	if (g) {
		gtk_drag_dest_set(row, GTK_DEST_DEFAULT_ALL, drag_targets, 1, GDK_ACTION_COPY);
		g_signal_connect(row, "drag-data-received", G_CALLBACK(group_drop), NULL);
		g_signal_connect(row, "button-press-event", G_CALLBACK(on_side_press), NULL);
	}
	gtk_widget_show_all(row);
	gtk_container_add(GTK_CONTAINER(side), row);
	return row;
}

void window_reload_books(void)
{
	filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(side));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	GtkWidget *sel = side_row("All Contacts", NULL, NULL, TRUE);
	gboolean found = !cur_book && !cur_group;
	for (guint i = 0; i < books->len; i++) {
		Book *b = books->pdata[i];
		g_autofree char *t = books->len > 1 || b->account ? g_strdup_printf("All %s", b->account ? b->name : "on My Mac")
								  : g_strdup("All on My Mac");
		GtkWidget *r = side_row(t, b, NULL, FALSE);
		if (cur_book == b && !cur_group) {
			sel = r;
			found = TRUE;
		}
		g_autoptr(GPtrArray) groups = store_groups(b);
		for (guint k = 0; k < groups->len; k++) {
			Contact *g = groups->pdata[k];
			GtkWidget *gr = side_row(g->display, b, g, FALSE);
			if (cur_group == g) {
				sel = gr;
				found = TRUE;
			}
		}
	}
	if (!found)
		cur_book = NULL, cur_group = NULL;
	gtk_list_box_invalidate_headers(GTK_LIST_BOX(side));
	gtk_list_box_select_row(GTK_LIST_BOX(side), GTK_LIST_BOX_ROW(sel));
	filling = FALSE;
	window_refresh();
}

/* ---- New cards and groups ---- */

static Book *book_for_new(void)
{
	if (book_writable(cur_book))
		return cur_book;
	if (cur_group && book_writable(cur_group->book))
		return cur_group->book;
	return store_default_book();
}

void window_new_contact(gboolean company)
{
	Book *b = book_for_new();
	if (!b) {
		window_status("There's no address book to add to.", TRUE);
		return;
	}
	Contact *c = contact_new(b, company);
	if (!c)
		return;
	if (cur_group && cur_group->book == b)
		group_add(cur_group, c);
	gtk_entry_set_text(GTK_ENTRY(search), "");
	cur_person = c;
	window_refresh();
	card_edit(TRUE);
}

void window_new_group(void)
{
	Book *b = book_for_new();
	if (!b)
		return;
	/* An untitled group, named straight away. */
	int n = 1;
	g_autofree char *name = g_strdup("untitled group");
	for (;;) {
		gboolean taken = FALSE;
		g_autoptr(GPtrArray) gs = store_groups(b);
		for (guint i = 0; i < gs->len && !taken; i++)
			taken = !strcmp(((Contact *)gs->pdata[i])->display, name);
		if (!taken)
			break;
		g_free(name);
		name = g_strdup_printf("untitled group %d", ++n);
	}
	Contact *g = group_new(b, name);
	if (!g)
		return;
	cur_book = b;
	cur_group = g;
	window_reload_books();
	group_rename(g);
	window_sync(FALSE);
}

void window_import(const char *given)
{
	g_autofree char *path = g_strdup(given);
	if (!path) {
		GtkFileChooserNative *fc = gtk_file_chooser_native_new("Import", GTK_WINDOW(main_window), GTK_FILE_CHOOSER_ACTION_OPEN,
								       "Import", "Cancel");
		GtkFileFilter *f = gtk_file_filter_new();
		gtk_file_filter_set_name(f, "Cards (.vcf)");
		gtk_file_filter_add_pattern(f, "*.vcf");
		gtk_file_filter_add_pattern(f, "*.VCF");
		gtk_file_filter_add_pattern(f, "*.vcard");
		gtk_file_filter_add_mime_type(f, "text/vcard");
		gtk_file_filter_add_mime_type(f, "text/x-vcard");
		gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), f);
		if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT)
			path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
		g_object_unref(fc);
		if (!path)
			return;
	}
	Book *b = book_for_new();
	if (!b)
		return;
	g_autofree char *text = NULL;
	g_file_get_contents(path, &text, NULL, NULL);
	g_autoptr(GPtrArray) cards = vcard_parse(text);
	g_autofree char *base = g_path_get_basename(path);
	g_autofree char *q = cards->len == 1 ? g_strdup_printf("Add 1 card to “%s”?", b->name)
					     : g_strdup_printf("Add %u cards to “%s”?", cards->len, b->name);
	GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
					      "%s", q);
	if (cards->len != 1)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "From “%s”. A card already there is replaced by the one in the file.", base);
	else
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "From “%s”.", base);
	gtk_dialog_add_button(GTK_DIALOG(m), "Cancel", GTK_RESPONSE_CANCEL);
	gtk_dialog_add_button(GTK_DIALOG(m), "Import", GTK_RESPONSE_ACCEPT);
	gtk_dialog_set_default_response(GTK_DIALOG(m), GTK_RESPONSE_ACCEPT);
	int r = cards->len ? gtk_dialog_run(GTK_DIALOG(m)) : GTK_RESPONSE_CANCEL;
	gtk_widget_destroy(m);
	if (!cards->len) {
		window_status("There are no cards in that file.", TRUE);
		return;
	}
	if (r != GTK_RESPONSE_ACCEPT)
		return;
	GError *err = NULL;
	int n = import_vcf(path, b, &err);
	if (n < 0) {
		window_status(err->message, TRUE);
		g_error_free(err);
		return;
	}
	g_autofree char *msg = g_strdup_printf("%d card%s added to “%s”.", n, n == 1 ? "" : "s", b->name);
	window_status(msg, FALSE);
	window_reload_books();
	window_sync(FALSE);
}

void window_open_vcf(GFile *f)
{
	g_autofree char *path = g_file_get_path(f);
	if (path)
		window_import(path);
}

/* ---- Sync ---- */

static void synced(SyncResult *r, gpointer u)
{
	(void)u;
	gtk_spinner_stop(GTK_SPINNER(status_spin));
	gtk_widget_hide(status_spin);
	if (r->changed->len || r->removed->len) {
		Contact *keep = cur_person;
		g_autofree char *uid = keep ? g_strdup(keep->uid) : NULL;
		store_rescan();
		store_watch(NULL);
		cur_person = uid ? contact_find(uid) : NULL;
		if (cur_group && !contact_find(cur_group->uid))
			cur_group = NULL;
		window_reload_books();
	}
	if (g_hash_table_size(r->errors)) {
		GString *s = g_string_new("");
		GHashTableIter it;
		gpointer k, v;
		g_hash_table_iter_init(&it, r->errors);
		while (g_hash_table_iter_next(&it, &k, &v))
			g_string_append_printf(s, "%s%s", s->len ? "\n" : "", (char *)v);
		window_status(s->str, TRUE);
		g_string_free(s, TRUE);
	} else {
		g_autoptr(GDateTime) now = g_date_time_new_now_local();
		/* As the menu bar's clock: 24-hour if System Settings says so. */
		g_autofree char *cf = g_build_filename(g_get_user_config_dir(), "g4linux", "clock", NULL);
		g_autofree char *ct = NULL;
		gboolean h24 = g_file_get_contents(cf, &ct, NULL, NULL) && (strstr(ct, "24-hour=yes") || strstr(ct, "24-hour=1") ||
									  strstr(ct, "24-hour=true"));
		g_autofree char *t = g_date_time_format(now, h24 ? "%H:%M" : "%-I:%M %p");
		g_autofree char *msg = g_strdup_printf("Updated at %s", t);
		window_status(msg, FALSE);
	}
}

void window_sync(gboolean force)
{
	g_autoptr(GPtrArray) accs = accounts_load();
	gboolean any = FALSE;
	for (guint i = 0; i < accs->len; i++)
		any |= ((Account *)accs->pdata[i])->contacts && *((Account *)accs->pdata[i])->carddav;
	if (!any)
		return;
	gtk_widget_show(status_spin);
	gtk_spinner_start(GTK_SPINNER(status_spin));
	gtk_label_set_text(GTK_LABEL(status_label), "Updating…");
	sync_start(&target, NULL, force, synced, NULL);
}

/* Calendar's helper (g4-calendar --daemon) syncs address books in the background too;
 * while it runs, this leaves that to it. */
static gboolean helper_running(void)
{
	GDBusConnection *c = g_application_get_dbus_connection(G_APPLICATION(app));
	if (!c)
		return FALSE;
	GVariant *v = g_dbus_connection_call_sync(c, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
						  "NameHasOwner", g_variant_new("(s)", "org.g4linux.CalendarAlerts"),
						  G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL);
	gboolean b = FALSE;
	if (v) {
		g_variant_get(v, "(b)", &b);
		g_variant_unref(v);
	}
	return b;
}

static gboolean sync_tick(gpointer u)
{
	(void)u;
	static gint64 last;
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	g_autoptr(GPtrArray) accs = accounts_load();
	int every = 0;
	for (guint i = 0; i < accs->len; i++) {
		Account *a = accs->pdata[i];
		if (a->contacts && a->refresh && (!every || a->refresh < every))
			every = a->refresh;
	}
	if (every && now - last >= every * 60 && !helper_running()) {
		last = now;
		window_sync(FALSE);
	}
	return G_SOURCE_CONTINUE;
}

/* ---- The menu and keys ---- */

static void act_new(GtkMenuItem *i, gpointer u) { (void)i; window_new_contact(GPOINTER_TO_INT(u)); }
static void act_new_group(GtkMenuItem *i, gpointer u) { (void)i; (void)u; window_new_group(); }
static void act_import(GtkMenuItem *i, gpointer u) { (void)i; (void)u; window_import(NULL); }
static void act_export_all(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	g_autoptr(GPtrArray) list = store_people(cur_book, cur_group, gtk_entry_get_text(GTK_ENTRY(search)));
	export_cards(list, cur_group ? cur_group->display : "Contacts");
}
static void act_refresh(GtkMenuItem *i, gpointer u) { (void)i; (void)u; window_sync(TRUE); }
static void act_prefs(GtkMenuItem *i, gpointer u) { (void)i; prefs_open(GTK_WINDOW(main_window), GPOINTER_TO_INT(u)); }
static void act_quit(GtkMenuItem *i, gpointer u) { (void)i; (void)u; gtk_widget_destroy(main_window); }
static void act_about(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	gtk_show_about_dialog(GTK_WINDOW(main_window), "program-name", "Contacts", "version", CONTACTS_VERSION,
			      "comments", "G4 Linux's address book: local, or kept in step with iCloud, Fastmail and other CardDAV servers.",
			      "logo-icon-name", "g4-contacts", "license-type", GTK_LICENSE_GPL_2_0, "website", "https://g4linux.com", NULL);
}

static GtkWidget *mitem(GtkWidget *m, const char *label, guint key, GdkModifierType mods, GCallback cb, gpointer u)
{
	GtkWidget *i = gtk_menu_item_new_with_label(label);
	if (key)
		gtk_accel_label_set_accel(GTK_ACCEL_LABEL(gtk_bin_get_child(GTK_BIN(i))), key, mods);
	g_signal_connect(i, "activate", cb, u);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), i);
	return i;
}

GtkWidget *window_add_menu(void)
{
	GtkWidget *m = gtk_menu_new();
	mitem(m, "New Contact", GDK_KEY_n, GDK_CONTROL_MASK, G_CALLBACK(act_new), GINT_TO_POINTER(0));
	mitem(m, "New Company", 0, 0, G_CALLBACK(act_new), GINT_TO_POINTER(1));
	mitem(m, "New Group", GDK_KEY_n, GDK_CONTROL_MASK | GDK_SHIFT_MASK, G_CALLBACK(act_new_group), NULL);
	gtk_widget_show_all(m);
	return m;
}

GtkWidget *window_more_menu(void)
{
	GtkWidget *m = gtk_menu_new();
	mitem(m, "Import…", GDK_KEY_o, GDK_CONTROL_MASK, G_CALLBACK(act_import), NULL);
	mitem(m, "Export vCards…", 0, 0, G_CALLBACK(act_export_all), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	mitem(m, "Refresh", GDK_KEY_r, GDK_CONTROL_MASK, G_CALLBACK(act_refresh), NULL);
	mitem(m, "Settings…", GDK_KEY_comma, GDK_CONTROL_MASK, G_CALLBACK(act_prefs), GINT_TO_POINTER(0));
	mitem(m, "Accounts…", 0, 0, G_CALLBACK(act_prefs), GINT_TO_POINTER(1));
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	mitem(m, "About Contacts", 0, 0, G_CALLBACK(act_about), NULL);
	mitem(m, "Quit Contacts", GDK_KEY_q, GDK_CONTROL_MASK, G_CALLBACK(act_quit), NULL);
	gtk_widget_show_all(m);
	return m;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	GdkModifierType m = e->state;
	gboolean cmd = (m & (GDK_SUPER_MASK | GDK_MOD4_MASK | GDK_CONTROL_MASK)) != 0;
	gboolean shift = (m & GDK_SHIFT_MASK) != 0;
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(main_window));
	gboolean typing = focus && (GTK_IS_ENTRY(focus) || GTK_IS_TEXT_VIEW(focus));
	guint k = gdk_keyval_to_lower(e->keyval);
	if (cmd && !(m & GDK_MOD1_MASK)) {
		switch (k) {
		case GDK_KEY_n: shift ? window_new_group() : window_new_contact(FALSE); return TRUE;
		case GDK_KEY_f: gtk_widget_grab_focus(search); return TRUE;
		case GDK_KEY_l: if (cur_person) card_edit(!card_editing()); return TRUE;
		case GDK_KEY_o: window_import(NULL); return TRUE;
		case GDK_KEY_r: window_sync(TRUE); return TRUE;
		case GDK_KEY_comma: prefs_open(GTK_WINDOW(main_window), 0); return TRUE;
		case GDK_KEY_q: case GDK_KEY_w: gtk_widget_destroy(main_window); return TRUE;
		}
		return FALSE;
	}
	if (typing)
		return FALSE;
	if ((k == GDK_KEY_Delete || k == GDK_KEY_BackSpace) && cur_person && !card_editing()) {
		delete_contact(cur_person);
		return TRUE;
	}
	if (k == GDK_KEY_Return && cur_person && !card_editing()) {
		card_edit(TRUE);
		return TRUE;
	}
	return FALSE;
}

/* ---- The menu bar's menus (g4menu.h): each item an action of Contacts' ---- */

static void a_about(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; act_about(NULL, NULL); }
static void a_prefs(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; prefs_open(GTK_WINDOW(main_window), 0); }
static void a_accounts(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; prefs_open(GTK_WINDOW(main_window), 1); }
static void a_quit(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; if (main_window) gtk_widget_destroy(main_window); }
static void a_new(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; window_new_contact(FALSE); }
static void a_new_company(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; window_new_contact(TRUE); }
static void a_new_group(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; window_new_group(); }
static void a_import(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; window_import(NULL); }
static void a_export(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; act_export_all(NULL, NULL); }
static void a_refresh(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; window_sync(TRUE); }
static void a_find(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_grab_focus(search); }

/* Edit Card (Command-L) and Delete: the card shown, as the keys do */
static void a_edit_card(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a; (void)v; (void)u;
	if (cur_person)
		card_edit(!card_editing());
}

static void a_delete(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a; (void)v; (void)u;
	if (cur_person && !card_editing())
		delete_contact(cur_person);
}

static const GActionEntry actions[] = {
	{"about", a_about, NULL, NULL, NULL, {0}}, {"preferences", a_prefs, NULL, NULL, NULL, {0}},
	{"accounts", a_accounts, NULL, NULL, NULL, {0}}, {"quit", a_quit, NULL, NULL, NULL, {0}},
	{"close", a_quit, NULL, NULL, NULL, {0}},
	{"new-contact", a_new, NULL, NULL, NULL, {0}}, {"new-company", a_new_company, NULL, NULL, NULL, {0}},
	{"new-group", a_new_group, NULL, NULL, NULL, {0}}, {"import", a_import, NULL, NULL, NULL, {0}},
	{"export", a_export, NULL, NULL, NULL, {0}}, {"refresh", a_refresh, NULL, NULL, NULL, {0}},
	{"find", a_find, NULL, NULL, NULL, {0}}, {"edit-card", a_edit_card, NULL, NULL, NULL, {0}},
	{"delete", a_delete, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Contacts", NULL, NULL},
	{"About Contacts", "app.about", NULL}, {"-", NULL, NULL},
	{"Preferences…", "app.preferences", "<Primary>comma"}, {"Accounts…", "app.accounts", NULL}, {"-", NULL, NULL},
	{"Hide Contacts", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Contacts", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Contact", "app.new-contact", "<Primary>n"}, {"New Company", "app.new-company", NULL},
	{"New Group", "app.new-group", "<Primary><Shift>n"}, {"-", NULL, NULL}, {"Close", "app.close", "<Primary>w"},
	{"-", NULL, NULL}, {"Import…", "app.import", "<Primary>o"}, {"Export vCards…", "app.export", NULL},
	{"-", NULL, NULL}, {"Refresh", "app.refresh", "<Primary>r"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Delete", "app.delete", NULL}, {"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL},
	{"Edit Card", "app.edit-card", "<Primary>l"}, {"-", NULL, NULL}, {"Find", "app.find", "<Primary>f"},
};

static void menus_install(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
}

/* ---- The window ---- */

static const char CSS[] =
	".g4contacts .sidebar, .g4contacts .sidebar list { background: mix(@theme_bg_color, @theme_fg_color, 0.055); }"
	".g4contacts .sidebar { border-right: 1px solid alpha(@theme_fg_color, 0.12); }"
	".g4contacts .sidebar row { padding: 4px 10px 4px 22px; background: none; }"
	".g4contacts .sidebar row.all { padding-left: 12px; }"
	".g4contacts .sidebar row:selected { background: alpha(@theme_fg_color, 0.16); }"
	".g4contacts .sidebar row:selected label { color: @theme_fg_color; }"
	".g4contacts .sidebar .heading { font-size: 11px; font-weight: 700; color: alpha(@theme_fg_color, 0.48); padding: 12px 12px 3px; }"
	".g4contacts .sidebar .status { font-size: 11px; color: alpha(@theme_fg_color, 0.55); padding: 2px 12px 6px; }"
	".g4contacts .sidebar .status.error, .g4contacts .error { color: #d70015; }"
	".g4contacts .people-pane { background: @theme_base_color; border-right: 1px solid alpha(@theme_fg_color, 0.12); }"
	".g4contacts .people row { padding: 5px 14px; }"
	".g4contacts .people row:selected { background: alpha(@theme_fg_color, 0.14); }"
	".g4contacts .people row:selected label { color: @theme_fg_color; }"
	".g4contacts .people-pane .count { font-size: 11px; color: alpha(@theme_fg_color, 0.5); padding: 4px; }"
	".g4contacts .card { background: @theme_base_color; }"
	".g4contacts .card .name { font-size: 22px; }"
	".g4contacts .card .company { color: alpha(@theme_fg_color, 0.55); font-size: 14px; }"
	".g4contacts .card .key { color: alpha(@theme_fg_color, 0.5); font-size: 12px; }"
	".g4contacts .card .key-edit { color: @theme_selected_bg_color; font-size: 12px; }"
	".g4contacts .card .rule { background: alpha(@theme_fg_color, 0.09); min-height: 1px; }"
	".g4contacts .card .add-link { padding: 0 4px; min-height: 0; color: @theme_selected_bg_color; }"
	".g4contacts .card .minus { min-height: 16px; min-width: 16px; padding: 0; border-radius: 9px; background: #ff3b30;"
	"  color: white; border: none; font-weight: 700; }"
	".g4contacts .card .bottom { border-top: 1px solid alpha(@theme_fg_color, 0.10); padding: 8px 12px; }"
	".g4contacts .card .empty { color: alpha(@theme_fg_color, 0.4); font-size: 16px; }";

static void on_style(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	update_dark();
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)e; (void)u;
	cur_person = NULL;
	window_refresh();
}

static void store_changed(void)
{
	g_autofree char *uid = cur_person ? g_strdup(cur_person->uid) : NULL;
	cur_person = uid ? contact_find(uid) : NULL;
	if (cur_group && !contact_find(cur_group->uid))
		cur_group = NULL;
	if (cur_book && !store_book_for_dir(cur_book->dir))
		cur_book = NULL;
	if (!card_editing())
		window_reload_books();
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	if (card_editing())
		card_edit(FALSE);
	if (sync_timer)
		g_source_remove(sync_timer);
	sync_timer = 0;
	main_window = NULL;
}

static gboolean on_delete_event(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	prefs_save();
	return FALSE;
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
	if (main_window) {
		gtk_window_present(GTK_WINDOW(main_window));
		return;
	}
	target = (SyncTarget){.kind = DAV_CARDDAV, .root = vdir_root(DAV_CARDDAV)};
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
	menus_install();
	main_window = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(main_window), "Contacts");
	gtk_window_set_icon_name(GTK_WINDOW(main_window), "g4-contacts");
	gtk_window_set_default_size(GTK_WINDOW(main_window), 900, 600);
	gtk_style_context_add_class(gtk_widget_get_style_context(main_window), "g4contacts");
	g_signal_connect(main_window, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(main_window, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(main_window, "delete-event", G_CALLBACK(on_delete_event), NULL);
	g_signal_connect(main_window, "style-updated", G_CALLBACK(on_style), NULL);

	GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_container_add(GTK_CONTAINER(main_window), body);

	/* Groups. */
	GtkWidget *sbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(sbox), "sidebar");
	gtk_widget_set_size_request(sbox, 180, -1);
	side = gtk_list_box_new();
	gtk_list_box_set_header_func(GTK_LIST_BOX(side), side_header, NULL, NULL);
	g_signal_connect(side, "row-selected", G_CALLBACK(on_side), NULL);
	GtkWidget *ssw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(ssw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(ssw), side);
	gtk_box_pack_start(GTK_BOX(sbox), ssw, TRUE, TRUE, 0);
	GtkWidget *st = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	status_spin = gtk_spinner_new();
	gtk_widget_set_margin_start(status_spin, 12);
	status_label = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(status_label), 0);
	gtk_label_set_ellipsize(GTK_LABEL(status_label), PANGO_ELLIPSIZE_END);
	gtk_style_context_add_class(gtk_widget_get_style_context(status_label), "status");
	gtk_box_pack_start(GTK_BOX(st), status_spin, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(st), status_label, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(sbox), st, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(body), sbox, FALSE, FALSE, 0);

	/* People. */
	GtkWidget *pbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(pbox), "people-pane");
	gtk_widget_set_size_request(pbox, 230, -1);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_widget_set_margin_start(search, 10);
	gtk_widget_set_margin_end(search, 10);
	gtk_widget_set_margin_top(search, 10);
	gtk_widget_set_margin_bottom(search, 6);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_start(GTK_BOX(pbox), search, FALSE, FALSE, 0);
	people = gtk_list_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(people), "people");
	g_signal_connect(people, "row-selected", G_CALLBACK(on_person), NULL);
	GtkWidget *psw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(psw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(psw), people);
	gtk_box_pack_start(GTK_BOX(pbox), psw, TRUE, TRUE, 0);
	count_label = gtk_label_new("");
	gtk_style_context_add_class(gtk_widget_get_style_context(count_label), "count");
	gtk_box_pack_end(GTK_BOX(pbox), count_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(body), pbox, FALSE, FALSE, 0);

	/* The card. */
	gtk_box_pack_start(GTK_BOX(body), card_new(), TRUE, TRUE, 0);

	gtk_widget_show_all(body);
	gtk_widget_hide(status_spin);
	update_dark();
	window_reload_books();
	gtk_window_present(GTK_WINDOW(main_window));
	gtk_window_set_focus(GTK_WINDOW(main_window), NULL);
	store_watch(store_changed);
	sync_timer = g_timeout_add_seconds(60, sync_tick, NULL);
	window_sync(FALSE);
}
