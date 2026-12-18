/* SPDX-License-Identifier: GPL-2.0-or-later */
/* settings.c: ~/.config/g4linux/lock, read again whenever it changes.
 *
 *   display-sleep=10        minutes without use before the screen dims, then turns off (never: 0)
 *   screen-saver=0          minutes before the screen saver begins (0: none)
 *   require-password=0      seconds after the screen saver begins or the screen turns off
 *                           before the password is needed (never: don't lock by itself)
 *   lock-on-lid=no          lock when the lid closes
 *   saver=aurora            the screen saver: a program in /usr/libexec/g4linux/savers
 *                           (blank: none, the screen goes black)
 *   saver-on-battery=no     run it on battery too (otherwise blank, to save power)
 *   drift.speed=1           a saver's own settings: NAME.SETTING=value (SAVERS.md)
 *
 * Times may say their unit: 30s, 5m, 1h. On the live CD, where the person has no
 * password, the screen isn't locked by itself unless the file says so. */
#define _GNU_SOURCE
#include "lock.h"

#include <ctype.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

Settings settings;
static char path[600];
static struct timespec seen;
static bool existed;

static bool live_cd(void)
{
	char line[4096] = "";
	FILE *f = fopen("/proc/cmdline", "re");
	if (!f)
		return false;
	if (!fgets(line, sizeof line, f))
		line[0] = 0;
	fclose(f);
	for (char *w = strtok(line, " \t\n"); w; w = strtok(NULL, " \t\n"))
		if (!strcmp(w, "g4linux.live") || !strncmp(w, "g4linux.live=", 13))
			return true;
	return false;
}

/* "10", "30s", "5m", "1h", "never". unit: what a bare number counts (1 or 60). */
static bool duration(const char *v, int unit, int *out)
{
	if (!strcasecmp(v, "never") || !strcasecmp(v, "off") || !strcasecmp(v, "no")) {
		*out = -1;
		return true;
	}
	char *end;
	double d = strtod(v, &end);
	if (end == v || d < 0)
		return false;
	while (isspace((unsigned char)*end))
		end++;
	int k = unit;
	if (*end == 's' || *end == 'S')
		k = 1;
	else if (*end == 'm' || *end == 'M')
		k = 60;
	else if (*end == 'h' || *end == 'H')
		k = 3600;
	double s = d * k;
	*out = s > 7 * 86400 ? 7 * 86400 : (int)(s + .5);
	return true;
}

static bool yes(const char *v)
{
	return !strcasecmp(v, "yes") || !strcasecmp(v, "true") || !strcasecmp(v, "on") || !strcmp(v, "1");
}

static void find_path(void)
{
	if (path[0])
		return;
	const char *cfg = getenv("XDG_CONFIG_HOME");
	if (cfg && *cfg == '/') {
		snprintf(path, sizeof path, "%s/g4linux/lock", cfg);
		return;
	}
	const char *home = getenv("HOME");
	struct passwd *p = getpwuid(getuid());
	if (!home || !*home)
		home = p ? p->pw_dir : "/";
	snprintf(path, sizeof path, "%s/.config/g4linux/lock", home);
}

void settings_load(void)
{
	find_path();
	settings = (Settings){.display_sleep = 600, .screen_saver = 0, .require_password = live_cd() ? -1 : 0,
			      .lock_on_lid = false, .saver = "aurora", .saver_on_battery = false};
	struct stat st;
	existed = stat(path, &st) == 0;
	seen = existed ? st.st_mtim : (struct timespec){0};
	FILE *f = existed ? fopen(path, "re") : NULL;
	if (!f)
		return;
	char line[256];
	while (fgets(line, sizeof line, f)) {
		char *h = strchr(line, '#');
		if (h)
			*h = 0;
		char *eq = strchr(line, '=');
		if (!eq)
			continue;
		*eq = 0;
		char *k = line, *v = eq + 1;
		while (isspace((unsigned char)*k)) k++;
		while (isspace((unsigned char)*v)) v++;
		for (char *e = k + strlen(k); e > k && isspace((unsigned char)e[-1]);) *--e = 0;
		for (char *e = v + strlen(v); e > v && isspace((unsigned char)e[-1]);) *--e = 0;
		int n;
		if (!strcmp(k, "display-sleep") && duration(v, 60, &n))
			settings.display_sleep = n > 0 ? n : 0;
		else if (!strcmp(k, "screen-saver") && duration(v, 60, &n))
			settings.screen_saver = n > 0 ? n : 0;
		else if (!strcmp(k, "require-password") && duration(v, 1, &n))
			settings.require_password = n;
		else if (!strcmp(k, "lock-on-lid"))
			settings.lock_on_lid = yes(v);
		else if (!strcmp(k, "saver-on-battery"))
			settings.saver_on_battery = yes(v);
		else if (!strcmp(k, "saver") && *v && strlen(v) < sizeof settings.saver)
			snprintf(settings.saver, sizeof settings.saver, "%s", v);
	}
	fclose(f);
}

const char *settings_file(void)
{
	find_path();
	return path;
}

bool settings_changed(void)
{
	find_path();
	struct stat st;
	bool is = stat(path, &st) == 0;
	if (is == existed && (!is || (st.st_mtim.tv_sec == seen.tv_sec && st.st_mtim.tv_nsec == seen.tv_nsec)))
		return false;
	settings_load();
	say("settings: display sleep %ds, screen saver %ds (%s), password %ds after, lock on lid %s",
	    settings.display_sleep, settings.screen_saver, settings.saver, settings.require_password,
	    settings.lock_on_lid ? "yes" : "no");
	return true;
}
