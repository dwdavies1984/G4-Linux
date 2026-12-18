/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Books (g4-books): G4 Linux's e-book reader, as Catalina's Books.
 *
 *   g4-books                 the library (~/Books)
 *   g4-books FILE.epub…      read them (a PDF opens in Pictures)
 *   g4-books --bench FILE [W H]   lay a book out with no window, and say how long it took
 *                            (and write its first page to /tmp/g4-books-page.png)
 *
 * One copy runs per session; G4_BOOKS_NO_UNIQUE=1 runs another. */
#include "books.h"
#include <glib-unix.h>
#include <math.h>
#include <string.h>

GtkApplication *app;
gint64 started;

void add_class(GtkWidget *w, const char *cls)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(w), cls);
}

/* ---- Little drawings for the toolbars, in the text's colour ---- */

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

static gboolean draw_glyph(GtkWidget *w, cairo_t *cr, gpointer data)
{
	const char *name = data;
	double s = MIN(gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
	double ox = (gtk_widget_get_allocated_width(w) - s) / 2, oy = (gtk_widget_get_allocated_height(w) - s) / 2;
	GdkRGBA fg;
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
	gdk_cairo_set_source_rgba(cr, &fg);
	cairo_translate(cr, ox, oy);
	cairo_scale(cr, s, s);
	cairo_set_line_width(cr, 1.5 / s);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (!strcmp(name, "library")) {            /* three books on a shelf */
		rounded(cr, .14, .2, .16, .66, .03);
		rounded(cr, .36, .2, .16, .66, .03);
		cairo_stroke(cr);
		cairo_save(cr);
		cairo_translate(cr, .72, .52);
		cairo_rotate(cr, -.25);
		rounded(cr, -.08, -.33, .16, .66, .03);
		cairo_restore(cr);
		cairo_stroke(cr);
	} else if (!strcmp(name, "contents")) {    /* a list */
		for (int i = 0; i < 3; i++) {
			cairo_arc(cr, .2, .3 + i * .2, .045, 0, 2 * G_PI);
			cairo_fill(cr);
			cairo_move_to(cr, .34, .3 + i * .2);
			cairo_line_to(cr, .84, .3 + i * .2);
			cairo_stroke(cr);
		}
	} else if (!strcmp(name, "bookmark")) {
		cairo_move_to(cr, .28, .12);
		cairo_line_to(cr, .72, .12);
		cairo_line_to(cr, .72, .88);
		cairo_line_to(cr, .5, .7);
		cairo_line_to(cr, .28, .88);
		cairo_close_path(cr);
		if (g_object_get_data(G_OBJECT(w), "on"))
			cairo_fill(cr);
		else
			cairo_stroke(cr);
	} else if (!strcmp(name, "down")) {
		cairo_move_to(cr, .25, .38);
		cairo_line_to(cr, .5, .62);
		cairo_line_to(cr, .75, .38);
		cairo_stroke(cr);
	} else if (!strcmp(name, "book")) {        /* an open book */
		cairo_move_to(cr, .5, .3);
		cairo_curve_to(cr, .38, .22, .2, .22, .1, .26);
		cairo_line_to(cr, .1, .78);
		cairo_curve_to(cr, .2, .74, .38, .74, .5, .82);
		cairo_curve_to(cr, .62, .74, .8, .74, .9, .78);
		cairo_line_to(cr, .9, .26);
		cairo_curve_to(cr, .8, .22, .62, .22, .5, .3);
		cairo_line_to(cr, .5, .82);
		cairo_stroke(cr);
	} else if (!strcmp(name, "pdf")) {
		rounded(cr, .22, .1, .56, .8, .05);
		cairo_stroke(cr);
		for (int i = 0; i < 3; i++) {
			cairo_move_to(cr, .34, .36 + i * .14);
			cairo_line_to(cr, .66, .36 + i * .14);
		}
		cairo_stroke(cr);
	} else if (!strcmp(name, "person")) {
		cairo_arc(cr, .5, .34, .15, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_arc(cr, .5, .92, .32, G_PI * 1.15, G_PI * 1.85);
		cairo_stroke(cr);
	} else if (!strcmp(name, "books")) {       /* All Books */
		rounded(cr, .12, .18, .22, .66, .03);
		rounded(cr, .4, .18, .22, .66, .03);
		rounded(cr, .68, .18, .2, .66, .03);
		cairo_stroke(cr);
	}
	return TRUE;
}

GtkWidget *glyph_new(const char *name, int size)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, size, size);
	gtk_widget_set_valign(d, GTK_ALIGN_CENTER);
	gtk_widget_set_halign(d, GTK_ALIGN_CENTER);
	g_signal_connect(d, "draw", G_CALLBACK(draw_glyph), (gpointer)g_intern_string(name));
	return d;
}

static const char CSS[] =
	"window.g4-books { background: @g4_window; }"
	".g4-books .toolbar { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-bottom: 1px solid @g4_toolbar_line; padding: 5px 10px 6px; }"
	".g4-books .toolbar button { min-height: 22px; min-width: 26px; padding: 0 7px; border-radius: 5px; border: 1px solid @g4_border;"
	"  background: @g4_control; box-shadow: 0 1px @g4_shadow; color: mix(@g4_text_secondary, @g4_text, 0.3); outline: none; }"
	".g4-books .toolbar button:checked { background: mix(@g4_text_secondary, @g4_window, 0.25); color: #ffffff; }"
	".g4-books .toolbar .title { font-weight: 600; font-size: 13px; color: @g4_text; }"
	".g4-books .segmented button { border-radius: 0; min-width: 110px; font-size: 12px; }"
	".g4-books .segmented button:first-child { border-radius: 5px 0 0 5px; }"
	".g4-books .segmented button:last-child { border-radius: 0 5px 5px 0; border-left-width: 0; }"
	".g4-books .sidebar, .g4-books .sidebar list { background: @g4_sidebar; }"
	".g4-books .sidebar { border-right: 1px solid @g4_separator; }"
	".g4-books .sidebar .section { font-size: 11px; font-weight: 700; color: @g4_text_secondary; padding: 10px 14px 3px; }"
	".g4-books .sidebar row { padding: 4px 12px; border-radius: 6px; margin: 0 6px; }"
	".g4-books .sidebar row:selected { background: alpha(@g4_text, .1); color: @g4_text; }"
	".g4-books .sidebar row label { font-size: 13px; }"
	".g4-books .content, .g4-books .content viewport, .g4-books flowbox { background: @g4_content; }"
	".g4-books .sortby { border: none; background: none; box-shadow: none; font-size: 13px; color: @g4_text; }"
	".g4-books image.cover { box-shadow: 0 2px 7px alpha(black, .28); border: 1px solid alpha(black, .08); }"
	".g4-books .tile-title { font-size: 12px; color: @g4_text; }"
	".g4-books .tile-author, .g4-books .muted { font-size: 11px; color: @g4_text_secondary; }"
	".g4-books .badge { font-size: 10px; font-weight: 700; color: #ffffff; background: @g4_accent; border-radius: 8px; padding: 0 6px; }"
	".g4-books .hero-title { font-size: 22px; font-weight: 700; color: @g4_text; }"
	".g4-books .hero-author { font-size: 15px; color: @g4_text_secondary; }"
	".g4-books .heading { font-size: 17px; font-weight: 700; color: @g4_text; }"
	".g4-books progressbar trough { min-height: 4px; border-radius: 2px; }"
	".g4-books progressbar progress { min-height: 4px; border-radius: 2px; background: @g4_accent; }"
	".g4-books .continue { font-size: 13px; padding: 3px 14px; border-radius: 6px; background: @g4_accent; color: #ffffff; border: none; box-shadow: none; }"
	".g4-books .theme-dot { min-width: 26px; min-height: 26px; padding: 0; border-radius: 13px; border: 1px solid alpha(black, .25); }"
	".g4-books .theme-dot:checked { border: 2px solid @g4_accent; }"
	".g4-books .theme-white { background: #ffffff; } .g4-books .theme-sepia { background: #f9f1e1; }"
	".g4-books .theme-gray { background: #5c5c5e; } .g4-books .theme-night { background: #121213; }"
	".g4-books .size-button { min-width: 60px; font-size: 13px; } .g4-books .size-button.big { font-size: 19px; }"
	".g4-books popover list, .g4-books popover listbox { background: transparent; }"
	".g4-books .toc-row { padding: 5px 10px; font-size: 13px; }"
	".g4-books .toc-row.level1 { padding-left: 26px; } .g4-books .toc-row.level2 { padding-left: 42px; }";

/* ---- The bench: the engine on its own, timed (in the build root, for the G4) ---- */

static double ms(gint64 since)
{
	return (g_get_monotonic_time() - since) / 1000.0;
}

static int bench(const char *path, int w, int h)
{
	gint64 t0 = g_get_monotonic_time(), t;
	EBook *b = epub_open(path, TRUE, NULL);
	if (!b) {
		g_printerr("can't open %s\n", path);
		return 1;
	}
	printf("opened (every text file read, pictures' sizes): %.0f ms; %u chapters, %u contents entries, %u pictures\n", ms(t0), b->spine->len,
	       b->toc->len, g_hash_table_size(b->pictures));
	PangoFontMap *fm = pango_cairo_font_map_get_default();
	PangoContext *ctx = pango_font_map_create_context(fm);
	pango_cairo_context_set_resolution(ctx, 96);
	Layouter *l = lay_new(b, ctx);
	lay_set_look(l, state_look());
	lay_set_page(l, w, h);
	/* The first chapter with words in it, as a book opens at its start */
	t = g_get_monotonic_time();
	int c = 0;
	while (c < (int)b->spine->len - 1 && !lay_has_page(l, c, 1) && c < 4)
		c++;
	lay_has_page(l, c, 2);
	printf("chapter %d laid out as far as its first pages: %.0f ms\n", c, ms(t));
	int pages = 20;
	while (pages > 1 && !lay_has_page(l, c, pages - 1))
		pages--;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w + 120, h + 120);
	cairo_t *cr = cairo_create(s);
	double bg[3], fg[3];
	lay_theme_colours(state_look()->theme, bg, fg);
	t = g_get_monotonic_time();
	cairo_set_source_rgb(cr, bg[0], bg[1], bg[2]);
	cairo_paint(cr);
	lay_draw_page(l, cr, c, MIN(1, pages - 1), 60, 60);
	cairo_surface_flush(s);
	printf("a page drawn: %.1f ms\n", ms(t));
	t = g_get_monotonic_time();
	for (int i = 0; i < 20 && i < pages; i++) {
		cairo_set_source_rgb(cr, bg[0], bg[1], bg[2]);
		cairo_paint(cr);
		lay_draw_page(l, cr, c, i, 60, 60);
	}
	cairo_surface_flush(s);
	printf("pages drawn one after another: %.1f ms each\n", ms(t) / MAX(1, MIN(20, pages)));
	cairo_set_source_rgb(cr, bg[0], bg[1], bg[2]);
	cairo_paint(cr);
	lay_draw_page(l, cr, c, MIN(1, pages - 1), 60, 60);
	cairo_surface_write_to_png(s, "/tmp/g4-books-page.png");
	printf("to the first page shown, all told: %.0f ms\n", ms(t0));
	t = g_get_monotonic_time();
	while (lay_step(l))
		;
	printf("the rest of the book laid out: %.0f ms; %d pages in all\n", ms(t), lay_total_pages(l));
	char line[256];
	FILE *f = fopen("/proc/self/status", "r");
	while (f && fgets(line, sizeof line, f))
		if (g_str_has_prefix(line, "VmRSS") || g_str_has_prefix(line, "RssAnon"))
			printf("%s", line);
	if (f)
		fclose(f);
	cairo_destroy(cr);
	cairo_surface_destroy(s);
	lay_free(l);
	g_object_unref(ctx);
	epub_free(b);
	return 0;
}

/* ---- The program ---- */

static void open_path(const char *path)
{
	char *low = g_ascii_strdown(path, -1);
	if (g_str_has_suffix(low, ".pdf")) {
		/* PDFs: Pictures reads them (its PDF part is made for it) */
		const char *argv[] = {"g4-pictures", path, NULL};
		g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
	} else
		reader_open(path);
	g_free(low);
}

static int on_command_line(GApplication *a, GApplicationCommandLine *cl, gpointer u)
{
	(void)a;
	(void)u;
	int argc;
	char **argv = g_application_command_line_get_arguments(cl, &argc);
	gboolean any = FALSE;
	for (int i = 1; i < argc; i++) {
		if (argv[i][0] == '-')
			continue;
		GFile *f = g_application_command_line_create_file_for_arg(cl, argv[i]);
		char *p = g_file_get_path(f);
		if (p) {
			open_path(p);
			any = TRUE;
		}
		g_free(p);
		g_object_unref(f);
	}
	if (!any)
		library_show();
	g_strfreev(argv);
	return 0;
}

/* Logging out (or kill): the books close as they would, each saving its place. */
static gboolean on_signal(gpointer u)
{
	(void)u;
	reader_close_all();
	g_application_quit(G_APPLICATION(app));
	return G_SOURCE_REMOVE;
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

static void on_startup(GApplication *a, gpointer u)
{
	(void)a;
	(void)u;
	g_set_application_name("Books");
	gdk_set_program_class("Books");
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
	state_load();
	books_menus_install();
	g_unix_signal_add(SIGTERM, on_signal, NULL);
	g_unix_signal_add(SIGHUP, on_signal, NULL);
}

int main(int argc, char **argv)
{
	started = g_get_monotonic_time();
	if (argc >= 3 && !strcmp(argv[1], "--bench")) {
		int w = argc >= 5 ? atoi(argv[3]) : 520, h = argc >= 5 ? atoi(argv[4]) : 600;
		state_load();
		return bench(argv[2], w, h);
	}
	gdk_set_allowed_backends("x11");
	g_set_prgname("g4-books");
	gdk_set_program_class("Books");
	GApplicationFlags flags = G_APPLICATION_HANDLES_COMMAND_LINE;
	if (!g_strcmp0(g_getenv("G4_BOOKS_NO_UNIQUE"), "1"))
		flags |= G_APPLICATION_NON_UNIQUE;
	app = gtk_application_new("org.g4linux.Books", flags);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	state_save();
	g_object_unref(app);
	return r;
}
