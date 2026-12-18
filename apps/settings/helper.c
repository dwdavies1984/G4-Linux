/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-settings-helper: the few changes System Settings makes as root. Run only through
 * pkexec, which has asked polkit first (org.g4linux.settings.policy: one action for
 * each task, so each asks for what it should), and which says who asked (PKEXEC_UID).
 *
 *   timezone ZONE              /etc/timezone and /etc/localtime (as g4-setup --timezone)
 *   network-time on|off        chronyd at start-up and now, or neither
 *   set-time SECONDS           the clock, by hand (only while network time is off)
 *   date-time timezone ZONE | network-time on|off | set-time SECONDS
 *                              any of those three, under one action (org.g4linux.settings.date-time):
 *                              the Date & Time pane's lock, one administrator's password for the pane
 *   autologin on|off           /etc/g4linux/login.conf's autologin= (the one asking, or no one)
 *   real-name NAME             the full name of the account asking
 *   picture                    the picture of the account asking, for the login window:
 *                              a PNG on standard input -> /var/lib/g4linux/pictures/LOGIN.png
 *   picture-remove             and taking it away
 *   login-wallpaper            the wallpaper of the account asking, as the login window shows
 *                              it (g4-login --login-wallpaper makes it): a PNG on standard
 *                              input -> /var/lib/g4linux/login-wallpapers/LOGIN.png
 *   login-wallpaper-remove     and taking it away
 *   brightness DEVICE LEVEL    /sys/class/backlight/DEVICE/brightness (where elogind can't)
 *   keyboard LAYOUT            the login screen's and console's keyboard (g4-setup --keyboard)
 *   auto-update on|off         /etc/g4linux/update.conf's AUTO_UPDATE= (Software Update keeps the
 *                              Mac up to date by itself: /etc/cron.daily/g4-auto-update reads it)
 *   wifi-password NAME         a Wi-Fi network's password as iwd keeps it, to standard output,
 *                              for Passwords' Show (an administrator's password asked each time)
 *   printer-add NAME URI MODEL a printer, through CUPS's lpadmin: MODEL "everywhere" (a driverless
 *                              printer, which CUPS asks what it can do) or a driver CUPS has; not shared,
 *                              and the paper size in /etc/papersize its default
 *   printer-remove NAME        and taking it away
 *   printer-pause NAME         a printer paused (cupsdisable), or
 *   printer-resume NAME        printing again (cupsenable)
 *   paper-size SIZE            /etc/papersize (a4, letter, legal, a5, a3, b5, tabloid), and each printer's
 *                              default paper
 *
 * Plain C and libc: nothing a caller's environment can reach (it's cleared; pkexec
 * clears it too). Every argument is checked strictly before anything is done; other
 * programs are started with an argument list, never a shell; files are written whole
 * beside the old one and renamed over it. A user can change only their own picture,
 * name and automatic login, whatever they pass. Exit status 0 when done; otherwise a
 * message on standard error, for System Settings to show. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/rtc.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Where it acts: a test build (make test-helper) puts a directory of its own in front. */
#ifndef ROOT
#define ROOT ""
#endif
#define ZONEINFO "/usr/share/zoneinfo"
#define LOGIN_CONF ROOT "/etc/g4linux/login.conf"
#define UPDATE_CONF ROOT "/etc/g4linux/update.conf"
#define PICTURES ROOT "/var/lib/g4linux/pictures"
#define LOGIN_WALLPAPERS ROOT "/var/lib/g4linux/login-wallpapers"
#define BACKLIGHT ROOT "/sys/class/backlight"
#define IWD_DIR ROOT "/var/lib/iwd"
/* Ordinary accounts' uids, as /etc/login.defs has them (the forge VM's tests start lower). */
#ifndef FIRST_UID
#define FIRST_UID 1000
#endif

/* The programs it runs (a test build gives stand-ins that note what they were asked). */
#ifndef G4_SETUP
#define G4_SETUP "/usr/libexec/g4linux/g4-setup"
#endif
#ifndef USERMOD
#define USERMOD "/usr/sbin/usermod"
#endif
#ifndef RC_SERVICE
#define RC_SERVICE "/sbin/rc-service"
#endif
#ifndef RC_UPDATE
#define RC_UPDATE "/sbin/rc-update"
#endif
#ifndef LPADMIN
#define LPADMIN "/usr/sbin/lpadmin"
#endif
#ifndef CUPSENABLE
#define CUPSENABLE "/usr/sbin/cupsenable"
#endif
#ifndef CUPSDISABLE
#define CUPSDISABLE "/usr/sbin/cupsdisable"
#endif
#define PAPERSIZE ROOT "/etc/papersize"
#define PRINTERS_CONF ROOT "/etc/cups/printers.conf"

static __attribute__((noreturn, format(printf, 1, 2))) void fail(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("g4-settings-helper: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(1);
}

static __attribute__((noreturn)) void usage(void)
{
	fputs("usage: pkexec g4-settings-helper timezone ZONE | network-time on|off | set-time SECONDS |\n"
	      "         autologin on|off | real-name NAME | picture < PNG | picture-remove |\n"
	      "         login-wallpaper < PNG | login-wallpaper-remove |\n"
	      "         brightness DEVICE LEVEL | keyboard LAYOUT | auto-update on|off |\n"
	      "         wifi-password NAME |\n"
	      "         date-time timezone ZONE | date-time network-time on|off | date-time set-time SECONDS |\n"
	      "         printer-add NAME URI MODEL | printer-remove NAME |\n"
	      "         printer-pause NAME | printer-resume NAME | paper-size SIZE\n", stderr);
	exit(2);
}

/* ---- Who asked ---- */

static struct passwd caller;

/* The account pkexec says asked. */
static void find_caller(void)
{
	const char *s = getenv("PKEXEC_UID");
	char *end;
	errno = 0;
	unsigned long uid = s && *s ? strtoul(s, &end, 10) : 0;
	if (!s || !*s || *end || errno)
		fail("run this through pkexec (System Settings does)");
	struct passwd *p = getpwuid((uid_t)uid);
	if (!p)
		fail("no account has uid %lu", uid);
	caller = *p;
	caller.pw_name = strdup(p->pw_name);
	caller.pw_gecos = strdup(p->pw_gecos ? p->pw_gecos : "");
	if (!caller.pw_name || !caller.pw_gecos)
		fail("out of memory");
}

static bool ordinary_account(void)
{
	return caller.pw_uid >= FIRST_UID && caller.pw_uid < 60000;
}

/* A login name as g4-dm takes them: a letter or _, then letters, digits, _ and -. */
static bool valid_login(const char *n)
{
	size_t len = strlen(n);
	if (!len || len > 32 || !(islower((unsigned char)n[0]) || n[0] == '_'))
		return false;
	for (const char *c = n; *c; c++)
		if (!islower((unsigned char)*c) && !isdigit((unsigned char)*c) && *c != '_' && *c != '-')
			return false;
	return true;
}

/* ---- Files ---- */

/* The directory must be root's, not writable by anyone else, and not a link. */
static void check_dir(const char *dir)
{
	struct stat st;
	if (lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022))
		fail("%s isn't a directory only root can change", dir);
}

static void make_dir(const char *dir, mode_t mode)
{
	if (mkdir(dir, mode) && errno != EEXIST)
		fail("can't make %s: %s", dir, strerror(errno));
	check_dir(dir);
}

/* path, written whole: a new file beside it, then renamed over it. */
static void write_file(const char *path, const void *data, size_t len, mode_t mode)
{
	char tmp[PATH_MAX];
	if (snprintf(tmp, sizeof tmp, "%s.new-%d", path, (int)getpid()) >= (int)sizeof tmp)
		fail("%s: name too long", path);
	unlink(tmp);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
	if (fd < 0)
		fail("can't write %s: %s", path, strerror(errno));
	const char *p = data;
	while (len) {
		ssize_t n = write(fd, p, len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			unlink(tmp);
			fail("can't write %s: %s", path, strerror(errno));
		}
		p += n;
		len -= (size_t)n;
	}
	if (fchown(fd, 0, 0) || fchmod(fd, mode) || fsync(fd) || close(fd) || rename(tmp, path)) {
		unlink(tmp);
		fail("can't write %s: %s", path, strerror(errno));
	}
}

/* A whole small file (at most max bytes), or NULL if there's none. */
static char *read_file(const char *path, size_t max, size_t *len)
{
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		if (errno == ENOENT)
			return NULL;
		fail("can't read %s: %s", path, strerror(errno));
	}
	struct stat st;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || (size_t)st.st_size > max)
		fail("%s isn't a file System Settings can change", path);
	char *buf = calloc(1, (size_t)st.st_size + 1);
	if (!buf)
		fail("out of memory");
	size_t got = 0;
	while (got < (size_t)st.st_size) {
		ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		got += (size_t)n;
	}
	close(fd);
	if (len)
		*len = got;
	return buf;
}

/* ---- Other programs: an argument list, a clean environment, and their exit status ---- */

static int run(const char *const argv[])
{
	pid_t pid = fork();
	if (pid < 0)
		fail("can't start %s: %s", argv[0], strerror(errno));
	if (pid == 0) {
		char *envp[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL=C", NULL};
		/* Their messages go where ours do (System Settings shows them). */
		dup2(2, 1);
		execve(argv[0], (char *const *)argv, envp);
		fprintf(stderr, "g4-settings-helper: can't run %s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	int status;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			fail("lost %s: %s", argv[0], strerror(errno));
	return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

/* ---- timezone ---- */

static void set_timezone(const char *zone)
{
	/* Letters, digits, _ + - in up to three parts, as the zones are named. */
	size_t len = strlen(zone);
	if (!len || len > 64 || zone[0] == '/' || zone[len - 1] == '/' || strstr(zone, "//"))
		fail("not a time zone: %s", zone);
	for (const char *c = zone; *c; c++)
		if (!isalnum((unsigned char)*c) && !strchr("/_+-", *c))
			fail("not a time zone: %s", zone);
	int parts = 1;
	for (const char *c = zone; *c; c++)
		if (*c == '/') {
			parts++;
			if (c[1] == '.' || c[1] == '-')
				fail("not a time zone: %s", zone);
		}
	if (parts > 3 || zone[0] == '.' || zone[0] == '-' || !strncmp(zone, "posix/", 6) || !strncmp(zone, "right/", 6))
		fail("not a time zone: %s", zone);
	/* A zone file that's really in the zone files, and is one. */
	char path[PATH_MAX], real[PATH_MAX];
	snprintf(path, sizeof path, ZONEINFO "/%s", zone);
	if (!realpath(path, real) || strncmp(real, ZONEINFO "/", strlen(ZONEINFO) + 1))
		fail("no such time zone: %s", zone);
	size_t n;
	char *head = read_file(real, 4 << 20, &n);
	if (!head || n < 4 || memcmp(head, "TZif", 4))
		fail("%s isn't a time zone file", zone);
	free(head);
	check_dir(ROOT "/etc");
	char line[80];
	snprintf(line, sizeof line, "%s\n", zone);
	write_file(ROOT "/etc/timezone", line, strlen(line), 0644);
	/* /etc/localtime: a link into the zone files, replaced in one step. */
	char target[PATH_MAX], tmp[PATH_MAX];
	snprintf(target, sizeof target, "../usr/share/zoneinfo/%s", zone);
	snprintf(tmp, sizeof tmp, ROOT "/etc/.localtime.new-%d", (int)getpid());
	unlink(tmp);
	if (symlink(target, tmp) || rename(tmp, ROOT "/etc/localtime")) {
		unlink(tmp);
		fail("can't set /etc/localtime: %s", strerror(errno));
	}
}

/* ---- network-time ---- */

static bool exists(const char *path)
{
	struct stat st;
	return lstat(path, &st) == 0;
}

static void network_time(bool on)
{
	if (!exists(ROOT "/etc/init.d/chronyd"))
		fail("chrony isn't installed");
	if (on) {
		const char *add[] = {RC_UPDATE, "add", "chronyd", "default", NULL};
		const char *start[] = {RC_SERVICE, "chronyd", "start", NULL};
		if (!exists(ROOT "/etc/runlevels/default/chronyd") && run(add))
			fail("couldn't start chrony at start-up");
		if (!exists("/run/openrc/started/chronyd") && run(start))
			fail("chrony didn't start");
	} else {
		const char *stop[] = {RC_SERVICE, "chronyd", "stop", NULL};
		const char *del[] = {RC_UPDATE, "del", "chronyd", "default", NULL};
		if (exists("/run/openrc/started/chronyd") && run(stop))
			fail("chrony didn't stop");
		if (exists(ROOT "/etc/runlevels/default/chronyd") && run(del))
			fail("couldn't keep chrony from starting");
	}
}

/* ---- set-time ---- */

static void set_time(const char *s)
{
	size_t len = strlen(s);
	if (len < 9 || len > 11)
		fail("not a time: %s", s);
	for (const char *c = s; *c; c++)
		if (!isdigit((unsigned char)*c))
			fail("not a time: %s", s);
	long long t = strtoll(s, NULL, 10);
	/* 2020 to 2100. */
	if (t < 1577836800LL || t >= 4102444800LL)
		fail("that date can't be right");
	if (exists("/run/openrc/started/chronyd"))
		fail("turn off \"Set the date and time automatically\" first: chrony keeps the clock");
	if (*ROOT) {
		/* A test build: say what it would set, and leave the real clock alone. */
		char note[32];
		int nl = snprintf(note, sizeof note, "%lld\n", t);
		write_file(ROOT "/set-time", note, (size_t)nl, 0644);
		return;
	}
	struct timespec ts = {.tv_sec = (time_t)t};
	if (clock_settime(CLOCK_REALTIME, &ts))
		fail("can't set the clock: %s", strerror(errno));
	/* The Mac's own clock (in UTC, as G4 Linux keeps it), for the next start-up. */
	int fd = open("/dev/rtc0", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		fd = open("/dev/rtc", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		struct tm tm;
		time_t tt = (time_t)t;
		gmtime_r(&tt, &tm);
		struct rtc_time r = {.tm_sec = tm.tm_sec, .tm_min = tm.tm_min, .tm_hour = tm.tm_hour, .tm_mday = tm.tm_mday,
				     .tm_mon = tm.tm_mon, .tm_year = tm.tm_year, .tm_wday = tm.tm_wday, .tm_yday = tm.tm_yday};
		if (ioctl(fd, RTC_SET_TIME, &r))
			fprintf(stderr, "g4-settings-helper: (the Mac's own clock wasn't set: %s)\n", strerror(errno));
		close(fd);
	}
}

/* ---- autologin ---- */

/* login.conf with autologin= set: the line replaced where it is, the rest kept. */
static void autologin(bool on)
{
	if (on && (!ordinary_account() || !valid_login(caller.pw_name)))
		fail("%s can't log in automatically", caller.pw_name);
	check_dir(ROOT "/etc");
	make_dir(ROOT "/etc/g4linux", 0755);
	size_t len = 0;
	char *text = read_file(LOGIN_CONF, 64 * 1024, &len);
	size_t cap = len + 128;
	char *out = malloc(cap), *o = out;
	if (!out)
		fail("out of memory");
	bool done = false;
	char value[64];
	snprintf(value, sizeof value, "autologin=%s\n", on ? caller.pw_name : "");
	for (char *line = text, *next; line && *line; line = next) {
		next = strchr(line, '\n');
		size_t l = next ? (size_t)(next - line) + 1 : strlen(line);
		if (next)
			next++;
		/* "autologin=", with any spaces around the key. */
		const char *k = line;
		while (k < line + l && (*k == ' ' || *k == '\t'))
			k++;
		bool is_key = false;
		if ((size_t)(line + l - k) > 9 && !strncmp(k, "autologin", 9)) {
			const char *after = k + 9;
			while (after < line + l && (*after == ' ' || *after == '\t'))
				after++;
			is_key = after < line + l && *after == '=';
		}
		if (is_key) {
			if (!done) {
				memcpy(o, value, strlen(value));
				o += strlen(value);
				done = true;
			}
			continue;      /* (a second one: gone) */
		}
		memcpy(o, line, l);
		o += l;
		if (!next && l && line[l - 1] != '\n')
			*o++ = '\n';
	}
	if (!done) {
		memcpy(o, value, strlen(value));
		o += strlen(value);
	}
	write_file(LOGIN_CONF, out, (size_t)(o - out), 0644);
	free(text);
	free(out);
}

/* ---- auto-update ---- */

/* update.conf with AUTO_UPDATE= set (yes or no): its line replaced where it is, every
 * other line (REPO=, BASE=: g4-update's own) kept as it was. */
static void auto_update(bool on)
{
	check_dir(ROOT "/etc");
	make_dir(ROOT "/etc/g4linux", 0755);
	size_t len = 0;
	char *text = read_file(UPDATE_CONF, 64 * 1024, &len);
	const char *value = on ? "AUTO_UPDATE=yes\n" : "AUTO_UPDATE=no\n";
	size_t cap = len + strlen(value) + 2;
	char *out = malloc(cap), *o = out;
	if (!out)
		fail("out of memory");
	bool done = false;
	for (char *line = text, *next; line && *line; line = next) {
		next = strchr(line, '\n');
		size_t l = next ? (size_t)(next - line) + 1 : strlen(line);
		if (next)
			next++;
		const char *k = line;
		while (k < line + l && (*k == ' ' || *k == '\t'))
			k++;
		if ((size_t)(line + l - k) > 12 && !strncmp(k, "AUTO_UPDATE=", 12)) {
			if (!done) {
				memcpy(o, value, strlen(value));
				o += strlen(value);
				done = true;
			}
			continue;      /* (a second one: gone) */
		}
		memcpy(o, line, l);
		o += l;
		if (!next && l && line[l - 1] != '\n')
			*o++ = '\n';
	}
	if (!done) {
		memcpy(o, value, strlen(value));
		o += strlen(value);
	}
	write_file(UPDATE_CONF, out, (size_t)(o - out), 0644);
	free(text);
	free(out);
}

/* ---- real-name ---- */

/* UTF-8 that is well formed: no overlong forms, no surrogates, nothing past U+10FFFF. */
static bool utf8_ok(const unsigned char *s)
{
	while (*s) {
		unsigned c = *s;
		int n = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
		if (n < 0 || (n == 1 && c < 0xc2))
			return false;
		unsigned long cp = n ? c & (0x3f >> n) : c;
		for (int i = 1; i <= n; i++) {
			if ((s[i] & 0xc0) != 0x80)
				return false;
			cp = cp << 6 | (s[i] & 0x3f);
		}
		if ((n == 2 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (n == 3 && (cp < 0x10000 || cp > 0x10ffff)))
			return false;
		s += n + 1;
	}
	return true;
}

static void real_name(const char *name)
{
	size_t len = strlen(name);
	if (!ordinary_account() || !valid_login(caller.pw_name))
		fail("this account's name can't be changed here");
	if (!len || len > 64 || !utf8_ok((const unsigned char *)name) || name[0] == ' ' || name[len - 1] == ' ')
		fail("that name can't be used");
	for (const unsigned char *c = (const unsigned char *)name; *c; c++)
		if (*c < 0x20 || *c == 0x7f || strchr(":,=\\", *c))
			fail("a name can't have : , = or \\ in it");
	/* The rest of the GECOS field (after the first comma) stays as it was. */
	const char *rest = strchr(caller.pw_gecos, ',');
	char gecos[512];
	if (snprintf(gecos, sizeof gecos, "%s%s", name, rest ? rest : "") >= (int)sizeof gecos || strpbrk(gecos, ":\n"))
		fail("that name can't be used");
	const char *argv[] = {USERMOD, "-c", gecos, "--", caller.pw_name, NULL};
	if (run(argv))
		fail("usermod didn't change the name");
}

/* ---- picture ---- */

static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* A PNG, and only that: the signature, an IHDR of a sensible size first, whole chunks
 * with plain names, IEND last, nothing after it. (The login window reads it as its
 * own unprivileged account, not as root: this keeps out anything that isn't a picture.) */
static void check_png(const unsigned char *d, size_t n)
{
	static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
	if (n < 8 + 25 + 12 || memcmp(d, sig, 8))
		fail("the picture isn't a PNG");
	size_t at = 8;
	bool first = true, end = false;
	while (at < n) {
		if (end || n - at < 12)
			fail("the picture isn't a whole PNG");
		uint32_t len = be32(d + at);
		const unsigned char *type = d + at + 4;
		if (len > n - at - 12)
			fail("the picture isn't a whole PNG");
		for (int i = 0; i < 4; i++)
			if (!isalpha(type[i]))
				fail("the picture isn't a PNG");
		if (first) {
			if (memcmp(type, "IHDR", 4) || len != 13)
				fail("the picture isn't a PNG");
			uint32_t w = be32(d + at + 8), h = be32(d + at + 12);
			if (!w || !h || w > 1024 || h > 1024)
				fail("the picture is too big (1024 x 1024 at most)");
			first = false;
		}
		end = !memcmp(type, "IEND", 4);
		at += 12 + len;
	}
	if (!end)
		fail("the picture isn't a whole PNG");
}

/* A checked PNG from standard input, 1 MB at most. */
static unsigned char *png_from_stdin(size_t *len)
{
	size_t cap = 1 << 20, n = 0;
	unsigned char *buf = malloc(cap + 1);
	if (!buf)
		fail("out of memory");
	for (;;) {
		ssize_t r = read(0, buf + n, cap + 1 - n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			fail("can't read the picture: %s", strerror(errno));
		if (r == 0)
			break;
		n += (size_t)r;
		if (n > cap)
			fail("the picture is too big (1 MB at most)");
	}
	check_png(buf, n);
	*len = n;
	return buf;
}

/* A PNG for the login window, kept as DIR/LOGIN.png (the account asking). */
static void keep_png(const char *dir)
{
	size_t n;
	unsigned char *buf = png_from_stdin(&n);
	make_dir(ROOT "/var/lib/g4linux", 0755);
	make_dir(dir, 0755);
	char path[PATH_MAX];
	snprintf(path, sizeof path, "%s/%s.png", dir, caller.pw_name);
	write_file(path, buf, n, 0644);
	free(buf);
}

static void picture(void)
{
	if (!ordinary_account() || !valid_login(caller.pw_name))
		fail("this account can't have a picture at the login window");
	keep_png(PICTURES);
}

static void picture_remove(void)
{
	if (!valid_login(caller.pw_name))
		fail("no such picture");
	char path[PATH_MAX];
	snprintf(path, sizeof path, PICTURES "/%s.png", caller.pw_name);
	if (unlink(path) && errno != ENOENT)
		fail("can't remove the picture: %s", strerror(errno));
}

/* ---- login-wallpaper: as the picture ---- */

static void login_wallpaper(void)
{
	if (!ordinary_account() || !valid_login(caller.pw_name))
		fail("this account can't have a wallpaper at the login window");
	keep_png(LOGIN_WALLPAPERS);
}

static void login_wallpaper_remove(void)
{
	if (!valid_login(caller.pw_name))
		fail("no such wallpaper");
	char path[PATH_MAX];
	snprintf(path, sizeof path, LOGIN_WALLPAPERS "/%s.png", caller.pw_name);
	if (unlink(path) && errno != ENOENT)
		fail("can't remove the wallpaper: %s", strerror(errno));
}

/* ---- brightness ---- */

static void brightness(const char *dev, const char *level)
{
	size_t len = strlen(dev);
	if (!len || len > 64 || dev[0] == '.')
		fail("no such backlight: %s", dev);
	for (const char *c = dev; *c; c++)
		if (!isalnum((unsigned char)*c) && !strchr("_.:-", *c))
			fail("no such backlight: %s", dev);
	size_t ll = strlen(level);
	if (!ll || ll > 6)
		fail("not a brightness: %s", level);
	for (const char *c = level; *c; c++)
		if (!isdigit((unsigned char)*c))
			fail("not a brightness: %s", level);
	char path[PATH_MAX];
	snprintf(path, sizeof path, BACKLIGHT "/%s/max_brightness", dev);
	FILE *f = fopen(path, "re");
	long max = -1;
	if (!f || fscanf(f, "%ld", &max) != 1 || max < 1)
		fail("no such backlight: %s", dev);
	fclose(f);
	long v = strtol(level, NULL, 10);
	if (v > max)
		fail("%s goes up to %ld", dev, max);
	snprintf(path, sizeof path, BACKLIGHT "/%s/brightness", dev);
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	char s[16];
	int sl = snprintf(s, sizeof s, "%ld\n", v);
	if (fd < 0 || write(fd, s, (size_t)sl) != sl)
		fail("can't set the brightness: %s", strerror(errno));
	close(fd);
}

/* ---- keyboard ---- */

static void keyboard(const char *layout)
{
	/* g4-setup's own list, and nothing else. */
	static const char *known[] = {"nz-mac", "gb-mac", "gb", "us-mac", "us", "de-mac", "fr-mac", "es-mac", "it-mac"};
	bool ok = false;
	for (size_t i = 0; i < sizeof known / sizeof *known; i++)
		ok |= !strcmp(layout, known[i]);
	if (!ok)
		fail("not a keyboard G4 Linux knows: %s", layout);
	const char *argv[] = {G4_SETUP, "--keyboard", layout, NULL};
	if (run(argv))
		fail("g4-setup didn't change the keyboard");
}

/* A Wi-Fi network's password, as iwd keeps it: /var/lib/iwd/NAME.psk, root's alone.
 * The file is named for the network where its name is only letters, digits, spaces, _ and
 * -; otherwise "=" and the name's bytes in hex (iwd's rule). Only [Security]'s Passphrase
 * is read, and it goes to standard output, nowhere else. */
static void wifi_password(const char *name)
{
	size_t n = strlen(name);
	if (n == 0 || n > 32)
		fail("that isn't a Wi-Fi network's name");
	bool plain = true;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)name[i];
		if (!(isascii(c) && (isalnum(c) || c == ' ' || c == '_' || c == '-')))
			plain = false;
	}
	char file[80], path[PATH_MAX];
	if (plain) {
		snprintf(file, sizeof file, "%s", name);
	} else {
		file[0] = '=';
		for (size_t i = 0; i < n; i++)
			snprintf(file + 1 + 2 * i, 3, "%02x", (unsigned char)name[i]);
	}
	snprintf(path, sizeof path, IWD_DIR "/%s.psk", file);
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	FILE *f = fd >= 0 ? fdopen(fd, "r") : NULL;
	if (!f)
		fail("no password is kept for that network");
	char line[600];
	bool security = false, found = false;
	while (!found && fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[')
			security = !strcmp(line, "[Security]");
		else if (security && !strncmp(line, "Passphrase=", 11)) {
			printf("%s\n", line + 11);
			found = true;
		}
	}
	explicit_bzero(line, sizeof line);
	fclose(f);
	if (!found)
		fail("iwd keeps only a key for that network, not its password");
}

/* ---- Printers (CUPS) ---- */

/* A queue's name as System Settings makes them: a letter or digit, then letters, digits, - and _. */
static void check_printer(const char *name)
{
	size_t len = strlen(name);
	if (!len || len > 64 || !isalnum((unsigned char)name[0]))
		fail("not a printer's name: %s", name);
	for (const char *c = name; *c; c++)
		if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_')
			fail("not a printer's name: %s", name);
}

/* What a printer is reached by: a scheme CUPS has a backend for, then printable characters, no spaces or
 * quotes. (The scheme comes first, so nothing here reads as one of lpadmin's options.) */
static void check_uri(const char *uri)
{
	static const char *const schemes[] = {"ipp://", "ipps://", "dnssd://", "usb://", "socket://", "lpd://", NULL};
	bool known = false;
	for (int i = 0; schemes[i]; i++)
		known |= !strncmp(uri, schemes[i], strlen(schemes[i]));
	size_t len = strlen(uri);
	if (!known || len > 1024)
		fail("not a printer's address: %s", uri);
	for (const char *c = uri; *c; c++)
		if ((unsigned char)*c <= ' ' || (unsigned char)*c >= 127 || strchr("\"'\\`<>", *c))
			fail("not a printer's address: %s", uri);
}

/* "everywhere", or a driver's name as CUPS lists them (lpinfo -m): letters, digits and . _ - / : + */
static void check_model(const char *model)
{
	size_t len = strlen(model);
	if (!len || len > 256 || !isalnum((unsigned char)model[0]))
		fail("not a printer driver: %s", model);
	for (const char *c = model; *c; c++)
		if (!isalnum((unsigned char)*c) && !strchr("._-/:+", *c))
			fail("not a printer driver: %s", model);
	if (strstr(model, ".."))
		fail("not a printer driver: %s", model);
}

static const char *const paper_sizes[][2] = {
	{"a4", "A4"}, {"letter", "Letter"}, {"legal", "Legal"}, {"a5", "A5"}, {"a3", "A3"}, {"b5", "B5"},
	{"tabloid", "Tabloid"},
};

/* The paper in /etc/papersize, as CUPS's PageSize names it (A4 when there's none). */
static const char *page_size(void)
{
	char *text = read_file(PAPERSIZE, 64, NULL);
	const char *out = "A4";
	if (text) {
		text[strcspn(text, " \t\r\n")] = '\0';
		for (size_t i = 0; i < sizeof paper_sizes / sizeof *paper_sizes; i++)
			if (!strcasecmp(text, paper_sizes[i][0]))
				out = paper_sizes[i][1];
		free(text);
	}
	return out;
}

static void printer_add(const char *name, const char *uri, const char *model)
{
	check_printer(name);
	check_uri(uri);
	check_model(model);
	char paper[32];
	snprintf(paper, sizeof paper, "PageSize=%s", page_size());
	const char *argv[] = {LPADMIN, "-p", name, "-E", "-v", uri, "-m", model, "-o", "printer-is-shared=false", NULL};
	if (run(argv) != 0)
		fail("CUPS couldn't add the printer: is it switched on, and on this network?");
	/* The paper, once the printer's PPD is made (with -m in the same command, lpadmin sets it before
	 * there's a PPD to set it in, and the printer's own default, often Letter, stays). A printer
	 * without this paper keeps its own. */
	const char *paper_argv[] = {LPADMIN, "-p", name, "-o", paper, NULL};
	run(paper_argv);
}

static void printer_remove(const char *name)
{
	check_printer(name);
	const char *argv[] = {LPADMIN, "-x", name, NULL};
	if (run(argv) != 0)
		fail("CUPS couldn't delete the printer");
}

static void printer_pause(const char *name, bool pause)
{
	check_printer(name);
	const char *argv[] = {pause ? CUPSDISABLE : CUPSENABLE, name, NULL};
	if (run(argv) != 0)
		fail("CUPS couldn't %s the printer", pause ? "pause" : "resume");
}

static void paper_size(const char *size)
{
	const char *ppd = NULL;
	for (size_t i = 0; i < sizeof paper_sizes / sizeof *paper_sizes; i++)
		if (!strcmp(size, paper_sizes[i][0]))
			ppd = paper_sizes[i][1];
	if (!ppd)
		fail("not a paper size: %s", size);
	char line[32];
	int n = snprintf(line, sizeof line, "%s\n", size);
	write_file(PAPERSIZE, line, (size_t)n, 0644);
	/* Each printer's default too: the names in CUPS's printers.conf, <Printer NAME> and
	 * <DefaultPrinter NAME>. (A printer without this paper keeps its own.) */
	char *conf = read_file(PRINTERS_CONF, 1 << 20, NULL);
	if (!conf)
		return;
	char opt[32];
	snprintf(opt, sizeof opt, "PageSize=%s", ppd);
	for (char *l = strtok(conf, "\n"); l; l = strtok(NULL, "\n")) {
		const char *p = !strncmp(l, "<Printer ", 9) ? l + 9 : !strncmp(l, "<DefaultPrinter ", 16) ? l + 16 : NULL;
		if (!p)
			continue;
		char name[80];
		size_t len = strcspn(p, ">");
		if (len == 0 || len >= sizeof name)
			continue;
		memcpy(name, p, len);
		name[len] = '\0';
		bool ok = isalnum((unsigned char)name[0]);
		for (const char *c = name; *c; c++)
			ok &= isalnum((unsigned char)*c) || *c == '-' || *c == '_';
		if (!ok)
			continue;
		const char *argv[] = {LPADMIN, "-p", name, "-o", opt, NULL};
		run(argv);
	}
	free(conf);
}

int main(int argc, char **argv)
{
	/* Who asked (pkexec's word), then nothing more from whoever started it: not its
	 * environment, not its umask. */
	if (geteuid() != 0)
		fail("this runs as root, through pkexec");
	find_caller();
	clearenv();
	setenv("PATH", "/usr/sbin:/usr/bin:/sbin:/bin", 1);
	umask(022);
	if (argc < 2)
		usage();
	const char *op = argv[1];
	/* Each task's arguments, exactly. */
	struct { const char *op; int args; } ops[] = {
		{"timezone", 1}, {"network-time", 1}, {"set-time", 1}, {"autologin", 1}, {"real-name", 1},
		{"picture", 0}, {"picture-remove", 0}, {"brightness", 2}, {"keyboard", 1}, {"auto-update", 1},
		{"login-wallpaper", 0}, {"login-wallpaper-remove", 0}, {"wifi-password", 1}, {"date-time", 2},
		{"printer-add", 3}, {"printer-remove", 1}, {"printer-pause", 1}, {"printer-resume", 1}, {"paper-size", 1},
	};
	int want = -1;
	for (size_t i = 0; i < sizeof ops / sizeof *ops; i++)
		if (!strcmp(op, ops[i].op))
			want = ops[i].args;
	if (want < 0 || argc != want + 2)
		usage();
	const char *a = argc > 2 ? argv[2] : "";
	bool on = !strcmp(a, "on");
	if ((!strcmp(op, "network-time") || !strcmp(op, "autologin") || !strcmp(op, "auto-update")) && !on && strcmp(a, "off"))
		usage();
	if (!strcmp(op, "date-time")) {
		/* The same three tasks, each argument checked exactly as when asked for on its own. */
		const char *b = argv[3];
		if (!strcmp(a, "timezone"))
			set_timezone(b);
		else if (!strcmp(a, "network-time") && (!strcmp(b, "on") || !strcmp(b, "off")))
			network_time(!strcmp(b, "on"));
		else if (!strcmp(a, "set-time"))
			set_time(b);
		else
			usage();
		return 0;
	}
	if (!strcmp(op, "timezone"))
		set_timezone(a);
	else if (!strcmp(op, "network-time"))
		network_time(on);
	else if (!strcmp(op, "set-time"))
		set_time(a);
	else if (!strcmp(op, "autologin"))
		autologin(on);
	else if (!strcmp(op, "real-name"))
		real_name(a);
	else if (!strcmp(op, "picture"))
		picture();
	else if (!strcmp(op, "picture-remove"))
		picture_remove();
	else if (!strcmp(op, "login-wallpaper"))
		login_wallpaper();
	else if (!strcmp(op, "login-wallpaper-remove"))
		login_wallpaper_remove();
	else if (!strcmp(op, "brightness"))
		brightness(a, argv[3]);
	else if (!strcmp(op, "keyboard"))
		keyboard(a);
	else if (!strcmp(op, "auto-update"))
		auto_update(on);
	else if (!strcmp(op, "wifi-password"))
		wifi_password(a);
	else if (!strcmp(op, "printer-add"))
		printer_add(a, argv[3], argv[4]);
	else if (!strcmp(op, "printer-remove"))
		printer_remove(a);
	else if (!strcmp(op, "printer-pause") || !strcmp(op, "printer-resume"))
		printer_pause(a, !strcmp(op, "printer-pause"));
	else if (!strcmp(op, "paper-size"))
		paper_size(a);
	return 0;
}
