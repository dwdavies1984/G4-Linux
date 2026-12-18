/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Quick View: the space bar shows what the chosen file holds without opening it.
 * Pictures scaled to fit, the start of a text file, a PDF's first page (drawn by
 * mutool, as big as the window), and for anything else its big icon, name, kind and
 * size. Along the top, as Catalina's Quick Look: Rotate Left, Markup (in Pictures),
 * Share, and Open with Pictures (or the program that opens it). The window never
 * takes the keyboard, so the arrow keys keep moving through the files and it follows;
 * space or Escape closes it. When the file shown changes (Markup saved), it's read again.
 */
#include "files.h"
#include <glib/gstdio.h>
#include <string.h>

#define QV_BAR_H 36             /* the bar along the top: Rotate, Markup, Share, Open */

struct QuickView {
	Win *w;
	GtkWidget *win, *stack, *area, *text, *icon, *name, *kind, *size, *date, *caption;
	GtkWidget *bar, *b_rotate, *b_markup, *b_share, *b_open;
	GdkPixbuf *pixbuf;
	GFile *file;
	gint64 mtime;
	int pdf_w, pdf_h;       /* the box the PDF's page was drawn to fit (0: not a PDF) */
	guint grow_id;          /* drawing it again, bigger, once the window has grown */
	GCancellable *cancel;
	guint gen;
};

static void qv_info(QuickView *q, Entry *e, const char *extra)
{
	GdkPixbuf *pb = e && e->big ? e->big : icon_pixbuf(e ? e->icon : NULL, 128);
	if (gdk_pixbuf_get_width(pb) > 160 || gdk_pixbuf_get_height(pb) > 160)
		pb = icon_pixbuf(e ? e->icon : NULL, 128);
	gtk_image_set_from_pixbuf(GTK_IMAGE(q->icon), pb);
	gtk_label_set_text(GTK_LABEL(q->name), e ? e->name : "No items chosen");
	gtk_label_set_text(GTK_LABEL(q->kind), e ? e->kind : "");
	char *size = NULL, *date = NULL;
	if (e && !e->is_dir)
		size = format_size_long(e->size);
	if (e) {
		char *d = format_date(e->mtime);
		date = g_strdup_printf("Modified %s", d);
		g_free(d);
	}
	gtk_label_set_text(GTK_LABEL(q->size), extra ? extra : size ? size : "");
	gtk_label_set_text(GTK_LABEL(q->date), date ? date : "");
	g_free(size);
	g_free(date);
	gtk_stack_set_visible_child_name(GTK_STACK(q->stack), "info");
}

static gboolean draw_image(GtkWidget *a, cairo_t *cr, QuickView *q)
{
	int W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a);
	set_rgb(cr, 0x2b2b2e, 1);
	cairo_paint(cr);
	if (!q->pixbuf)
		return TRUE;
	int w = gdk_pixbuf_get_width(q->pixbuf), h = gdk_pixbuf_get_height(q->pixbuf);
	double k = MIN(1.0, MIN((W - 24.0) / w, (H - 24.0) / h));
	double dw = w * k, dh = h * k, x = (W - dw) / 2, y = (H - dh) / 2;
	cairo_save(cr);
	cairo_translate(cr, (int)x, (int)y);
	cairo_scale(cr, k, k);
	gdk_cairo_set_source_pixbuf(cr, q->pixbuf, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), k < 1 ? CAIRO_FILTER_GOOD : CAIRO_FILTER_FAST);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);
	cairo_restore(cr);
	return TRUE;
}

static void show_pixbuf(QuickView *q, GdkPixbuf *pb)
{
	g_clear_object(&q->pixbuf);
	q->pixbuf = pb ? g_object_ref(pb) : NULL;
	gtk_stack_set_visible_child_name(GTK_STACK(q->stack), "image");
	gtk_widget_queue_draw(q->area);
}

/* ---- Pictures, read in a thread ---- */

static void load_picture(GTask *t, gpointer src, gpointer data, GCancellable *cancel)
{
	(void)src;
	(void)cancel;
	const char *path = data;
	int w = 0, h = 0;
	GError *err = NULL;
	GdkPixbuf *pb = NULL;
	if (gdk_pixbuf_get_file_info(path, &w, &h) && ((gint64)w * h < 60000000 || w <= 0)) {
		pb = (w > 1600 || h > 1200) ? gdk_pixbuf_new_from_file_at_scale(path, 1600, 1200, TRUE, &err) : gdk_pixbuf_new_from_file(path, &err);
		if (pb) {
			GdkPixbuf *o = gdk_pixbuf_apply_embedded_orientation(pb);
			g_object_unref(pb);
			pb = o;
		}
	}
	if (pb)
		g_task_return_pointer(t, pb, g_object_unref);
	else if (err)
		g_task_return_error(t, err);
	else
		g_task_return_new_error(t, G_IO_ERROR, G_IO_ERROR_FAILED, "too big");
}

typedef struct {
	QuickView *q;
	guint gen;
	char *tmp;
} Req;

static gboolean req_current(Req *r)
{
	/* The QuickView may be closed: its gen lives on in a still-open one only. */
	for (GList *l = windows; l; l = l->next)
		if (((Win *)l->data)->qv == r->q)
			return r->q->gen == r->gen;
	Win *dw = desk_win();     /* the desktop's */
	return dw && dw->qv == r->q && r->q->gen == r->gen;
}

static void req_free(Req *r)
{
	if (r->tmp) {
		g_remove(r->tmp); /* this run's own scratch file */
		g_free(r->tmp);
	}
	g_free(r);
}

static void picture_done(GObject *src, GAsyncResult *res, gpointer p)
{
	(void)src;
	Req *r = p;
	GError *err = NULL;
	GdkPixbuf *pb = g_task_propagate_pointer(G_TASK(res), &err);
	if (req_current(r)) {
		if (pb)
			show_pixbuf(r->q, pb);
		else
			gtk_label_set_text(GTK_LABEL(r->q->caption), "This picture couldn’t be shown.");
	}
	g_clear_error(&err);
	g_clear_object(&pb);
	req_free(r);
}

static void start_picture(QuickView *q, const char *path, Req *r)
{
	GTask *t = g_task_new(NULL, q->cancel, picture_done, r);
	g_task_set_task_data(t, g_strdup(path), g_free);
	g_task_run_in_thread(t, load_picture);
	g_object_unref(t);
}

static void pdf_done(GObject *src, GAsyncResult *res, gpointer p)
{
	Req *r = p;
	GError *err = NULL;
	gboolean ok = g_subprocess_wait_check_finish(G_SUBPROCESS(src), res, &err);
	if (ok && req_current(r)) {
		Req *r2 = g_new0(Req, 1);
		*r2 = *r;
		r->tmp = NULL;
		start_picture(r->q, r2->tmp, r2);
	} else if (req_current(r))
		gtk_label_set_text(GTK_LABEL(r->q->caption), "This PDF couldn’t be shown.");
	g_clear_error(&err);
	req_free(r);
}

/* ---- Text ---- */

static void text_done(GObject *src, GAsyncResult *res, gpointer p)
{
	Req *r = p;
	char *data = NULL;
	gsize len = 0;
	GError *err = NULL;
	gboolean ok = g_file_load_partial_contents_finish(G_FILE(src), res, &data, &len, NULL, &err);
	if (req_current(r)) {
		QuickView *q = r->q;
		gboolean binary = !ok || memchr(data, 0, MIN(len, 4096)) != NULL;
		if (binary) {
			GList *sel = win_selected(q->w);
			qv_info(q, sel ? sel->data : NULL, NULL);
			g_list_free(sel);
		} else {
			char *valid = g_utf8_make_valid(data, len);
			GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(q->text));
			gtk_text_buffer_set_text(b, valid, -1);
			GtkTextIter start;
			gtk_text_buffer_get_start_iter(b, &start);
			gtk_text_buffer_place_cursor(b, &start);
			GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(q->text));
			gtk_adjustment_set_value(adj, 0);
			g_free(valid);
			gtk_stack_set_visible_child_name(GTK_STACK(q->stack), "text");
		}
	}
	g_free(data);
	g_clear_error(&err);
	req_free(r);
}

/* The first 64 KB or so is plenty for a look. */
static gboolean read_some(const char *chunk, goffset size, gpointer p)
{
	(void)chunk;
	(void)p;
	return size < 65536;
}

static gboolean is_text(const char *type)
{
	return g_content_type_is_a(type, "text/plain") || !strcmp(type, "application/x-desktop") ||
	       !strcmp(type, "application/json") || !strcmp(type, "application/xml") || !strcmp(type, "application/x-shellscript") ||
	       !strcmp(type, "application/javascript") || !strcmp(type, "application/x-perl") || !strcmp(type, "application/x-ruby");
}

/* ---- The bar along the top ---- */

static Entry *qv_entry(QuickView *q)
{
	GList *sel = win_selected(q->w);
	Entry *e = sel ? sel->data : NULL;
	g_list_free(sel);
	return e;
}

static void on_qv_rotate(GtkButton *b, QuickView *q)
{
	(void)b;
	GList *sel = win_selected(q->w);
	ops_rotate_left(GTK_WINDOW(q->w->window), sel);
	g_list_free(sel);
}

static void on_qv_markup(GtkButton *b, QuickView *q)
{
	(void)b;
	Entry *e = qv_entry(q);
	if (!e || !markup_can(e))
		return;
	markup_open(GTK_WINDOW(q->w->window), e->file);
	quickview_close(q->w);          /* Markup goes on in Pictures */
}

static void on_qv_share(GtkButton *b, QuickView *q)
{
	GList *sel = win_selected(q->w);
	GtkWidget *menu = share_menu(q->w, sel);
	g_list_free(sel);
	gtk_menu_attach_to_widget(GTK_MENU(menu), q->win, NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(menu_destroy_later), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_EAST, GDK_GRAVITY_NORTH_EAST, NULL);
}

static void on_qv_open(GtkButton *b, QuickView *q)
{
	(void)b;
	Entry *e = qv_entry(q);
	if (!e)
		return;
	if (pictures_opens(e)) {
		pictures_open(GTK_WINDOW(q->w->window), e->file);
	} else {
		GList *one = g_list_prepend(NULL, e);
		win_open(q->w, one, FALSE);
		g_list_free(one);
	}
	quickview_close(q->w);
}

static void qv_bar(QuickView *q, Entry *e, int count)
{
	apps_refresh();
	gboolean one = e && count == 1;
	gboolean in_trash = file_is_trash(win_target_dir(q->w));
	gtk_widget_set_visible(q->b_rotate, one && !in_trash && ops_can_rotate(e));
	gtk_widget_set_visible(q->b_markup, one && !in_trash && markup_can(e));
	GList *sel = e ? win_selected(q->w) : NULL;
	gtk_widget_set_visible(q->b_share, have_mail && !in_trash && share_can(sel));
	g_list_free(sel);
	char *label = NULL;
	if (one && pictures_opens(e)) {
		label = g_strdup("Open with Pictures");
	} else if (one && !e->is_dir && e->type) {
		GAppInfo *def = g_app_info_get_default_for_type(e->type, FALSE);
		label = def ? g_strdup_printf("Open with %s", g_app_info_get_name(def)) : NULL;
		g_clear_object(&def);
	} else if (one) {
		label = g_strdup("Open");
	}
	gtk_widget_set_visible(q->b_open, label != NULL);
	if (label)
		gtk_button_set_label(GTK_BUTTON(q->b_open), label);
	g_free(label);
}

static GtkWidget *qv_button(const char *glyph, const char *tip, GCallback cb, QuickView *q)
{
	GtkWidget *b = gtk_button_new();
	gtk_container_add(GTK_CONTAINER(b), glyph_new(glyph, 16));
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	g_signal_connect(b, "clicked", cb, q);
	gtk_widget_show_all(b);
	gtk_widget_set_no_show_all(b, TRUE);
	return b;
}

/* ---- Showing the chosen file ---- */

static void qv_show(QuickView *q, Entry *e, int count)
{
	q->gen++;
	if (q->cancel) {
		g_cancellable_cancel(q->cancel);
		g_object_unref(q->cancel);
	}
	q->cancel = g_cancellable_new();
	g_clear_object(&q->file);
	gtk_label_set_text(GTK_LABEL(q->caption), "");
	if (!e) {
		gtk_window_set_title(GTK_WINDOW(q->win), "Quick View");
		qv_bar(q, NULL, 0);
		qv_info(q, NULL, NULL);
		return;
	}
	q->file = g_object_ref(e->file);
	q->mtime = e->mtime;
	q->pdf_w = q->pdf_h = 0;
	qv_bar(q, e, count);
	char *title = count > 1 ? g_strdup_printf("%s (1 of %d)", e->name, count) : g_strdup(e->name);
	gtk_window_set_title(GTK_WINDOW(q->win), title);
	g_free(title);
	Req *r = g_new0(Req, 1);
	r->q = q;
	r->gen = q->gen;
	const char *path = g_file_peek_path(e->file);
	gboolean picture = path && e->can_thumb && g_str_has_prefix(e->type, "image/");
	if (picture) {
		GdkPixbuf *quick = e->big ? g_object_ref(e->big) : thumbs_load_now(e->file, e->type, e->mtime, 256);
		if (quick) {
			show_pixbuf(q, quick);
			g_object_unref(quick);
		} else
			show_pixbuf(q, NULL);
		start_picture(q, path, r);
	} else if (path && have_mutool && !strcmp(e->type, "application/pdf")) {
		GdkPixbuf *quick = e->big ? g_object_ref(e->big) : NULL;
		show_pixbuf(q, quick);
		g_clear_object(&quick);
		r->tmp = g_strdup_printf("%s/page-%u.png", temp_dir(), q->gen);
		/* The first page as big as the window shows it, no bigger (a G4 draws it); before
		 * the window is laid out, as big as it will be. */
		int aw = gtk_widget_get_allocated_width(q->area), ah = gtk_widget_get_allocated_height(q->area);
		if (aw <= 100 || ah <= 100) {
			gtk_window_get_default_size(GTK_WINDOW(q->win), &aw, &ah);
			ah -= QV_BAR_H;
		}
		q->pdf_w = CLAMP(aw - 24, 200, 1600);
		q->pdf_h = CLAMP(ah - 24, 200, 1600);
		char wpx[16], hpx[16];
		g_snprintf(wpx, sizeof wpx, "%d", q->pdf_w);
		g_snprintf(hpx, sizeof hpx, "%d", q->pdf_h);
		GError *err = NULL;
		GSubprocess *sp = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &err, "mutool", "draw",
						   "-o", r->tmp, "-w", wpx, "-h", hpx, path, "1", NULL);
		if (sp) {
			g_subprocess_wait_check_async(sp, q->cancel, pdf_done, r);
			g_object_unref(sp);
		} else {
			g_clear_error(&err);
			qv_info(q, e, NULL);
			req_free(r);
		}
	} else if (!e->is_dir && !e->is_app && e->size > 0 &&
		   (is_text(e->type) || (!e->exec && !strcmp(e->type, "application/octet-stream") && e->size < 4 * 1024 * 1024))) {
		g_file_load_partial_contents_async(e->file, q->cancel, read_some, text_done, r);
	} else {
		char *extra = NULL;
		if (e->is_app && e->app) {
			const char *d = g_app_info_get_description(e->app);
			extra = d ? g_strdup(d) : NULL;
		}
		qv_info(q, e, extra);
		g_free(extra);
		req_free(r);
	}
}

/* The file shown changed on disk (Markup saved it, say): shown afresh. */
void quickview_file_changed(Win *w)
{
	QuickView *q = w->qv;
	if (!q || !q->file)
		return;
	GList *sel = win_selected(w);
	Entry *e = sel ? sel->data : NULL;
	if (e && g_file_equal(e->file, q->file) && e->mtime != q->mtime)
		qv_show(q, e, g_list_length(sel));
	g_list_free(sel);
}

void quickview_update(Win *w)
{
	QuickView *q = w->qv;
	if (!q)
		return;
	GList *sel = win_selected(w);
	qv_show(q, sel ? sel->data : NULL, g_list_length(sel));
	g_list_free(sel);
}

static gboolean on_qv_key(GtkWidget *wid, GdkEventKey *e, QuickView *q)
{
	(void)wid;
	if (e->keyval == GDK_KEY_space || e->keyval == GDK_KEY_Escape) {
		quickview_close(q->w);
		return TRUE;
	}
	return win_key(q->w, e);
}

static gboolean on_qv_delete(GtkWidget *wid, GdkEvent *e, QuickView *q)
{
	(void)wid;
	(void)e;
	quickview_close(q->w);
	return TRUE;
}

static gboolean grow_now(gpointer p)
{
	QuickView *q = p;
	q->grow_id = 0;
	quickview_update(q->w);
	return G_SOURCE_REMOVE;
}

/* A PDF's page is drawn again when the window has grown well past it. */
static void on_area_size(GtkWidget *a, GdkRectangle *al, QuickView *q)
{
	(void)a;
	if (!q->pdf_w || q->grow_id)
		return;
	if (al->width - 24 > q->pdf_w + 48 || al->height - 24 > q->pdf_h + 48)
		q->grow_id = g_timeout_add(300, grow_now, q);
}

/* As Catalina's: a PDF's window is tall, for a page that stands upright. */
static gboolean is_pdf_entry(Entry *e)
{
	return e && e->type && !strcmp(e->type, "application/pdf");
}

gboolean quickview_open(Win *w)
{
	if (w->qv) {
		quickview_update(w);
		return TRUE;
	}
	QuickView *q = g_new0(QuickView, 1);
	q->w = w;
	w->qv = q;
	q->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	add_class(q->win, "g4-files-aux");
	add_class(q->win, "quickview");
	gtk_window_set_transient_for(GTK_WINDOW(q->win), GTK_WINDOW(w->window));
	gtk_window_set_type_hint(GTK_WINDOW(q->win), GDK_WINDOW_TYPE_HINT_UTILITY);
	gtk_window_set_accept_focus(GTK_WINDOW(q->win), FALSE);
	gtk_window_set_focus_on_map(GTK_WINDOW(q->win), FALSE);
	GList *sel = win_selected(w);
	int height = 470;
	if (sel && is_pdf_entry(sel->data)) {
		GdkRectangle wa = {0, 0, 1024, 768};
		GdkWindow *pw = gtk_widget_get_window(w->window);
		GdkMonitor *m = pw ? gdk_display_get_monitor_at_window(gdk_window_get_display(pw), pw) : NULL;
		if (m)
			gdk_monitor_get_workarea(m, &wa);
		height = CLAMP(wa.height - 80, 470, 900);
	}
	g_list_free(sel);
	gtk_window_set_default_size(GTK_WINDOW(q->win), 600, height);
	gtk_window_set_position(GTK_WINDOW(q->win), GTK_WIN_POS_CENTER_ON_PARENT);
	g_signal_connect(q->win, "key-press-event", G_CALLBACK(on_qv_key), q);
	g_signal_connect(q->win, "delete-event", G_CALLBACK(on_qv_delete), q);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(q->win), v);
	q->bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	add_class(q->bar, "qv-bar");
	q->b_open = gtk_button_new_with_label("Open");
	gtk_widget_set_focus_on_click(q->b_open, FALSE);
	g_signal_connect(q->b_open, "clicked", G_CALLBACK(on_qv_open), q);
	gtk_widget_set_no_show_all(q->b_open, TRUE);
	q->b_share = qv_button("share", "Share", G_CALLBACK(on_qv_share), q);
	q->b_markup = qv_button("markup", "Markup, in Pictures", G_CALLBACK(on_qv_markup), q);
	q->b_rotate = qv_button("rotate-left", "Rotate Left", G_CALLBACK(on_qv_rotate), q);
	gtk_box_pack_end(GTK_BOX(q->bar), q->b_open, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(q->bar), q->b_share, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(q->bar), q->b_markup, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(q->bar), q->b_rotate, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), q->bar, FALSE, FALSE, 0);
	q->stack = gtk_stack_new();
	gtk_box_pack_start(GTK_BOX(v), q->stack, TRUE, TRUE, 0);
	q->area = gtk_drawing_area_new();
	g_signal_connect(q->area, "draw", G_CALLBACK(draw_image), q);
	g_signal_connect(q->area, "size-allocate", G_CALLBACK(on_area_size), q);
	gtk_stack_add_named(GTK_STACK(q->stack), q->area, "image");
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_widget_set_margin_start(sw, 14);
	gtk_widget_set_margin_end(sw, 14);
	gtk_widget_set_margin_top(sw, 14);
	gtk_widget_set_margin_bottom(sw, 4);
	q->text = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(q->text), FALSE);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(q->text), FALSE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(q->text), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(q->text), 16);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(q->text), 16);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(q->text), 14);
	gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(q->text), 14);
	gtk_widget_set_can_focus(q->text, FALSE);
	gtk_container_add(GTK_CONTAINER(sw), q->text);
	gtk_stack_add_named(GTK_STACK(q->stack), sw, "text");
	GtkWidget *info = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_widget_set_valign(info, GTK_ALIGN_CENTER);
	q->icon = gtk_image_new();
	q->name = label_new("", "title", .5);
	gtk_label_set_ellipsize(GTK_LABEL(q->name), PANGO_ELLIPSIZE_MIDDLE);
	gtk_label_set_max_width_chars(GTK_LABEL(q->name), 50);
	q->kind = label_new("", "sub", .5);
	q->size = label_new("", "sub", .5);
	q->date = label_new("", "sub", .5);
	gtk_box_pack_start(GTK_BOX(info), q->icon, FALSE, FALSE, 8);
	gtk_box_pack_start(GTK_BOX(info), q->name, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(info), q->kind, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(info), q->size, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(info), q->date, FALSE, FALSE, 0);
	gtk_stack_add_named(GTK_STACK(q->stack), info, "info");
	q->caption = label_new("", "sub", .5);
	gtk_widget_set_margin_bottom(q->caption, 8);
	gtk_box_pack_start(GTK_BOX(v), q->caption, FALSE, FALSE, 0);
	gtk_widget_show_all(q->win);
	quickview_update(w);
	return TRUE;
}

void quickview_close(Win *w)
{
	QuickView *q = w->qv;
	if (!q)
		return;
	w->qv = NULL;
	q->gen++;
	if (q->grow_id) {
		g_source_remove(q->grow_id);
		q->grow_id = 0;
	}
	q->pdf_w = 0;
	if (q->cancel) {
		g_cancellable_cancel(q->cancel);
		g_object_unref(q->cancel);
	}
	g_clear_object(&q->pixbuf);
	g_clear_object(&q->file);
	gtk_widget_destroy(q->win);
	/* Requests still on their way compare against windows' QuickViews and drop out;
	 * the struct itself stays (a few dozen bytes) so they may look at it safely. */
}

void quickview_toggle(Win *w)
{
	if (w->qv)
		quickview_close(w);
	else
		quickview_open(w);
}
