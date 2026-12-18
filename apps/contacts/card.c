/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The card, as the Mac's: the picture in a circle (or the initials), the name large and
 * the company under it, then each phone, email, address and web page with its label,
 * the birthday and the notes. Edit turns it into fields where it stands: a red minus
 * takes a line away, "add phone" (and so on) adds one, and the labels can be any word. */
#include "contacts.h"
#include "g4print.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
	FieldKind kind;
	GtkWidget *box, *label, *value;
	GtkWidget *street, *city, *region, *code, *country;
	char *pobox, *extended;         /* an address's parts not shown, kept */
} FRow;

static GtkWidget *root, *content, *edit_btn, *share_btn;
static GtkWidget *avatar;
static GtkWidget *e_first, *e_last, *e_org, *e_job, *e_company, *e_bday, *e_note, *e_nick;
static GtkWidget *sections[F_KINDS];
static GPtrArray *frows;
static Contact *cur;
static gboolean editing;

static const char *const add_words[F_KINDS] = {"add phone", "add email", "add address", "add URL"};
static const char *const placeholders[F_KINDS] = {"Phone", "Email", "", "URL"};

Contact *card_contact(void)
{
	return cur;
}

gboolean card_editing(void)
{
	return editing && cur;
}

void card_forget(Contact *c)
{
	if (c && c == cur) {
		cur = NULL;
		editing = FALSE;
	}
}

static void frow_free(FRow *r)
{
	g_free(r->pobox);
	g_free(r->extended);
	g_free(r);
}

static void clear(void)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(content));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	if (frows)
		g_ptr_array_set_size(frows, 0);
	memset(sections, 0, sizeof sections);
	avatar = e_first = e_last = e_org = e_job = e_company = e_bday = e_note = e_nick = NULL;
}

/* ---- The picture ---- */

static gboolean draw_avatar(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	if (!cur)
		return FALSE;
	int s = MIN(gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
	cairo_arc(cr, s / 2.0, s / 2.0, s / 2.0, 0, 2 * G_PI);
	cairo_clip(cr);
	g_autoptr(GdkPixbuf) pb = contact_photo(cur, s);
	if (pb) {
		gdk_cairo_set_source_pixbuf(cr, pb, 0, 0);
		cairo_paint(cr);
	} else {
		cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, s);
		cairo_pattern_add_color_stop_rgb(g, 0, 0.66, 0.67, 0.71);
		cairo_pattern_add_color_stop_rgb(g, 1, 0.50, 0.51, 0.55);
		cairo_set_source(cr, g);
		cairo_paint(cr);
		cairo_pattern_destroy(g);
		g_autofree char *ini = contact_initials(cur);
		PangoLayout *l = gtk_widget_create_pango_layout(w, ini);
		PangoFontDescription *fd = pango_font_description_from_string("Inter Semi-Bold");
		pango_font_description_set_absolute_size(fd, s * 0.38 * PANGO_SCALE);
		pango_layout_set_font_description(l, fd);
		pango_font_description_free(fd);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_move_to(cr, (s - lw) / 2.0, (s - lh) / 2.0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	if (editing) {
		cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
		cairo_rectangle(cr, 0, s * 0.72, s, s * 0.28);
		cairo_fill(cr);
		PangoLayout *l = gtk_widget_create_pango_layout(w, "edit");
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_move_to(cr, (s - lw) / 2.0, s * 0.72 + (s * 0.28 - lh) / 2.0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	return TRUE;
}

static void choose_picture(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	GtkFileChooserNative *fc = gtk_file_chooser_native_new("Choose a Picture", GTK_WINDOW(main_window),
							       GTK_FILE_CHOOSER_ACTION_OPEN, "Choose", "Cancel");
	GtkFileFilter *f = gtk_file_filter_new();
	gtk_file_filter_set_name(f, "Pictures");
	gtk_file_filter_add_pixbuf_formats(f);
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), f);
	g_autofree char *pics = g_build_filename(g_get_home_dir(), "Pictures", NULL);
	gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(fc), pics);
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT && cur) {
		g_autofree char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
		GError *err = NULL;
		if (!contact_set_photo(cur, path, &err)) {
			window_status(err->message, TRUE);
			g_error_free(err);
		}
		gtk_widget_queue_draw(avatar);
	}
	g_object_unref(fc);
}

static void remove_picture(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	if (cur) {
		contact_clear_photo(cur);
		gtk_widget_queue_draw(avatar);
	}
}

static gboolean on_avatar(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (!editing || e->type != GDK_BUTTON_PRESS)
		return FALSE;
	GtkWidget *m = gtk_menu_new();
	GtkWidget *a = gtk_menu_item_new_with_label("Choose a Picture…");
	g_signal_connect(a, "activate", G_CALLBACK(choose_picture), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), a);
	if (vcard_get(cur->card, "PHOTO")) {
		GtkWidget *r = gtk_menu_item_new_with_label("Remove the Picture");
		g_signal_connect(r, "activate", G_CALLBACK(remove_picture), NULL);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), r);
	}
	gtk_widget_show_all(m);
	gtk_menu_attach_to_widget(GTK_MENU(m), w, NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(m), (GdkEvent *)e);
	return TRUE;
}

static GtkWidget *avatar_new(int size)
{
	GtkWidget *ev = gtk_event_box_new();
	avatar = gtk_drawing_area_new();
	gtk_widget_set_size_request(avatar, size, size);
	g_signal_connect(avatar, "draw", G_CALLBACK(draw_avatar), NULL);
	gtk_container_add(GTK_CONTAINER(ev), avatar);
	g_signal_connect(ev, "button-press-event", G_CALLBACK(on_avatar), NULL);
	gtk_widget_set_valign(ev, GTK_ALIGN_START);
	return ev;
}

/* ---- Birthdays in words ---- */

static char *bday_words(const char *b)
{
	if (!b)
		return NULL;
	int y = 0, m = 0, d = 0;
	if (g_str_has_prefix(b, "--"))
		sscanf(b + 2, "%2d-%2d", &m, &d);
	else
		sscanf(b, "%4d-%2d-%2d", &y, &m, &d);
	static const char *const months[] = {"January", "February", "March", "April", "May", "June", "July", "August",
					     "September", "October", "November", "December"};
	if (m < 1 || m > 12)
		return g_strdup(b);
	return y ? g_strdup_printf("%d %s %d", d, months[m - 1], y) : g_strdup_printf("%d %s", d, months[m - 1]);
}

/* "17/5/1990", "17 May 1990", "1990-05-17", "17/5" (no year). NULL if it isn't a date. */
static char *parse_bday(const char *s)
{
	g_autofree char *t = g_strstrip(g_ascii_strdown(s, -1));
	if (!*t)
		return g_strdup("");
	static const char *const mon[] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
	g_auto(GStrv) parts = g_regex_split_simple("[\\s/.,-]+", t, 0, 0);
	int nums[3], nn = 0, m = 0;
	for (int i = 0; parts[i]; i++) {
		if (!*parts[i])
			continue;
		if (g_ascii_isdigit(parts[i][0])) {
			if (nn < 3)
				nums[nn++] = atoi(parts[i]);
		} else {
			for (int k = 0; k < 12; k++)
				if (!strncmp(parts[i], mon[k], 3))
					m = k + 1;
		}
	}
	int y = 0, d = 0;
	if (m && nn >= 1) {
		d = nums[0];
		y = nn >= 2 ? nums[1] : 0;
	} else if (nn == 3 && nums[0] > 31) {
		y = nums[0];
		m = nums[1];
		d = nums[2];
	} else if (nn >= 2) {
		d = nums[0];
		m = nums[1];
		y = nn == 3 ? nums[2] : 0;
	}
	if (y && y < 100)
		y += y > 30 ? 1900 : 2000;
	if (m < 1 || m > 12 || d < 1 || d > 31)
		return NULL;
	return y ? g_strdup_printf("%04d-%02d-%02d", y, m, d) : g_strdup_printf("--%02d-%02d", m, d);
}

/* ---- Showing ---- */

static GtkWidget *key(const char *t, gboolean edit)
{
	GtkWidget *l = gtk_label_new(t);
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	gtk_label_set_yalign(GTK_LABEL(l), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), edit ? "key-edit" : "key");
	gtk_widget_set_size_request(l, 92, -1);
	return l;
}

static GtkWidget *value_label(const char *text, const char *link)
{
	GtkWidget *l = gtk_label_new(NULL);
	if (link) {
		g_autofree char *mk = g_markup_printf_escaped("<a href=\"%s\">%s</a>", link, text);
		gtk_label_set_markup(GTK_LABEL(l), mk);
	} else {
		gtk_label_set_text(GTK_LABEL(l), text);
	}
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_selectable(GTK_LABEL(l), TRUE);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_widget_set_can_focus(l, FALSE);
	return l;
}

static void rule(GtkWidget *box)
{
	GtkWidget *r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(r), "rule");
	gtk_widget_set_margin_top(r, 6);
	gtk_widget_set_margin_bottom(r, 6);
	gtk_box_pack_start(GTK_BOX(box), r, FALSE, FALSE, 0);
}

static void row(GtkWidget *box, const char *label, GtkWidget *value)
{
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_box_pack_start(GTK_BOX(h), key(label, FALSE), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(h), value, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), h, FALSE, FALSE, 2);
}

static char *address_text(Field *f)
{
	GString *s = g_string_new("");
	for (int i = 0; i < 3; i++)
		if (f->parts[i] && *f->parts[i])
			g_string_append_printf(s, "%s%s", s->len ? "\n" : "", f->parts[i]);
	GString *line = g_string_new("");
	if (f->parts[3] && *f->parts[3])
		g_string_append(line, f->parts[3]);
	if (f->parts[4] && *f->parts[4])
		g_string_append_printf(line, "%s%s", line->len ? " " : "", f->parts[4]);
	if (f->parts[5] && *f->parts[5])
		g_string_append_printf(line, "%s%s", line->len ? " " : "", f->parts[5]);
	if (line->len)
		g_string_append_printf(s, "%s%s", s->len ? "\n" : "", line->str);
	g_string_free(line, TRUE);
	if (f->parts[6] && *f->parts[6])
		g_string_append_printf(s, "%s%s", s->len ? "\n" : "", f->parts[6]);
	return g_string_free(s, FALSE);
}

static GtkWidget *header(void)
{
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	gtk_box_pack_start(GTK_BOX(h), avatar_new(84), FALSE, FALSE, 0);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_valign(v, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(h), v, TRUE, TRUE, 0);
	if (!editing) {
		GtkWidget *n = gtk_label_new(cur->display);
		gtk_label_set_xalign(GTK_LABEL(n), 0);
		gtk_label_set_line_wrap(GTK_LABEL(n), TRUE);
		gtk_label_set_selectable(GTK_LABEL(n), TRUE);
		gtk_widget_set_can_focus(n, FALSE);
		gtk_style_context_add_class(gtk_widget_get_style_context(n), "name");
		gtk_box_pack_start(GTK_BOX(v), n, FALSE, FALSE, 0);
		GString *sub = g_string_new("");
		if (cur->job)
			g_string_append(sub, cur->job);
		if (!cur->company && cur->org)
			g_string_append_printf(sub, "%s%s", sub->len ? ", " : "", cur->org);
		if (sub->len) {
			GtkWidget *c = gtk_label_new(sub->str);
			gtk_label_set_xalign(GTK_LABEL(c), 0);
			gtk_label_set_line_wrap(GTK_LABEL(c), TRUE);
			gtk_style_context_add_class(gtk_widget_get_style_context(c), "company");
			gtk_box_pack_start(GTK_BOX(v), c, FALSE, FALSE, 0);
		}
		g_string_free(sub, TRUE);
		return h;
	}
	GtkWidget *names = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	e_first = gtk_entry_new();
	e_last = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(e_first), "First");
	gtk_entry_set_placeholder_text(GTK_ENTRY(e_last), "Last");
	gtk_entry_set_text(GTK_ENTRY(e_first), cur->first ? cur->first : "");
	gtk_entry_set_text(GTK_ENTRY(e_last), cur->last ? cur->last : "");
	gtk_entry_set_width_chars(GTK_ENTRY(e_first), 12);
	gtk_entry_set_width_chars(GTK_ENTRY(e_last), 12);
	gtk_box_pack_start(GTK_BOX(names), first_name_last ? e_last : e_first, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(names), first_name_last ? e_first : e_last, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(v), names, FALSE, FALSE, 0);
	e_job = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(e_job), "Job title");
	gtk_entry_set_text(GTK_ENTRY(e_job), cur->job ? cur->job : "");
	gtk_box_pack_start(GTK_BOX(v), e_job, FALSE, FALSE, 0);
	e_org = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(e_org), "Company");
	gtk_entry_set_text(GTK_ENTRY(e_org), cur->org ? cur->org : "");
	gtk_box_pack_start(GTK_BOX(v), e_org, FALSE, FALSE, 0);
	e_company = gtk_check_button_new_with_label("Company");
	gtk_widget_set_tooltip_text(e_company, "Show this card by its company's name");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(e_company), cur->company);
	gtk_box_pack_start(GTK_BOX(v), e_company, FALSE, FALSE, 0);
	return h;
}

/* ---- Editing: a line of a kind ---- */

static void on_minus(GtkButton *b, gpointer u)
{
	(void)b;
	FRow *r = u;
	gtk_widget_destroy(r->box);
	g_ptr_array_remove(frows, r);
}

static GtkWidget *small_entry(const char *placeholder, const char *text, int chars)
{
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(e), placeholder);
	gtk_entry_set_text(GTK_ENTRY(e), text ? text : "");
	gtk_entry_set_width_chars(GTK_ENTRY(e), chars);
	return e;
}

static FRow *add_frow(FieldKind k, Field *f)
{
	FRow *r = g_new0(FRow, 1);
	r->kind = k;
	r->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *minus = gtk_button_new_with_label("−");
	gtk_style_context_add_class(gtk_widget_get_style_context(minus), "minus");
	gtk_widget_set_valign(minus, GTK_ALIGN_START);
	gtk_widget_set_margin_top(minus, 5);
	gtk_widget_set_tooltip_text(minus, "Take this away");
	g_signal_connect(minus, "clicked", G_CALLBACK(on_minus), r);
	gtk_box_pack_start(GTK_BOX(r->box), minus, FALSE, FALSE, 0);
	r->label = gtk_combo_box_text_new_with_entry();
	const char *const *labels = field_labels(k);
	for (int i = 0; labels[i]; i++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(r->label), labels[i]);
	GtkWidget *le = gtk_bin_get_child(GTK_BIN(r->label));
	gtk_entry_set_width_chars(GTK_ENTRY(le), 8);
	gtk_entry_set_text(GTK_ENTRY(le), f ? f->label : labels[0]);
	gtk_widget_set_valign(r->label, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(r->box), r->label, FALSE, FALSE, 0);
	if (k == F_ADDRESS) {
		GtkWidget *g = gtk_grid_new();
		gtk_grid_set_row_spacing(GTK_GRID(g), 4);
		gtk_grid_set_column_spacing(GTK_GRID(g), 4);
		r->street = small_entry("Street", f ? f->parts[2] : NULL, 22);
		r->city = small_entry("City", f ? f->parts[3] : NULL, 10);
		r->region = small_entry("Region", f ? f->parts[4] : NULL, 8);
		r->code = small_entry("Postcode", f ? f->parts[5] : NULL, 6);
		r->country = small_entry("Country", f ? f->parts[6] : (f ? NULL : "New Zealand"), 14);
		r->pobox = g_strdup(f ? f->parts[0] : NULL);
		r->extended = g_strdup(f ? f->parts[1] : NULL);
		gtk_grid_attach(GTK_GRID(g), r->street, 0, 0, 2, 1);
		gtk_grid_attach(GTK_GRID(g), r->city, 0, 1, 1, 1);
		gtk_grid_attach(GTK_GRID(g), r->region, 1, 1, 1, 1);
		gtk_grid_attach(GTK_GRID(g), r->code, 0, 2, 1, 1);
		gtk_grid_attach(GTK_GRID(g), r->country, 1, 2, 1, 1);
		gtk_box_pack_start(GTK_BOX(r->box), g, TRUE, TRUE, 0);
	} else {
		r->value = small_entry(placeholders[k], f ? f->value : NULL, 20);
		if (k == F_EMAIL)
			gtk_entry_set_input_purpose(GTK_ENTRY(r->value), GTK_INPUT_PURPOSE_EMAIL);
		else if (k == F_PHONE)
			gtk_entry_set_input_purpose(GTK_ENTRY(r->value), GTK_INPUT_PURPOSE_PHONE);
		else
			gtk_entry_set_input_purpose(GTK_ENTRY(r->value), GTK_INPUT_PURPOSE_URL);
		gtk_box_pack_start(GTK_BOX(r->box), r->value, TRUE, TRUE, 0);
	}
	g_ptr_array_add(frows, r);
	return r;
}

static void on_add(GtkButton *b, gpointer u)
{
	(void)b;
	FieldKind k = GPOINTER_TO_INT(u);
	/* A label not yet used, as the Mac picks one. */
	const char *const *labels = field_labels(k);
	const char *pick = labels[0];
	for (int i = 0; labels[i]; i++) {
		gboolean used = FALSE;
		for (guint j = 0; j < frows->len; j++) {
			FRow *r = frows->pdata[j];
			if (r->kind == k && !strcmp(gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(r->label)))), labels[i]))
				used = TRUE;
		}
		if (!used) {
			pick = labels[i];
			break;
		}
	}
	Field *f = field_new(pick, "");
	FRow *r = add_frow(k, f);
	field_free(f);
	gtk_box_pack_start(GTK_BOX(sections[k]), r->box, FALSE, FALSE, 0);
	gtk_widget_show_all(r->box);
	gtk_widget_grab_focus(r->value ? r->value : r->street);
}

/* ---- Building it ---- */

static void build(void)
{
	clear();
	if (!cur) {
		GtkWidget *e = gtk_label_new("No Card Selected");
		gtk_style_context_add_class(gtk_widget_get_style_context(e), "empty");
		gtk_widget_set_vexpand(e, TRUE);
		gtk_widget_set_valign(e, GTK_ALIGN_CENTER);
		gtk_box_pack_start(GTK_BOX(content), e, TRUE, TRUE, 0);
		gtk_widget_show_all(content);
		gtk_widget_set_sensitive(edit_btn, FALSE);
		gtk_widget_set_sensitive(share_btn, FALSE);
		gtk_button_set_label(GTK_BUTTON(edit_btn), "Edit");
		gtk_style_context_remove_class(gtk_widget_get_style_context(edit_btn), "done");
		return;
	}
	gtk_widget_set_sensitive(edit_btn, book_writable(cur->book));
	gtk_widget_set_sensitive(share_btn, TRUE);
	gtk_button_set_label(GTK_BUTTON(edit_btn), editing ? "Done" : "Edit");
	if (editing)
		gtk_style_context_add_class(gtk_widget_get_style_context(edit_btn), "done");
	else
		gtk_style_context_remove_class(gtk_widget_get_style_context(edit_btn), "done");
	gtk_box_pack_start(GTK_BOX(content), header(), FALSE, FALSE, 0);
	rule(content);
	static const char *const urls[F_KINDS] = {"tel:", "mailto:", NULL, ""};
	for (int k = 0; k < F_KINDS; k++) {
		GPtrArray *fs = cur->fields[k];
		if (!editing) {
			for (guint i = 0; i < fs->len; i++) {
				Field *f = fs->pdata[i];
				if (k == F_ADDRESS) {
					g_autofree char *t = address_text(f);
					row(content, f->label, value_label(t, NULL));
					continue;
				}
				g_autofree char *link = NULL;
				if (k == F_URL)
					link = strstr(f->value, "://") ? g_strdup(f->value) : g_strconcat("https://", f->value, NULL);
				else if (k == F_EMAIL)
					link = g_strconcat(urls[k], f->value, NULL);
				row(content, f->label, value_label(f->value, link));
			}
			if (fs->len)
				rule(content);
			continue;
		}
		sections[k] = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
		for (guint i = 0; i < fs->len; i++)
			gtk_box_pack_start(GTK_BOX(sections[k]), add_frow(k, fs->pdata[i])->box, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(content), sections[k], FALSE, FALSE, 0);
		GtkWidget *add = gtk_button_new_with_label(add_words[k]);
		gtk_button_set_relief(GTK_BUTTON(add), GTK_RELIEF_NONE);
		gtk_style_context_add_class(gtk_widget_get_style_context(add), "add-link");
		gtk_widget_set_halign(add, GTK_ALIGN_START);
		gtk_widget_set_margin_start(add, 24);
		g_signal_connect(add, "clicked", G_CALLBACK(on_add), GINT_TO_POINTER(k));
		gtk_box_pack_start(GTK_BOX(content), add, FALSE, FALSE, 0);
		rule(content);
	}
	if (!editing) {
		g_autofree char *b = bday_words(cur->bday);
		if (b)
			row(content, "birthday", value_label(b, NULL));
		if (cur->nickname)
			row(content, "nickname", value_label(cur->nickname, NULL));
		if (cur->note)
			row(content, "note", value_label(cur->note, NULL));
	} else {
		GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
		gtk_box_pack_start(GTK_BOX(h), key("birthday", TRUE), FALSE, FALSE, 0);
		g_autofree char *b = bday_words(cur->bday);
		e_bday = small_entry("17 May 1990, or 17/5", b, 18);
		gtk_box_pack_start(GTK_BOX(h), e_bday, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(content), h, FALSE, FALSE, 2);
		h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
		gtk_box_pack_start(GTK_BOX(h), key("nickname", TRUE), FALSE, FALSE, 0);
		e_nick = small_entry("Nickname", cur->nickname, 18);
		gtk_box_pack_start(GTK_BOX(h), e_nick, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(content), h, FALSE, FALSE, 2);
		h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
		gtk_box_pack_start(GTK_BOX(h), key("note", TRUE), FALSE, FALSE, 0);
		e_note = gtk_text_view_new();
		gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(e_note), GTK_WRAP_WORD_CHAR);
		gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(e_note)), cur->note ? cur->note : "", -1);
		GtkWidget *f = gtk_frame_new(NULL);
		gtk_widget_set_size_request(f, -1, 70);
		gtk_container_add(GTK_CONTAINER(f), e_note);
		gtk_box_pack_start(GTK_BOX(h), f, TRUE, TRUE, 0);
		gtk_box_pack_start(GTK_BOX(content), h, FALSE, FALSE, 2);
	}
	gtk_widget_show_all(content);
}

void card_show(Contact *c)
{
	if (editing && cur && c != cur)
		card_edit(FALSE);
	cur = c;
	editing = FALSE;
	build();
}

static char *entry_text(GtkWidget *e)
{
	if (!e)
		return NULL;
	const char *t = gtk_entry_get_text(GTK_ENTRY(e));
	char *s = g_strstrip(g_strdup(t));
	if (!*s) {
		g_free(s);
		return NULL;
	}
	return s;
}

/* Done: what's in the fields becomes the card. */
static void commit(void)
{
	if (!cur || !e_first)
		return;
	g_free(cur->first);
	g_free(cur->last);
	g_free(cur->org);
	g_free(cur->job);
	g_free(cur->nickname);
	cur->first = entry_text(e_first);
	cur->last = entry_text(e_last);
	cur->org = entry_text(e_org);
	cur->job = entry_text(e_job);
	cur->nickname = entry_text(e_nick);
	cur->company = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e_company)) && cur->org;
	g_autofree char *bt = entry_text(e_bday);
	if (!bt) {
		g_clear_pointer(&cur->bday, g_free);
	} else {
		char *b = parse_bday(bt);
		if (b) {
			g_free(cur->bday);
			cur->bday = *b ? b : (g_free(b), NULL);
		} else {
			window_status("The birthday wasn't a date Contacts understands, so it wasn't changed.", TRUE);
		}
	}
	GtkTextBuffer *nb = gtk_text_view_get_buffer(GTK_TEXT_VIEW(e_note));
	GtkTextIter a, z;
	gtk_text_buffer_get_bounds(nb, &a, &z);
	g_free(cur->note);
	cur->note = gtk_text_buffer_get_text(nb, &a, &z, FALSE);
	if (!*g_strstrip(cur->note))
		g_clear_pointer(&cur->note, g_free);
	for (int k = 0; k < F_KINDS; k++)
		g_ptr_array_set_size(cur->fields[k], 0);
	for (guint i = 0; i < frows->len; i++) {
		FRow *r = frows->pdata[i];
		const char *label = gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(r->label))));
		Field *f = field_new(*label ? label : "other", NULL);
		if (r->kind == F_ADDRESS) {
			f->parts[0] = g_strdup(r->pobox);
			f->parts[1] = g_strdup(r->extended);
			f->parts[2] = entry_text(r->street);
			f->parts[3] = entry_text(r->city);
			f->parts[4] = entry_text(r->region);
			f->parts[5] = entry_text(r->code);
			f->parts[6] = entry_text(r->country);
			if (!f->parts[2] && !f->parts[3] && !f->parts[4] && !f->parts[5]) {
				field_free(f);
				continue;
			}
		} else {
			g_free(f->value);
			f->value = entry_text(r->value);
			if (!f->value) {
				field_free(f);
				continue;
			}
		}
		g_ptr_array_add(cur->fields[r->kind], f);
	}
	GError *err = NULL;
	if (!contact_save(cur, &err)) {
		window_status(err->message, TRUE);
		g_error_free(err);
	}
}

void card_edit(gboolean on)
{
	if (!cur || (on && !book_writable(cur->book)))
		return;
	if (!on && editing) {
		commit();
		editing = FALSE;
		build();
		window_refresh();       /* (its name may sort it elsewhere) */
		window_sync(FALSE);
		return;
	}
	editing = on;
	build();
	if (on && e_first)
		gtk_widget_grab_focus(cur->company ? e_org : e_first);
}

static void on_edit(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	card_edit(!editing);
}

static void on_share(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (!cur)
		return;
	GtkFileChooserNative *fc = gtk_file_chooser_native_new("Export vCard", GTK_WINDOW(main_window), GTK_FILE_CHOOSER_ACTION_SAVE,
							       "Export", "Cancel");
	gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(fc), TRUE);
	g_autofree char *name = g_strconcat(cur->display, ".vcf", NULL);
	gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(fc), name);
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
		g_autoptr(GPtrArray) one = g_ptr_array_new();
		g_ptr_array_add(one, cur);
		GError *err = NULL;
		if (!export_vcf(one, path, &err)) {
			window_status(err->message, TRUE);
			g_error_free(err);
		}
	}
	g_object_unref(fc);
}

/* Print: the card as it's shown (its picture, name and fields), through GTK's print dialog (g4print.h),
 * whose Print to File makes a PDF. */
void card_print(GtkWindow *parent)
{
	Contact *c = card_contact();
	if (!c || card_editing() || !content)
		return;
	g4_print_widget(parent, c->display && *c->display ? c->display : "Contact", NULL, content);
}

GtkWidget *card_new(void)
{
	frows = g_ptr_array_new_with_free_func((GDestroyNotify)frow_free);
	root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(root), "card");
	gtk_style_context_add_class(gtk_widget_get_style_context(root), "g4-content");
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_container_set_border_width(GTK_CONTAINER(content), 26);
	gtk_container_add(GTK_CONTAINER(sw), content);
	gtk_box_pack_start(GTK_BOX(root), sw, TRUE, TRUE, 0);
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "bottom");
	GtkWidget *add = gtk_menu_button_new();
	gtk_button_set_label(GTK_BUTTON(add), "+");
	gtk_widget_set_tooltip_text(add, "New contact or group");
	gtk_menu_button_set_popup(GTK_MENU_BUTTON(add), window_add_menu());
	gtk_box_pack_start(GTK_BOX(bar), add, FALSE, FALSE, 0);
	share_btn = gtk_button_new_from_icon_name("document-send-symbolic", GTK_ICON_SIZE_MENU);
	gtk_widget_set_tooltip_text(share_btn, "Export this card");
	g_signal_connect(share_btn, "clicked", G_CALLBACK(on_share), NULL);
	gtk_box_pack_end(GTK_BOX(bar), share_btn, FALSE, FALSE, 0);
	edit_btn = gtk_button_new_with_label("Edit");
	gtk_widget_set_size_request(edit_btn, 72, -1);
	g_signal_connect(edit_btn, "clicked", G_CALLBACK(on_edit), NULL);
	gtk_box_pack_end(GTK_BOX(bar), edit_btn, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(root), bar, FALSE, FALSE, 0);
	return root;
}
