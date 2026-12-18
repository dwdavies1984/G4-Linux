/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The log: ~/.cache/g4-wm.log (or $XDG_CACHE_HOME's), a few lines a session at most
 * unless --debug asks for more. When it passes 256 KB it becomes g4-wm.log.1 (the one
 * before that goes) and a new one starts, so it never grows without end. */
#include "wm.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LOG_MAX (256 * 1024)

static char log_path[1024];
static FILE *log_file;
static long log_size;

void log_open(void)
{
	const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
	char dir[900];
	if (cache && cache[0] == '/')
		snprintf(dir, sizeof dir, "%s", cache);
	else if (home && home[0])
		snprintf(dir, sizeof dir, "%s/.cache", home);
	else
		return;
	mkdir(dir, 0700);           /* (fails harmlessly if it's there) */
	snprintf(log_path, sizeof log_path, "%s/g4-wm.log", dir);
	log_file = fopen(log_path, "a");
	if (!log_file)
		return;
	struct stat st;
	log_size = fstat(fileno(log_file), &st) == 0 ? st.st_size : 0;
	setvbuf(log_file, NULL, _IOLBF, 0);
}

static void rotate(void)
{
	char old[1100];
	fclose(log_file);
	snprintf(old, sizeof old, "%s.1", log_path);
	rename(log_path, old);
	log_file = fopen(log_path, "w");
	log_size = 0;
	if (log_file)
		setvbuf(log_file, NULL, _IOLBF, 0);
}

static void write_line(const char *fmt, va_list ap)
{
	char line[1024];
	int n = vsnprintf(line, sizeof line, fmt, ap);
	if (n < 0)
		return;
	if (debug_on)
		fprintf(stderr, "g4-wm: %s\n", line);
	if (!log_file)
		return;
	if (log_size > LOG_MAX)
		rotate();
	if (!log_file)
		return;
	char when[32];
	time_t t = time(NULL);
	struct tm tm;
	strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", localtime_r(&t, &tm));
	int w = fprintf(log_file, "%s [%d] %s\n", when, (int)getpid(), line);
	if (w > 0)
		log_size += w;
}

void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	write_line(fmt, ap);
	va_end(ap);
}

void debug(const char *fmt, ...)
{
	if (!debug_on)
		return;
	va_list ap;
	va_start(ap, fmt);
	write_line(fmt, ap);
	va_end(ap);
}

/* ---- The census: what wakes g4-wm ----
 * At rest g4-wm sleeps until X has something for it (no timers of its own). To see what
 * keeps waking it on a Mac at rest: SIGUSR1 starts counting what each wake-up was for
 * (each X event, by kind, by property or message, and by window; a timer; a signal), and a
 * second SIGUSR1 writes the counts to the log, most first, and stops.
 *   pkill -USR1 -x g4-wm; sleep 60; pkill -USR1 -x g4-wm; tail -30 ~/.cache/g4-wm.log */
#define CENSUS_MAX 64
static struct {
	int type;
	Atom what;
	Window win;
	unsigned long n;
} census[CENSUS_MAX];
static int ncensus;
static unsigned long census_wakes, census_timer, census_signal, census_more;
static struct timespec census_t0;
bool census_on;

void census_wake(int why)
{
	if (!census_on)
		return;
	census_wakes++;
	if (why == 1)
		census_timer++;
	else if (why == 2)
		census_signal++;
}

void census_event(XEvent *e)
{
	int type = e->type & 0x7f;
	Atom what = None;
	Window win = e->xany.window;
	switch (type) {
	case PropertyNotify:
		what = e->xproperty.atom;
		break;
	case ClientMessage:
		what = e->xclient.message_type;
		break;
	case ConfigureNotify:
		win = e->xconfigure.window;
		break;
	case MapNotify:
		win = e->xmap.window;
		break;
	case UnmapNotify:
		win = e->xunmap.window;
		break;
	case CreateNotify:
		win = e->xcreatewindow.window;
		break;
	case DestroyNotify:
		win = e->xdestroywindow.window;
		break;
	}
	for (int i = 0; i < ncensus; i++)
		if (census[i].type == type && census[i].what == what && census[i].win == win) {
			census[i].n++;
			return;
		}
	if (ncensus == CENSUS_MAX) {
		census_more++;
		return;
	}
	census[ncensus].type = type;
	census[ncensus].what = what;
	census[ncensus].win = win;
	census[ncensus++].n = 1;
}

static int by_count(const void *a, const void *b)
{
	unsigned long x = ((const typeof(census[0]) *)a)->n, y = ((const typeof(census[0]) *)b)->n;
	return x < y ? 1 : x > y ? -1 : 0;
}

void census_toggle(void)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (!census_on) {
		ncensus = 0;
		census_wakes = census_timer = census_signal = census_more = 0;
		census_t0 = now;
		census_on = true;
		say("census: counting what wakes g4-wm (SIGUSR1 again to see)");
		return;
	}
	census_on = false;
	double secs = (double)(now.tv_sec - census_t0.tv_sec) + (now.tv_nsec - census_t0.tv_nsec) / 1e9;
	say("census: %lu wake-ups in %.0f s (%.2f a second): %lu for a timer, %lu for a signal, the rest for X:",
	    census_wakes, secs, secs > 0 ? census_wakes / secs : 0, census_timer, census_signal);
	static const char *names[] = {[KeyPress] = "KeyPress", [KeyRelease] = "KeyRelease",
		[ButtonPress] = "ButtonPress", [ButtonRelease] = "ButtonRelease", [MotionNotify] = "MotionNotify",
		[EnterNotify] = "EnterNotify", [LeaveNotify] = "LeaveNotify", [FocusIn] = "FocusIn",
		[FocusOut] = "FocusOut", [Expose] = "Expose", [CreateNotify] = "CreateNotify",
		[DestroyNotify] = "DestroyNotify", [UnmapNotify] = "UnmapNotify", [MapNotify] = "MapNotify",
		[MapRequest] = "MapRequest", [ReparentNotify] = "ReparentNotify",
		[ConfigureNotify] = "ConfigureNotify", [ConfigureRequest] = "ConfigureRequest",
		[PropertyNotify] = "PropertyNotify", [SelectionClear] = "SelectionClear",
		[SelectionRequest] = "SelectionRequest", [ClientMessage] = "ClientMessage",
		[MappingNotify] = "MappingNotify"};
	qsort(census, (size_t)ncensus, sizeof census[0], by_count);
	for (int i = 0; i < ncensus; i++) {
		char kind[32], whose[160];
		const char *nm = census[i].type < (int)(sizeof names / sizeof names[0]) ? names[census[i].type] : NULL;
		if (nm)
			snprintf(kind, sizeof kind, "%s", nm);
		else
			snprintf(kind, sizeof kind, "event %d", census[i].type);
		char *an = census[i].what ? XGetAtomName(dpy, census[i].what) : NULL;
		Client *c = find_client(census[i].win);
		if (census[i].win == root)
			snprintf(whose, sizeof whose, "the root");
		else if (c)
			snprintf(whose, sizeof whose, "0x%lx (%s, \"%.60s\")", census[i].win, c->res_class ? c->res_class : "?",
				 c->name ? c->name : "");
		else
			snprintf(whose, sizeof whose, "0x%lx", census[i].win);
		say("census: %6lu  %s%s%s on %s", census[i].n, kind, an ? " " : "", an ? an : "", whose);
		if (an)
			XFree(an);
	}
	if (census_more)
		say("census: %lu more, of kinds past the first %d", census_more, CENSUS_MAX);
}
