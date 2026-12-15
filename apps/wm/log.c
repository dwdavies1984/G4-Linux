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
