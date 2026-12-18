/* SPDX-License-Identifier: GPL-2.0-or-later */
/* appearance.c: the Appearance settings (appearance.h), where the sun is, and the
 * theme they make. */
#include "appearance.h"
#include "apply.h"
#include "kv.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The Mac's accent colours, each as Light and Dark show it. */
const AccentColor accents[N_ACCENTS] = {
	{"blue", "Blue", 0x007aff, 0x0a84ff},
	{"purple", "Purple", 0x953d96, 0xa550a7},
	{"pink", "Pink", 0xf74f9e, 0xf74f9e},
	{"red", "Red", 0xe0383e, 0xff5257},
	{"orange", "Orange", 0xf7821b, 0xf7821b},
	{"yellow", "Yellow", 0xffc600, 0xffc600},
	{"green", "Green", 0x62ba46, 0x62ba46},
	{"graphite", "Graphite", 0x989898, 0x8c8c8c},
};

static int accent_named(const char *id, int fallback)
{
	for (int i = 0; id && i < N_ACCENTS; i++)
		if (!g_ascii_strcasecmp(id, accents[i].id))
			return i;
	return fallback;
}

static char *file_path(void)
{
	return g4_config_file("appearance");
}

void appearance_load(Appearance *a)
{
	g_autofree char *path = file_path();
	g_autoptr(KvFile) kv = kv_load(path, NULL);
	const char *m = kv_get(kv, "mode");
	a->mode = m && !g_ascii_strcasecmp(m, "dark") ? APPEAR_DARK : m && !g_ascii_strcasecmp(m, "auto") ? APPEAR_AUTO : APPEAR_LIGHT;
	a->accent = accent_named(kv_get(kv, "accent"), 0);
	const char *h = kv_get(kv, "highlight");
	a->highlight = !h || !g_ascii_strcasecmp(h, "accent") ? -1 : accent_named(h, -1);
}

gboolean appearance_save(const Appearance *a)
{
	g_autofree char *path = file_path();
	g_autoptr(KvFile) kv = kv_load(path, "# Light, Dark or Auto, and the accent: System Settings' General pane writes this.");
	kv_set(kv, "mode", a->mode == APPEAR_DARK ? "dark" : a->mode == APPEAR_AUTO ? "auto" : "light");
	kv_set(kv, "accent", accents[CLAMP(a->accent, 0, N_ACCENTS - 1)].id);
	kv_set(kv, "highlight", a->highlight < 0 ? "accent" : accents[a->highlight].id);
	return kv_save(kv);
}

/* ---- Where the sun is ---- */

/* "+DDMM" / "+DDMMSS" / "+DDDMM" / "+DDDMMSS" degrees (zone1970.tab's ISO 6709) */
static double degrees(const char *s, int dlen, int len)
{
	char buf[8];
	int sign = s[0] == '-' ? -1 : 1;
	double d = 0, m = 0, sec = 0;
	memcpy(buf, s + 1, dlen);
	buf[dlen] = 0;
	d = atoi(buf);
	memcpy(buf, s + 1 + dlen, 2);
	buf[2] = 0;
	m = atoi(buf);
	if (len > 1 + dlen + 2) {
		memcpy(buf, s + 1 + dlen + 2, 2);
		buf[2] = 0;
		sec = atoi(buf);
	}
	return sign * (d + m / 60 + sec / 3600);
}

static char *zone_now(void)
{
	const char *tz = g_getenv("TZ");
	if (tz && *tz) {
		if (*tz == ':')
			tz++;
		if (strchr(tz, '/'))
			return g_strdup(tz);
	}
	g_autofree char *tzfile = g4_system_path("/etc/timezone");
	char *s = NULL;
	if (g_file_get_contents(tzfile, &s, NULL, NULL) && *g_strstrip(s))
		return s;
	g_free(s);
	g_autofree char *lt = g4_system_path("/etc/localtime");
	g_autofree char *target = g_file_read_link(lt, NULL);
	const char *z = target ? strstr(target, "zoneinfo/") : NULL;
	return z ? g_strdup(z + 9) : NULL;
}

void sun_place(double *lat, double *lon, char **zone_name)
{
	/* Auckland, unless the time zone says otherwise */
	*lat = -36.8667;
	*lon = 174.7667;
	g_autofree char *zone = zone_now();
	if (zone_name)
		*zone_name = g_strdup(zone ? zone : "Pacific/Auckland");
	if (!zone)
		return;
	const char *tabs[] = {"/usr/share/zoneinfo/zone1970.tab", "/usr/share/zoneinfo/zone.tab"};
	for (gsize t = 0; t < G_N_ELEMENTS(tabs); t++) {
		g_autofree char *path = g4_system_path(tabs[t]);
		g_autofree char *data = NULL;
		if (!g_file_get_contents(path, &data, NULL, NULL))
			continue;
		gchar **lines = g_strsplit(data, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			if (lines[i][0] == '#')
				continue;
			gchar **f = g_strsplit(lines[i], "\t", 4);
			if (g_strv_length(f) >= 3 && !strcmp(f[2], zone)) {
				/* "-3652+17446": latitude then longitude */
				const char *c = f[1];
				const char *split = strpbrk(c + 1, "+-");
				if (split) {
					int la = split - c, lo = strlen(split);
					*lat = degrees(c, 2, la);
					*lon = degrees(split, 3, lo);
				}
				g_strfreev(f);
				g_strfreev(lines);
				return;
			}
			g_strfreev(f);
		}
		g_strfreev(lines);
	}
}

/* NOAA's simple sunrise equation: good to a minute or two, which is plenty here. */
gboolean sun_times(time_t t, int *rise, int *set, gboolean *always_up)
{
	double lat, lon;
	sun_place(&lat, &lon, NULL);
	struct tm lt;
	localtime_r(&t, &lt);
	double g = 2 * M_PI / 365.0 * (lt.tm_yday);   /* at about noon */
	double eqtime = 229.18 * (0.000075 + 0.001868 * cos(g) - 0.032077 * sin(g) - 0.014615 * cos(2 * g) - 0.040849 * sin(2 * g));
	double decl = 0.006918 - 0.399912 * cos(g) + 0.070257 * sin(g) - 0.006758 * cos(2 * g) + 0.000907 * sin(2 * g) -
		      0.002697 * cos(3 * g) + 0.00148 * sin(3 * g);
	double la = lat * M_PI / 180;
	double x = cos(90.833 * M_PI / 180) / (cos(la) * cos(decl)) - tan(la) * tan(decl);
	if (always_up)
		*always_up = x < -1;
	if (x > 1 || x < -1)
		return FALSE;
	double ha = acos(x) * 180 / M_PI;
	double offset = lt.tm_gmtoff / 60.0;     /* the zone's minutes ahead of UTC that day */
	double r = 720 - 4 * (lon + ha) - eqtime + offset;
	double s = 720 - 4 * (lon - ha) - eqtime + offset;
	*rise = ((int)lround(r) % 1440 + 1440) % 1440;
	*set = ((int)lround(s) % 1440 + 1440) % 1440;
	return TRUE;
}

gboolean appearance_is_dark(const Appearance *a, time_t now)
{
	if (a->mode != APPEAR_AUTO)
		return a->mode == APPEAR_DARK;
	int rise, set;
	gboolean up = TRUE;
	if (!sun_times(now, &rise, &set, &up))
		return !up;
	struct tm lt;
	localtime_r(&now, &lt);
	int m = lt.tm_hour * 60 + lt.tm_min;
	/* (where sunset comes after midnight in local time, rise > set: night is between) */
	return rise < set ? (m < rise || m >= set) : (m >= set && m < rise);
}

time_t appearance_next_change(const Appearance *a, time_t now)
{
	if (a->mode != APPEAR_AUTO)
		return 0;
	/* the next minute at which the answer changes, within two days */
	gboolean dark = appearance_is_dark(a, now);
	for (int d = 0; d < 3; d++) {
		time_t day = now + d * 86400;
		int rise, set;
		gboolean up;
		if (!sun_times(day, &rise, &set, &up))
			continue;
		struct tm lt;
		localtime_r(&day, &lt);
		int marks[2] = {rise, set};
		time_t best = 0;
		for (int k = 0; k < 2; k++) {
			struct tm m = lt;
			m.tm_hour = marks[k] / 60;
			m.tm_min = marks[k] % 60;
			m.tm_sec = 0;
			m.tm_isdst = -1;
			time_t at = mktime(&m);
			if (at > now && (!best || at < best) && appearance_is_dark(a, at + 30) != dark)
				best = at;
		}
		if (best)
			return best;
	}
	return 0;
}

/* ---- The theme ---- */

char *g4_theme_dir(void)
{
	const char *const *dirs = g_get_system_data_dirs();
	for (int i = 0; dirs[i]; i++) {
		char *d = g_build_filename(dirs[i], "themes", "G4", "gtk-3.0", NULL);
		char *base = g_build_filename(d, "base.css", NULL);
		gboolean ok = g_file_test(base, G_FILE_TEST_EXISTS);
		g_free(base);
		if (ok)
			return d;
		g_free(d);
	}
	return NULL;
}

static void hex(char out[8], unsigned rgb)
{
	g_snprintf(out, 8, "#%06x", rgb & 0xffffff);
}

/* The accent's and highlight's lines, for both the theme and the colours alone. */
static void accent_lines(GString *o, const Appearance *a, gboolean dark)
{
	const AccentColor *c = &accents[CLAMP(a->accent, 0, N_ACCENTS - 1)];
	char acc[8], hl[8];
	hex(acc, dark ? c->dark : c->light);
	g_string_append_printf(o, "@define-color g4_accent %s;\n", acc);
	if (a->highlight >= 0) {
		const AccentColor *h = &accents[a->highlight];
		hex(hl, dark ? h->dark : h->light);
		g_string_append_printf(o, "@define-color g4_highlight mix(%s, %s, %s);\n", hl, dark ? "#1e1e1e" : "#ffffff",
				       dark ? "0.55" : "0.7");
	}
}

char *appearance_colours_css(const Appearance *a, gboolean dark, const char *theme_dir)
{
	GString *o = g_string_new("/* g4-appearance: the colours alone, laid over the theme by libg4-appearance */\n");
	g_string_append_printf(o, "@import url(\"%s/colors-%s.css\");\n", theme_dir, dark ? "dark" : "light");
	accent_lines(o, a, dark);
	return g_string_free(o, FALSE);
}

char *appearance_css(const Appearance *a, gboolean dark, const char *theme_dir)
{
	const AccentColor *c = &accents[CLAMP(a->accent, 0, N_ACCENTS - 1)];
	GString *o = g_string_new(NULL);
	g_string_append_printf(o,
			       "/* Made by g4-settingsd from ~/.config/g4linux/appearance (System Settings, General): %s, "
			       "accent %s, highlight %s. Edits here are replaced. */\n",
			       dark ? "Dark" : "Light", c->name, a->highlight < 0 ? "as the accent" : accents[a->highlight].name);
	g_string_append_printf(o, "@import url(\"%s/colors-%s.css\");\n", theme_dir, dark ? "dark" : "light");
	g_string_append_printf(o, "@import url(\"%s/base.css\");\n", theme_dir);
	accent_lines(o, a, dark);
	return g_string_free(o, FALSE);
}
