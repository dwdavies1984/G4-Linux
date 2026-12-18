/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Font Book's window, as the Mac's: the collections down the left (All Fonts, the
 * computer's and yours, English, Fixed Width, then your own collections, made with + at the
 * sidebar's foot and filled from a family's menu), the families in the middle (each opens to
 * its styles; those turned off in grey), and the one chosen on the right in one of four
 * views: Sample, Repertoire (every character), Custom (your own words) and Info. The
 * toolbar: the views, + (add fonts), the tick (turn the font off or on), and Search. Fonts
 * dropped on the window are installed for you. */
#include "fontbook.h"
#include "g4menu.h"
#include <stdlib.h>
#include <string.h>

enum { V_SAMPLE, V_REPERTOIRE, V_CUSTOM, V_INFO };
enum { C_NAME, C_FAMILY, C_FACE, C_ON, C_N };

typedef struct {
	GtkWidget *win, *side, *tree, *search, *stack, *sample, *rep, *custom, *info, *size_label, *size_combo, *size_scale, *toggle, *views[4];
	GtkTreeStore *store;
	int collection, view, size;
	Family *family;
	Face *face;
	char *keep_family, *keep_style;   /* (to choose again after the list is made again) */
	gboolean quiet, quiet_side;
} Win;

static GList *wins;
static const int SIZES[] = {9, 10, 11, 12, 14, 18, 24, 36, 48, 64, 72, 96, 144, 288};

static void show(Win *w);
static GtkWidget *side_row(const char *label, int c);
static void on_add_to_item(GtkMenuItem *mi, Win *w);
static void on_take_out_item(GtkMenuItem *mi, Win *w);

static void set_title(Win *w)
{
	int n = fonts_count(w->collection);
	char *t = g_strdup_printf("%s (%d Font%s)", collection_name(w->collection), n, n == 1 ? "" : "s");
	gtk_window_set_title(GTK_WINDOW(w->win), t);
	g_free(t);
}

/* ---- The families ---- */

static gboolean matches(Family *f, const char *q)
{
	if (!*q)
		return TRUE;
	char *a = g_utf8_casefold(f->name, -1), *b = g_utf8_casefold(q, -1);
	gboolean r = strstr(a, b) != NULL;
	g_free(a);
	g_free(b);
	return r;
}

static void fill(Win *w)
{
	w->quiet = TRUE;
	gtk_tree_store_clear(w->store);
	GPtrArray *a = fonts_families();
	const char *q = gtk_entry_get_text(GTK_ENTRY(w->search));
	GtkTreeIter pick;
	gboolean picked = FALSE, pick_face = FALSE;
	for (guint i = 0; i < a->len; i++) {
		Family *f = a->pdata[i];
		if (!fonts_in(f, w->collection) || !matches(f, q))
			continue;
		GtkTreeIter it, child;
		gtk_tree_store_insert_with_values(w->store, &it, NULL, -1, C_NAME, f->name, C_FAMILY, f, C_FACE, NULL, C_ON,
						  f->off < (int)f->faces->len, -1);
		gboolean this_one = w->keep_family && !strcmp(w->keep_family, f->name);
		if (this_one && !w->keep_style) {
			pick = it;
			picked = TRUE;
		}
		for (guint j = 0; j < f->faces->len; j++) {
			Face *x = f->faces->pdata[j];
			gtk_tree_store_insert_with_values(w->store, &child, &it, -1, C_NAME, x->style, C_FAMILY, f, C_FACE, x, C_ON, !x->disabled, -1);
			if (this_one && w->keep_style && !strcmp(w->keep_style, x->style)) {
				pick = child;
				picked = pick_face = TRUE;
			}
		}
		if (!picked && this_one) {
			pick = it;
			picked = TRUE;
		}
	}
	w->quiet = FALSE;
	set_title(w);
	GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(w->tree));
	if (!picked && gtk_tree_model_get_iter_first(GTK_TREE_MODEL(w->store), &pick))
		picked = TRUE;
	if (picked) {
		GtkTreePath *p = gtk_tree_model_get_path(GTK_TREE_MODEL(w->store), &pick);
		if (pick_face)
			gtk_tree_view_expand_to_path(GTK_TREE_VIEW(w->tree), p);
		gtk_tree_selection_select_path(sel, p);
		gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(w->tree), p, NULL, FALSE, 0, 0);
		gtk_tree_path_free(p);
	} else {
		w->family = NULL;
		w->face = NULL;
		show(w);
	}
}

static void on_select(GtkTreeSelection *sel, Win *w)
{
	if (w->quiet)
		return;
	GtkTreeModel *m;
	GtkTreeIter it;
	if (!gtk_tree_selection_get_selected(sel, &m, &it))
		return;
	gtk_tree_model_get(m, &it, C_FAMILY, &w->family, C_FACE, &w->face, -1);
	g_free(w->keep_family);
	g_free(w->keep_style);
	w->keep_family = g_strdup(w->family->name);
	w->keep_style = w->face ? g_strdup(w->face->style) : NULL;
	show(w);
}

/* ---- The one chosen ---- */

static void info_row(GtkGrid *g, int row, const char *key, const char *value)
{
	if (!value || !*value)
		return;
	GtkWidget *k = gtk_label_new(key), *v = gtk_label_new(value);
	add_class(k, "info-key");
	gtk_label_set_xalign(GTK_LABEL(k), 1);
	gtk_label_set_yalign(GTK_LABEL(k), 0);
	gtk_label_set_xalign(GTK_LABEL(v), 0);
	gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
	gtk_label_set_line_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_max_width_chars(GTK_LABEL(v), 52);
	gtk_label_set_selectable(GTK_LABEL(v), TRUE);
	gtk_grid_attach(g, k, 0, row, 1, 1);
	gtk_grid_attach(g, v, 1, row, 1, 1);
}

static const char *kind_of(Face *f)
{
	if (!f->format)
		return NULL;
	if (!strcmp(f->format, "CFF"))
		return "OpenType PostScript";
	if (!strcmp(f->format, "TrueType"))
		return g_str_has_suffix(f->file, ".otf") ? "OpenType TrueType" : "TrueType";
	if (!strcmp(f->format, "Type 1"))
		return "PostScript Type 1";
	return f->format;
}

static void fill_info(Win *w)
{
	GtkWidget *old = gtk_bin_get_child(GTK_BIN(w->info));
	if (old)
		gtk_widget_destroy(old);
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(g), 14);
	gtk_grid_set_row_spacing(GTK_GRID(g), 7);
	gtk_widget_set_margin_start(g, 26);
	gtk_widget_set_margin_end(g, 26);
	gtk_widget_set_margin_top(g, 22);
	Face *f = w->face ? w->face : w->family ? w->family->faces->pdata[0] : NULL;
	if (f) {
		GtkWidget *h = gtk_label_new(f->fullname);
		add_class(h, "info-head");
		gtk_label_set_xalign(GTK_LABEL(h), 0);
		gtk_grid_attach(GTK_GRID(g), h, 0, 0, 2, 1);
		char *ver = face_sfnt_name(f, 5), *copy = face_sfnt_name(f, 0), *designer = face_sfnt_name(f, 9), *langs = face_languages(f);
		GArray *cs = face_chars(f);
		char *count = g_strdup_printf("%u", cs->len);
		g_array_unref(cs);
		int r = 1;
		info_row(GTK_GRID(g), r++, "PostScript name", f->postscript);
		info_row(GTK_GRID(g), r++, "Full name", f->fullname);
		info_row(GTK_GRID(g), r++, "Family", f->family->name);
		info_row(GTK_GRID(g), r++, "Style", f->style);
		info_row(GTK_GRID(g), r++, "Kind", kind_of(f));
		info_row(GTK_GRID(g), r++, "Language", langs);
		info_row(GTK_GRID(g), r++, "Version", ver);
		info_row(GTK_GRID(g), r++, "Location", f->file);
		info_row(GTK_GRID(g), r++, "Installed for", f->user ? "You" : "Everyone on this computer");
		info_row(GTK_GRID(g), r++, "Enabled", f->disabled ? "No" : "Yes");
		info_row(GTK_GRID(g), r++, "Characters", count);
		info_row(GTK_GRID(g), r++, "Fixed width", f->mono ? "Yes" : "No");
		info_row(GTK_GRID(g), r++, "Designer", designer);
		info_row(GTK_GRID(g), r++, "Copyright", copy);
		g_free(ver);
		g_free(copy);
		g_free(designer);
		g_free(langs);
		g_free(count);
	}
	gtk_container_add(GTK_CONTAINER(w->info), g);
	gtk_widget_show_all(g);
}

static void custom_font(Win *w)
{
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w->custom));
	GtkTextTag *t = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(b), "font");
	Face *f = w->face ? w->face : w->family ? w->family->faces->pdata[0] : NULL;
	if (!t || !f)
		return;
	PangoFontDescription *d = pango_font_description_copy(f->desc);
	pango_font_description_set_absolute_size(d, w->size * PANGO_SCALE);
	g_object_set(t, "font-desc", d, NULL);
	pango_font_description_free(d);
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(b, &s, &e);
	gtk_text_buffer_apply_tag(b, t, &s, &e);
}

static void on_custom_changed(GtkTextBuffer *b, Win *w)
{
	(void)b;
	custom_font(w);
}

static void win_menus(Win *w);

static void show(Win *w)
{
	gboolean any = w->family != NULL;
	gtk_widget_set_sensitive(w->toggle, any);
	win_menus(w);
	if (any) {
		gboolean on = w->face ? !w->face->disabled : w->family->off < (int)w->family->faces->len;
		w->quiet = TRUE;
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->toggle), on);
		w->quiet = FALSE;
		char *tip = g_strdup_printf(on ? "Turn off \xe2\x80\x9c%s\xe2\x80\x9d" : "Turn on \xe2\x80\x9c%s\xe2\x80\x9d", w->face ? w->face->fullname : w->family->name);
		gtk_widget_set_tooltip_text(w->toggle, tip);
		g_free(tip);
	}
	switch (w->view) {
	case V_SAMPLE:
		sample_set(w->sample, w->family, w->face, w->size);
		break;
	case V_REPERTOIRE:
		repertoire_set(w->rep, w->face ? w->face : any ? w->family->faces->pdata[0] : NULL, w->size);
		break;
	case V_CUSTOM:
		custom_font(w);
		break;
	case V_INFO:
		fill_info(w);
		break;
	}
}

/* ---- Views and size ---- */

static void on_view(GtkToggleButton *b, Win *w)
{
	if (!gtk_toggle_button_get_active(b) || w->quiet)
		return;
	for (int i = 0; i < 4; i++)
		if (GTK_WIDGET(b) == w->views[i])
			w->view = i;
	const char *names[] = {"sample", "repertoire", "custom", "info"};
	gtk_stack_set_visible_child_name(GTK_STACK(w->stack), names[w->view]);
	gtk_widget_set_visible(w->size_combo, w->view != V_INFO);
	gtk_widget_set_visible(w->size_label, w->view != V_INFO);
	gtk_widget_set_visible(w->size_scale, w->view != V_INFO);
	show(w);
}

static void set_size(Win *w, int size)
{
	size = CLAMP(size, 6, 288);
	if (size == w->size)
		return;
	w->size = size;
	w->quiet = TRUE;
	char n[8];
	snprintf(n, sizeof n, "%d", size);
	gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(w->size_combo))), n);
	gtk_range_set_value(GTK_RANGE(w->size_scale), size);
	w->quiet = FALSE;
	show(w);
}

static void on_size_combo(GtkComboBox *c, Win *w)
{
	if (w->quiet)
		return;
	int s = atoi(gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(c)))));
	if (s >= 6)
		set_size(w, s);
}

static void on_size_scale(GtkRange *r, Win *w)
{
	if (!w->quiet)
		set_size(w, (int)gtk_range_get_value(r));
}

/* ---- Turning off, removing, adding ---- */

static void tell(GtkWidget *parent, const char *title, const char *text)
{
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(parent), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_INFO,
					      GTK_BUTTONS_OK, "%s", title);
	if (text)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", text);
	gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
}

static void turn(Win *w, gboolean on)
{
	if (!w->family)
		return;
	char *why = NULL;
	if (!on && fonts_protected(w->family, &why)) {
		tell(w->win, "This font stays on", why);
		g_free(why);
		show(w);
		return;
	}
	fonts_set_enabled(w->family, w->face, on);
}

static void on_toggle(GtkToggleButton *b, Win *w)
{
	if (!w->quiet)
		turn(w, gtk_toggle_button_get_active(b));
}

static void remove_family(Win *w)
{
	if (!w->family)
		return;
	if (!w->family->user) {
		char *t = g_strdup_printf("\xe2\x80\x9c%s\xe2\x80\x9d belongs to the computer, for everyone who uses it, so it can only be turned off.", w->family->name);
		tell(w->win, "This font can\xe2\x80\x99t be removed", t);
		g_free(t);
		return;
	}
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(w->win), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_QUESTION,
					      GTK_BUTTONS_NONE, "Remove \xe2\x80\x9c%s\xe2\x80\x9d?", w->family->name);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "Its files go to the Trash. Documents that use it will show another font.");
	gtk_dialog_add_buttons(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL, "Remove", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		char *err = NULL;
		if (!fonts_remove(w->family, &err))
			tell(w->win, "The font couldn\xe2\x80\x99t be removed", err);
		g_free(err);
	}
	gtk_widget_destroy(d);
}

static void installed(gpointer data)
{
	Win *w = g_list_find(wins, data) ? data : NULL;
	if (w && w->collection != COL_ALL && w->collection != COL_USER) {
		w->collection = COL_USER;
		gtk_list_box_select_row(GTK_LIST_BOX(w->side), gtk_list_box_get_row_at_index(GTK_LIST_BOX(w->side), COL_USER));
	}
}

static void install(Win *w, char **paths)
{
	char *bad = NULL;
	/* the first file's family, chosen once it's in */
	Family *f = fonts_preview_file(paths[0]);
	if (f) {
		g_free(w->keep_family);
		g_free(w->keep_style);
		w->keep_family = g_strdup(f->name);
		w->keep_style = NULL;
		g_ptr_array_unref(f->faces);
		g_free(f->name);
		g_free(f);
	}
	fonts_install(paths, installed, w, &bad);
	if (bad) {
		char *t = g_strdup_printf("These aren\xe2\x80\x99t fonts Font Book can install: %s.", bad);
		tell(w->win, "Some files weren\xe2\x80\x99t installed", t);
		g_free(t);
		g_free(bad);
	}
}

static void on_add(GtkButton *b, Win *w)
{
	(void)b;
	GtkFileChooserNative *c = gtk_file_chooser_native_new("Add Fonts", GTK_WINDOW(w->win), GTK_FILE_CHOOSER_ACTION_OPEN, "Install", "Cancel");
	gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(c), TRUE);
	GtkFileFilter *ff = gtk_file_filter_new();
	gtk_file_filter_set_name(ff, "Fonts");
	const char *pats[] = {"*.ttf", "*.otf", "*.ttc", "*.otc", "*.pfb", "*.pfa", "*.woff", "*.woff2", "*.TTF", "*.OTF"};
	for (guint i = 0; i < G_N_ELEMENTS(pats); i++)
		gtk_file_filter_add_pattern(ff, pats[i]);
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(c), ff);
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(c)) == GTK_RESPONSE_ACCEPT) {
		GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(c));
		GPtrArray *a = g_ptr_array_new();
		for (GSList *l = files; l; l = l->next)
			g_ptr_array_add(a, l->data);
		g_ptr_array_add(a, NULL);
		if (a->len > 1)
			install(w, (char **)a->pdata);
		g_ptr_array_unref(a);
		g_slist_free_full(files, g_free);
	}
	g_object_unref(c);
}

static void on_drop(GtkWidget *wid, GdkDragContext *ctx, int x, int y, GtkSelectionData *sd, guint info, guint time, Win *w)
{
	(void)wid;
	(void)x;
	(void)y;
	(void)info;
	char **uris = gtk_selection_data_get_uris(sd);
	GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
	for (int i = 0; uris && uris[i]; i++) {
		char *p = g_filename_from_uri(uris[i], NULL, NULL);
		if (p)
			g_ptr_array_add(a, p);
	}
	g_ptr_array_add(a, NULL);
	if (a->len > 1)
		install(w, (char **)a->pdata);
	g_ptr_array_unref(a);
	g_strfreev(uris);
	gtk_drag_finish(ctx, TRUE, FALSE, time);
}

/* ---- The family's menu ---- */

static void on_turn_item(GtkMenuItem *m, Win *w)
{
	turn(w, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(m), "on")));
}

static void on_remove_item(GtkMenuItem *m, Win *w)
{
	(void)m;
	remove_family(w);
}

static void on_show_item(GtkMenuItem *m, Win *w)
{
	(void)m;
	Face *f = w->face ? w->face : w->family ? w->family->faces->pdata[0] : NULL;
	if (!f)
		return;
	const char *argv[] = {"g4-files", f->file, NULL};
	g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
}

static gboolean destroy_later(gpointer m)
{
	gtk_widget_destroy(m);
	g_object_unref(m);
	return G_SOURCE_REMOVE;
}

static void on_menu_done(GtkWidget *m, gpointer u)
{
	(void)u;
	g_idle_add(destroy_later, g_object_ref(m));   /* (after the item's own handler) */
}

static gboolean on_tree_press(GtkWidget *t, GdkEventButton *e, Win *w)
{
	if (e->button != 3 || e->type != GDK_BUTTON_PRESS)
		return FALSE;
	GtkTreePath *p = NULL;
	if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(t), (int)e->x, (int)e->y, &p, NULL, NULL, NULL)) {
		gtk_tree_selection_select_path(gtk_tree_view_get_selection(GTK_TREE_VIEW(t)), p);
		gtk_tree_path_free(p);
	}
	if (!w->family)
		return TRUE;
	const char *name = w->face ? w->face->fullname : w->family->name;
	gboolean on = w->face ? !w->face->disabled : w->family->off < (int)w->family->faces->len;
	GtkWidget *menu = gtk_menu_new();
	char *l = g_strdup_printf(on ? "Turn Off \xe2\x80\x9c%s\xe2\x80\x9d" : "Turn On \xe2\x80\x9c%s\xe2\x80\x9d", name);
	GtkWidget *mi = gtk_menu_item_new_with_label(l);
	g_free(l);
	g_object_set_data(G_OBJECT(mi), "on", GINT_TO_POINTER(!on));
	gtk_widget_set_sensitive(mi, on ? !fonts_protected(w->family, NULL) : TRUE);
	g_signal_connect(mi, "activate", G_CALLBACK(on_turn_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	l = g_strdup_printf("Remove \xe2\x80\x9c%s\xe2\x80\x9d Family\xe2\x80\xa6", w->family->name);
	mi = gtk_menu_item_new_with_label(l);
	g_free(l);
	gtk_widget_set_sensitive(mi, w->family->user);
	g_signal_connect(mi, "activate", G_CALLBACK(on_remove_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
	/* Your own collections */
	GtkWidget *sub = gtk_menu_new();
	for (int c = COL_N; c < COL_N + collections_count(); c++) {
		GtkWidget *ci = gtk_menu_item_new_with_label(collection_name(c));
		g_object_set_data(G_OBJECT(ci), "c", GINT_TO_POINTER(c));
		gtk_widget_set_sensitive(ci, !collection_has(c, w->family->name));
		g_signal_connect(ci, "activate", G_CALLBACK(on_add_to_item), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), ci);
	}
	if (collections_count())
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), gtk_separator_menu_item_new());
	GtkWidget *ni = gtk_menu_item_new_with_label("New Collection");
	g_object_set_data(G_OBJECT(ni), "c", GINT_TO_POINTER(-1));
	g_signal_connect(ni, "activate", G_CALLBACK(on_add_to_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(sub), ni);
	mi = gtk_menu_item_new_with_label("Add to Collection");
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi), sub);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	if (w->collection >= COL_N) {
		l = g_strdup_printf("Remove from \xe2\x80\x9c%s\xe2\x80\x9d", collection_name(w->collection));
		mi = gtk_menu_item_new_with_label(l);
		g_free(l);
		g_signal_connect(mi, "activate", G_CALLBACK(on_take_out_item), w);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	}
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
	mi = gtk_menu_item_new_with_label("Show in Files");
	g_signal_connect(mi, "activate", G_CALLBACK(on_show_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	gtk_widget_show_all(menu);
	gtk_menu_attach_to_widget(GTK_MENU(menu), t, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(on_menu_done), NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)e);
	return TRUE;
}

static gboolean on_key(GtkWidget *win, GdkEventKey *e, Win *w)
{
	(void)win;
	gboolean cmd = (e->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)) != 0;
	if (cmd && e->keyval == GDK_KEY_f) {
		gtk_widget_grab_focus(w->search);
		return TRUE;
	}
	if (cmd && (e->keyval == GDK_KEY_plus || e->keyval == GDK_KEY_equal)) {
		set_size(w, w->size + (w->size < 24 ? 2 : 6));
		return TRUE;
	}
	if (cmd && e->keyval == GDK_KEY_minus) {
		set_size(w, w->size - (w->size <= 24 ? 2 : 6));
		return TRUE;
	}
	if (cmd && e->keyval == GDK_KEY_o) {
		on_add(NULL, w);
		return TRUE;
	}
	if (cmd && e->keyval == GDK_KEY_w) {
		gtk_widget_destroy(w->win);
		return TRUE;
	}
	if ((e->keyval == GDK_KEY_Delete || e->keyval == GDK_KEY_BackSpace) && gtk_widget_has_focus(w->tree)) {
		remove_family(w);
		return TRUE;
	}
	return FALSE;
}

/* ---- Making it ---- */

static void on_search(GtkSearchEntry *e, Win *w)
{
	(void)e;
	fill(w);
}

static void on_side(GtkListBox *lb, GtkListBoxRow *row, Win *w)
{
	(void)lb;
	if (!row || w->quiet_side)
		return;
	w->collection = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "c"));
	fill(w);
}

/* ---- Your own collections ---- */

/* The sidebar's rows again (a collection made, renamed or deleted), the window's choice kept */
static void side_fill(Win *w)
{
	w->quiet_side = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w->side));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	int n = COL_N + collections_count();
	if (w->collection >= n)
		w->collection = COL_ALL;
	for (int c = 0; c < n; c++) {
		GtkWidget *row = side_row(collection_name(c), c);
		gtk_widget_show_all(row);
		gtk_list_box_insert(GTK_LIST_BOX(w->side), row, -1);
		if (c == w->collection)
			gtk_list_box_select_row(GTK_LIST_BOX(w->side), GTK_LIST_BOX_ROW(row));
	}
	w->quiet_side = FALSE;
}

static void sides_refresh(void)
{
	for (GList *l = wins; l; l = l->next) {
		Win *w = l->data;
		int was = w->collection;
		side_fill(w);
		if (w->collection != was || w->collection >= COL_N)
			fill(w);   /* (its collection gone, or its fonts changed) */
		set_title(w);
	}
}

static GtkListBoxRow *side_row_for(Win *w, int c)
{
	for (int i = 0;; i++) {
		GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w->side), i);
		if (!r || GPOINTER_TO_INT(g_object_get_data(G_OBJECT(r), "c")) == c)
			return r;
	}
}

/* Renaming in place: the row's name becomes a field until Return, Escape or a click elsewhere */
static void rename_done(GtkWidget *e, gboolean keep)
{
	if (g_object_get_data(G_OBJECT(e), "done"))
		return;
	g_object_set_data(G_OBJECT(e), "done", GINT_TO_POINTER(1));
	int c = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(e), "c"));
	g_autofree char *name = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(e))));
	if (keep && *name)
		collection_rename(c, name);
	sides_refresh();
}

static void on_rename_activate(GtkEntry *e, gpointer u) { (void)u; rename_done(GTK_WIDGET(e), TRUE); }
static gboolean on_rename_focus_out(GtkWidget *e, GdkEvent *ev, gpointer u) { (void)ev; (void)u; rename_done(e, TRUE); return FALSE; }
static gboolean on_rename_key(GtkWidget *e, GdkEventKey *ev, gpointer u)
{
	(void)u;
	if (ev->keyval != GDK_KEY_Escape)
		return FALSE;
	rename_done(e, FALSE);
	return TRUE;
}

static void rename_start(Win *w, int c)
{
	GtkListBoxRow *row = side_row_for(w, c);
	if (!row)
		return;
	GtkWidget *box = g_object_get_data(G_OBJECT(row), "box"), *l = g_object_get_data(G_OBJECT(row), "label");
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e), collection_name(c));
	gtk_entry_set_width_chars(GTK_ENTRY(e), 8);
	g_object_set_data(G_OBJECT(e), "c", GINT_TO_POINTER(c));
	g_signal_connect(e, "activate", G_CALLBACK(on_rename_activate), NULL);
	g_signal_connect(e, "focus-out-event", G_CALLBACK(on_rename_focus_out), NULL);
	g_signal_connect(e, "key-press-event", G_CALLBACK(on_rename_key), NULL);
	gtk_widget_hide(l);
	gtk_box_pack_start(GTK_BOX(box), e, TRUE, TRUE, 0);
	gtk_widget_show(e);
	gtk_widget_grab_focus(e);
	gtk_editable_select_region(GTK_EDITABLE(e), 0, -1);
}

static void on_new_collection(GtkButton *b, Win *w)
{
	(void)b;
	int c = collection_new();
	w->collection = c;
	sides_refresh();
	rename_start(w, c);
}

static void on_rename_item(GtkMenuItem *mi, Win *w)
{
	rename_start(w, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(mi), "c")));
}

static void on_delete_item(GtkMenuItem *mi, Win *w)
{
	(void)w;
	collection_delete(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(mi), "c")));
	sides_refresh();
}

/* A collection of your own, right-clicked: Rename, Delete */
static gboolean on_side_press(GtkWidget *lb, GdkEventButton *e, Win *w)
{
	if (e->button != 3 || e->type != GDK_BUTTON_PRESS)
		return FALSE;
	GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(lb), (int)e->y);
	int c = row ? GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "c")) : -1;
	if (c < COL_N)
		return FALSE;
	GtkWidget *menu = gtk_menu_new();
	GtkWidget *mi = gtk_menu_item_new_with_label("Rename Collection");
	g_object_set_data(G_OBJECT(mi), "c", GINT_TO_POINTER(c));
	g_signal_connect(mi, "activate", G_CALLBACK(on_rename_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	g_autofree char *l = g_strdup_printf("Delete \xe2\x80\x9c%s\xe2\x80\x9d", collection_name(c));
	mi = gtk_menu_item_new_with_label(l);
	g_object_set_data(G_OBJECT(mi), "c", GINT_TO_POINTER(c));
	g_signal_connect(mi, "activate", G_CALLBACK(on_delete_item), w);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	gtk_widget_show_all(menu);
	gtk_menu_attach_to_widget(GTK_MENU(menu), lb, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(on_menu_done), NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)e);
	return TRUE;
}

/* A family's menu: into a collection of yours, or out of the one shown */
static void on_add_to_item(GtkMenuItem *mi, Win *w)
{
	int c = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(mi), "c"));
	if (c < 0) {   /* New Collection: made, the family put in, named in place */
		c = collection_new();
		collection_add(c, w->family->name);
		sides_refresh();
		rename_start(w, c);
		return;
	}
	collection_add(c, w->family->name);
	sides_refresh();
}

static void on_take_out_item(GtkMenuItem *mi, Win *w)
{
	(void)mi;
	collection_remove(w->collection, w->family->name);
	sides_refresh();
}

static void refill_all(void)
{
	for (GList *l = wins; l; l = l->next) {
		Win *w = l->data;
		w->family = NULL;
		w->face = NULL;
		sample_set(w->sample, NULL, NULL, w->size);      /* (what they drew is gone) */
		repertoire_set(w->rep, NULL, w->size);
		fill(w);
	}
}

static void on_destroy(GtkWidget *x, Win *w)
{
	(void)x;
	wins = g_list_remove(wins, w);
	g_object_unref(w->store);
	g_free(w->keep_family);
	g_free(w->keep_style);
	g_free(w);
}

/* The views' pictures: lines (Sample), a grid (Repertoire), "Aa" and a caret (Custom), "i" (Info). */
static gboolean draw_view(GtkWidget *a, cairo_t *cr, gpointer kind)
{
	int k = GPOINTER_TO_INT(kind);
	double W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a), cx = W / 2, cy = H / 2;
	GdkRGBA c;
	gtk_style_context_get_color(gtk_widget_get_style_context(a), gtk_widget_get_state_flags(a), &c);
	gdk_cairo_set_source_rgba(cr, &c);
	cairo_set_line_width(cr, 1.3);
	if (k == V_SAMPLE) {
		for (int i = 0; i < 4; i++) {
			cairo_move_to(cr, cx - 7, cy - 4.5 + i * 3 + .5);
			cairo_line_to(cr, cx + (i == 3 ? 3 : 7), cy - 4.5 + i * 3 + .5);
		}
		cairo_stroke(cr);
	} else if (k == V_REPERTOIRE) {
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
				cairo_rectangle(cr, cx - 6 + i * 4.5, cy - 6 + j * 4.5, 2.6, 2.6);
		cairo_fill(cr);
	} else if (k == V_CUSTOM) {
		PangoLayout *l = gtk_widget_create_pango_layout(a, "Aa");
		PangoFontDescription *d = pango_font_description_from_string("Inter 12px");
		pango_layout_set_font_description(l, d);
		pango_font_description_free(d);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		cairo_move_to(cr, cx - lw / 2.0 - 2, cy - lh / 2.0);
		pango_cairo_show_layout(cr, l);
		cairo_move_to(cr, cx + lw / 2.0 + 1.5, cy - 5);
		cairo_line_to(cr, cx + lw / 2.0 + 1.5, cy + 5);
		cairo_stroke(cr);
		g_object_unref(l);
	} else {
		cairo_arc(cr, cx, cy, 6.5, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_arc(cr, cx, cy - 3, 1, 0, 2 * G_PI);
		cairo_fill(cr);
		cairo_rectangle(cr, cx - .8, cy - 1, 1.6, 4.5);
		cairo_fill(cr);
	}
	return TRUE;
}

static GtkWidget *glyph_button(GtkWidget *group, int kind, const char *tip)
{
	GtkWidget *b = group ? gtk_radio_button_new_from_widget(GTK_RADIO_BUTTON(group)) : gtk_radio_button_new(NULL);
	gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(b), FALSE);
	GtkWidget *a = gtk_drawing_area_new();
	gtk_widget_set_size_request(a, 20, 16);
	g_signal_connect(a, "draw", G_CALLBACK(draw_view), GINT_TO_POINTER(kind));
	gtk_container_add(GTK_CONTAINER(b), a);
	gtk_widget_set_tooltip_text(b, tip);
	return b;
}

static gboolean draw_tick(GtkWidget *a, cairo_t *cr, gpointer u)
{
	(void)u;
	double cx = gtk_widget_get_allocated_width(a) / 2.0, cy = gtk_widget_get_allocated_height(a) / 2.0;
	GdkRGBA c;
	gtk_style_context_get_color(gtk_widget_get_style_context(a), gtk_widget_get_state_flags(a), &c);
	gdk_cairo_set_source_rgba(cr, &c);
	cairo_set_line_width(cr, 1.2);
	cairo_rectangle(cr, cx - 6.5, cy - 6.5, 13, 13);
	cairo_stroke(cr);
	GtkWidget *b = gtk_widget_get_parent(a);
	if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(b))) {
		cairo_set_line_width(cr, 1.6);
		cairo_move_to(cr, cx - 3.5, cy);
		cairo_line_to(cr, cx - 1, cy + 3);
		cairo_line_to(cr, cx + 4, cy - 3.5);
		cairo_stroke(cr);
	}
	return TRUE;
}

/* A collection's glyph, as the Mac's: a letter in a rounded square ("F" for the fonts you have, "A" for a
 * collection of your own), a gear for a smart collection; in the sidebar's glyph colour. */
static gboolean draw_coll_glyph(GtkWidget *a, cairo_t *cr, gpointer kind)
{
	int k = GPOINTER_TO_INT(kind);
	GdkRGBA c;
	gtk_style_context_get_color(gtk_widget_get_style_context(a), gtk_widget_get_state_flags(a), &c);
	gdk_cairo_set_source_rgba(cr, &c);
	double w = gtk_widget_get_allocated_width(a), h = gtk_widget_get_allocated_height(a);
	double cx = w / 2, cy = h / 2;
	if (k == 'G') {   /* a gear: eight teeth round a ring */
		cairo_set_line_width(cr, 1.6);
		static const double dir[8][2] = {{1, 0}, {.7071, .7071}, {0, 1}, {-.7071, .7071}, {-1, 0}, {-.7071, -.7071}, {0, -1}, {.7071, -.7071}};
		for (int i = 0; i < 8; i++) {
			cairo_move_to(cr, cx + 4.2 * dir[i][0], cy + 4.2 * dir[i][1]);
			cairo_line_to(cr, cx + 6.3 * dir[i][0], cy + 6.3 * dir[i][1]);
		}
		cairo_stroke(cr);
		cairo_arc(cr, cx, cy, 4.2, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_arc(cr, cx, cy, 1.6, 0, 2 * G_PI);
		cairo_fill(cr);
		return TRUE;
	}
	double x = cx - 6.5, y = cy - 6.5, s = 13, r = 2.5;
	cairo_set_line_width(cr, 1.1);
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + s - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + s - r, y + s - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + s - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
	cairo_stroke(cr);
	PangoLayout *l = gtk_widget_create_pango_layout(a, k == 'A' ? "A" : "F");
	PangoFontDescription *fd = pango_font_description_from_string("Inter Bold 7.5");
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	cairo_move_to(cr, cx - lw / 2.0, cy - lh / 2.0);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return TRUE;
}

static GtkWidget *side_row(const char *label, int c)
{
	GtkWidget *row = gtk_list_box_row_new(), *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7), *l = gtk_label_new(label);
	GtkWidget *g = gtk_drawing_area_new();
	gtk_widget_set_size_request(g, 16, 16);
	gtk_widget_set_valign(g, GTK_ALIGN_CENTER);
	add_class(g, "coll-glyph");
	g_signal_connect(g, "draw", G_CALLBACK(draw_coll_glyph), GINT_TO_POINTER(c >= COL_N ? 'A' : c == COL_ENGLISH || c == COL_MONO ? 'G' : 'F'));
	gtk_box_pack_start(GTK_BOX(box), g, FALSE, FALSE, 0);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(box), l, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(row), box);
	g_object_set_data(G_OBJECT(row), "c", GINT_TO_POINTER(c));
	g_object_set_data(G_OBJECT(row), "box", box);
	g_object_set_data(G_OBJECT(row), "label", l);
	return row;
}

static void side_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)before;
	(void)u;
	int c = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "c"));
	const char *h = c == COL_COMPUTER ? "Library" : c == COL_ENGLISH ? "Smart Collection" : c == COL_N ? "Collection" : NULL;
	if (h && !gtk_list_box_row_get_header(row)) {
		GtkWidget *l = gtk_label_new(h);
		add_class(l, "g4-sidebar-heading");
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_list_box_row_set_header(row, l);
	}
}

/* ---- The menu bar's menus (g4menu.h): each item an action of the window's (win.*); a font file's window has
 * Install Font of its own ---- */

static void a_new(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; (void)w; gtk_window_present(GTK_WINDOW(fontbook_window())); }
static void a_add(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; on_add(NULL, w); }
static void a_close(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; gtk_widget_destroy(((Win *)w)->win); }
static void a_find(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; gtk_widget_grab_focus(((Win *)w)->search); }
static void a_remove(GSimpleAction *a, GVariant *v, gpointer w) { (void)a; (void)v; remove_family(w); }
static void a_bigger(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; Win *w = d; set_size(w, w->size + (w->size < 24 ? 2 : 6)); }
static void a_smaller(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; Win *w = d; set_size(w, w->size - (w->size <= 24 ? 2 : 6)); }

/* View > Sample... Info: as the toolbar's buttons */
static void a_view(GSimpleAction *a, GVariant *v, gpointer d)
{
	(void)a;
	Win *w = d;
	int i = g_variant_get_int32(v);
	if (i >= 0 && i < 4)
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->views[i]), TRUE);
}

/* Edit > Turned On: the family (or face) chosen, as the toolbar's tick */
static void a_on(GSimpleAction *a, GVariant *v, gpointer d)
{
	(void)a;
	Win *w = d;
	if (w->family)
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->toggle), g_variant_get_boolean(v));
}

static const GActionEntry win_actions[] = {
	{"new-window", a_new, NULL, NULL, NULL, {0}}, {"add-fonts", a_add, NULL, NULL, NULL, {0}},
	{"close", a_close, NULL, NULL, NULL, {0}}, {"find", a_find, NULL, NULL, NULL, {0}},
	{"remove", a_remove, NULL, NULL, NULL, {0}}, {"turned-on", NULL, NULL, "false", a_on, {0}},
	{"view", NULL, "i", "0", a_view, {0}},
	{"bigger", a_bigger, NULL, NULL, NULL, {0}}, {"smaller", a_smaller, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Font Book", NULL, NULL},
	{"Hide Font Book", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Font Book", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Window", "win.new-window", NULL}, {"-", NULL, NULL}, {"Add Fonts…", "win.add-fonts", "<Primary>o"},
	{"Install Font", "win.install", NULL}, {"-", NULL, NULL}, {"Close", "win.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL},
	{"Turned On", "win.turned-on", NULL}, {"Remove Font Family…", "win.remove", "BackSpace"},
	{"-", NULL, NULL}, {"Find", "win.find", "<Primary>f"},
	{"View", NULL, NULL},
	{"Sample", "win.view(0)", "<Primary>1"}, {"Repertoire", "win.view(1)", "<Primary>2"},
	{"Custom", "win.view(2)", "<Primary>3"}, {"Info", "win.view(3)", "<Primary>4"}, {"-", NULL, NULL},
	{"Bigger", "win.bigger", "<Primary>plus"}, {"Smaller", "win.smaller", "<Primary>minus"},
};

/* The menus' ticks and what can be chosen, as the window is */
static void win_menus(Win *w)
{
	GActionMap *m = G_ACTION_MAP(w->win);
	GAction *a;
	if ((a = g_action_map_lookup_action(m, "view")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(w->view));
	if ((a = g_action_map_lookup_action(m, "turned-on"))) {
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), w->family != NULL);
		if (w->family)
			g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(
				w->face ? !w->face->disabled : w->family->off < (int)w->family->faces->len));
	}
	if ((a = g_action_map_lookup_action(m, "remove")))
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), w->family != NULL);
}

/* (once: the program's, whichever window comes first) */
static void menus_once(void)
{
	static gboolean done;
	if (!done)
		g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	done = TRUE;
}

/* g4-wm draws the title bar in the toolbar's colour, with no line between: one band. */
static void on_realize_unified(GtkWidget *win, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(win), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"unified", 7);
}


GtkWidget *fontbook_window(void)
{
	static gboolean listening;
	if (!listening) {
		fonts_changed(refill_all);
		listening = TRUE;
	}
	menus_once();
	Win *w = g_new0(Win, 1);
	w->size = 36;
	w->win = gtk_application_window_new(app);
	g_action_map_add_action_entries(G_ACTION_MAP(w->win), win_actions, G_N_ELEMENTS(win_actions), w);
	add_class(w->win, "g4-fontbook");
	g_signal_connect(w->win, "realize", G_CALLBACK(on_realize_unified), NULL);
	gtk_window_set_default_size(GTK_WINDOW(w->win), 900, 600);
	g_signal_connect(w->win, "destroy", G_CALLBACK(on_destroy), w);
	g_signal_connect(w->win, "key-press-event", G_CALLBACK(on_key), w);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(w->win), v);

	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	add_class(bar, "g4-toolbar");
	gtk_box_pack_start(GTK_BOX(v), bar, FALSE, FALSE, 0);
	GtkWidget *vb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(vb, "group");
	add_class(vb, "linked");
	add_class(vb, "g4-segmented");
	gtk_widget_set_valign(vb, GTK_ALIGN_CENTER);
	const char *tips[] = {"Sample", "Repertoire", "Custom", "Info"};
	for (int i = 0; i < 4; i++) {
		w->views[i] = glyph_button(i ? w->views[0] : NULL, i, tips[i]);
		gtk_box_pack_start(GTK_BOX(vb), w->views[i], FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(bar), vb, FALSE, FALSE, 0);
	GtkWidget *add = gtk_button_new_with_label("+");
	add_class(add, "wide");
	gtk_widget_set_valign(add, GTK_ALIGN_CENTER);
	gtk_widget_set_tooltip_text(add, "Add fonts (Command-O)");
	g_signal_connect(add, "clicked", G_CALLBACK(on_add), w);
	gtk_box_pack_start(GTK_BOX(bar), add, FALSE, FALSE, 18);
	w->toggle = gtk_toggle_button_new();
	add_class(w->toggle, "wide");
	gtk_widget_set_valign(w->toggle, GTK_ALIGN_CENTER);
	GtkWidget *ta = gtk_drawing_area_new();
	gtk_widget_set_size_request(ta, 18, 16);
	g_signal_connect(ta, "draw", G_CALLBACK(draw_tick), NULL);
	gtk_container_add(GTK_CONTAINER(w->toggle), ta);
	g_signal_connect(w->toggle, "toggled", G_CALLBACK(on_toggle), w);
	gtk_box_pack_start(GTK_BOX(bar), w->toggle, FALSE, FALSE, 0);
	w->search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(w->search), "Search");
	gtk_widget_set_size_request(w->search, 260, -1);
	gtk_widget_set_valign(w->search, GTK_ALIGN_CENTER);
	g_signal_connect(w->search, "search-changed", G_CALLBACK(on_search), w);
	gtk_box_pack_end(GTK_BOX(bar), w->search, FALSE, FALSE, 0);

	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(v), h, TRUE, TRUE, 0);
	/* The sidebar: the collections, + at its foot for one of your own */
	GtkWidget *sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(sidebar, "g4-sidebar");
	gtk_widget_set_size_request(sidebar, 170, -1);
	GtkWidget *ssw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(ssw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	w->side = gtk_list_box_new();
	gtk_list_box_set_header_func(GTK_LIST_BOX(w->side), side_header, NULL, NULL);
	g_signal_connect(w->side, "row-selected", G_CALLBACK(on_side), w);
	g_signal_connect(w->side, "button-press-event", G_CALLBACK(on_side_press), w);
	gtk_container_add(GTK_CONTAINER(ssw), w->side);
	gtk_box_pack_start(GTK_BOX(sidebar), ssw, TRUE, TRUE, 0);
	GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(foot, "g4-sidebar-footer");
	GtkWidget *plus = gtk_button_new_with_label("+");
	gtk_widget_set_tooltip_text(plus, "New Collection");
	gtk_widget_set_focus_on_click(plus, FALSE);
	g_signal_connect(plus, "clicked", G_CALLBACK(on_new_collection), w);
	gtk_box_pack_start(GTK_BOX(foot), plus, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(sidebar), foot, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(h), sidebar, FALSE, FALSE, 0);
	side_fill(w);

	w->store = gtk_tree_store_new(C_N, G_TYPE_STRING, G_TYPE_POINTER, G_TYPE_POINTER, G_TYPE_BOOLEAN);
	w->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(w->store));
	gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(w->tree), FALSE);
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(w->tree), FALSE);
	GtkCellRenderer *cr = gtk_cell_renderer_text_new();
	g_object_set(cr, "ypad", 3, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
	GtkTreeViewColumn *col = gtk_tree_view_column_new_with_attributes(NULL, cr, "text", C_NAME, "sensitive", C_ON, NULL);
	gtk_tree_view_append_column(GTK_TREE_VIEW(w->tree), col);
	g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(w->tree)), "changed", G_CALLBACK(on_select), w);
	g_signal_connect(w->tree, "button-press-event", G_CALLBACK(on_tree_press), w);
	GtkWidget *tsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tsw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(tsw, 220, -1);
	add_class(tsw, "families");
	gtk_container_add(GTK_CONTAINER(tsw), w->tree);
	gtk_box_pack_start(GTK_BOX(h), tsw, FALSE, FALSE, 0);

	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(right, "preview");
	gtk_box_pack_start(GTK_BOX(h), right, TRUE, TRUE, 0);
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_top(top, 10);
	gtk_widget_set_margin_end(top, 14);
	w->size_combo = gtk_combo_box_text_new_with_entry();
	for (guint i = 0; i < G_N_ELEMENTS(SIZES); i++) {
		char n[8];
		snprintf(n, sizeof n, "%d", SIZES[i]);
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(w->size_combo), n);
	}
	gtk_entry_set_width_chars(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(w->size_combo))), 4);
	gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(w->size_combo))), "36");
	g_signal_connect(w->size_combo, "changed", G_CALLBACK(on_size_combo), w);
	gtk_box_pack_end(GTK_BOX(top), w->size_combo, FALSE, FALSE, 0);
	w->size_label = gtk_label_new("Size:");
	gtk_box_pack_end(GTK_BOX(top), w->size_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(right), top, FALSE, FALSE, 0);
	GtkWidget *mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(right), mid, TRUE, TRUE, 0);
	w->stack = gtk_stack_new();
	gtk_box_pack_start(GTK_BOX(mid), w->stack, TRUE, TRUE, 0);
	w->size_scale = gtk_scale_new_with_range(GTK_ORIENTATION_VERTICAL, 9, 200, 1);
	gtk_range_set_inverted(GTK_RANGE(w->size_scale), TRUE);
	gtk_scale_set_draw_value(GTK_SCALE(w->size_scale), FALSE);
	gtk_range_set_value(GTK_RANGE(w->size_scale), 36);
	gtk_widget_set_margin_end(w->size_scale, 10);
	gtk_widget_set_margin_bottom(w->size_scale, 14);
	g_signal_connect(w->size_scale, "value-changed", G_CALLBACK(on_size_scale), w);
	gtk_box_pack_start(GTK_BOX(mid), w->size_scale, FALSE, FALSE, 0);

	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	w->sample = sample_new();
	gtk_container_add(GTK_CONTAINER(sw), w->sample);
	gtk_stack_add_named(GTK_STACK(w->stack), sw, "sample");
	sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	w->rep = repertoire_new();
	gtk_container_add(GTK_CONTAINER(sw), w->rep);
	gtk_stack_add_named(GTK_STACK(w->stack), sw, "repertoire");
	sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
	w->custom = gtk_text_view_new();
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(w->custom), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(w->custom), 24);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(w->custom), 24);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(w->custom), 18);
	GtkTextBuffer *tb = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w->custom));
	gtk_text_buffer_create_tag(tb, "font", NULL);
	gtk_text_buffer_set_text(tb, "The quick brown fox jumps over the lazy dog. Kia ora! 0123456789", -1);
	g_signal_connect(tb, "changed", G_CALLBACK(on_custom_changed), w);
	gtk_container_add(GTK_CONTAINER(sw), w->custom);
	gtk_stack_add_named(GTK_STACK(w->stack), sw, "custom");
	w->info = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(w->info), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_stack_add_named(GTK_STACK(w->stack), w->info, "info");

	for (int i = 0; i < 4; i++)
		g_signal_connect(w->views[i], "toggled", G_CALLBACK(on_view), w);
	static const GtkTargetEntry uris[] = {{(char *)"text/uri-list", 0, 0}};
	gtk_drag_dest_set(w->win, GTK_DEST_DEFAULT_ALL, uris, 1, GDK_ACTION_COPY);
	g_signal_connect(w->win, "drag-data-received", G_CALLBACK(on_drop), w);

	wins = g_list_append(wins, w);
	gtk_widget_show_all(w->win);
	fill(w);   /* (All Fonts, chosen already by side_fill) */
	gtk_widget_grab_focus(w->tree);
	return w->win;
}

/* ---- A font file, opened ---- */

typedef struct {
	GtkWidget *win, *button;
	char *path;
} FileWin;

static void file_installed(gpointer data)
{
	FileWin *f = data;
	gtk_button_set_label(GTK_BUTTON(f->button), "Installed");
	gtk_widget_set_sensitive(f->button, FALSE);
}

static void on_install(GtkButton *b, FileWin *f)
{
	(void)b;
	char *paths[] = {f->path, NULL}, *bad = NULL;
	gtk_widget_set_sensitive(f->button, FALSE);
	fonts_install(paths, file_installed, f, &bad);
	if (bad)
		tell(f->win, "This file isn\xe2\x80\x99t a font Font Book can install", NULL);
	g_free(bad);
}

static void f_install(GSimpleAction *a, GVariant *v, gpointer f) { (void)a; (void)v; if (gtk_widget_get_sensitive(((FileWin *)f)->button)) on_install(NULL, f); }

static void file_free(FileWin *f)
{
	g_free(f->path);
	g_free(f);
}

GtkWidget *file_window(const char *path)
{
	Family *fam = fonts_preview_file(path);
	if (!fam) {
		tell(NULL, "This file isn\xe2\x80\x99t a font", path);
		return NULL;
	}
	FileWin *f = g_new0(FileWin, 1);
	f->path = g_strdup(path);
	menus_once();
	f->win = gtk_application_window_new(app);
	static const GActionEntry file_actions[] = {{"install", f_install, NULL, NULL, NULL, {0}}};   /* (File > Install Font) */
	g_action_map_add_action_entries(G_ACTION_MAP(f->win), file_actions, G_N_ELEMENTS(file_actions), f);
	add_class(f->win, "g4-fontbook");
	g_object_set_data_full(G_OBJECT(f->win), "file", f, (GDestroyNotify)file_free);
	gtk_window_set_title(GTK_WINDOW(f->win), fam->name);
	gtk_window_set_default_size(GTK_WINDOW(f->win), 600, 440);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(f->win), v);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	add_class(sw, "preview");
	GtkWidget *s = sample_new();
	gtk_container_add(GTK_CONTAINER(sw), s);
	gtk_box_pack_start(GTK_BOX(v), sw, TRUE, TRUE, 0);
	GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	add_class(foot, "footer");
	char *n = g_strdup_printf("%u style%s", fam->faces->len, fam->faces->len == 1 ? "" : "s");
	GtkWidget *count = gtk_label_new(n);
	g_free(n);
	add_class(count, "muted");
	gtk_box_pack_start(GTK_BOX(foot), count, FALSE, FALSE, 0);
	gboolean have = fonts_file_installed(path);
	f->button = gtk_button_new_with_label(have ? "Installed" : "Install Font");
	add_class(f->button, "install");
	gtk_widget_set_sensitive(f->button, !have);
	g_signal_connect(f->button, "clicked", G_CALLBACK(on_install), f);
	gtk_box_pack_end(GTK_BOX(foot), f->button, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), foot, FALSE, FALSE, 0);
	g_object_set_data_full(G_OBJECT(f->win), "family", fam, NULL);   /* (lives as long as the program) */
	gtk_widget_show_all(f->win);
	sample_set(s, fam, NULL, 36);
	return f->win;
}
