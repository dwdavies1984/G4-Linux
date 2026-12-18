/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Font Book (g4-fontbook): G4 Linux's fonts, after the Mac's Font Book. Every font
 * fontconfig knows, by family and style, previewed (Sample, Repertoire, Custom, Info);
 * fonts installed for you (~/.local/share/fonts) and removed again; any font turned off
 * or on, for every program.
 *
 *   g4-fontbook              the window
 *   g4-fontbook FILE...      a font file: a look at it, with Install Font (as when one
 *                            is opened in Files)
 *
 * One program for all the windows (org.g4linux.FontBook). */
#include "fontbook.h"

GtkApplication *app;
gint64 started;

void add_class(GtkWidget *w, const char *cls)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(w), cls);
}

static const char CSS[] =
	"window.g4-fontbook { background: @g4_window; }"
	/* The toolbar, its segments, the search and the sidebar are the theme's (.g4-toolbar, .g4-segmented, .g4-sidebar) */
	".g4-fontbook .g4-toolbar button.wide { min-width: 40px; font-size: 15px; }"
	".g4-fontbook .g4-sidebar row:first-child { margin-top: 6px; }"
	".g4-fontbook .coll-glyph { color: @g4_glyph; }"
	".g4-fontbook .g4-sidebar-footer button { font-size: 16px; min-width: 22px; }"
	".g4-fontbook .g4-sidebar row entry { min-height: 18px; padding: 0 4px; }"
	".g4-fontbook .families, .g4-fontbook .families treeview { background: @g4_content; }"
	".g4-fontbook .families { border-right: 1px solid @g4_separator; }"
	".g4-fontbook .families treeview { font-size: 13px; -GtkTreeView-vertical-separator: 0; }"
	".g4-fontbook .families treeview:selected { background-color: @g4_accent; color: #ffffff; }"
	".g4-fontbook .families treeview:selected:backdrop { background-color: @g4_unfocused_selection; color: @g4_text; }"
	".g4-fontbook .preview, .g4-fontbook .preview viewport, .g4-fontbook .preview textview, .g4-fontbook .preview text { background: @g4_content; color: @g4_text; }"
	".g4-fontbook .preview label { color: @g4_text; }"
	".g4-fontbook .info-head { font-size: 17px; font-weight: 600; margin-bottom: 8px; }"
	".g4-fontbook .preview .info-key { color: @g4_text_secondary; font-size: 12px; }"
	".g4-fontbook .footer { border-top: 1px solid @g4_separator; padding: 8px 14px; background: @g4_window; }"
	".g4-fontbook .muted { color: @g4_text_secondary; font-size: 12px; }"
	".g4-fontbook .install { font-size: 13px; padding: 3px 14px; border-radius: 6px; background: @g4_accent; color: #ffffff; border: none; box-shadow: none; }"
	".g4-fontbook .install:disabled { background: @g4_control; color: @g4_text_secondary; }";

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
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
	gdk_set_program_class("Font Book");     /* again, in case starting GTK reset it */
}

static void on_activate(GApplication *a, gpointer u)
{
	(void)a;
	(void)u;
	GList *ws = gtk_application_get_windows(app);
	for (GList *l = ws; l; l = l->next)
		if (!g_object_get_data(l->data, "file")) {
			gtk_window_present(l->data);
			return;
		}
	gtk_window_present(GTK_WINDOW(fontbook_window()));
}

static void on_open(GApplication *a, GFile **files, int n, const char *hint, gpointer u)
{
	(void)a;
	(void)hint;
	(void)u;
	for (int i = 0; i < n; i++) {
		char *p = g_file_get_path(files[i]);
		GtkWidget *w = p ? file_window(p) : NULL;
		if (w)
			gtk_window_present(GTK_WINDOW(w));
		g_free(p);
	}
}

int main(int argc, char **argv)
{
	started = g_get_monotonic_time();
	g_set_prgname("g4-fontbook");
	g_set_application_name("Font Book");
	gdk_set_program_class("Font Book");
	app = gtk_application_new("org.g4linux.FontBook", G_APPLICATION_HANDLES_OPEN);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
