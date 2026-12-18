/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Console (g4-console): G4 Linux's logs, after the Mac's Console. The session's log
 * (what the desktop's programs say), the kernel's messages, the system's (sysklogd's)
 * and the other log files, followed as they're written, searched, and filtered to the
 * errors; one only root may read is read through pkexec (g4-console-read).
 *
 * One window (org.g4linux.Console). GTK 3 and GLib only. */
#include "console.h"

GtkApplication *app;

void add_class(GtkWidget *w, const char *cls)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(w), cls);
}

static const char CSS[] =
	"window.g4-console { background: @g4_window; }"
	/* The toolbar and sidebar are the theme's (.g4-toolbar, .g4-sidebar); the scope bar continues the toolbar */
	".g4-console .g4-toolbar.with-scopes { border-bottom: none; padding: 5px 12px 2px; }"
	".g4-console .g4-toolbar button { min-width: 38px; }"
	".g4-console .g4-toolbar button:checked image { color: @g4_accent; }"
	".g4-console .tool-label { font-size: 11px; color: @g4_text_secondary; }"
	".g4-console .scopebar { background-color: @g4_toolbar; background-image: none; border-bottom: 1px solid @g4_toolbar_line; padding: 0 10px 5px; }"
	".g4-console .scopebar button { border: none; background: none; box-shadow: none; padding: 1px 7px; min-height: 18px; border-radius: 5px;"
	"  font-size: 13px; color: @g4_text; outline: none; }"
	".g4-console .scopebar button.plain { color: @g4_text_secondary; margin-right: 6px; }"
	".g4-console .scopebar button.scope:checked { background: @g4_segment_on; color: #ffffff; }"
	".g4-console .logview, .g4-console .logview drawingarea { background: @g4_content; color: @g4_text; }"
	".g4-console .details { background: @g4_content; padding: 14px 22px; }"
	".g4-console .details textview, .g4-console .details text, .g4-console .details scrolledwindow { background: @g4_content; color: @g4_text; }"
	".g4-console .d-proc { font-size: 15px; font-weight: 600; color: @g4_text; }"
	".g4-console .d-time { font-size: 12px; color: @g4_text_secondary; }"
	".g4-console .d-text { font-family: 'JetBrains Mono', monospace; font-size: 12px; }"
	".g4-console .page { background: @g4_content; color: @g4_text_secondary; }"
	".g4-console .unlock { font-size: 13px; padding: 3px 14px; border-radius: 6px; background: @g4_accent; color: #ffffff; border: none; box-shadow: none; }"
	".g4-console paned > separator { background: @g4_separator; min-height: 1px; }";

static void on_startup(GApplication *a, gpointer u)
{
	(void)a;
	(void)u;
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
	gdk_set_program_class("Console");     /* again, in case starting GTK reset it */
}

static void on_activate(GApplication *a, gpointer u)
{
	(void)a;
	(void)u;
	GList *ws = gtk_application_get_windows(app);
	gtk_window_present(ws ? ws->data : GTK_WINDOW(console_window()));
}

int main(int argc, char **argv)
{
	g_set_prgname("g4-console");
	g_set_application_name("Console");
	gdk_set_program_class("Console");
	app = gtk_application_new("org.g4linux.Console", (GApplicationFlags)0);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
