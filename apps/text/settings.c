/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Text's settings: the fonts, wrapping, line numbers and colours, kept in
 * ~/.config/g4linux/text.ini and shared by every window. */
#include "text.h"

Settings settings;

static char *settings_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "text.ini", NULL);
}

static void get_bool(GKeyFile *k, const char *key, gboolean *out)
{
	GError *e = NULL;
	gboolean v = g_key_file_get_boolean(k, "Text", key, &e);
	if (!e)
		*out = v;
	g_clear_error(&e);
}

static void get_int(GKeyFile *k, const char *key, int lo, int hi, int *out)
{
	GError *e = NULL;
	int v = g_key_file_get_integer(k, "Text", key, &e);
	if (!e && v >= lo && v <= hi)
		*out = v;
	g_clear_error(&e);
}

static void get_font(GKeyFile *k, const char *key, char **out)
{
	g_autofree char *v = g_key_file_get_string(k, "Text", key, NULL);
	if (v) {
		g_free(*out);
		*out = g_strstrip(g_strdup(v));
	}
}

void settings_load(void)
{
	g_free(settings.font);
	g_free(settings.mono_font);
	settings.font = g_strdup("");
	settings.mono_font = g_strdup("JetBrains Mono");
	settings.font_size = DEFAULT_SIZE;
	settings.mono = FALSE;
	settings.wrap = TRUE;
	settings.line_numbers = FALSE;
	settings.colours = TRUE;
	settings.rich = TRUE;
	settings.tab_width = 4;
	settings.width = 660;
	settings.height = 560;

	g_autofree char *path = settings_path();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL))
		return;
	get_font(k, "font", &settings.font);
	get_font(k, "mono-font", &settings.mono_font);
	if (!*settings.mono_font) {
		g_free(settings.mono_font);
		settings.mono_font = g_strdup("Monospace");
	}
	get_int(k, "font-size", 6, 72, &settings.font_size);
	get_bool(k, "fixed-width", &settings.mono);
	get_bool(k, "wrap", &settings.wrap);
	get_bool(k, "line-numbers", &settings.line_numbers);
	get_bool(k, "syntax-colours", &settings.colours);
	get_bool(k, "rich-text", &settings.rich);
	get_int(k, "tab-width", 1, 16, &settings.tab_width);
	get_int(k, "width", 300, 4000, &settings.width);
	get_int(k, "height", 200, 4000, &settings.height);
}

void settings_save(void)
{
	g_autofree char *path = settings_path();
	g_autofree char *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_load_from_file(k, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_string(k, "Text", "font", settings.font);
	g_key_file_set_string(k, "Text", "mono-font", settings.mono_font);
	g_key_file_set_integer(k, "Text", "font-size", settings.font_size);
	g_key_file_set_boolean(k, "Text", "fixed-width", settings.mono);
	g_key_file_set_boolean(k, "Text", "wrap", settings.wrap);
	g_key_file_set_boolean(k, "Text", "line-numbers", settings.line_numbers);
	g_key_file_set_boolean(k, "Text", "syntax-colours", settings.colours);
	g_key_file_set_boolean(k, "Text", "rich-text", settings.rich);
	g_key_file_set_integer(k, "Text", "tab-width", settings.tab_width);
	g_key_file_set_integer(k, "Text", "width", settings.width);
	g_key_file_set_integer(k, "Text", "height", settings.height);
	g_autoptr(GError) err = NULL;
	if (!g_key_file_save_to_file(k, path, &err))
		g_printerr("g4-text: can't keep the settings: %s\n", err->message);
}
