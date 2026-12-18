/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Today's settings, in ~/.config/g4linux/today.ini: which widgets, in what order, the
 * weather's place and units, and the World Clock's cities. */
#include "today.h"

#include <string.h>

TodaySettings tset;

static const char *const keys[W_COUNT] = {"calendar", "reminders", "weather", "clock"};
static const char *const names[W_COUNT] = {"Calendar", "Reminders", "Weather", "World Clock"};

const char *widget_name(WidgetKind k) { return names[k]; }
const char *widget_key(WidgetKind k) { return keys[k]; }

static char *path(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "today.ini", NULL);
}

static int key_kind(const char *s)
{
	for (int k = 0; k < W_COUNT; k++)
		if (!g_strcmp0(s, keys[k]))
			return k;
	return -1;
}

void tset_load(void)
{
	g_free(tset.weather_place);
	for (int i = 0; i < 4; i++)
		g_free(tset.clocks[i]);
	memset(&tset, 0, sizeof tset);
	for (int k = 0; k < W_COUNT; k++) {
		tset.order[k] = k;
		tset.shown[k] = TRUE;
	}
	/* (Catalina's: Cupertino, New York, London, Tokyo. Ours, from New Zealand.) */
	static const char *const def[4] = {"Sydney", "London", "New York", "Tokyo"};
	for (int i = 0; i < 4; i++)
		tset.clocks[i] = g_strdup(def[i]);
	g_autofree char *p = path();
	g_autoptr(GKeyFile) kf = g_key_file_new();
	if (!g_key_file_load_from_file(kf, p, G_KEY_FILE_NONE, NULL))
		return;
	g_auto(GStrv) order = g_key_file_get_string_list(kf, "Today", "widgets", NULL, NULL);
	if (order) {
		gboolean seen[W_COUNT] = {0};
		int n = 0;
		for (int i = 0; order[i] && n < W_COUNT; i++) {
			int k = key_kind(order[i]);
			if (k >= 0 && !seen[k]) {
				seen[k] = TRUE;
				tset.order[n++] = k;
			}
		}
		/* Widgets new since the file was written go at the end. */
		for (int k = 0; k < W_COUNT; k++)
			if (!seen[k])
				tset.order[n++] = k;
	}
	g_auto(GStrv) hidden = g_key_file_get_string_list(kf, "Today", "hidden", NULL, NULL);
	for (int i = 0; hidden && hidden[i]; i++) {
		int k = key_kind(hidden[i]);
		if (k >= 0)
			tset.shown[k] = FALSE;
	}
	g_autofree char *wp = g_key_file_get_string(kf, "Today", "weather-place", NULL);
	if (wp && place_named(wp))
		tset.weather_place = g_strdup(wp);
	tset.fahrenheit = g_key_file_get_boolean(kf, "Today", "fahrenheit", NULL);
	g_auto(GStrv) clocks = g_key_file_get_string_list(kf, "Today", "clocks", NULL, NULL);
	for (int i = 0; clocks && clocks[i] && i < 4; i++)
		if (place_named(clocks[i])) {
			g_free(tset.clocks[i]);
			tset.clocks[i] = g_strdup(clocks[i]);
		}
}

void tset_save(void)
{
	g_autofree char *p = path();
	g_autofree char *dir = g_path_get_dirname(p);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) kf = g_key_file_new();
	const char *order[W_COUNT], *hidden[W_COUNT];
	int nh = 0;
	for (int i = 0; i < W_COUNT; i++) {
		order[i] = keys[tset.order[i]];
		if (!tset.shown[i])
			hidden[nh++] = keys[i];
	}
	g_key_file_set_string_list(kf, "Today", "widgets", order, W_COUNT);
	g_key_file_set_string_list(kf, "Today", "hidden", hidden, nh);
	g_key_file_set_string(kf, "Today", "weather-place", tset.weather_place ? tset.weather_place : "");
	g_key_file_set_boolean(kf, "Today", "fahrenheit", tset.fahrenheit);
	g_key_file_set_string_list(kf, "Today", "clocks", (const char *const *)tset.clocks, 4);
	g_key_file_save_to_file(kf, p, NULL);
}
