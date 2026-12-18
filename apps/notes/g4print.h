/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4print.h: File › Print… for G4 Linux's programs. GTK's print dialog: its printers are CUPS's (those added in
 * System Settings' Printers & Scanners, and the driverless ones nearby), and with none it still has Print to
 * File, which makes a PDF. The same file in each program that prints.
 *
 *   g4_print_prepare(op, name)       a print operation as every program's starts: the job's name, what was
 *                                    chosen last time in this program (printer, copies, paper), and a PDF
 *                                    named after the document, in Documents, for Print to File
 *   g4_print_run(op, parent)         the dialog over the window; what was chosen is kept for next time;
 *                                    a message if it couldn't print
 *   g4_print_markup(parent, name, markup)       words (Pango markup) over as many pages as they need
 *   g4_print_pictures(parent, name, files)      pictures, one a page, as large as the paper allows
 *   g4_print_widget(parent, name, heading, widget)   a view as it looks (a calendar's month), fitted to a
 *                                    page under a heading ("December 2026"; NULL: none)
 *
 * Each page has a small page number at its foot when there's more than one. Nothing here starts CUPS or
 * waits for it: GTK asks it for printers while the dialog is open. */
#ifndef G4PRINT_H
#define G4PRINT_H
#include <gtk/gtk.h>
#include <string.h>

static GtkPrintSettings *g4_print_kept;    /* what was chosen last, this run of the program */
static GtkPageSetup *g4_print_kept_setup;

/* A PDF's name from the document's: "Shopping list.txt" -> "Shopping list" (Print to File adds .pdf). */
G_GNUC_UNUSED static char *g4_print_basename(const char *name)
{
	char *b = g_strdup(name && *name ? name : "Untitled");
	char *dot = strrchr(b, '.');
	if (dot && dot != b && strlen(dot) <= 5)
		*dot = '\0';
	for (char *c = b; *c; c++)
		if (*c == '/')
			*c = '-';
	return b;
}

G_GNUC_UNUSED static void g4_print_prepare(GtkPrintOperation *op, const char *name)
{
	GtkPrintSettings *s = g4_print_kept ? gtk_print_settings_copy(g4_print_kept) : gtk_print_settings_new();
	g_autofree char *base = g4_print_basename(name);
	gtk_print_settings_set(s, GTK_PRINT_SETTINGS_OUTPUT_BASENAME, base);
	gtk_print_settings_set(s, GTK_PRINT_SETTINGS_OUTPUT_FILE_FORMAT, "pdf");
	if (!gtk_print_settings_get(s, GTK_PRINT_SETTINGS_OUTPUT_DIR)) {
		const char *docs = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
		g_autofree char *uri = g_filename_to_uri(docs && g_file_test(docs, G_FILE_TEST_IS_DIR) ? docs : g_get_home_dir(),
							 NULL, NULL);
		if (uri)
			gtk_print_settings_set(s, GTK_PRINT_SETTINGS_OUTPUT_DIR, uri);
	}
	gtk_print_operation_set_print_settings(op, s);
	g_object_unref(s);
	if (g4_print_kept_setup)
		gtk_print_operation_set_default_page_setup(op, g4_print_kept_setup);
	gtk_print_operation_set_job_name(op, name && *name ? name : "Untitled");
	/* Paper and orientation in the print dialog itself, as the Mac's has them (no Page Setup). */
	gtk_print_operation_set_embed_page_setup(op, TRUE);
}

G_GNUC_UNUSED static GtkPrintOperationResult g4_print_run(GtkPrintOperation *op, GtkWindow *parent)
{
	GError *e = NULL;
	GtkPrintOperationResult r = gtk_print_operation_run(op, GTK_PRINT_OPERATION_ACTION_PRINT_DIALOG, parent, &e);
	if (r == GTK_PRINT_OPERATION_RESULT_APPLY) {
		GtkPrintSettings *s = gtk_print_operation_get_print_settings(op);
		if (s) {
			g_clear_object(&g4_print_kept);
			g4_print_kept = gtk_print_settings_copy(s);
			/* (the paper chosen in the dialog, for the next one's page setup) */
			GtkPaperSize *ps = gtk_print_settings_get_paper_size(s);
			if (ps) {
				g_clear_object(&g4_print_kept_setup);
				g4_print_kept_setup = gtk_page_setup_new();
				gtk_page_setup_set_paper_size_and_default_margins(g4_print_kept_setup, ps);
				gtk_page_setup_set_orientation(g4_print_kept_setup, gtk_print_settings_get_orientation(s));
				gtk_paper_size_free(ps);
			}
		}
	} else if (r == GTK_PRINT_OPERATION_RESULT_ERROR) {
		GtkWidget *d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "This couldn’t be printed.");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", e ? e->message : "The printer didn’t say why.");
		gtk_dialog_run(GTK_DIALOG(d));
		gtk_widget_destroy(d);
	}
	g_clear_error(&e);
	return r;
}

/* The page number at a page's foot, small and grey, when there's more than one page. */
G_GNUC_UNUSED static void g4_print_folio(GtkPrintOperation *op, GtkPrintContext *pc, int page)
{
	int n = 0;
	g_object_get(op, "n-pages", &n, NULL);
	if (n < 2)
		return;
	cairo_t *cr = gtk_print_context_get_cairo_context(pc);
	PangoLayout *l = gtk_print_context_create_pango_layout(pc);
	PangoFontDescription *fd = pango_font_description_from_string("Sans 8");
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	g_autofree char *t = g_strdup_printf("%d of %d", page + 1, n);
	pango_layout_set_text(l, t, -1);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	cairo_save(cr);
	cairo_set_source_rgb(cr, .45, .45, .45);
	cairo_move_to(cr, (gtk_print_context_get_width(pc) - w) / 2, gtk_print_context_get_height(pc) - h);
	pango_cairo_show_layout(cr, l);
	cairo_restore(cr);
	g_object_unref(l);
}

/* ---- Words over pages ---- */

typedef struct {
	char *markup;
	PangoLayout *layout;
	GArray *starts;         /* the first line of each page */
	double foot;            /* room kept for the page number */
} G4PrintWords;

G_GNUC_UNUSED static void g4_words_begin(GtkPrintOperation *op, GtkPrintContext *pc, G4PrintWords *pw)
{
	double w = gtk_print_context_get_width(pc), h = gtk_print_context_get_height(pc);
	/* (again for each run: a preview, then the print) */
	g_clear_object(&pw->layout);
	if (pw->starts)
		g_array_free(pw->starts, TRUE);
	pw->layout = gtk_print_context_create_pango_layout(pc);
	PangoFontDescription *fd = pango_font_description_from_string("Sans 11");
	pango_layout_set_font_description(pw->layout, fd);
	pango_font_description_free(fd);
	pango_layout_set_width(pw->layout, (int)(w * PANGO_SCALE));
	pango_layout_set_wrap(pw->layout, PANGO_WRAP_WORD_CHAR);
	pango_layout_set_markup(pw->layout, pw->markup, -1);
	pw->foot = 18;
	pw->starts = g_array_new(FALSE, FALSE, sizeof(int));
	int line = 0, first = 0;
	double top = 0;
	PangoLayoutIter *it = pango_layout_get_iter(pw->layout);
	g_array_append_val(pw->starts, first);
	do {
		PangoRectangle r;
		pango_layout_iter_get_line_extents(it, NULL, &r);
		double y = r.y / (double)PANGO_SCALE, lh = r.height / (double)PANGO_SCALE;
		if (y + lh - top > h - pw->foot && line > first) {
			first = line;
			top = y;
			g_array_append_val(pw->starts, first);
		}
		line++;
	} while (pango_layout_iter_next_line(it));
	pango_layout_iter_free(it);
	gtk_print_operation_set_n_pages(op, (int)pw->starts->len);
}

G_GNUC_UNUSED static void g4_words_page(GtkPrintOperation *op, GtkPrintContext *pc, int page, G4PrintWords *pw)
{
	cairo_t *cr = gtk_print_context_get_cairo_context(pc);
	int first = g_array_index(pw->starts, int, page);
	int last = page + 1 < (int)pw->starts->len ? g_array_index(pw->starts, int, page + 1) : G_MAXINT;
	PangoLayoutIter *it = pango_layout_get_iter(pw->layout);
	double top = -1;
	int line = 0;
	cairo_set_source_rgb(cr, 0, 0, 0);
	do {
		if (line >= first && line < last) {
			PangoRectangle r;
			pango_layout_iter_get_line_extents(it, NULL, &r);
			int baseline = pango_layout_iter_get_baseline(it);
			if (top < 0)
				top = r.y / (double)PANGO_SCALE;
			cairo_move_to(cr, r.x / (double)PANGO_SCALE, baseline / (double)PANGO_SCALE - top);
			pango_cairo_show_layout_line(cr, pango_layout_iter_get_line_readonly(it));
		}
		line++;
	} while (line < last && pango_layout_iter_next_line(it));
	pango_layout_iter_free(it);
	g4_print_folio(op, pc, page);
}

G_GNUC_UNUSED static void g4_words_free(G4PrintWords *pw)
{
	g_free(pw->markup);
	g_clear_object(&pw->layout);
	if (pw->starts)
		g_array_free(pw->starts, TRUE);
	g_free(pw);
}

G_GNUC_UNUSED static void g4_print_markup(GtkWindow *parent, const char *name, const char *markup)
{
	G4PrintWords *pw = g_new0(G4PrintWords, 1);
	pw->markup = g_strdup(markup);
	GtkPrintOperation *op = gtk_print_operation_new();
	g4_print_prepare(op, name);
	g_signal_connect(op, "begin-print", G_CALLBACK(g4_words_begin), pw);
	g_signal_connect(op, "draw-page", G_CALLBACK(g4_words_page), pw);
	g4_print_run(op, parent);
	g_object_unref(op);
	g4_words_free(pw);
}

/* ---- Pictures, one a page ---- */

typedef struct {
	GPtrArray *files;
} G4PrintPictures;

G_GNUC_UNUSED static void g4_pictures_begin(GtkPrintOperation *op, GtkPrintContext *pc, G4PrintPictures *pp)
{
	(void)pc;
	gtk_print_operation_set_n_pages(op, (int)pp->files->len);
}

G_GNUC_UNUSED static void g4_pictures_page(GtkPrintOperation *op, GtkPrintContext *pc, int page, G4PrintPictures *pp)
{
	(void)op;
	double w = gtk_print_context_get_width(pc), h = gtk_print_context_get_height(pc);
	/* As many pixels as the printer can show, up to 3000 across: a G4's memory is the limit. */
	double dpi = MIN(gtk_print_context_get_dpi_x(pc), 300);
	int pw = (int)MIN(w / 72 * dpi, 3000), ph = (int)MIN(h / 72 * dpi, 3000);
	GError *e = NULL;
	GdkPixbuf *raw = gdk_pixbuf_new_from_file_at_scale(pp->files->pdata[page], pw, ph, TRUE, &e);
	if (!raw) {
		g_printerr("print: %s: %s\n", (char *)pp->files->pdata[page], e ? e->message : "unreadable");
		g_clear_error(&e);
		return;
	}
	GdkPixbuf *pb = gdk_pixbuf_apply_embedded_orientation(raw);
	g_object_unref(raw);
	/* (a picture turned the long way, if it fits the page better that way: the dialog's orientation
	 * is for the whole job) */
	double iw = gdk_pixbuf_get_width(pb), ih = gdk_pixbuf_get_height(pb);
	double s = MIN(w / iw, h / ih);
	cairo_t *cr = gtk_print_context_get_cairo_context(pc);
	cairo_save(cr);
	cairo_translate(cr, (w - iw * s) / 2, (h - ih * s) / 2);
	cairo_scale(cr, s, s);
	gdk_cairo_set_source_pixbuf(cr, pb, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
	cairo_restore(cr);
	g_object_unref(pb);
}

/* files: paths (char *), kept by the caller until this returns. */
G_GNUC_UNUSED static void g4_print_pictures(GtkWindow *parent, const char *name, GPtrArray *files)
{
	if (!files || !files->len)
		return;
	G4PrintPictures pp = {files};
	GtkPrintOperation *op = gtk_print_operation_new();
	g4_print_prepare(op, name);
	g_signal_connect(op, "begin-print", G_CALLBACK(g4_pictures_begin), &pp);
	g_signal_connect(op, "draw-page", G_CALLBACK(g4_pictures_page), &pp);
	g4_print_run(op, parent);
	g_object_unref(op);
}

/* ---- A view as it looks ---- */

typedef struct {
	GtkWidget *w;
	char *heading;
} G4PrintView;

G_GNUC_UNUSED static void g4_widget_begin(GtkPrintOperation *op, GtkPrintContext *pc, G4PrintView *pv)
{
	(void)pc;
	(void)pv;
	gtk_print_operation_set_n_pages(op, 1);
}

G_GNUC_UNUSED static void g4_widget_page(GtkPrintOperation *op, GtkPrintContext *pc, int page, G4PrintView *pv)
{
	(void)op;
	(void)page;
	double pw = gtk_print_context_get_width(pc), ph = gtk_print_context_get_height(pc);
	double ww = gtk_widget_get_allocated_width(pv->w), wh = gtk_widget_get_allocated_height(pv->w);
	if (ww < 1 || wh < 1)
		return;
	cairo_t *cr = gtk_print_context_get_cairo_context(pc);
	double top = 0;
	if (pv->heading) {
		PangoLayout *l = gtk_print_context_create_pango_layout(pc);
		PangoFontDescription *fd = pango_font_description_from_string("Sans Bold 16");
		pango_layout_set_font_description(l, fd);
		pango_font_description_free(fd);
		pango_layout_set_text(l, pv->heading, -1);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		cairo_set_source_rgb(cr, 0, 0, 0);
		cairo_move_to(cr, 0, 0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
		top = lh + 10;
	}
	double s = MIN(pw / ww, (ph - top) / wh);
	cairo_save(cr);
	cairo_translate(cr, (pw - ww * s) / 2, top);
	cairo_scale(cr, s, s);
	cairo_rectangle(cr, 0, 0, ww, wh);
	cairo_clip(cr);
	gtk_widget_draw(pv->w, cr);
	cairo_restore(cr);
}

G_GNUC_UNUSED static void g4_print_widget(GtkWindow *parent, const char *name, const char *heading, GtkWidget *w)
{
	if (!w || !gtk_widget_get_realized(w))
		return;
	G4PrintView pv = {w, (char *)heading};
	GtkPrintOperation *op = gtk_print_operation_new();
	g4_print_prepare(op, name);
	/* A wide view (a month, a week) prints across the paper unless the dialog says otherwise. */
	if (gtk_widget_get_allocated_width(w) > gtk_widget_get_allocated_height(w) && !g4_print_kept_setup) {
		GtkPageSetup *ps = gtk_page_setup_new();
		gtk_page_setup_set_orientation(ps, GTK_PAGE_ORIENTATION_LANDSCAPE);
		gtk_print_operation_set_default_page_setup(op, ps);
		g_object_unref(ps);
	}
	g_signal_connect(op, "begin-print", G_CALLBACK(g4_widget_begin), &pv);
	g_signal_connect(op, "draw-page", G_CALLBACK(g4_widget_page), &pv);
	g4_print_run(op, parent);
	g_object_unref(op);
}

#endif
