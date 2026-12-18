/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The paper tape: each sum and its answer, as an adding machine prints them, in a
 * window of its own beside the calculator. It can be cleared, printed and saved as
 * text. It is kept while Calculator runs, shown or not. */
#include "calculator.h"

#include <string.h>

static GString *text;                   /* every line, each ending in \n */
static GtkWidget *win, *view;
static GtkTextBuffer *buf;
static GtkTextTag *answer;
static void (*on_hide)(void);

const char *tape_text(void)
{
	return text ? text->str : "";
}

void tape_set_on_hide(void (*fn)(void))
{
	on_hide = fn;
}

static void put_line(const char *line)
{
	GtkTextIter end;
	gtk_text_buffer_get_end_iter(buf, &end);
	if (g_str_has_prefix(line, "= "))
		gtk_text_buffer_insert_with_tags(buf, &end, line, -1, answer, NULL);
	else
		gtk_text_buffer_insert(buf, &end, line, -1);
	gtk_text_buffer_get_end_iter(buf, &end);
	gtk_text_buffer_insert(buf, &end, "\n", 1);
}

static gboolean scroll_later(gpointer data)
{
	(void)data;
	if (view) {
		GtkTextIter end;
		gtk_text_buffer_get_end_iter(buf, &end);
		gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(view), &end, 0, FALSE, 0, 0);
	}
	return G_SOURCE_REMOVE;
}

static void scroll_down(void)
{
	g_idle_add(scroll_later, NULL);
	GtkTextIter end;
	gtk_text_buffer_get_end_iter(buf, &end);
	GtkTextMark *m = gtk_text_buffer_create_mark(buf, NULL, &end, FALSE);
	gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(view), m);
	gtk_text_buffer_delete_mark(buf, m);
}

void tape_add(const char *line, gpointer data)
{
	(void)data;
	if (!text)
		text = g_string_new("");
	g_string_append_printf(text, "%s\n", line);
	/* A blank line after each answer, between one sum and the next. */
	if (g_str_has_prefix(line, "= "))
		g_string_append_c(text, '\n');
	if (buf) {
		put_line(line);
		if (g_str_has_prefix(line, "= "))
			put_line("");
		scroll_down();
	}
}

void tape_clear(void)
{
	if (text)
		g_string_truncate(text, 0);
	if (buf)
		gtk_text_buffer_set_text(buf, "", 0);
}

gboolean tape_visible(void)
{
	return win && gtk_widget_get_visible(win);
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, gpointer data)
{
	(void)e;
	(void)data;
	gtk_widget_hide(w);
	if (on_hide)
		on_hide();
	return TRUE;
}

static void on_clear(GtkButton *b, gpointer data)
{
	(void)b;
	(void)data;
	tape_clear();
}

static void on_save(GtkButton *b, gpointer data)
{
	(void)b;
	(void)data;
	tape_save_as(GTK_WINDOW(win));
}

static void on_print(GtkButton *b, gpointer data)
{
	(void)b;
	(void)data;
	tape_print(GTK_WINDOW(win));
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer data)
{
	(void)data;
	if ((e->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)) &&
	    (gdk_keyval_to_lower(e->keyval) == GDK_KEY_w || gdk_keyval_to_lower(e->keyval) == GDK_KEY_t)) {
		on_delete(w, NULL, NULL);
		return TRUE;
	}
	if (e->keyval == GDK_KEY_Escape) {
		on_delete(w, NULL, NULL);
		return TRUE;
	}
	return FALSE;
}

static void make(void)
{
	win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_style_context_add_class(gtk_widget_get_style_context(win), "g4tape");
	gtk_window_set_title(GTK_WINDOW(win), "Paper Tape");
	gtk_window_set_icon_name(GTK_WINDOW(win), "g4-calculator");
	gtk_window_set_default_size(GTK_WINDOW(win), 260, 360);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), v);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	view = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view), FALSE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 12);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 12);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 10);
	gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(view), 10);
	gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(view), 2);
	buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
	answer = gtk_text_buffer_create_tag(buf, "answer", "weight", PANGO_WEIGHT_SEMIBOLD, NULL);
	gtk_container_add(GTK_CONTAINER(sw), view);
	gtk_box_pack_start(GTK_BOX(v), sw, TRUE, TRUE, 0);

	GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(bottom), "bottom");
	GtkWidget *clear = gtk_button_new_with_label("Clear");
	GtkWidget *save = gtk_button_new_with_label("Save As…");
	GtkWidget *print = gtk_button_new_with_label("Print…");
	gtk_widget_set_tooltip_text(clear, "Clear the tape");
	g_signal_connect(clear, "clicked", G_CALLBACK(on_clear), NULL);
	g_signal_connect(save, "clicked", G_CALLBACK(on_save), NULL);
	g_signal_connect(print, "clicked", G_CALLBACK(on_print), NULL);
	gtk_box_pack_start(GTK_BOX(bottom), clear, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bottom), print, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bottom), save, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(v), bottom, FALSE, FALSE, 0);

	if (text) {
		gchar **lines = g_strsplit(text->str, "\n", -1);
		for (int i = 0; lines[i] && lines[i + 1]; i++)
			put_line(lines[i]);
		g_strfreev(lines);
	}
	gtk_widget_show_all(v);
}

void tape_show(GtkWindow *beside, gboolean on)
{
	if (!beside) {
		/* Calculator's window has gone: the tape with it. */
		if (win)
			gtk_widget_destroy(win);
		win = view = NULL;
		buf = NULL;
		return;
	}
	if (!on) {
		if (win)
			gtk_widget_hide(win);
		return;
	}
	if (!win) {
		make();
		/* Beside Calculator, on the right if there is room, else on the left. */
		int x, y, w, h;
		gtk_window_get_position(beside, &x, &y);
		gtk_window_get_size(beside, &w, &h);
		GdkRectangle wa = {0, 0, 1024, 768};
		GdkMonitor *mon = gdk_display_get_monitor_at_window(gdk_display_get_default(), gtk_widget_get_window(GTK_WIDGET(beside)));
		if (mon)
			gdk_monitor_get_workarea(mon, &wa);
		int tx = x + w + 14;
		if (tx + 260 > wa.x + wa.width)
			tx = MAX(wa.x, x - 260 - 14);
		gtk_window_move(GTK_WINDOW(win), tx, y);
	}
	gtk_widget_show(win);
	gtk_window_present(GTK_WINDOW(win));
	scroll_down();
}

gboolean tape_save_to(const char *path, GError **error)
{
	return g_file_set_contents(path, tape_text(), -1, error);
}

void tape_save_as(GtkWindow *parent)
{
	GtkWidget *d = gtk_file_chooser_dialog_new("Save Paper Tape", parent, GTK_FILE_CHOOSER_ACTION_SAVE,
						   "Cancel", GTK_RESPONSE_CANCEL, "Save", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d), TRUE);
	gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d), "Paper Tape.txt");
	const char *docs = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
	gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), docs ? docs : g_get_home_dir());
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
		GError *err = NULL;
		if (path && !tape_save_to(path, &err)) {
			GtkWidget *m = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK,
							      "The paper tape couldn't be saved.");
			gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", err->message);
			gtk_window_set_title(GTK_WINDOW(m), "Calculator");
			gtk_dialog_run(GTK_DIALOG(m));
			gtk_widget_destroy(m);
			g_clear_error(&err);
		}
	}
	gtk_widget_destroy(d);
}

/* ---- Printing: the tape's lines, as many pages as they need ---- */

typedef struct {
	char **lines;
	int n, per_page;
	double line_h;
} Job;

static PangoLayout *print_layout(GtkPrintContext *pc, const char *t, gboolean bold)
{
	PangoLayout *l = gtk_print_context_create_pango_layout(pc);
	PangoFontDescription *fd = pango_font_description_from_string("Inter 10");
	if (bold)
		pango_font_description_set_weight(fd, PANGO_WEIGHT_SEMIBOLD);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	pango_layout_set_text(l, t, -1);
	return l;
}

static void on_begin(GtkPrintOperation *op, GtkPrintContext *pc, gpointer data)
{
	Job *j = data;
	PangoLayout *l = print_layout(pc, "0", FALSE);
	int lh;
	pango_layout_get_pixel_size(l, NULL, &lh);
	g_object_unref(l);
	j->line_h = lh * 1.25;
	double h = gtk_print_context_get_height(pc) - 2 * j->line_h;
	j->per_page = MAX(1, (int)(h / j->line_h));
	gtk_print_operation_set_n_pages(op, MAX(1, (j->n + j->per_page - 1) / j->per_page));
}

static void on_draw(GtkPrintOperation *op, GtkPrintContext *pc, int page, gpointer data)
{
	(void)op;
	Job *j = data;
	cairo_t *cr = gtk_print_context_get_cairo_context(pc);
	cairo_set_source_rgb(cr, 0, 0, 0);
	PangoLayout *head = print_layout(pc, "Calculator: Paper Tape", TRUE);
	cairo_move_to(cr, 0, 0);
	pango_cairo_show_layout(cr, head);
	g_object_unref(head);
	for (int i = 0; i < j->per_page; i++) {
		int k = page * j->per_page + i;
		if (k >= j->n)
			break;
		PangoLayout *l = print_layout(pc, j->lines[k], g_str_has_prefix(j->lines[k], "= "));
		cairo_move_to(cr, 0, (i + 2) * j->line_h);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
}

static gboolean run_print(GtkWindow *parent, const char *pdf)
{
	Job j = {0};
	j.lines = g_strsplit(tape_text(), "\n", -1);
	j.n = g_strv_length(j.lines);
	while (j.n > 0 && !j.lines[j.n - 1][0])
		j.n--;
	GtkPrintOperation *op = gtk_print_operation_new();
	gtk_print_operation_set_job_name(op, "Paper Tape");
	gtk_print_operation_set_unit(op, GTK_UNIT_POINTS);
	gtk_print_operation_set_embed_page_setup(op, TRUE);
	g_signal_connect(op, "begin-print", G_CALLBACK(on_begin), &j);
	g_signal_connect(op, "draw-page", G_CALLBACK(on_draw), &j);
	if (pdf)
		gtk_print_operation_set_export_filename(op, pdf);
	GError *err = NULL;
	GtkPrintOperationResult r = gtk_print_operation_run(op, pdf ? GTK_PRINT_OPERATION_ACTION_EXPORT
								   : GTK_PRINT_OPERATION_ACTION_PRINT_DIALOG, parent, &err);
	if (r == GTK_PRINT_OPERATION_RESULT_ERROR && !pdf) {
		GtkWidget *m = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK,
						      "The paper tape couldn't be printed.");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", err ? err->message : "");
		gtk_window_set_title(GTK_WINDOW(m), "Calculator");
		gtk_dialog_run(GTK_DIALOG(m));
		gtk_widget_destroy(m);
	}
	g_clear_error(&err);
	g_object_unref(op);
	g_strfreev(j.lines);
	return r != GTK_PRINT_OPERATION_RESULT_ERROR;
}

void tape_print(GtkWindow *parent)
{
	run_print(parent, NULL);
}

gboolean tape_export_pdf(const char *path)
{
	return run_print(NULL, path);
}
