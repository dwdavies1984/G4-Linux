/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Dictionary (g4-dictionary): G4 Linux's dictionary and thesaurus, after the Mac's.
 * English from WordNet (Princeton's, 3.1) and pronunciations from CMU's dictionary,
 * both on the Mac itself: searched as you type, with no network and nothing loaded
 * until it's needed.
 *
 *   g4-dictionary [WORD...]      a window, on the word
 *   g4-dictionary --look-up [WORD...]   Look Up: a small panel by the pointer with the
 *                                word's meaning (none given: the selected text, in any
 *                                program). For a shortcut (Control-Command-D, as on the
 *                                Mac) and the programs' "Look Up" menu items.
 *
 * One program for all the windows (org.g4linux.Dictionary): a second g4-dictionary
 * hands its words to the first. */
#include "dictionary.h"
#include <string.h>

GtkApplication *app;
gint64 started;
int text_size = 11, scope = SCOPE_DICTIONARY;

void add_class(GtkWidget *w, const char *cls)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(w), cls);
}

static char *settings_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "dictionary.conf", NULL);
}

static void settings_load(void)
{
	GKeyFile *k = g_key_file_new();
	char *p = settings_path();
	if (g_key_file_load_from_file(k, p, G_KEY_FILE_NONE, NULL)) {
		int s = g_key_file_get_integer(k, "Dictionary", "TextSize", NULL);
		if (s >= 9 && s <= 24)
			text_size = s;
		char *sc = g_key_file_get_string(k, "Dictionary", "Show", NULL);
		if (sc)
			scope = !strcmp(sc, "All") ? SCOPE_ALL : !strcmp(sc, "Thesaurus") ? SCOPE_THESAURUS : SCOPE_DICTIONARY;
		g_free(sc);
	}
	g_free(p);
	g_key_file_unref(k);
}

void settings_save(void)
{
	GKeyFile *k = g_key_file_new();
	char *p = settings_path(), *dir = g_path_get_dirname(p);
	g_key_file_load_from_file(k, p, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_integer(k, "Dictionary", "TextSize", text_size);
	g_key_file_set_string(k, "Dictionary", "Show", scope == SCOPE_ALL ? "All" : scope == SCOPE_THESAURUS ? "Thesaurus" : "Dictionary");
	g_mkdir_with_parents(dir, 0700);
	g_key_file_save_to_file(k, p, NULL);
	g_free(dir);
	g_free(p);
	g_key_file_unref(k);
}

static const char CSS[] =
	"window.g4-dictionary { background: @g4_window; }"
	".g4-dictionary .toolbar { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); padding: 5px 10px 5px; }"
	".g4-dictionary .toolbar button { min-height: 22px; min-width: 26px; padding: 0 6px; border-radius: 5px; border: 1px solid @g4_border;"
	"  background: @g4_control; box-shadow: 0 1px @g4_shadow; color: mix(@g4_text_secondary, @g4_text, 0.3); outline: none; }"
	".g4-dictionary .toolbar button:disabled { color: alpha(@g4_text_secondary, .5); }"
	".g4-dictionary .pair button:first-child { border-radius: 5px 0 0 5px; }"
	".g4-dictionary .pair button:last-child { border-radius: 0 5px 5px 0; border-left-width: 0; }"
	".g4-dictionary .size-small { font-size: 12px; } .g4-dictionary .size-big { font-size: 16px; }"
	".g4-dictionary .scopebar { background-image: linear-gradient(@g4_toolbar_bottom, @g4_toolbar_bottom);"
	"  border-bottom: 1px solid @g4_toolbar_line; padding: 0 12px 5px; }"
	".g4-dictionary .scopebar button { border: none; background: none; box-shadow: none; padding: 1px 7px; min-height: 18px;"
	"  border-radius: 5px; font-size: 13px; color: @g4_text; outline: none; }"
	".g4-dictionary .scopebar button:checked { background: mix(@g4_text_secondary, @g4_window, 0.3); color: #ffffff; }"
	".g4-dictionary .wordlist, .g4-dictionary .wordlist treeview { background: @g4_sidebar; }"
	".g4-dictionary .wordlist { border-right: 1px solid @g4_separator; }"
	".g4-dictionary .wordlist treeview { font-size: 13px; color: @g4_text; }"
	".g4-dictionary .wordlist treeview:selected { background: alpha(@g4_text, .13); color: @g4_text; }"
	".g4-dictionary .page, .g4-dictionary .page textview, .g4-dictionary .page text { background: @g4_content; color: @g4_text; }"
	".g4-dictionary.lookup { background: @g4_content; } .g4-dictionary.lookup.clear { background: transparent; }"
	".g4-dictionary.lookup .card { background: @g4_content; border: 1px solid @g4_menu_border; }"
	".g4-dictionary.lookup.clear .card { border-radius: 9px; }"
	".g4-dictionary.lookup.clear .footer { border-radius: 0 0 9px 9px; }"
	".g4-dictionary.lookup textview, .g4-dictionary.lookup text, .g4-dictionary.lookup scrolledwindow { background: transparent; color: @g4_text; }"
	".g4-dictionary .footer { border-top: 1px solid @g4_separator; padding: 3px 8px 4px 14px; }"
	".g4-dictionary .footer label { font-size: 11px; color: @g4_text_secondary; }"
	".g4-dictionary .footer button { border: none; background: none; box-shadow: none; padding: 1px 6px; font-size: 12px; color: @g4_link; }";

static int on_command_line(GApplication *a, GApplicationCommandLine *cl, gpointer u)
{
	(void)a;
	(void)u;
	int argc;
	char **argv = g_application_command_line_get_arguments(cl, &argc);
	gboolean lookup = FALSE;
	GString *word = g_string_new(NULL);
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--look-up") || !strcmp(argv[i], "--lookup"))
			lookup = TRUE;
		else if (strcmp(argv[i], "--"))
			g_string_append_printf(word, word->len ? " %s" : "%s", argv[i]);
	}
	if (lookup)
		look_up(word->len ? word->str : NULL);
	else {
		GList *ws = gtk_application_get_windows(app);
		GtkWidget *w = NULL;
		for (GList *l = ws; l && !w; l = l->next)
			if (g_object_get_data(l->data, "dictionary"))
				w = l->data;
		if (!w || word->len)
			w = dictionary_window(word->len ? word->str : NULL);
		gtk_window_present(GTK_WINDOW(w));
	}
	g_string_free(word, TRUE);
	g_strfreev(argv);
	return 0;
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
	settings_load();
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
	gdk_set_program_class("Dictionary");    /* again, in case starting GTK reset it */
}

int main(int argc, char **argv)
{
	started = g_get_monotonic_time();
	g_set_prgname("g4-dictionary");
	g_set_application_name("Dictionary");
	gdk_set_program_class("Dictionary");
	app = gtk_application_new("org.g4linux.Dictionary", G_APPLICATION_HANDLES_COMMAND_LINE);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
