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
	".g4-console .toolbar { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); padding: 6px 12px 4px; }"
	".g4-console .toolbar button { min-height: 22px; min-width: 38px; padding: 0 6px; border-radius: 5px; border: 1px solid @g4_border;"
	"  background: @g4_control; box-shadow: 0 1px @g4_shadow; color: mix(@g4_text_secondary, @g4_text, 0.3); outline: none; }"
	".g4-console .toolbar button:checked { color: @g4_accent; }"
	".g4-console .tool-label { font-size: 11px; color: @g4_text_secondary; }"
	".g4-console .scopebar { background-image: linear-gradient(@g4_toolbar_bottom, @g4_toolbar_bottom); border-bottom: 1px solid @g4_toolbar_line; padding: 0 10px 5px; }"
	".g4-console .scopebar button { border: none; background: none; box-shadow: none; padding: 1px 7px; min-height: 18px; border-radius: 5px;"
	"  font-size: 13px; color: @g4_text; outline: none; }"
	".g4-console .scopebar button.plain { color: @g4_text_secondary; margin-right: 6px; }"
	".g4-console .scopebar button.scope:checked { background: mix(@g4_text_secondary, @g4_window, 0.3); color: #ffffff; }"
	".g4-console .sidebar, .g4-console .sidebar list { background: @g4_sidebar; }"
	".g4-console scrolledwindow.sidebar { border-right: 1px solid @g4_separator; }"
	".g4-console .sidebar .section { font-size: 11px; font-weight: 700; color: @g4_text_secondary; padding: 12px 14px 3px; }"
	".g4-console .sidebar row { padding: 4px 12px; border-radius: 6px; margin: 0 6px; color: @g4_text; }"
	".g4-console .sidebar row:selected { background: alpha(@g4_text, .1); color: @g4_text; }"
	".g4-console .sidebar row label { font-size: 13px; }"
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
