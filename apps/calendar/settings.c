/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Calendar's settings, in ~/.config/g4linux/calendar.ini. */
#include "cal.h"

#include <langinfo.h>
#include <string.h>

Settings settings;

static char *settings_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "calendar.ini", NULL);
}

static void get_int(GKeyFile *k, const char *key, int lo, int hi, int *out)
{
	GError *e = NULL;
	int v = g_key_file_get_integer(k, "Calendar", key, &e);
	if (!e && v >= lo && v <= hi)
		*out = v;
	g_clear_error(&e);
}

static void get_bool(GKeyFile *k, const char *key, gboolean *out)
{
	GError *e = NULL;
	gboolean v = g_key_file_get_boolean(k, "Calendar", key, &e);
	if (!e)
		*out = v;
	g_clear_error(&e);
}

void settings_load(void)
{
	g_free(settings.default_cal);
	g_free(settings.tz);
	if (settings.hidden)
		g_hash_table_unref(settings.hidden);
	settings = (Settings){
		.view = VIEW_WEEK, .sidebar = TRUE, .week_start = -1, .days = 7,
		.day_start = 8, .day_end = 18, .hours_shown = 12, .birthdays = TRUE,
		.time24 = -1, .alert_event = -1, .alert_allday = -1, .alert_birthday = -1,
		.width = 980, .height = 680,
	};
	settings.hidden = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autofree char *path = settings_path();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL))
		return;
	int v = settings.view;
	get_int(k, "view", 0, VIEW_COUNT - 1, &v);
	settings.view = v;
	get_bool(k, "sidebar", &settings.sidebar);
	get_int(k, "week-start", -1, 6, &settings.week_start);
	get_int(k, "days-per-week", 5, 7, &settings.days);
	if (settings.days != 5)
		settings.days = 7;
	get_int(k, "day-starts", 0, 23, &settings.day_start);
	get_int(k, "day-ends", 1, 24, &settings.day_end);
	get_int(k, "hours-shown", 6, 24, &settings.hours_shown);
	get_bool(k, "birthdays", &settings.birthdays);
	get_int(k, "time-24", -1, 1, &settings.time24);
	get_bool(k, "week-numbers", &settings.week_numbers);
	get_int(k, "alert-events", -1, 60 * 24 * 14, &settings.alert_event);
	get_int(k, "alert-all-day", -10080, 60 * 24 * 14, &settings.alert_allday);
	get_int(k, "alert-birthdays", -10080, 60 * 24 * 14, &settings.alert_birthday);
	get_int(k, "width", 600, 4000, &settings.width);
	get_int(k, "height", 400, 4000, &settings.height);
	settings.default_cal = g_key_file_get_string(k, "Calendar", "default-calendar", NULL);
	settings.tz = g_key_file_get_string(k, "Calendar", "time-zone", NULL);
	if (settings.tz && !*settings.tz)
		g_clear_pointer(&settings.tz, g_free);
	g_auto(GStrv) hidden = g_key_file_get_string_list(k, "Calendar", "hidden", NULL, NULL);
	for (int i = 0; hidden && hidden[i]; i++)
		g_hash_table_add(settings.hidden, g_strdup(hidden[i]));
}

void settings_save(void)
{
	g_autofree char *path = settings_path();
	g_autofree char *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_load_from_file(k, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_integer(k, "Calendar", "view", settings.view);
	g_key_file_set_boolean(k, "Calendar", "sidebar", settings.sidebar);
	g_key_file_set_integer(k, "Calendar", "week-start", settings.week_start);
	g_key_file_set_integer(k, "Calendar", "days-per-week", settings.days);
	g_key_file_set_integer(k, "Calendar", "day-starts", settings.day_start);
	g_key_file_set_integer(k, "Calendar", "day-ends", settings.day_end);
	g_key_file_set_integer(k, "Calendar", "hours-shown", settings.hours_shown);
	g_key_file_set_boolean(k, "Calendar", "birthdays", settings.birthdays);
	g_key_file_set_integer(k, "Calendar", "time-24", settings.time24);
	g_key_file_set_boolean(k, "Calendar", "week-numbers", settings.week_numbers);
	g_key_file_set_integer(k, "Calendar", "alert-events", settings.alert_event);
	g_key_file_set_integer(k, "Calendar", "alert-all-day", settings.alert_allday);
	g_key_file_set_integer(k, "Calendar", "alert-birthdays", settings.alert_birthday);
	g_key_file_set_integer(k, "Calendar", "width", settings.width);
	g_key_file_set_integer(k, "Calendar", "height", settings.height);
	g_key_file_set_string(k, "Calendar", "default-calendar", settings.default_cal ? settings.default_cal : "");
	g_key_file_set_string(k, "Calendar", "time-zone", settings.tz ? settings.tz : "");
	GPtrArray *h = g_ptr_array_new();
	GHashTableIter it;
	gpointer key;
	g_hash_table_iter_init(&it, settings.hidden);
	while (g_hash_table_iter_next(&it, &key, NULL))
		g_ptr_array_add(h, key);
	g_key_file_set_string_list(k, "Calendar", "hidden", (const char *const *)h->pdata, h->len);
	g_ptr_array_free(h, TRUE);
	g_autoptr(GError) err = NULL;
	if (!g_key_file_save_to_file(k, path, &err))
		g_printerr("g4-calendar: can't keep the settings: %s\n", err->message);
}

/* The locale's first day of the week (glibc's _NL_TIME_FIRST_WEEKDAY, counted from
 * its _NL_TIME_WEEK_1STDAY: 19971130 is a Sunday). en_NZ, en_GB: Monday. */
int first_weekday(void)
{
	if (settings.week_start >= 0)
		return settings.week_start;
#ifdef _NL_TIME_FIRST_WEEKDAY
	int first = *nl_langinfo(_NL_TIME_FIRST_WEEKDAY);
	union { unsigned int word; char *string; } w1;
	w1.string = nl_langinfo(_NL_TIME_WEEK_1STDAY);
	int base = w1.word == 19971201 ? 1 : 0;         /* a Monday */
	int wd = (first - 1 + base) % 7;
	if (wd >= 0 && wd < 7)
		return wd;
#endif
	return 1;
}

gboolean use_24h(void)
{
	if (settings.time24 >= 0)
		return settings.time24;
	/* As the menu bar's clock: System Settings' choice (~/.config/g4linux/clock,
	 * "24-hour=yes"), 12-hour unless it says otherwise. Read once a minute at most. */
	static gint64 read_at;
	static gboolean h24;
	gint64 now = g_get_monotonic_time();
	if (read_at && now - read_at < 60 * G_USEC_PER_SEC)
		return h24;
	read_at = now;
	h24 = FALSE;
	g_autofree char *path = g_build_filename(g_get_user_config_dir(), "g4linux", "clock", NULL);
	g_autofree char *text = NULL;
	if (g_file_get_contents(path, &text, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
		for (char **l = lines; *l; l++) {
			g_strstrip(*l);
			if (g_str_has_prefix(*l, "24-hour="))
				h24 = !g_ascii_strcasecmp(*l + 8, "yes") || !strcmp(*l + 8, "1") || !g_ascii_strcasecmp(*l + 8, "true");
		}
	}
	return h24;
}
