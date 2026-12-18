/* SPDX-License-Identifier: GPL-2.0-or-later */
/* util.c: the settings, the log, and small things the rest share. */
#define _GNU_SOURCE
#include "dm.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

Conf conf;
bool log_echo;

#define LOG_MAX (512 * 1024)

/* ---- Settings ---- */

static void set(char *dst, size_t size, const char *v)
{
	snprintf(dst, size, "%s", v);
}
#define SET(field, v) set(field, sizeof field, v)

void conf_defaults(void)
{
	memset(&conf, 0, sizeof conf);
	SET(conf.cursor_theme, "macOS");
	SET(conf.x_server, "/usr/bin/X");
	SET(conf.display, ":0");
	conf.vt = 7;
	SET(conf.greeter, "/usr/bin/g4-login");
	SET(conf.greeter_user, "g4-greeter");
	SET(conf.session, "/usr/bin/g4-session");
	SET(conf.restart, "/sbin/reboot");
	SET(conf.shut_down, "/sbin/poweroff");
	SET(conf.sleep, "/usr/bin/loginctl");      /* (as the menu bar's Sleep: elogind) */
	SET(conf.sleep_arg, "suspend");
	SET(conf.log, "/var/log/g4-dm.log");
}

/* A program's path: absolute, and only letters, digits and / . _ - (it goes into a
 * shell's command line for the session). */
static bool plain_path(const char *v)
{
	if (v[0] != '/')
		return false;
	for (const char *p = v; *p; p++)
		if (!isalnum((unsigned char)*p) && !strchr("/._-+", *p))
			return false;
	return true;
}

static bool display_name(const char *v)
{
	if (v[0] != ':' || !isdigit((unsigned char)v[1]))
		return false;
	for (const char *p = v + 1; *p; p++)
		if (!isdigit((unsigned char)*p))
			return false;
	return strlen(v) < 8;
}

/* key=value lines; # starts a comment. Only root may write it: a file others can
 * change is ignored, as are values that don't make sense (each says so in the log). */
void conf_load(const char *path)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) {
		if (errno != ENOENT)
			say("settings: can't read %s: %s", path, strerror(errno));
		return;
	}
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022)) {
		say("settings: %s ignored: it must be root's, and only root may change it", path);
		close(fd);
		return;
	}
	FILE *f = fdopen(fd, "r");
	if (!f) {
		close(fd);
		return;
	}
	char line[1024];
	int n = 0;
	while (fgets(line, sizeof line, f)) {
		n++;
		char *s = line, *e;
		while (isspace((unsigned char)*s))
			s++;
		if (!*s || *s == '#')
			continue;
		char *eq = strchr(s, '=');
		if (!eq) {
			say("settings: line %d of %s has no '='", n, path);
			continue;
		}
		*eq = 0;
		char *v = eq + 1;
		for (e = eq; e > s && isspace((unsigned char)e[-1]); e--)
			e[-1] = 0;
		while (isspace((unsigned char)*v))
			v++;
		for (e = v + strlen(v); e > v && isspace((unsigned char)e[-1]); e--)
			e[-1] = 0;

		bool ok = true;
		if (!strcmp(s, "autologin")) {
			ok = !*v || valid_name(v);
			if (ok) SET(conf.autologin, v);
		} else if (!strcmp(s, "cursor-theme")) {
			ok = !strchr(v, '/') && strlen(v) < sizeof conf.cursor_theme;
			if (ok) SET(conf.cursor_theme, v);
		} else if (!strcmp(s, "sleep")) {
			/* A program and at most one plain word for it: "/usr/bin/loginctl suspend". */
			char *sp = strchr(v, ' ');
			const char *arg = "";
			if (sp) {
				*sp = 0;
				arg = sp + 1;
				while (*arg == ' ')
					arg++;
			}
			ok = plain_path(v) && strlen(v) < sizeof conf.sleep && strlen(arg) < sizeof conf.sleep_arg;
			for (const char *a = arg; ok && *a; a++)
				ok = isalnum((unsigned char)*a) || *a == '-';
			if (ok) {
				SET(conf.sleep, v);
				SET(conf.sleep_arg, arg);
			}
		} else if (!strcmp(s, "x-options")) {
			ok = strlen(v) < sizeof conf.x_options;
			if (ok) SET(conf.x_options, v);
		} else if (!strcmp(s, "display")) {
			ok = display_name(v);
			if (ok) SET(conf.display, v);
		} else if (!strcmp(s, "vt")) {
			char *end;
			long t = strtol(v, &end, 10);
			ok = *v && !*end && t >= 0 && t < 64;
			if (ok) conf.vt = (int)t;
		} else if (!strcmp(s, "greeter-user")) {
			ok = valid_name(v) && strcmp(v, "root");
			if (ok) SET(conf.greeter_user, v);
		} else {
			struct { const char *key; char *field; size_t size; } paths[] = {
				{"x-server", conf.x_server, sizeof conf.x_server},
				{"greeter", conf.greeter, sizeof conf.greeter},
				{"session", conf.session, sizeof conf.session},
				{"restart", conf.restart, sizeof conf.restart},
				{"shut-down", conf.shut_down, sizeof conf.shut_down},
				{"log", conf.log, sizeof conf.log},
			};
			size_t i;
			for (i = 0; i < sizeof paths / sizeof paths[0]; i++)
				if (!strcmp(s, paths[i].key))
					break;
			if (i == sizeof paths / sizeof paths[0]) {
				say("settings: unknown setting '%s' on line %d of %s", s, n, path);
				continue;
			}
			ok = plain_path(v) && strlen(v) < paths[i].size;
			if (ok)
				set(paths[i].field, paths[i].size, v);
		}
		if (!ok)
			say("settings: '%s' on line %d of %s isn't usable; kept the default", s, n, path);
	}
	fclose(f);
}

/* ---- The log ---- */

static int logfd = -1;

/* Kept to about half a megabyte: when it's bigger, it becomes .old and a new one starts. */
static void log_reopen(bool rotate)
{
	struct stat st;
	if (rotate && stat(conf.log, &st) == 0 && st.st_size > LOG_MAX) {
		char old[300];
		snprintf(old, sizeof old, "%s.old", conf.log);
		rename(conf.log, old);
	}
	int fd = open(conf.log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
	if (logfd >= 0)
		close(logfd);
	logfd = fd;
}

void log_open(void) { log_reopen(true); }
void log_rotate_if_big(void) { log_reopen(true); }
int log_fd(void) { return logfd; }

void say(const char *fmt, ...)
{
	char line[1200], text[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text, sizeof text, fmt, ap);
	va_end(ap);
	time_t t = time(NULL);
	struct tm tm;
	char when[32];
	strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", localtime_r(&t, &tm));
	int n = snprintf(line, sizeof line, "%s g4-dm[%d]: %s\n", when, (int)getpid(), text);
	if (n < 0)
		return;
	if ((size_t)n >= sizeof line)
		n = sizeof line - 1;
	if (logfd >= 0 && write(logfd, line, n) < 0) {
		/* nowhere else to say it */
	}
	if (log_echo && write(2, line, n) < 0) {
		/* (nor here) */
	}
}

/* ---- Small things ---- */

double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

void nap(int ms)
{
	struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}

bool random_bytes(unsigned char *buf, size_t len)
{
	size_t got = 0;
	while (got < len) {
		ssize_t n = getrandom(buf + got, len - got, 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		got += n;
	}
	return true;
}

/* One entry of an Xauthority file, as libXau writes it: for display DISPLAY on any
 * host (FamilyWild), the MIT-MAGIC-COOKIE-1 cookie. Its length, or 0 if it won't fit. */
size_t xauth_entry(unsigned char *out, size_t size, const char *display, const unsigned char *cookie)
{
	static const char proto[] = "MIT-MAGIC-COOKIE-1";
	char number[16];
	snprintf(number, sizeof number, "%s", display[0] == ':' ? display + 1 : display);
	number[strcspn(number, ".")] = 0;          /* ":0.0" is display 0 */
	struct { const void *data; size_t len; } parts[] = {
		{"", 0}, {number, strlen(number)}, {proto, sizeof proto - 1}, {cookie, COOKIE_LEN}};
	size_t at = 0;
	if (size < 2)
		return 0;
	out[at++] = 0xff;                          /* FamilyWild */
	out[at++] = 0xff;
	for (size_t i = 0; i < 4; i++) {
		if (at + 2 + parts[i].len > size)
			return 0;
		out[at++] = parts[i].len >> 8;
		out[at++] = parts[i].len & 0xff;
		memcpy(out + at, parts[i].data, parts[i].len);
		at += parts[i].len;
	}
	return at;
}

/* Write a whole file at once: a new one beside it, then renamed over it, so nothing
 * ever sees half of one. owner/group (uid_t)-1 to leave them as they come. */
bool write_file(const char *path, const void *data, size_t len, mode_t mode, uid_t owner, gid_t group)
{
	char tmp[600];
	unsigned char r[6];
	if (!random_bytes(r, sizeof r))
		return false;
	snprintf(tmp, sizeof tmp, "%s.%02x%02x%02x%02x%02x%02x", path, r[0], r[1], r[2], r[3], r[4], r[5]);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		return false;
	bool ok = true;
	if ((owner != (uid_t)-1 || group != (gid_t)-1) && fchown(fd, owner, group) != 0)
		ok = false;
	if (ok && fchmod(fd, mode) != 0)
		ok = false;
	const unsigned char *p = data;
	size_t done = 0;
	while (ok && done < len) {
		ssize_t n = write(fd, p + done, len - done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			ok = false;
		else
			done += n;
	}
	if (close(fd) != 0)
		ok = false;
	if (ok && rename(tmp, path) != 0)
		ok = false;
	if (!ok)
		unlink(tmp);
	return ok;
}

/* g4-dm keeps most signals blocked (it reads them from a signalfd) and ignores
 * SIGPIPE; a program it starts gets them all back as usual. */
void child_defaults(void)
{
	sigset_t none;
	sigemptyset(&none);
	for (int s = 1; s < NSIG; s++)
		if (s != SIGKILL && s != SIGSTOP)
			signal(s, SIG_DFL);
	sigprocmask(SIG_SETMASK, &none, NULL);
}

void plain_text(char *out, size_t size, const char *in)
{
	size_t k = 0;
	for (; *in && k + 1 < size; in++)
		out[k++] = (*in >= 0x20 && *in < 0x7f) ? *in : '?';
	out[k] = 0;
}

/* An account name: what useradd allows, and nothing a path could trip on. */
bool valid_name(const char *name)
{
	size_t n = strlen(name);
	if (n == 0 || n >= NAME_MAX_LEN || name[0] == '-' || name[0] == '.')
		return false;
	for (const char *p = name; *p; p++)
		if (!isalnum((unsigned char)*p) && !strchr("._-$", *p))
			return false;
	return true;
}

/* ---- Environments: arrays of "KEY=value", as execve takes ---- */

void env_set(char ***env, size_t *n, const char *key, const char *value)
{
	size_t k = strlen(key);
	char *item;
	if (asprintf(&item, "%s=%s", key, value) < 0)
		return;
	for (size_t i = 0; i < *n; i++)
		if (!strncmp((*env)[i], key, k) && (*env)[i][k] == '=') {
			free((*env)[i]);
			(*env)[i] = item;
			return;
		}
	char **grown = realloc(*env, (*n + 2) * sizeof *grown);
	if (!grown) {
		free(item);
		return;
	}
	*env = grown;
	(*env)[(*n)++] = item;
	(*env)[*n] = NULL;
}

const char *env_get(char **env, size_t n, const char *key)
{
	size_t k = strlen(key);
	for (size_t i = 0; i < n; i++)
		if (!strncmp(env[i], key, k) && env[i][k] == '=')
			return env[i] + k + 1;
	return NULL;
}

/* The language: LANG, LANGUAGE and LC_* from Gentoo's /etc/env.d/02locale, then
 * /etc/locale.conf where there is one. (PAM's pam_env usually gives the session the
 * same from /etc/profile.env; this is for the login window, and in case it doesn't.) */
void locale_from_files(char ***env, size_t *n)
{
	static const char *files[] = {"/etc/env.d/02locale", "/etc/locale.conf"};
	for (size_t i = 0; i < 2; i++) {
		FILE *f = fopen(files[i], "re");
		if (!f)
			continue;
		char line[256];
		while (fgets(line, sizeof line, f)) {
			char *s = line;
			while (isspace((unsigned char)*s))
				s++;
			if (!strncmp(s, "export ", 7))
				s += 7;
			char *eq = strchr(s, '=');
			if (!eq)
				continue;
			*eq = 0;
			if (strcmp(s, "LANG") && strcmp(s, "LANGUAGE") && strncmp(s, "LC_", 3))
				continue;
			char *v = eq + 1, *e;
			if (*v == '"' || *v == '\'') {
				char q = *v++;
				if ((e = strchr(v, q)))
					*e = 0;
			}
			v[strcspn(v, " \t\r\n#")] = 0;
			bool ok = *v != 0;
			for (e = v; *e; e++)
				if (!isalnum((unsigned char)*e) && !strchr("._-@:", *e))
					ok = false;
			for (e = s; *e; e++)
				if (!isupper((unsigned char)*e) && *e != '_')
					ok = false;
			if (ok)
				env_set(env, n, s, v);
		}
		fclose(f);
	}
}
