/* SPDX-License-Identifier: GPL-2.0-or-later */
/* appearance-module.c: libg4-appearance, the GTK 3 module that lets a program switch between Light and Dark,
 * or to another accent colour, without reading its theme again.
 *
 * GTK 3 reads its whole theme at each change of theme name: on a G4 that is a few hundred milliseconds in
 * every open program, one after another on its one processor. So g4-settingsd names this module in
 * Gtk/Modules (every GTK 3 program loads it, ours and others), keeps the theme's name as it is at a switch
 * (rewriting the theme's files for programs started later), and says the new colours in Gtk/ColorScheme, a
 * setting GTK 3 itself has ignored since 3.8: the colours alone (colors-dark.css, the accent and highlight,
 * about 2 kB). This lays them over the theme, a step above it, so the theme's rules take them; GTK restyles
 * each window and nothing else is read. A program in another theme is left alone.
 *
 * It costs a program nothing until a switch: no timers, nothing watched but GTK's own settings. */
#include <gtk/gtk.h>
#include <string.h>

#define MARK "/* g4-appearance"

static GtkCssProvider *colours;
static char *at_start;   /* Gtk/ColorScheme as it was when this program started: its theme has those colours */

static gboolean g4_theme(GtkSettings *s)
{
	g_autofree char *name = NULL;
	g_object_get(s, "gtk-theme-name", &name, NULL);
	return name && !g_ascii_strncasecmp(name, "G4", 2);
}

static void on_scheme(GtkSettings *s, GParamSpec *ps, gpointer u)
{
	(void)ps;
	(void)u;
	g_autofree char *scheme = NULL;
	g_object_get(s, "gtk-color-scheme", &scheme, NULL);
	gboolean ours = scheme && g_str_has_prefix(scheme, MARK) && g4_theme(s);
	if (g_getenv("G4_APPEARANCE_DEBUG"))
		g_printerr("libg4-appearance: scheme %s, ours %d, at start %s, laid over %d\n", scheme ? "set" : "none", ours,
			   !g_strcmp0(scheme, at_start) ? "same" : "different", colours != NULL);
	if (!ours || (!colours && !g_strcmp0(scheme, at_start))) {
		/* (another theme: what was laid over it goes; or the colours the theme already has) */
		if (colours && !ours)
			gtk_css_provider_load_from_data(colours, "", -1, NULL);
		return;
	}
	if (!colours) {
		colours = gtk_css_provider_new();
		/* (GTK 3 puts the theme at the settings' priority, not GTK_STYLE_PROVIDER_PRIORITY_THEME: just above it,
		 * and below every program's own CSS) */
		gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(colours),
							  GTK_STYLE_PROVIDER_PRIORITY_SETTINGS + 1);
	}
	gtk_css_provider_load_from_data(colours, scheme, -1, NULL);
}

/* (a theme change, someone choosing another theme: the colours laid over G4's then go) */
static void on_theme(GtkSettings *s, GParamSpec *ps, gpointer u)
{
	if (colours)
		on_scheme(s, ps, u);
}

G_MODULE_EXPORT void gtk_module_init(gint *argc, gchar ***argv);
G_MODULE_EXPORT const gchar *g_module_check_init(GModule *module);

G_MODULE_EXPORT void gtk_module_init(gint *argc, gchar ***argv)
{
	(void)argc;
	(void)argv;
	GtkSettings *s = gtk_settings_get_default();
	if (!s)
		return;
	g_object_get(s, "gtk-color-scheme", &at_start, NULL);
	if (g_getenv("G4_APPEARANCE_DEBUG"))
		g_printerr("libg4-appearance: loaded, scheme at start %s\n", at_start && *at_start ? "set" : "none");
	g_signal_connect(s, "notify::gtk-color-scheme", G_CALLBACK(on_scheme), NULL);
	g_signal_connect(s, "notify::gtk-theme-name", G_CALLBACK(on_theme), NULL);
}

/* (kept loaded: GTK may unload modules a settings change no longer names, and its handlers are connected) */
G_MODULE_EXPORT const gchar *g_module_check_init(GModule *module)
{
	g_module_make_resident(module);
	return NULL;
}
