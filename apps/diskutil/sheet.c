/* sheet.c: sheets, as on the Mac: a panel that drops from under the toolbar and holds
 * the window until it's answered. Every question Disk Utility asks before it changes a
 * disk is one, with the disk's picture, its name in the question and plain words for
 * what will happen; and every task shows its progress in one, with what it did under
 * Show Details. (GTK 3 and the window manager have no sheets: they're drawn here, over
 * the window's own content, holding the keyboard and mouse while they're open.) */
#include "diskutil.h"
#include <string.h>

struct Sheet {
	GtkWidget *revealer, *panel, *icon, *title, *text, *body, *form, *buttons;
	int form_rows;
	gboolean use_glyph;
	Glyph glyph;
	Item look;                /* enough of the disk to draw its picture */
	/* The progress view */
	GtkWidget *bar, *status, *expander, *log_view, *extra, *stop_btn;
	GtkTextBuffer *log;
	guint pulse_id;
	SheetFn stop_fn;
	gpointer stop_data;
	GtkWidget *cancel_btn;
	gboolean closing;
};

static GtkWidget *overlay, *scrim;
static Sheet *current;

GtkWidget *sheet_host(GtkWidget *content)
{
	overlay = gtk_overlay_new();
	gtk_container_add(GTK_CONTAINER(overlay), content);
	return overlay;
}

gboolean sheet_open(void) { return current != NULL; }

static gboolean icon_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	Sheet *s = u;
	double W = gtk_widget_get_allocated_width(w);
	if (s->use_glyph)
		draw_glyph(cr, s->glyph, 4, 4, W - 8, 0x0a78f0);
	else
		draw_disk_icon(cr, &s->look, 0, 0, W);
	return FALSE;
}

static GtkWidget *wrap_label(const char *text, const char *cls)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 58);
	gtk_label_set_width_chars(GTK_LABEL(l), 46);
	if (cls)
		gtk_style_context_add_class(gtk_widget_get_style_context(l), cls);
	return l;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w;
	Sheet *s = u;
	if (e->keyval == GDK_KEY_Escape && s->cancel_btn && gtk_widget_get_visible(s->cancel_btn) &&
	    gtk_widget_get_sensitive(s->cancel_btn)) {
		gtk_button_clicked(GTK_BUTTON(s->cancel_btn));
		return TRUE;
	}
	return FALSE;
}

static Sheet *make(const char *title, const char *text)
{
	Sheet *s = g_new0(Sheet, 1);
	s->revealer = gtk_revealer_new();
	gtk_revealer_set_transition_type(GTK_REVEALER(s->revealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
	gtk_revealer_set_transition_duration(GTK_REVEALER(s->revealer), 180);
	gtk_widget_set_halign(s->revealer, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(s->revealer, GTK_ALIGN_START);
	s->panel = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
	gtk_style_context_add_class(gtk_widget_get_style_context(s->panel), "du-sheet");
	gtk_container_add(GTK_CONTAINER(s->revealer), s->panel);
	g_signal_connect(s->revealer, "key-press-event", G_CALLBACK(on_key), s);

	s->icon = gtk_drawing_area_new();
	gtk_widget_set_size_request(s->icon, 64, 64);
	gtk_widget_set_valign(s->icon, GTK_ALIGN_START);
	g_signal_connect(s->icon, "draw", G_CALLBACK(icon_draw), s);
	gtk_box_pack_start(GTK_BOX(s->panel), s->icon, FALSE, FALSE, 0);

	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_box_pack_start(GTK_BOX(s->panel), right, TRUE, TRUE, 0);
	s->title = wrap_label(title, "du-sheet-title");
	gtk_box_pack_start(GTK_BOX(right), s->title, FALSE, FALSE, 0);
	s->text = wrap_label(text ? text : "", "du-sheet-text");
	gtk_box_pack_start(GTK_BOX(right), s->text, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(s->text, text == NULL);
	s->body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_box_pack_start(GTK_BOX(right), s->body, FALSE, FALSE, 0);
	s->buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_widget_set_halign(s->buttons, GTK_ALIGN_END);
	gtk_widget_set_margin_top(s->buttons, 8);
	gtk_box_pack_start(GTK_BOX(right), s->buttons, FALSE, FALSE, 0);
	return s;
}

Sheet *sheet_new(const Item *it, const char *title, const char *text)
{
	Sheet *s = make(title, text);
	const Item *d = item_disk(it);
	if (d) {
		s->look.is_disk = TRUE;
		s->look.media = d->media;
		s->look.has_media = d->has_media;
	}
	return s;
}

Sheet *sheet_new_glyph(Glyph g, const char *title, const char *text)
{
	Sheet *s = make(title, text);
	s->use_glyph = TRUE;
	s->glyph = g;
	return s;
}

GtkWidget *sheet_body(Sheet *s) { return s->body; }

GtkWidget *sheet_form(Sheet *s)
{
	if (!s->form) {
		s->form = gtk_grid_new();
		gtk_grid_set_row_spacing(GTK_GRID(s->form), 8);
		gtk_grid_set_column_spacing(GTK_GRID(s->form), 10);
		gtk_widget_set_margin_top(s->form, 6);
		gtk_box_pack_start(GTK_BOX(s->body), s->form, FALSE, FALSE, 0);
	}
	return s->form;
}

int sheet_form_row(Sheet *s, const char *caption, GtkWidget *field)
{
	GtkWidget *g = sheet_form(s);
	GtkWidget *l = gtk_label_new(caption);
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	gtk_widget_set_size_request(l, 96, -1);
	gtk_grid_attach(GTK_GRID(g), l, 0, s->form_rows, 1, 1);
	gtk_widget_set_hexpand(field, TRUE);
	gtk_grid_attach(GTK_GRID(g), field, 1, s->form_rows, 1, 1);
	return s->form_rows++;
}

GtkWidget *sheet_note(Sheet *s, const char *text)
{
	GtkWidget *l = wrap_label(text, "du-sheet-note");
	gtk_box_pack_start(GTK_BOX(s->body), l, FALSE, FALSE, 0);
	return l;
}

typedef struct {
	Sheet *s;
	SheetFn fn;
	gpointer data;
} Btn;

static void on_button(GtkButton *b, gpointer u)
{
	(void)b;
	Btn *x = u;
	if (x->fn)
		x->fn(x->s, x->data);
	else
		sheet_close(x->s);
}

GtkWidget *sheet_button(Sheet *s, const char *label, gboolean primary, SheetFn fn, gpointer data)
{
	GtkWidget *b = gtk_button_new_with_label(label);
	gtk_widget_set_size_request(b, 86, -1);
	if (primary)
		gtk_style_context_add_class(gtk_widget_get_style_context(b), "suggested-action");
	Btn *x = g_new0(Btn, 1);
	x->s = s;
	x->fn = fn;
	x->data = data;
	g_signal_connect_data(b, "clicked", G_CALLBACK(on_button), x, (GClosureNotify)(void (*)(void))g_free, 0);
	gtk_box_pack_start(GTK_BOX(s->buttons), b, FALSE, FALSE, 0);
	if (!fn && !s->cancel_btn)
		s->cancel_btn = b;
	return b;
}

void sheet_show(Sheet *s)
{
	if (current)
		sheet_close(current);
	current = s;
	if (!scrim) {
		scrim = gtk_event_box_new();
		gtk_style_context_add_class(gtk_widget_get_style_context(scrim), "du-scrim");
		gtk_overlay_add_overlay(GTK_OVERLAY(overlay), scrim);
	}
	gtk_widget_show(scrim);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), s->revealer);
	gtk_widget_show_all(s->revealer);
	gtk_revealer_set_reveal_child(GTK_REVEALER(s->revealer), TRUE);
	gtk_grab_add(s->revealer);
	/* The first thing to type in, or the last button. */
	GList *kids = gtk_container_get_children(GTK_CONTAINER(s->buttons));
	GList *last = g_list_last(kids);
	if (last)
		gtk_widget_grab_focus(last->data);
	g_list_free(kids);
	window_busy(TRUE);
}

static void destroy_sheet(Sheet *s)
{
	if (s->pulse_id)
		g_source_remove(s->pulse_id);
	gtk_widget_destroy(s->revealer);
	g_free(s);
}

static gboolean finish_close(gpointer u)
{
	destroy_sheet(u);
	return G_SOURCE_REMOVE;
}

void sheet_close(Sheet *s)
{
	if (!s || s->closing)
		return;
	s->closing = TRUE;
	gtk_grab_remove(s->revealer);
	if (current == s) {
		current = NULL;
		if (scrim)
			gtk_widget_hide(scrim);
		window_busy(FALSE);
	}
	gtk_revealer_set_reveal_child(GTK_REVEALER(s->revealer), FALSE);
	gboolean anim = TRUE;
	g_object_get(gtk_settings_get_default(), "gtk-enable-animations", &anim, NULL);
	g_timeout_add(anim ? 220 : 0, finish_close, s);
}

/* ---- The progress view ---- */

static void clear(GtkWidget *box)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(box));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
}

static void on_stop(GtkButton *b, gpointer u)
{
	(void)b;
	Sheet *s = u;
	if (s->stop_fn) {
		gtk_widget_set_sensitive(s->stop_btn, FALSE);
		s->stop_fn(s, s->stop_data);
	}
}

void sheet_progress(Sheet *s, const char *title)
{
	clear(s->body);
	clear(s->buttons);
	s->form = NULL;
	s->form_rows = 0;
	s->cancel_btn = NULL;
	gtk_label_set_text(GTK_LABEL(s->title), title);
	gtk_widget_hide(s->text);
	s->bar = gtk_progress_bar_new();
	gtk_widget_set_margin_top(s->bar, 4);
	gtk_box_pack_start(GTK_BOX(s->body), s->bar, FALSE, FALSE, 0);
	s->status = wrap_label("", "du-sheet-note");
	gtk_box_pack_start(GTK_BOX(s->body), s->status, FALSE, FALSE, 0);
	s->expander = gtk_expander_new("Show Details");
	gtk_box_pack_start(GTK_BOX(s->body), s->expander, FALSE, FALSE, 0);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(sw), "du-log");
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(sw, 440, 150);
	s->log_view = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(s->log_view), FALSE);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(s->log_view), FALSE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(s->log_view), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(s->log_view), 6);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(s->log_view), 4);
	s->log = gtk_text_view_get_buffer(GTK_TEXT_VIEW(s->log_view));
	gtk_container_add(GTK_CONTAINER(sw), s->log_view);
	gtk_widget_set_margin_top(sw, 6);
	gtk_container_add(GTK_CONTAINER(s->expander), sw);
	s->extra = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_box_pack_start(GTK_BOX(s->body), s->extra, FALSE, FALSE, 0);
	s->stop_btn = gtk_button_new_with_label("Stop");
	gtk_widget_set_size_request(s->stop_btn, 86, -1);
	g_signal_connect(s->stop_btn, "clicked", G_CALLBACK(on_stop), s);
	gtk_box_pack_start(GTK_BOX(s->buttons), s->stop_btn, FALSE, FALSE, 0);
	gtk_widget_show_all(s->panel);
	gtk_widget_set_visible(s->stop_btn, FALSE);
	gtk_widget_set_no_show_all(s->stop_btn, TRUE);
}

void sheet_on_stop(Sheet *s, SheetFn fn, gpointer data)
{
	s->stop_fn = fn;
	s->stop_data = data;
	if (s->stop_btn) {
		gtk_widget_set_sensitive(s->stop_btn, TRUE);
		gtk_widget_set_visible(s->stop_btn, fn != NULL);
	}
}

static gboolean pulse(gpointer u)
{
	Sheet *s = u;
	gtk_progress_bar_pulse(GTK_PROGRESS_BAR(s->bar));
	return G_SOURCE_CONTINUE;
}

void sheet_set_progress(Sheet *s, double fraction, const char *text)
{
	if (!s->bar)
		return;
	if (fraction < 0) {
		if (!s->pulse_id)
			s->pulse_id = g_timeout_add(120, pulse, s);
	} else {
		if (s->pulse_id) {
			g_source_remove(s->pulse_id);
			s->pulse_id = 0;
		}
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(s->bar), CLAMP(fraction, 0, 1));
	}
	if (text)
		gtk_label_set_text(GTK_LABEL(s->status), text);
}

void sheet_log(Sheet *s, const char *fmt, ...)
{
	if (!s->log)
		return;
	va_list ap;
	va_start(ap, fmt);
	g_autofree char *line = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	GtkTextIter end;
	gtk_text_buffer_get_end_iter(s->log, &end);
	if (gtk_text_buffer_get_char_count(s->log))
		gtk_text_buffer_insert(s->log, &end, "\n", 1);
	gtk_text_buffer_insert(s->log, &end, line, -1);
	gtk_text_buffer_get_end_iter(s->log, &end);
	GtkTextMark *m = gtk_text_buffer_create_mark(s->log, NULL, &end, FALSE);
	gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(s->log_view), m);
	gtk_text_buffer_delete_mark(s->log, m);
}

void sheet_show_details(Sheet *s, gboolean show)
{
	if (s->expander)
		gtk_expander_set_expanded(GTK_EXPANDER(s->expander), show);
}

GtkWidget *sheet_extra(Sheet *s) { return s->extra; }

static void on_done(Sheet *s, gpointer u)
{
	(void)u;
	sheet_close(s);
}

void sheet_done(Sheet *s, gboolean ok, const char *title, const char *text)
{
	if (s->pulse_id) {
		g_source_remove(s->pulse_id);
		s->pulse_id = 0;
	}
	if (s->bar) {
		if (ok)
			gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(s->bar), 1);
		gtk_widget_hide(s->bar);
	}
	if (title)
		gtk_label_set_text(GTK_LABEL(s->title), title);
	if (s->status) {
		gtk_label_set_text(GTK_LABEL(s->status), text ? text : "");
		GtkStyleContext *sc = gtk_widget_get_style_context(s->status);
		if (ok)
			gtk_style_context_remove_class(sc, "du-error");
		else
			gtk_style_context_add_class(sc, "du-error");
	}
	if (s->stop_btn)
		gtk_widget_destroy(s->stop_btn);
	s->stop_btn = NULL;
	s->stop_fn = NULL;
	GtkWidget *b = sheet_button(s, "Done", TRUE, on_done, NULL);
	gtk_widget_show(b);
	gtk_widget_grab_focus(b);
}
