/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-diskutil-helper: the few things Disk Utility does as root that udisks can't. Run
 * only through pkexec, which has asked polkit first (org.g4linux.diskutil.policy: an
 * action for each task, by the first argument, so each asks for what it should), and
 * which says who asked (PKEXEC_UID).
 *
 *   erase DEVICE SCHEME FORMAT NAME   erase a whole removable disk with a new partition
 *                                     map (SCHEME mbr, gpt or apm) and one volume, or one
 *                                     partition of it (SCHEME -); FORMAT fat32, exfat,
 *                                     hfsplus or ext4; the volume named NAME
 *   restore DISK [verify]             the disk image on standard input, written over a
 *                                     whole removable disk, then read back and compared
 *   burn DRIVE SPEED [blank] [verify] [eject] [simulate]
 *                                     the disc image on standard input, burned to the disc
 *                                     in DRIVE at SPEED (0: the slowest it offers, or a
 *                                     speed such as 4 or 2.4 for 4x or 2.4x)
 *   blank DRIVE                       erase the rewritable disc in DRIVE
 *   disc-info DRIVE                   the disc in DRIVE, and the speeds it can be burned at
 *   first-aid DEVICE check|repair     check a volume's file system, and repair it
 *
 * What it says goes to standard output a line at a time, for Disk Utility to show:
 *   P PERMILLE TEXT   how far it has got (PERMILLE -1: busy, but no telling how far)
 *   L TEXT            a line for the log
 *   I KEY VALUE       a fact (disc-info, first-aid)
 * It exits 0 when done. Otherwise a message on standard error, for people, and exit
 * status 1 (2: a request it doesn't understand, 3: stopped because Disk Utility went).
 * If Disk Utility goes away (its end of standard output closes) the helper stops what
 * it's doing, and the programs it started, as soon as it can.
 *
 * Safety comes first: every device is checked before anything is done to it. It must
 * be a removable disk (USB, FireWire or a card) or a disc drive, or a partition of one;
 * nothing on the disk may be mounted where the system uses it (never the disk G4 Linux
 * is running from, its bootstrap partition, or the live disc or stick it started from),
 * nor be part of encrypted or LVM storage, nor hold swap or an open disk image; and what
 * is written to must itself be unmounted (Disk Utility unmounts through udisks first).
 * Writes go through O_EXCL, which the kernel refuses while anything holds the device.
 *
 * Plain C and libc. Other programs are started from fixed places with an argument list,
 * never a shell, and a clean environment. Images come in on standard input, opened by
 * Disk Utility as the person using it, so the helper never opens a file for them as
 * root. Each task is noted in syslog and in /var/log/g4-diskutil.log. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <grp.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/cdrom.h>
#include <linux/fs.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

/* A test build (make test-helper) lets loop devices whose files are in TEST_DIR stand in
 * for USB sticks, and files there named *.disc stand in for disc drives; it keeps its
 * log and scratch files there too. An installed helper has none of this. */
#ifdef TEST_DIR
#ifndef LOG_FILE
#define LOG_FILE TEST_DIR "/helper.log"
#endif
#ifndef SCRATCH
#define SCRATCH TEST_DIR "/scratch"
#endif
#endif
#ifndef LOG_FILE
#define LOG_FILE "/var/log/g4-diskutil.log"
#endif
#ifndef SCRATCH
#define SCRATCH "/var/tmp/g4-diskutil"
#endif

#define MiB (1024ULL * 1024ULL)
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

/* ---- Saying things ---- */

/* snprintf, for text that may be cut short on purpose (names, messages). */
static __attribute__((format(printf, 3, 4))) void sfmt(char *buf, size_t n, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, n, fmt, ap);
	va_end(ap);
}

static char what_now[200];  /* the task, for the log when it ends */
static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void stop_children(void);
static void cleanup(void);

static __attribute__((noreturn, format(printf, 1, 2))) void fail(const char *fmt, ...)
{
	char msg[600];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	stop_children();
	cleanup();
	if (what_now[0])
		note("%s: failed: %s", what_now, msg);
	fprintf(stderr, "g4-diskutil-helper: %s\n", msg);
	exit(1);
}

static __attribute__((noreturn)) void usage(void)
{
	fputs("usage: pkexec g4-diskutil-helper erase DEVICE mbr|gpt|apm|- fat32|exfat|hfsplus|ext4 NAME |\n"
	      "         restore DISK [verify] < IMAGE | burn DRIVE SPEED [blank] [verify] [eject] [simulate] < IMAGE |\n"
	      "         blank DRIVE | disc-info DRIVE | first-aid DEVICE check|repair\n", stderr);
	exit(2);
}

/* Disk Utility went away: stop, and say so in the log. */
static __attribute__((noreturn)) void gone(void)
{
	stop_children();
	cleanup();
	if (what_now[0])
		note("%s: stopped (Disk Utility closed or stopped it)", what_now);
	exit(3);
}

/* A line to Disk Utility, written whole. */
static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
	char line[1100];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof line - 1, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n > sizeof line - 2)
		n = sizeof line - 2;
	line[n++] = '\n';
	const char *p = line;
	while (n > 0) {
		ssize_t w = write(1, p, (size_t)n);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			gone();
		p += w;
		n -= (int)w;
	}
}

static void progress(int permille, const char *text) { say("P %d %s", permille, text); }

/* A line from another program, made safe to show: no control characters. */
static void clean_line(char *s)
{
	for (unsigned char *c = (unsigned char *)s; *c; c++)
		if (*c < 32 || *c == 127)
			*c = ' ';
	size_t n = strlen(s);
	while (n && s[n - 1] == ' ')
		s[--n] = 0;
}

/* ---- Who asked, and the log ---- */

static uid_t caller_uid;
static gid_t caller_gid;
static char caller_name[64] = "?";

static void find_caller(void)
{
	const char *s = getenv("PKEXEC_UID");
	char *end;
	errno = 0;
	unsigned long uid = s && *s ? strtoul(s, &end, 10) : 0;
	if (!s || !*s || *end || errno)
		fail("run this through pkexec (Disk Utility does)");
	struct passwd *p = getpwuid((uid_t)uid);
	if (!p)
		fail("no account has uid %lu", uid);
	caller_uid = p->pw_uid;
	caller_gid = p->pw_gid;
	sfmt(caller_name, sizeof caller_name, "%s", p->pw_name);
}

static void note(const char *fmt, ...)
{
	char msg[700], line[900];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	syslog(LOG_NOTICE, "%s (asked by %s, uid %u)", msg, caller_name, (unsigned)caller_uid);
	time_t now = time(NULL);
	struct tm tm;
	char when[40];
	localtime_r(&now, &tm);
	strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S %z", &tm);
	int n = snprintf(line, sizeof line, "%s [%d] %s (asked by %s, uid %u)\n", when, (int)getpid(), msg, caller_name,
			 (unsigned)caller_uid);
	int fd = open(LOG_FILE, O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0640);
	if (fd < 0)
		return;
	struct stat st;
	/* Only a file of root's, not a link someone left. */
	if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() && n > 0)
		if (write(fd, line, (size_t)MIN(n, (int)sizeof line - 1)) < 0) {
			/* Nothing more to do: syslog has it. */
		}
	close(fd);
}

/* ---- Small file helpers ---- */

static bool read_line(const char *path, char *buf, size_t n)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	ssize_t r = read(fd, buf, n - 1);
	close(fd);
	if (r < 0)
		return false;
	buf[r] = 0;
	buf[strcspn(buf, "\n")] = 0;
	return true;
}

static __attribute__((format(printf, 3, 4))) bool read_linef(char *buf, size_t n, const char *fmt, ...)
{
	char path[PATH_MAX];
	va_list ap;
	va_start(ap, fmt);
	int k = vsnprintf(path, sizeof path, fmt, ap);
	va_end(ap);
	return k > 0 && (size_t)k < sizeof path && read_line(path, buf, n);
}

static __attribute__((format(printf, 1, 2))) long long read_numf(const char *fmt, ...)
{
	char path[PATH_MAX], buf[64];
	va_list ap;
	va_start(ap, fmt);
	int k = vsnprintf(path, sizeof path, fmt, ap);
	va_end(ap);
	if (k <= 0 || (size_t)k >= sizeof path || !read_line(path, buf, sizeof buf))
		return -1;
	char *end;
	long long v = strtoll(buf, &end, 10);
	return end == buf ? -1 : v;
}

static bool exists(const char *path)
{
	struct stat st;
	return lstat(path, &st) == 0;
}

static void trim(char *s)
{
	size_t n = strlen(s);
	while (n && isspace((unsigned char)s[n - 1]))
		s[--n] = 0;
	size_t i = 0;
	while (s[i] && isspace((unsigned char)s[i]))
		i++;
	memmove(s, s + i, strlen(s + i) + 1);
}

/* The directory must be root's, not writable by anyone else, and not a link. */
static void check_dir(const char *dir)
{
	struct stat st;
	if (lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077))
		fail("%s isn't a directory only root can use", dir);
}

/* ---- Other programs ---- */

/* A program, from the places programs are kept (never PATH), or NULL. */
static const char *tool(const char *name)
{
	static char found[8][PATH_MAX];
	static int next;
	static const char *const dirs[] = {
#ifdef TEST_DIR
		TEST_DIR "/bin",
#endif
		"/usr/sbin", "/usr/bin", "/sbin", "/bin",
	};
	for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
		char *p = found[next];
		sfmt(p, PATH_MAX, "%s/%s", dirs[i], name);
		struct stat st;
		if (!stat(p, &st) && S_ISREG(st.st_mode) && (st.st_mode & 0111) && !(st.st_mode & 022)) {
			next = (next + 1) % 8;
			return p;
		}
	}
	return NULL;
}

static const char *need_tool(const char *name, const char *package)
{
	const char *t = tool(name);
	if (!t)
		fail("%s isn't installed (it comes with %s)", name, package);
	return t;
}

/* The programs running now, to stop if Disk Utility goes. */
static pid_t kids[4];
#ifdef TEST_DIR
/* A test build runs cdrskin as the person asking when its "drive" is a test file: as
 * root, cdrskin won't write to a file (only to /dev/null) without /root/cdrskin_permissions. */
static bool next_as_caller;
#endif

static void stop_children(void)
{
	for (int i = 0; i < 4; i++)
		if (kids[i] > 0)
			kill(-kids[i], SIGTERM);
	for (int i = 0; i < 4; i++)
		if (kids[i] > 0) {
			for (int t = 0; t < 30 && waitpid(kids[i], NULL, WNOHANG) == 0; t++)
				usleep(100000);
			kill(-kids[i], SIGKILL);
			waitpid(kids[i], NULL, 0);
			kids[i] = 0;
		}
}

static void remember(pid_t pid)
{
	for (int i = 0; i < 4; i++)
		if (!kids[i]) {
			kids[i] = pid;
			return;
		}
}

static void forget(pid_t pid)
{
	for (int i = 0; i < 4; i++)
		if (kids[i] == pid)
			kids[i] = 0;
}

/* Start argv[0] with standard input from in_fd (or nothing), its output into a pipe
 * whose reading end goes in *out. In a process group of its own, so all of it stops. */
static pid_t start(const char *const argv[], int in_fd, int *out)
{
	int p[2];
	if (pipe2(p, O_CLOEXEC))
		fail("can't start %s: %s", argv[0], strerror(errno));
	pid_t pid = fork();
	if (pid < 0)
		fail("can't start %s: %s", argv[0], strerror(errno));
	if (pid == 0) {
		setpgid(0, 0);
		char *envp[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL=C", "HOME=/root", NULL};
		int in = in_fd >= 0 ? in_fd : open("/dev/null", O_RDONLY);
		if (in < 0 || dup2(in, 0) < 0 || dup2(p[1], 1) < 0 || dup2(p[1], 2) < 0)
			_exit(127);
		/* Nothing else of ours: not the image, not the device. */
		for (int fd = 3; fd < 1024; fd++)
			close(fd);
#ifdef TEST_DIR
		if (next_as_caller && (setgroups(0, NULL) || setgid(caller_gid) || setuid(caller_uid)))
			_exit(127);
#endif
		execve(argv[0], (char *const *)argv, envp);
		dprintf(2, "can't run %s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	setpgid(pid, pid);
	remember(pid);
	close(p[1]);
	*out = p[0];
#ifdef TEST_DIR
	next_as_caller = false;
#endif
	return pid;
}

typedef void (*LineFn)(char *line, void *data);
typedef void (*TickFn)(void *data);

/* Read a program's output a line at a time (\r ends one too, for progress), handing
 * each to fn and, if forward, to Disk Utility's log; tick, if given, runs a few times a
 * second. Returns its exit status (128+ for a signal). */
static int follow(pid_t pid, int out, LineFn fn, void *data, bool forward, TickFn tick, void *tdata)
{
	char buf[4096], line[1024];
	size_t len = 0;
	for (;;) {
		struct pollfd pf[2] = {{.fd = out, .events = POLLIN}, {.fd = 1, .events = 0}};
		int r = poll(pf, 2, 250);
		if (r < 0 && errno != EINTR)
			break;
		/* Disk Utility's end of the pipe is gone. */
		if (pf[1].revents & (POLLERR | POLLHUP))
			gone();
		if (tick)
			tick(tdata);
		if (r <= 0 || !(pf[0].revents & (POLLIN | POLLHUP)))
			continue;
		ssize_t n = read(out, buf, sizeof buf);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		for (ssize_t i = 0; i < n; i++) {
			char c = buf[i];
			if (c == '\n' || c == '\r' || len == sizeof line - 1) {
				line[len] = 0;
				clean_line(line);
				if (line[0]) {
					if (forward)
						say("L %s", line);
					if (fn)
						fn(line, data);
				}
				len = 0;
				if (c == '\n' || c == '\r')
					continue;
			}
			line[len++] = c;
		}
	}
	if (len) {
		line[len] = 0;
		clean_line(line);
		if (line[0]) {
			if (forward)
				say("L %s", line);
			if (fn)
				fn(line, data);
		}
	}
	close(out);
	int status;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR) {
			forget(pid);
			return 128;
		}
	forget(pid);
	if (tick)
		tick(tdata);
	return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}

/* Run a program to its end, its output in the log. */
static int run(const char *const argv[], LineFn fn, void *data)
{
	int out;
	pid_t pid = start(argv, -1, &out);
	return follow(pid, out, fn, data, true, NULL, NULL);
}

/* Run a program to its end, keeping its output (not shown) in buf. */
static void keep_line(char *line, void *data)
{
	char *buf = data;
	size_t n = strlen(buf);
	if (n + strlen(line) + 2 < 16384) {
		strcpy(buf + n, line);
		strcat(buf + n, "\n");
	}
}

static int capture(const char *const argv[], char *buf)
{
	buf[0] = 0;
	int out;
	pid_t pid = start(argv, -1, &out);
	return follow(pid, out, keep_line, buf, false, NULL, NULL);
}

/* ---- Devices: what is asked for, and whether Disk Utility may touch it ---- */

typedef struct {
	char path[PATH_MAX];   /* /dev/sdb1, or a test build's stand-in disc drive file */
	char name[32];         /* sdb1 */
	char disk[32];         /* sdb */
	dev_t rdev;
	bool part, optical, file, loop;
	unsigned long long size;
	char what[200];        /* for the log: "SanDisk Cruzer Blade, 16.0 GB" */
} Target;

enum { WANT_DISK = 1, WANT_PART = 2, WANT_OPTICAL = 4 };

static bool all_digits(const char *s)
{
	if (!*s)
		return false;
	for (; *s; s++)
		if (!isdigit((unsigned char)*s))
			return false;
	return true;
}

/* sdX[N], srN, mmcblkN[pN] (and, in a test build, loopN[pN]): the names of the disks
 * and partitions Disk Utility may be asked about. */
static bool good_name(const char *n)
{
	size_t len = strlen(n);
	if (len < 3 || len > 16)
		return false;
	if (!strncmp(n, "sd", 2)) {
		size_t i = 2;
		while (n[i] >= 'a' && n[i] <= 'z')
			i++;
		return i > 2 && i <= 5 && (!n[i] || all_digits(n + i));
	}
	if (!strncmp(n, "sr", 2))
		return all_digits(n + 2);
	const char *pfx = NULL;
	if (!strncmp(n, "mmcblk", 6))
		pfx = "mmcblk";
#ifdef TEST_DIR
	if (!strncmp(n, "loop", 4))
		pfx = "loop";
#endif
	if (!pfx)
		return false;
	const char *s = n + strlen(pfx);
	const char *p = strchr(s, 'p');
	if (!p)
		return all_digits(s);
	char num[16];
	if ((size_t)(p - s) >= sizeof num)
		return false;
	memcpy(num, s, (size_t)(p - s));
	num[p - s] = 0;
	return all_digits(num) && all_digits(p + 1);
}

/* The whole disk a block device (MAJ:MIN) is part of, in disk; false if it isn't one. */
static bool disk_of(dev_t d, char *disk, size_t n, bool *is_part)
{
	char link[PATH_MAX], real[PATH_MAX];
	sfmt(link, sizeof link, "/sys/dev/block/%u:%u", major(d), minor(d));
	if (!realpath(link, real))
		return false;
	char pf[PATH_MAX + 16];
	sfmt(pf, sizeof pf, "%s/partition", real);
	bool part = exists(pf);
	if (part) {
		char *slash = strrchr(real, '/');
		if (!slash)
			return false;
		*slash = 0;
	}
	const char *base = strrchr(real, '/');
	sfmt(disk, n, "%s", base ? base + 1 : real);
	if (is_part)
		*is_part = part;
	return true;
}

/* Where the system keeps itself: a disk with any of these mounted is G4 Linux's own
 * (the live disc or stick is mounted under /mnt/live). */
static bool system_place(const char *dir)
{
	static const char *const exact[] = {"/", "/usr", "/var", "/home", "/opt", "/root", "/srv", "/tmp"};
	for (size_t i = 0; i < sizeof exact / sizeof *exact; i++)
		if (!strcmp(dir, exact[i]))
			return true;
#ifdef TEST_DIR
	/* A test build's pretend system: what's mounted here stands for G4 Linux's own. */
	if (!strncmp(dir, TEST_DIR "/system", strlen(TEST_DIR "/system")))
		return true;
#endif
	return !strcmp(dir, "/boot") || !strncmp(dir, "/boot/", 6) || !strcmp(dir, "/mnt/live") || !strncmp(dir, "/mnt/live/", 10);
}

/* Undo /proc/self/mountinfo's \040-style escapes, in place. */
static void unescape(char *s)
{
	char *o = s;
	for (char *i = s; *i; i++) {
		if (i[0] == '\\' && i[1] >= '0' && i[1] <= '3' && i[2] >= '0' && i[2] <= '7' && i[3] >= '0' && i[3] <= '7') {
			*o++ = (char)((i[1] - '0') * 64 + (i[2] - '0') * 8 + (i[3] - '0'));
			i += 3;
		} else
			*o++ = *i;
	}
	*o = 0;
}

/* Whether a directory has anything in it but . and .. */
static bool has_entries(const char *dir)
{
	DIR *d = opendir(dir);
	if (!d)
		return false;
	struct dirent *e;
	bool any = false;
	while (!any && (e = readdir(d)))
		any = strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
	closedir(d);
	return any;
}

/* Whether device-mapper or RAID holds the disk or any partition of it. */
static bool held(const char *disk)
{
	char p[PATH_MAX];
	sfmt(p, sizeof p, "/sys/block/%s/holders", disk);
	if (has_entries(p))
		return true;
	sfmt(p, sizeof p, "/sys/block/%s", disk);
	DIR *d = opendir(p);
	if (!d)
		return false;
	struct dirent *e;
	bool any = false;
	size_t dl = strlen(disk);
	while (!any && (e = readdir(d))) {
		if (strncmp(e->d_name, disk, dl))
			continue;
		char h[PATH_MAX + 300];
		sfmt(h, sizeof h, "/sys/block/%s/%s/holders", disk, e->d_name);
		any = has_entries(h);
	}
	closedir(d);
	return any;
}

/* Whether anything on the target's disk is in use: mounted, swap, part of encrypted or
 * LVM storage, or holding an open disk image. Fails with the reason if so. For a
 * partition, other partitions mounted where people's volumes go (/run/media, /media)
 * are fine; the partition itself, and anything the system mounts, are not. */
static void check_unused(const Target *t)
{
	/* Mounts */
	FILE *f = fopen("/proc/self/mountinfo", "re");
	if (!f)
		fail("can't read /proc/self/mountinfo: %s", strerror(errno));
	char *line = NULL;
	size_t cap = 0;
	char busy_at[PATH_MAX] = "";
	while (getline(&line, &cap, f) > 0) {
		unsigned maj, min;
		char dir[PATH_MAX];
		/* id parent MAJ:MIN root mount-point ... */
		if (sscanf(line, "%*u %*u %u:%u %*s %4095s", &maj, &min, dir) != 3)
			continue;
		unescape(dir);
		char disk[32];
		bool part;
		dev_t d = makedev(maj, min);
		if (!disk_of(d, disk, sizeof disk, &part) || strcmp(disk, t->disk))
			continue;
		if (system_place(dir)) {
			free(line);
			fclose(f);
			fail("G4 Linux is running from %s (%s is mounted at %s), so Disk Utility won't change it", t->disk,
			     part ? "a partition of it" : "it", dir);
		}
		bool ours = d == t->rdev;
		bool media = !strncmp(dir, "/run/media/", 11) || !strncmp(dir, "/media/", 7);
		/* The device itself, the whole disk, or (for a whole disk) anything on it. */
		if (ours || !t->part || !media)
			sfmt(busy_at, sizeof busy_at, "%s", dir);
	}
	free(line);
	fclose(f);
	if (busy_at[0])
		fail("%s is in use: something on it is mounted at %s. Unmount it first", t->part ? t->name : t->disk, busy_at);

	/* Swap, on a partition or in a file on the disk */
	f = fopen("/proc/swaps", "re");
	if (f) {
		char sw[PATH_MAX];
		if (fscanf(f, "%*[^\n]\n") != 0) {
			/* The heading: nothing to keep. */
		}
		while (fscanf(f, "%4095s %*[^\n]\n", sw) == 1) {
			unescape(sw);
			struct stat st;
			if (stat(sw, &st))
				continue;
			char disk[32];
			dev_t d = S_ISBLK(st.st_mode) ? st.st_rdev : st.st_dev;
			if (disk_of(d, disk, sizeof disk, NULL) && !strcmp(disk, t->disk)) {
				fclose(f);
				fail("G4 Linux uses %s for swap, so Disk Utility won't change it", t->disk);
			}
		}
		fclose(f);
	}

	/* Encrypted or LVM storage (device-mapper, RAID) built on the disk */
	if (held(t->disk))
		fail("%s is part of encrypted or LVM storage the system is using, so Disk Utility won't change it", t->disk);

	/* An open disk image whose file is on the disk */
	for (int i = 0; i < 256; i++) {
		char bf[PATH_MAX];
		if (!read_linef(bf, sizeof bf, "/sys/block/loop%d/loop/backing_file", i))
			continue;
		struct stat st;
		char disk[32];
		if (!stat(bf, &st) && disk_of(st.st_dev, disk, sizeof disk, NULL) && !strcmp(disk, t->disk))
			fail("a disk image on %s is open (%s). Eject it first", t->disk, bf);
	}
}

/* Whether the whole disk is removable: a USB stick or disk, a card, a FireWire disk, or
 * anything the kernel calls removable. Never the Mac's own ATA disk. */
static bool removable(const char *disk)
{
	if (read_numf("/sys/block/%s/removable", disk) == 1)
		return true;
	char link[PATH_MAX], real[PATH_MAX];
	sfmt(link, sizeof link, "/sys/block/%s/device", disk);
	if (!realpath(link, real))
		return false;
	return strstr(real, "/usb") || strstr(real, "/mmc") || strstr(real, "/firewire") || strstr(real, "/fw");
}

static bool optical(const char *disk)
{
	return !strncmp(disk, "sr", 2) && read_numf("/sys/block/%s/device/type", disk) == 5;
}

#ifdef TEST_DIR
/* A test build's stand-in USB stick: a loop device on a file in TEST_DIR. */
static bool test_stick(const char *disk)
{
	char bf[PATH_MAX];
	return !strncmp(disk, "loop", 4) && read_linef(bf, sizeof bf, "/sys/block/%s/loop/backing_file", disk) &&
	       !strncmp(bf, TEST_DIR "/", strlen(TEST_DIR) + 1) && !strstr(bf, "/../");
}
#endif

static void human(unsigned long long b, char *out, size_t n)
{
	if (b >= 1000000000ULL)
		sfmt(out, n, "%.1f GB", b / 1e9);
	else
		sfmt(out, n, "%.0f MB", b / 1e6);
}

/* Check that path names a device Disk Utility may change, and describe it in t. */
static void check_target(const char *path, unsigned want, Target *t)
{
	memset(t, 0, sizeof *t);
	if (strlen(path) >= sizeof t->path)
		fail("not a device: %s", path);
	sfmt(t->path, sizeof t->path, "%s", path);
#ifdef TEST_DIR
	/* A stand-in disc drive: a plain file TEST_DIR/NAME.disc. */
	size_t pl = strlen(path);
	if ((want & WANT_OPTICAL) && !strncmp(path, TEST_DIR "/", strlen(TEST_DIR) + 1) && pl > 5 &&
	    !strcmp(path + pl - 5, ".disc") && !strstr(path, "/../") && !strchr(path + strlen(TEST_DIR) + 1, '/')) {
		struct stat st;
		if (lstat(path, &st) || !S_ISREG(st.st_mode))
			fail("no such test drive: %s", path);
		t->file = t->optical = true;
		sfmt(t->name, sizeof t->name, "test drive");
		sfmt(t->what, sizeof t->what, "test drive %s", path);
		return;
	}
#endif
	if (strncmp(path, "/dev/", 5) || !good_name(path + 5))
		fail("%s isn't a disk Disk Utility can change", path);
	sfmt(t->name, sizeof t->name, "%s", path + 5);
	struct stat st;
	if (lstat(path, &st) || !S_ISBLK(st.st_mode))
		fail("%s isn't a disk (is it still plugged in?)", path);
	t->rdev = st.st_rdev;
	if (!disk_of(t->rdev, t->disk, sizeof t->disk, &t->part))
		fail("%s isn't a disk the system knows", path);
	/* The name must be the device's own, and the disk the one its name says. */
	if (strncmp(t->name, t->disk, strlen(t->disk)) || (!t->part && strcmp(t->name, t->disk)))
		fail("%s isn't what it seems", path);
	t->optical = optical(t->disk);
	t->loop = !strncmp(t->disk, "loop", 4);
	bool ok = removable(t->disk) || t->optical;
#ifdef TEST_DIR
	ok = ok || test_stick(t->disk);
#endif
	if (t->loop
#ifdef TEST_DIR
	    && !test_stick(t->disk)
#endif
	)
		ok = false;
	if (!ok)
		fail("%s isn't a removable disk or a disc drive, and Disk Utility only writes to those", t->disk);
	if ((want & WANT_OPTICAL) && !t->optical)
		fail("%s isn't a disc drive", path);
	if (!(want & WANT_OPTICAL) && t->optical)
		fail("%s is a disc drive: burn or erase discs instead", path);
	if (t->part && !(want & WANT_PART))
		fail("%s is a partition: this needs the whole disk", path);
	if (!t->part && !(want & WANT_DISK))
		fail("%s is a whole disk: this needs one of its partitions", path);
	check_unused(t);
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0) {
		if (ioctl(fd, BLKGETSIZE64, &t->size))
			t->size = 0;
		close(fd);
	}
	char vendor[64] = "", model[96] = "", size[32];
	read_linef(vendor, sizeof vendor, "/sys/block/%s/device/vendor", t->disk);
	read_linef(model, sizeof model, "/sys/block/%s/device/model", t->disk);
	trim(vendor);
	trim(model);
	human(t->size, size, sizeof size);
	sfmt(t->what, sizeof t->what, "%s (%s%s%s, %s)", t->path, vendor, vendor[0] ? " " : "", model[0] ? model : t->disk, size);
}

/* Open the device to write it: exclusively (the kernel refuses while anything holds
 * it), and only if it is still the device that was checked. */
static int open_target(const Target *t, int flags)
{
	int fd = open(t->path, flags | O_EXCL | O_CLOEXEC);
	if (fd < 0)
		fail("can't open %s: %s", t->path, errno == EBUSY ? "it's in use (is something on it mounted?)" : strerror(errno));
	struct stat st;
	if (fstat(fd, &st) || !S_ISBLK(st.st_mode) || st.st_rdev != t->rdev)
		fail("%s changed while Disk Utility was using it", t->path);
	return fd;
}

/* Have the kernel and udev see a disk's partitions as they are now. */
static void settle(const Target *t)
{
	char disk[PATH_MAX];
	sfmt(disk, sizeof disk, "/dev/%s", t->disk);
	for (int i = 0; i < 10; i++) {
		int fd = open(disk, O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			break;
		int r = ioctl(fd, BLKRRPART);
		int e = errno;
		close(fd);
		if (!r || e != EBUSY)
			break;
		usleep(300000);
	}
	const char *udevadm = tool("udevadm");
	if (udevadm) {
		const char *trig[] = {udevadm, "trigger", "--action=change", disk, NULL};
		char out[16384];
		capture(trig, out);
		const char *s[] = {udevadm, "settle", "--timeout=15", NULL};
		capture(s, out);
	}
}

/* ---- Standard input: the image Disk Utility opened ---- */

static unsigned long long image_size(void)
{
	struct stat st;
	int fl = fcntl(0, F_GETFL);
	/* A file opened to be read (not some other kind, nor one only writable). */
	if (fstat(0, &st) || !S_ISREG(st.st_mode) || fl < 0 || (fl & O_ACCMODE) == O_WRONLY)
		fail("the image must come on standard input, as a file opened for reading");
	if (st.st_size <= 0)
		fail("the image is empty");
	return (unsigned long long)st.st_size;
}

static void read_image(void *buf, size_t n, unsigned long long off)
{
	size_t got = 0;
	while (got < n) {
		ssize_t r = pread(0, (char *)buf + got, n - got, (off_t)(off + got));
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			fail("can't read the image: %s", r < 0 ? strerror(errno) : "it ended early");
		got += (size_t)r;
	}
}

/* ---- erase ---- */

/* A volume name as each format allows it. FAT: up to 11 capitals, digits and some
 * punctuation (as the Mac and Windows show it); exFAT: 15 characters; ext4: 16 bytes;
 * Mac OS Extended: 255 characters, no colons. */
static void volume_name(const char *fmt, const char *in, char *out, size_t n)
{
	size_t o = 0;
	if (!strcmp(fmt, "fat32")) {
		for (const char *c = in; *c && o < 11; c++) {
			unsigned char u = (unsigned char)*c;
			if (u >= 128)
				continue;
			if (strchr("\"*+,./:;<=>?[\\]|", u))
				u = '_';
			out[o++] = (char)toupper(u);
		}
		out[o] = 0;
		trim(out);
		if (!out[0])
			sfmt(out, n, "UNTITLED");
		return;
	}
	size_t max_chars = !strcmp(fmt, "exfat") ? 15 : !strcmp(fmt, "ext4") ? 16 : 255;
	bool bytes = !strcmp(fmt, "ext4");
	size_t chars = 0;
	for (const unsigned char *c = (const unsigned char *)in; *c;) {
		size_t len = *c < 0x80 ? 1 : (*c >> 5) == 6 ? 2 : (*c >> 4) == 14 ? 3 : 4;
		if (chars + 1 > max_chars || (bytes && o + len > 16) || o + len >= n)
			break;
		for (size_t k = 0; k < len; k++)
			out[o++] = (char)(c[k] == ':' && !strcmp(fmt, "hfsplus") ? '-' : c[k]);
		c += len;
		chars++;
	}
	out[o] = 0;
	if (!out[0])
		sfmt(out, n, "Untitled");
}

/* A name Disk Utility may give: 1 to 255 bytes of UTF-8, no control characters, not
 * starting with "-" (it goes to other programs as an argument). */
static bool good_volume_name(const char *s)
{
	size_t n = strlen(s);
	if (!n || n > 255 || s[0] == '-' || s[0] == ' ')
		return false;
	for (const unsigned char *c = (const unsigned char *)s; *c;) {
		if (*c < 32 || *c == 127 || *c == '/' || *c == 0xc0 || *c == 0xc1 || *c > 0xf4)
			return false;
		size_t len = *c < 0x80 ? 1 : (*c >> 5) == 6 ? 2 : (*c >> 4) == 14 ? 3 : (*c >> 3) == 30 ? 4 : 0;
		if (!len)
			return false;
		for (size_t k = 1; k < len; k++)
			if ((c[k] & 0xc0) != 0x80)
				return false;
		c += len;
	}
	return true;
}

static int last_partition;
static void find_last_partition(char *line, void *data)
{
	(void)data;
	/* parted -m: "NUMBER:START:END:SIZE:FS:NAME:FLAGS;" */
	char *colon = strchr(line, ':');
	if (!colon)
		return;
	*colon = 0;
	if (all_digits(line))
		last_partition = atoi(line);
}

static void erase(const char *dev, const char *scheme, const char *fmt, const char *name_in)
{
	bool whole = strcmp(scheme, "-") != 0;
	if (whole && strcmp(scheme, "mbr") && strcmp(scheme, "gpt") && strcmp(scheme, "apm"))
		usage();
	if (strcmp(fmt, "fat32") && strcmp(fmt, "exfat") && strcmp(fmt, "hfsplus") && strcmp(fmt, "ext4"))
		usage();
	if (!good_volume_name(name_in))
		fail("that name can't be used: names can't be empty, start with \"-\", or have \"/\" or control characters");
	Target t;
	check_target(dev, whole ? WANT_DISK : WANT_PART, &t);
	char name[300];
	volume_name(fmt, name_in, name, sizeof name);
	const char *mkfs = !strcmp(fmt, "fat32") ? need_tool("mkfs.fat", "dosfstools")
			 : !strcmp(fmt, "exfat") ? need_tool("mkfs.exfat", "exfatprogs")
			 : !strcmp(fmt, "ext4") ? need_tool("mkfs.ext4", "e2fsprogs")
						: need_tool("mkfs.hfsplus", "diskdev_cmds (Mac OS Extended)");
	const char *wipefs = need_tool("wipefs", "util-linux");
	sfmt(what_now, sizeof what_now, "erase %s as %s %s \"%s\"", t.what, whole ? scheme : "a volume", fmt, name);
	note("%s: started", what_now);

	char part[PATH_MAX];
	sfmt(part, sizeof part, "%s", t.path);
	if (whole) {
		const char *parted = need_tool("parted", "parted");
		progress(-1, "Erasing the disk");
		const char *wipe[] = {wipefs, "--all", "--force", t.path, NULL};
		if (run(wipe, NULL, NULL))
			fail("couldn't clear %s", t.path);
		const char *label = !strcmp(scheme, "mbr") ? "msdos" : !strcmp(scheme, "gpt") ? "gpt" : "mac";
		say("L Writing a new partition map (%s)", !strcmp(scheme, "mbr") ? "Master Boot Record"
							  : !strcmp(scheme, "gpt") ? "GUID Partition Map"
										   : "Apple Partition Map");
		const char *mklabel[] = {parted, "-s", t.path, "mklabel", label, NULL};
		if (run(mklabel, NULL, NULL))
			fail("couldn't write a partition map on %s", t.path);
		/* parted's names for the formats, so it marks the partition's type to match. */
		const char *hint = !strcmp(fmt, "fat32") ? "fat32" : !strcmp(fmt, "exfat") ? "ntfs" : !strcmp(fmt, "ext4") ? "ext4" : "hfs+";
		/* MBR's partitions have no names; GUID's and Apple's do. */
		char pname[72];
		sfmt(pname, sizeof pname, "%s", !strcmp(label, "msdos") ? "primary" : name);
		for (char *c = pname; *c; c++)
			if ((unsigned char)*c < 32 || (unsigned char)*c > 126 || *c == '\'' || *c == '"' || *c == '\\')
				*c = '_';
		/* parted splits a word at its spaces, unless it's quoted */
		if (strcmp(label, "msdos")) {
			char q[76];
			sfmt(q, sizeof q, "'%s'", pname);
			sfmt(pname, sizeof pname, "%s", q);
		}
		say("L Making one partition across the disk");
		const char *mkpart[] = {parted, "-s", "-a", "optimal", t.path, "unit", "MiB", "mkpart", pname, hint, "1", "100%", NULL};
		if (run(mkpart, NULL, NULL))
			fail("couldn't make a partition on %s", t.path);
		last_partition = 0;
		const char *print[] = {parted, "-sm", t.path, "unit", "MiB", "print", NULL};
		int out;
		pid_t pid = start(print, -1, &out);
		follow(pid, out, find_last_partition, NULL, false, NULL, NULL);
		if (last_partition < 1)
			fail("the new partition on %s didn't appear", t.path);
		if (!strcmp(label, "msdos") && !strcmp(fmt, "fat32")) {
			char num[8];
			sfmt(num, sizeof num, "%d", last_partition);
			const char *lba[] = {parted, "-s", t.path, "set", num, "lba", "on", NULL};
			run(lba, NULL, NULL);
		}
		settle(&t);
		size_t dl = strlen(t.path);
		sfmt(part, sizeof part, "%s%s%d", t.path, isdigit((unsigned char)t.path[dl - 1]) ? "p" : "", last_partition);
		/* Wait for the partition's device, and make sure it is on this disk. */
		struct stat st;
		int tries = 0;
		while ((lstat(part, &st) || !S_ISBLK(st.st_mode)) && tries++ < 100)
			usleep(100000);
		char disk[32];
		bool is_part;
		if (lstat(part, &st) || !S_ISBLK(st.st_mode) || !disk_of(st.st_rdev, disk, sizeof disk, &is_part) || !is_part ||
		    strcmp(disk, t.disk))
			fail("the new partition %s didn't appear", part);
	} else {
		const char *wipe[] = {wipefs, "--all", "--force", t.path, NULL};
		if (run(wipe, NULL, NULL))
			fail("couldn't clear %s", t.path);
	}

	progress(-1, "Formatting");
	char owner[64];
	sfmt(owner, sizeof owner, "root_owner=%u:%u", (unsigned)caller_uid, (unsigned)caller_gid);
	int r;
	if (!strcmp(fmt, "fat32")) {
		say("L Formatting %s as MS-DOS (FAT32), named %s", part, name);
		/* FAT32 needs room: small cards get FAT16, as a Mac would make them. */
		unsigned long long psize = 0;
		int fd = open(part, O_RDONLY | O_CLOEXEC);
		if (fd >= 0) {
			if (ioctl(fd, BLKGETSIZE64, &psize))
				psize = 0;
			close(fd);
		}
		if (psize >= 256 * MiB) {
			const char *a[] = {mkfs, "-F", "32", "-n", name, part, NULL};
			r = run(a, NULL, NULL);
		} else {
			const char *a[] = {mkfs, "-n", name, part, NULL};
			r = run(a, NULL, NULL);
		}
	} else if (!strcmp(fmt, "exfat")) {
		say("L Formatting %s as ExFAT, named %s", part, name);
		const char *a[] = {mkfs, "-L", name, part, NULL};
		r = run(a, NULL, NULL);
	} else if (!strcmp(fmt, "ext4")) {
		say("L Formatting %s as Linux (ext4), named %s", part, name);
		const char *a[] = {mkfs, "-F", "-q", "-L", name, "-E", owner, part, NULL};
		r = run(a, NULL, NULL);
	} else {
		say("L Formatting %s as Mac OS Extended, named %s", part, name);
		const char *a[] = {mkfs, "-v", name, part, NULL};
		r = run(a, NULL, NULL);
	}
	if (r)
		fail("couldn't format %s", part);
	settle(&t);
	say("I volume %s", part);
	progress(1000, "Done");
	note("%s: done (%s)", what_now, part);
}

/* ---- restore ---- */

static void restore(const char *dev, bool verify)
{
	unsigned long long size = image_size();
	Target t;
	check_target(dev, WANT_DISK, &t);
	char a[32], b[32];
	human(size, a, sizeof a);
	human(t.size, b, sizeof b);
	if (size > t.size)
		fail("the image (%s) is bigger than %s (%s)", a, t.disk, b);
	const char *wipefs = need_tool("wipefs", "util-linux");
	sfmt(what_now, sizeof what_now, "restore %s from a %llu-byte image%s", t.what, size, verify ? ", verified" : "");
	note("%s: started", what_now);

	/* Clear what's there first: an old GUID map keeps a copy at the end of the disk. */
	const char *wipe[] = {wipefs, "--all", "--force", t.path, NULL};
	if (run(wipe, NULL, NULL))
		fail("couldn't clear %s", t.path);
	int fd = open_target(&t, O_WRONLY);
	const size_t CH = 1 * MiB;
	void *buf = NULL, *back = NULL;
	if (posix_memalign(&buf, 4096, CH) || posix_memalign(&back, 4096, CH))
		fail("out of memory");
	say("L Writing %s to %s", a, t.path);
	time_t last = 0;
	for (unsigned long long off = 0; off < size;) {
		size_t n = (size_t)MIN((unsigned long long)CH, size - off);
		read_image(buf, n, off);
		size_t done = 0;
		while (done < n) {
			ssize_t w = pwrite(fd, (char *)buf + done, n - done, (off_t)(off + done));
			if (w < 0 && errno == EINTR)
				continue;
			if (w <= 0)
				fail("couldn't write to %s at %llu MB: %s", t.path, (off + done) / 1000000, w < 0 ? strerror(errno) : "it's full");
			done += (size_t)w;
		}
		off += n;
		time_t now = time(NULL);
		if (now != last || off == size) {
			char msg[80];
			sfmt(msg, sizeof msg, "Writing: %llu of %llu MB", off / 1000000, size / 1000000);
			progress((int)(off * (verify ? 600 : 950) / size), msg);
			last = now;
		}
	}
	progress(verify ? 600 : 950, "Finishing writing");
	if (fsync(fd))
		fail("couldn't finish writing %s: %s", t.path, strerror(errno));
	ioctl(fd, BLKFLSBUF, 0);
	close(fd);

	if (verify) {
		/* Read it back past the cache, and compare with the image. */
		say("L Reading %s back to check it", t.path);
		fd = open(t.path, O_RDONLY | O_DIRECT | O_CLOEXEC);
		if (fd < 0)
			fail("can't read %s back: %s", t.path, strerror(errno));
		struct stat st;
		if (fstat(fd, &st) || st.st_rdev != t.rdev)
			fail("%s changed while Disk Utility was using it", t.path);
		for (unsigned long long off = 0; off < size;) {
			size_t n = (size_t)MIN((unsigned long long)CH, size - off);
			/* Direct reads come in whole 4 KB pieces; the image may end mid-way. */
			size_t rn = (n + 4095) & ~(size_t)4095;
			if (off + rn > t.size)
				rn = (size_t)(t.size - off);
			size_t got = 0;
			while (got < n) {
				ssize_t r = pread(fd, (char *)back + got, rn - got, (off_t)(off + got));
				if (r < 0 && errno == EINTR)
					continue;
				if (r <= 0)
					fail("couldn't read %s back at %llu MB: %s", t.path, (off + got) / 1000000,
					     r < 0 ? strerror(errno) : "it ended early");
				got += (size_t)r;
			}
			read_image(buf, n, off);
			if (memcmp(buf, back, n)) {
				size_t i = 0;
				while (i < n && ((char *)buf)[i] == ((char *)back)[i])
					i++;
				fail("%s doesn't hold what was written (from %llu MB in): it may be failing. Try another",
				     t.disk, (off + i) / 1000000);
			}
			off += n;
			time_t now = time(NULL);
			if (now != last || off == size) {
				char msg[80];
				sfmt(msg, sizeof msg, "Verifying: %llu of %llu MB", off / 1000000, size / 1000000);
				progress(600 + (int)(off * 380 / size), msg);
				last = now;
			}
		}
		close(fd);
		say("L Every byte matches the image");
	}
	free(buf);
	free(back);
	settle(&t);
	progress(1000, "Done");
	note("%s: done", what_now);
}

/* ---- Discs ---- */

typedef struct {
	char media[64];      /* "CD-R", "DVD-RW sequential recording" */
	char drive[160];     /* "MATSHITA CD-RW CW-8124" */
	bool present, blank, appendable, closed, rw, dvd, dvd_r;
	unsigned long long writable, readable;   /* blocks of 2048 bytes */
	int nspeeds;
	double speed_x[16];
	int speed_k[16];
} Disc;

static void parse_disc_line(char *l, void *data)
{
	Disc *d = data;
	char *v = strchr(l, ':');
	if (!v)
		return;
	v++;
	while (*v == ' ')
		v++;
	if (!strncmp(l, "Media current:", 14)) {
		if (strstr(v, "is not present")) {
			d->present = false;
			return;
		}
		d->present = true;
		sfmt(d->media, sizeof d->media, "%s", v);
		d->rw = strstr(v, "RW") != NULL || strstr(v, "overwriteable") != NULL || strstr(v, "RAM") != NULL;
		d->dvd = !strncmp(v, "DVD", 3);
		d->dvd_r = !strncmp(v, "DVD-R", 5) && strncmp(v, "DVD-RW", 6) && strncmp(v, "DVD-RAM", 7);
	} else if (!strncmp(l, "Media status :", 14)) {
		d->blank = strstr(v, "is blank") != NULL;
		d->appendable = strstr(v, "appendable") != NULL;
		d->closed = strstr(v, "closed") != NULL;
		if (strstr(v, "not present"))
			d->present = false;
	} else if (!strncmp(l, "Media blocks :", 14)) {
		unsigned long long r = 0, w = 0;
		if (sscanf(v, "%llu readable , %llu writable", &r, &w) == 2) {
			d->readable = r;
			d->writable = w;
		}
	} else if (!strncmp(l, "Drive type   :", 14)) {
		char vendor[40] = "", product[60] = "";
		if (sscanf(v, "vendor '%39[^']' product '%59[^']'", vendor, product) == 2) {
			trim(vendor);
			trim(product);
			sfmt(d->drive, sizeof d->drive, "%s %s", vendor, product);
		}
	} else if (!strncmp(l, "Write speed", 11) && d->nspeeds < 16) {
		int k;
		double x;
		if (sscanf(v, "%dk , %lfx", &k, &x) == 2 && x > 0) {
			for (int i = 0; i < d->nspeeds; i++)
				if (d->speed_k[i] == k)
					return;
			d->speed_k[d->nspeeds] = k;
			d->speed_x[d->nspeeds++] = x;
		}
	}
}

static void drive_arg(const Target *t, char *out, size_t n)
{
	sfmt(out, n, "%s%s", t->file ? "stdio:" : "", t->path);
}

static void read_disc(const Target *t, Disc *d, bool speeds)
{
	memset(d, 0, sizeof *d);
	const char *xorriso = need_tool("xorriso", "libisoburn");
	char drv[PATH_MAX + 8];
	drive_arg(t, drv, sizeof drv);
	char out[16384];
	const char *a1[] = {xorriso, "-outdev", drv, "-toc", NULL};
	const char *a2[] = {xorriso, "-outdev", drv, "-toc", "-list_speeds", NULL};
	capture(speeds ? a2 : a1, out);
	for (char *l = strtok(out, "\n"); l; l = strtok(NULL, "\n"))
		parse_disc_line(l, d);
#ifdef TEST_DIR
	/* A stand-in drive is a file: say what disc it pretends to hold, from its name
	 * (NAME.cdr.disc, .cdrw, .dvdr, .dvdrw), and the speeds a Combo drive or a
	 * SuperDrive would offer. */
	if (t->file) {
		const char *m = strstr(t->path, ".cdrw.") ? "CD-RW" : strstr(t->path, ".dvdrw.") ? "DVD-RW sequential recording"
				: strstr(t->path, ".dvdr.") ? "DVD-R sequential recording" : "CD-R";
		sfmt(d->media, sizeof d->media, "%s", m);
		sfmt(d->drive, sizeof d->drive, "TEST %s", strstr(m, "DVD") ? "DVD-RW SuperDrive" : "CD-RW Combo drive");
		d->present = true;
		d->rw = strstr(m, "RW") != NULL;
		d->dvd = strstr(m, "DVD") != NULL;
		d->dvd_r = !strncmp(m, "DVD-R ", 6);
		struct stat st;
		bool empty = !stat(t->path, &st) && st.st_size == 0;
		d->blank = empty;
		d->closed = !empty;
		d->readable = empty ? 0 : (unsigned long long)st.st_size / 2048;
		d->writable = empty ? (d->dvd ? 2295104ULL : 359846ULL) : 0;
		static const double cdx[] = {4, 8, 16, 24}, dvdx[] = {2, 4, 8};
		d->nspeeds = d->dvd ? 3 : 4;
		for (int i = 0; i < d->nspeeds; i++) {
			d->speed_x[i] = d->dvd ? dvdx[i] : cdx[i];
			d->speed_k[i] = (int)(d->speed_x[i] * (d->dvd ? 1385 : 176.4));
		}
	}
#endif
	/* Slowest first. */
	for (int i = 1; i < d->nspeeds; i++)
		for (int j = i; j > 0 && d->speed_k[j - 1] > d->speed_k[j]; j--) {
			int k = d->speed_k[j];
			double x = d->speed_x[j];
			d->speed_k[j] = d->speed_k[j - 1];
			d->speed_x[j] = d->speed_x[j - 1];
			d->speed_k[j - 1] = k;
			d->speed_x[j - 1] = x;
		}
}

static void disc_info(const char *dev)
{
	Target t;
	memset(&t, 0, sizeof t);
	/* Only looking: a mounted disc is fine. */
	if (strncmp(dev, "/dev/", 5) == 0) {
		if (!good_name(dev + 5) || strncmp(dev + 5, "sr", 2))
			fail("%s isn't a disc drive", dev);
		struct stat st;
		if (lstat(dev, &st) || !S_ISBLK(st.st_mode) || !optical(dev + 5))
			fail("%s isn't a disc drive", dev);
		sfmt(t.path, sizeof t.path, "%s", dev);
		sfmt(t.disk, sizeof t.disk, "%s", dev + 5);
		t.optical = true;
	} else
		check_target(dev, WANT_OPTICAL, &t);
	Disc d;
	read_disc(&t, &d, true);
	say("I drive %s", d.drive);
	say("I present %d", d.present);
	if (d.present) {
		say("I media %s", d.media);
		say("I status %s", d.blank ? "blank" : d.appendable ? "appendable" : d.closed ? "closed" : "written");
		say("I rewritable %d", d.rw);
		say("I free %llu", d.writable * 2048);
		say("I used %llu", d.readable * 2048);
		for (int i = 0; i < d.nspeeds; i++)
			say("I speed %g %d", d.speed_x[i], d.speed_k[i]);
	}
}

/* cdrskin's progress: "Track 01:   12 of  640 MB written" and "Blanking ( 12.3% done". */
typedef struct {
	int lo, hi;           /* the stretch of the progress bar this step has */
	const char *doing;
} Step;

static void burn_line(char *l, void *data)
{
	Step *s = data;
	int done, total;
	double pct;
	char msg[120];
	if (sscanf(l, "Track %*d: %d of %d MB written", &done, &total) == 2 && total > 0) {
		sfmt(msg, sizeof msg, "%s: %d of %d MB", s->doing, done, total);
		progress(s->lo + (s->hi - s->lo) * MIN(done, total) / total, msg);
	} else if (strstr(l, "Blanking") && sscanf(strchr(l, '(') ? strchr(l, '(') + 1 : "", "%lf%%", &pct) == 1) {
		sfmt(msg, sizeof msg, "%s: %.0f%%", s->doing, pct);
		progress(s->lo + (int)((s->hi - s->lo) * MIN(pct, 100.0) / 100), msg);
	}
}

static void blank_disc(const Target *t, bool rw, int lo, int hi)
{
	if (!rw)
		fail("this disc isn't rewritable, so it can't be erased");
	const char *cdrskin = need_tool("cdrskin", "libburn");
	char drv[PATH_MAX + 16];
	sfmt(drv, sizeof drv, "dev=%s%s", t->file ? "stdio:" : "", t->path);
	say("L Erasing the disc");
	progress(lo, "Erasing the disc");
	Step s = {lo, hi, "Erasing the disc"};
	const char *a[] = {cdrskin, "-v", drv, "gracetime=0", "blank=as_needed", NULL};
	const char *at[] = {cdrskin, "-v", "--allow_emulated_drives", drv, "gracetime=0", "blank=as_needed", NULL};
#ifdef TEST_DIR
	next_as_caller = t->file;
#endif
	if (run(t->file ? at : a, burn_line, &s))
		fail("the disc couldn't be erased");
}

static void blank(const char *dev)
{
	Target t;
	check_target(dev, WANT_OPTICAL, &t);
	Disc d;
	read_disc(&t, &d, false);
	if (!d.present)
		fail("there's no disc in the drive");
	sfmt(what_now, sizeof what_now, "erase the %s in %s", d.media, t.what);
	note("%s: started", what_now);
	blank_disc(&t, d.rw, 0, 980);
	progress(1000, "Done");
	note("%s: done", what_now);
}

/* Verifying a disc: libburn reads it back (as it reads any disc, not through the
 * kernel's idea of its size) into a scratch file, which is compared with the image as it
 * grows, and emptied behind the comparing so it never fills the disk. */
typedef struct {
	int fd;
	unsigned long long size, compared;
	unsigned long long bad;  /* where they first differ, or ~0 */
	int lo, hi;
	bool unreadable;
	time_t last;
	char *buf, *img;
} Verify;

static void verify_tick(void *data)
{
	Verify *v = data;
	struct stat st;
	if (fstat(v->fd, &st))
		return;
	unsigned long long have = MIN((unsigned long long)st.st_size, v->size);
	while (v->compared < have && v->bad == ~0ULL) {
		size_t n = (size_t)MIN(have - v->compared, (unsigned long long)MiB);
		ssize_t r = pread(v->fd, v->buf, n, (off_t)v->compared);
		if (r <= 0)
			break;
		read_image(v->img, (size_t)r, v->compared);
		if (memcmp(v->buf, v->img, (size_t)r)) {
			size_t i = 0;
			while (i < (size_t)r && v->buf[i] == v->img[i])
				i++;
			v->bad = v->compared + i;
			break;
		}
		unsigned long long from = v->compared & ~4095ULL;
		v->compared += (unsigned long long)r;
		unsigned long long to = v->compared & ~4095ULL;
		if (to > from)
			fallocate(v->fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)from, (off_t)(to - from));
	}
	time_t now = time(NULL);
	if (now != v->last) {
		char msg[80];
		sfmt(msg, sizeof msg, "Verifying: %llu of %llu MB", v->compared / 1000000, v->size / 1000000);
		progress(v->lo + (int)((v->hi - v->lo) * (double)v->compared / (double)v->size), msg);
		v->last = now;
	}
}

static void verify_line(char *l, void *data)
{
	Verify *v = data;
	/* "Media region :   LBA ,   SIZE , - unreadable" */
	unsigned long long lba, n;
	char q[8];
	if (!strncmp(l, "Media region :", 14) && sscanf(l + 14, " %llu , %llu , %7s", &lba, &n, q) == 3 && q[0] == '-' &&
	    lba * 2048 < v->size) {
		v->unreadable = true;
		say("L Unreadable: %llu blocks from block %llu", n, lba);
	}
}

static char scratch_path[PATH_MAX];

static void cleanup(void)
{
	if (scratch_path[0])
		unlink(scratch_path);
	scratch_path[0] = 0;
}

static void verify_disc(const Target *t, unsigned long long size, int lo, int hi)
{
	const char *xorriso = need_tool("xorriso", "libisoburn");
	if (mkdir(SCRATCH, 0700) && errno != EEXIST)
		fail("can't make %s: %s", SCRATCH, strerror(errno));
	check_dir(SCRATCH);
	sfmt(scratch_path, sizeof scratch_path, SCRATCH "/verify-%d", (int)getpid());
	unlink(scratch_path);
	Verify v = {.size = size, .bad = ~0ULL, .lo = lo, .hi = hi};
	v.fd = open(scratch_path, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (v.fd < 0)
		fail("can't make a scratch file in %s: %s", SCRATCH, strerror(errno));
	v.buf = malloc(MiB);
	v.img = malloc(MiB);
	if (!v.buf || !v.img)
		fail("out of memory");
	char drv[PATH_MAX + 8], maxl[40], data_to[PATH_MAX + 16];
	drive_arg(t, drv, sizeof drv);
	sfmt(maxl, sizeof maxl, "max_lba=%llu", (size + 2047) / 2048 - 1);
	sfmt(data_to, sizeof data_to, "data_to=%s", scratch_path);
	say("L Reading the disc back to check it");
	progress(lo, "Verifying");
	const char *a[] = {xorriso, "-outdev", drv, "-check_media", "use=outdev", "what=disc", "min_lba=0", maxl, data_to, "--", NULL};
	int out;
	pid_t pid = start(a, -1, &out);
	int r = follow(pid, out, verify_line, &v, false, verify_tick, &v);
	verify_tick(&v);
	close(v.fd);
	cleanup();
	free(v.buf);
	free(v.img);
	if (v.bad != ~0ULL)
		fail("the disc doesn't hold what was burned (from %llu MB in). Try a slower speed, or another disc", v.bad / 1000000);
	if (v.unreadable || v.compared < size)
		fail("this drive couldn't read the whole disc back (it read %llu of %llu MB). Try a slower speed, or another disc",
		     v.compared / 1000000, size / 1000000);
	if (r)
		fail("the disc couldn't be read back to check it");
	say("L Every byte matches the image");
}

/* A speed: 0 (the slowest), or a number of times 1x, such as 4 or 2.4. */
static bool good_speed(const char *s)
{
	size_t n = strlen(s);
	if (!n || n > 5)
		return false;
	int dots = 0;
	for (const char *c = s; *c; c++)
		if (*c == '.')
			dots++;
		else if (!isdigit((unsigned char)*c))
			return false;
	double v = atof(s);
	return dots <= 1 && s[0] != '.' && s[n - 1] != '.' && v >= 0 && v <= 64;
}

/* Feed the image to cdrskin through a pipe, from a process of its own. */
static pid_t feed(int to, int from, unsigned long long size)
{
	pid_t pid = fork();
	if (pid < 0)
		fail("can't start burning: %s", strerror(errno));
	if (pid == 0) {
		setpgid(0, 0);
		/* Not the reading end: if cdrskin stops, writing must fail, not wait. */
		close(from);
		signal(SIGPIPE, SIG_DFL);
		static char buf[256 * 1024];
		for (unsigned long long off = 0; off < size;) {
			size_t n = (size_t)MIN((unsigned long long)sizeof buf, size - off);
			ssize_t r = pread(0, buf, n, (off_t)off);
			if (r < 0 && errno == EINTR)
				continue;
			if (r <= 0)
				_exit(1);
			for (ssize_t w = 0; w < r;) {
				ssize_t k = write(to, buf + w, (size_t)(r - w));
				if (k < 0 && errno == EINTR)
					continue;
				if (k <= 0)
					_exit(1);
				w += k;
			}
			off += (unsigned long long)r;
		}
		_exit(0);
	}
	setpgid(pid, pid);
	remember(pid);
	return pid;
}

static void burn(int argc, char **argv)
{
	const char *dev = argv[0], *speed = argv[1];
	bool do_blank = false, verify = false, eject = false, simulate = false;
	for (int i = 2; i < argc; i++) {
		if (!strcmp(argv[i], "blank"))
			do_blank = true;
		else if (!strcmp(argv[i], "verify"))
			verify = true;
		else if (!strcmp(argv[i], "eject"))
			eject = true;
		else if (!strcmp(argv[i], "simulate"))
			simulate = true;
		else
			usage();
	}
	if (!good_speed(speed))
		usage();
	unsigned long long size = image_size();
	Target t;
	check_target(dev, WANT_OPTICAL, &t);
	const char *cdrskin = need_tool("cdrskin", "libburn");
	Disc d;
	read_disc(&t, &d, false);
	if (!d.present)
		fail("there's no disc in the drive");
	sfmt(what_now, sizeof what_now, "burn a %llu-byte image to the %s in %s at speed %s%s%s", size, d.media, t.what,
		 speed, verify ? ", verified" : "", simulate ? " (simulated)" : "");
	note("%s: started", what_now);
	int at = 0;
	if (!d.blank) {
		if (!d.rw)
			fail("the disc isn't blank, and it isn't rewritable: use a blank one");
		if (!do_blank)
			fail("the disc isn't blank: erase it first");
		blank_disc(&t, true, 0, 150);
		read_disc(&t, &d, false);
		at = 150;
	}
	if (d.writable && size > d.writable * 2048) {
		char a[32], b[32];
		human(size, a, sizeof a);
		human(d.writable * 2048, b, sizeof b);
		fail("the image (%s) is bigger than the disc holds (%s)", a, b);
	}

	char drv[PATH_MAX + 16], spd[24], tsize[40];
	sfmt(drv, sizeof drv, "dev=%s%s", t.file ? "stdio:" : "", t.path);
	sfmt(spd, sizeof spd, "speed=%s", speed);
	sfmt(tsize, sizeof tsize, "tsize=%llu", size);
	const char *a[24];
	int n = 0;
	a[n++] = cdrskin;
	a[n++] = "-v";
	if (t.file)
		a[n++] = "--allow_emulated_drives";
	a[n++] = drv;
	a[n++] = "gracetime=0";
	a[n++] = spd;
	a[n++] = "--adjust_speed_to_drive";
	/* Disc-at-once suits DVD-R best: DVD players and drives read it most readily. */
	if (d.dvd_r)
		a[n++] = "-dao";
	if (simulate)
		a[n++] = "-dummy";
	a[n++] = tsize;
	a[n++] = "-";
	a[n] = NULL;
	say("L Burning to the %s at %s", d.media, !strcmp(speed, "0") ? "the slowest speed" : speed);
	int p[2];
	if (pipe2(p, O_CLOEXEC))
		fail("can't start burning: %s", strerror(errno));
	pid_t feeder = feed(p[1], p[0], size);
	close(p[1]);
	int out;
#ifdef TEST_DIR
	next_as_caller = t.file;
#endif
	pid_t pid = start(a, p[0], &out);
	close(p[0]);
	Step s = {at, verify ? 650 : 970, simulate ? "Burning (simulated)" : "Burning"};
	int r = follow(pid, out, burn_line, &s, true, NULL, NULL);
	int fs;
	waitpid(feeder, &fs, 0);
	forget(feeder);
	if (r)
		fail("the disc couldn't be burned");
	if (verify && !simulate)
		verify_disc(&t, size, 650, 980);
	if (eject && !t.file) {
		int fd = open(t.path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0) {
			ioctl(fd, CDROM_LOCKDOOR, 0);
			ioctl(fd, CDROMEJECT, 0);
			close(fd);
		}
	}
	progress(1000, "Done");
	note("%s: done", what_now);
}

/* ---- first-aid ---- */

static char fs_type[32];
static void take_type(char *line, void *data)
{
	(void)data;
	if (!fs_type[0])
		sfmt(fs_type, sizeof fs_type, "%s", line);
}

/* The program that checks (or repairs) a file system of this type, in a[]; its name for
 * people in *what. Returns false if Disk Utility can't check this kind. */
static bool fsck_argv(const char *ty, bool repair, const char *dev, const char **a, const char **what)
{
	int n = 0;
	if (!strcmp(ty, "vfat")) {
		*what = "MS-DOS (FAT)";
		a[n++] = need_tool("fsck.fat", "dosfstools");
		a[n++] = repair ? "-a" : "-n";
		if (repair)
			a[n++] = "-w";
		a[n++] = "-v";
	} else if (!strcmp(ty, "exfat")) {
		*what = "ExFAT";
		a[n++] = need_tool("fsck.exfat", "exfatprogs");
		a[n++] = repair ? "-y" : "-n";
		a[n++] = "-v";
	} else if (!strcmp(ty, "ext2") || !strcmp(ty, "ext3") || !strcmp(ty, "ext4")) {
		*what = "Linux (ext)";
		a[n++] = need_tool("e2fsck", "e2fsprogs");
		a[n++] = "-f";
		a[n++] = repair ? "-y" : "-n";
		a[n++] = "-v";
	} else if (!strcmp(ty, "hfsplus")) {
		*what = "Mac OS Extended";
		a[n++] = need_tool("fsck.hfsplus", "diskdev_cmds");
		a[n++] = "-f";
		a[n++] = repair ? "-y" : "-n";
	} else if (!strcmp(ty, "hfs")) {
		*what = "Mac OS Standard";
		a[n++] = need_tool("hfsck", "hfsutils");
		a[n++] = "-v";
		a[n++] = repair ? "-a" : "-n";
	} else
		return false;
	a[n++] = dev;
	a[n] = NULL;
	return true;
}

/* What an exit status means, by each program's convention: 0 clean, 1 repaired (or, only
 * checking, problems found), 2 problems left, -1 the check itself failed. */
static int fsck_meaning(const char *ty, bool repair, int r)
{
	if (r == 0)
		return 0;
	if (!strcmp(ty, "vfat"))
		return r == 1 ? (repair ? 1 : 2) : -1;
	if (!strncmp(ty, "ext", 3) || !strcmp(ty, "exfat"))
		return r == 1 || r == 2 ? (repair ? 1 : 2) : r == 4 ? 2 : -1;
	return 2;
}

static void first_aid(const char *dev, const char *mode)
{
	bool repair = !strcmp(mode, "repair");
	if (!repair && strcmp(mode, "check"))
		usage();
	Target t;
	check_target(dev, WANT_DISK | WANT_PART, &t);
	/* What the volume is, from the device itself. */
	const char *blkid = need_tool("blkid", "util-linux");
	const char *b[] = {blkid, "-p", "-o", "value", "-s", "TYPE", t.path, NULL};
	fs_type[0] = 0;
	int out;
	pid_t pid = start(b, -1, &out);
	follow(pid, out, take_type, NULL, false, NULL, NULL);
	const char *ty = fs_type, *what = "";
	const char *chk[12], *fix[12];
	if (!fsck_argv(ty, false, t.path, chk, &what) || !fsck_argv(ty, true, t.path, fix, &what))
		fail("First Aid can't check this kind of volume (%s)", ty[0] ? ty : "no file system it knows");
	sfmt(what_now, sizeof what_now, "first aid (%s) on %s, %s", repair ? "repair" : "check", t.what, ty);
	note("%s: started", what_now);
	const char *result;
	int r = 0;
	if (!repair) {
		say("L Checking the %s file system on %s", what, t.path);
		progress(-1, "Checking");
		r = run(chk, NULL, NULL);
		int m = fsck_meaning(ty, false, r);
		result = m == 0 ? "ok" : m > 0 ? "problems" : "failed";
	} else {
		/* Repair, then check again; a badly damaged volume can take more than one pass. */
		bool changed = false;
		result = "unrepaired";
		for (int pass = 1; pass <= 3; pass++) {
			say("L %s the %s file system on %s", pass == 1 ? "Checking and repairing" : "Repairing again", what, t.path);
			progress(-1, "Repairing");
			r = run(fix, NULL, NULL);
			int m = fsck_meaning(ty, true, r);
			if (m < 0) {
				result = "failed";
				break;
			}
			changed |= m > 0;
			say("L Checking the repaired file system");
			progress(-1, "Checking");
			r = run(chk, NULL, NULL);
			m = fsck_meaning(ty, false, r);
			if (m < 0) {
				result = "failed";
				break;
			}
			if (m == 0) {
				result = changed ? "repaired" : "ok";
				break;
			}
			changed = true;
		}
	}
	say("I result %s", result);
	progress(1000, "Done");
	note("%s: %s (exit %d)", what_now, result, r);
	if (!strcmp(result, "failed"))
		fail("the check couldn't be finished (%s stopped with %d)", chk[0], r);
}

/* ---- Starting ---- */

static void on_signal(int sig)
{
	(void)sig;
	/* Only async-signal-safe work here: stop the children; main's next write ends it. */
	for (int i = 0; i < 4; i++)
		if (kids[i] > 0)
			kill(-kids[i], SIGTERM);
	_exit(3);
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
	umask(077);
	openlog("g4-diskutil-helper", LOG_PID, LOG_AUTHPRIV);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGHUP, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	if (argc < 2)
		usage();
	const char *op = argv[1];
	int n = argc - 2;
	char **a = argv + 2;
	if (!strcmp(op, "erase") && n == 4)
		erase(a[0], a[1], a[2], a[3]);
	else if (!strcmp(op, "restore") && (n == 1 || (n == 2 && !strcmp(a[1], "verify"))))
		restore(a[0], n == 2);
	else if (!strcmp(op, "burn") && n >= 2 && n <= 6)
		burn(n, a);
	else if (!strcmp(op, "blank") && n == 1)
		blank(a[0]);
	else if (!strcmp(op, "disc-info") && n == 1)
		disc_info(a[0]);
	else if (!strcmp(op, "first-aid") && n == 2)
		first_aid(a[0], a[1]);
	else
		usage();
	return 0;
}
